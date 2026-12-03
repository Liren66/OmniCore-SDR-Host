function r = fhss_transceiver(varargin)
%FHSS_TRANSCEIVER End-to-end frequency-hopping spread spectrum (FHSS) FDD transceiver.
%   Modeled after MathWorks Communications Toolbox Support Package for Xilinx Zynq-Based Radio
%   examples and OmniCoreSDR's FPGA Fastlock hopping engine (OC_HOP_ENGINE_AXI). Encodes a text
%   message with CRC-16 and a rate-1/2 K=7 convolutional code, block-interleaves coded bits across
%   a pseudo-random frequency-hopping sequence of QPSK bursts shaped by root-raised-cosine filters,
%   and transmits/receives synchronously across hopped RF channels.
%
%   Each hop burst carries Zadoff-Chu preamble and postamble sequences to track per-hop RFPLL phase
%   and timing after Fastlock settling. In simulation mode, an optional narrowband jammer hits one
%   RF channel to demonstrate cross-hop FEC interleaving resilience.
%
%   fhss_transceiver('Simulate', true) runs with simulated per-hop PLL phase, AWGN, and jammer.
%   R = fhss_transceiver(Name, Value, ...) accepts:
%     'Simulate'       false (default, real hardware) | true
%     'Serial'         device serial number (default '')
%     'Frequencies'    vector of RF channels in Hz (default 2.404e9:12e6:2.488e9, 8 channels)
%     'HopSequence'    1-based channel index sequence (default [1 5 3 7 2 6 4 8])
%     'SampleRate'     Hz >= 2.5e6 (default 3.072e6)
%     'DwellUs'        hop dwell time in microseconds (default 2000)
%     'GuardUs'        PLL guard time in microseconds (default 60)
%     'RxGain'         dB manual RX gain (default 35)
%     'TxGain'         dB TX gain (default 45)
%     'Message'        ASCII payload text (default 'OmniCoreSDR FHSS Link!')
%     'JammerChannel'  channel index (1..numel(Frequencies)) jammed in Simulate mode, or []
%                      (default 3; ignored on hardware)
%     'JammerSirDb'    signal-to-jammer ratio in dB on JammerChannel (default -8)
%     'SnrDb'          simulated SNR per sample in dB (default 22)
%     'Plot'           true (default) | false
%
%   Returns struct R with HopFrequenciesHz, HopSequence, HopsProcessed, CompletedHops,
%   RawBitCount, RawBitErrors, RawBer, CodedBitCount, CodedBitErrors, CodedBer, PerHopEvmDb,
%   PerHopRawBer, MeanEvmDb, CrcOk, RecoveredMessage, JammerChannel, SampleRate.
%
%   See also hop_wideband_sweep, qpsk_transceiver, lte_image_transceiver.

if ~license('test', 'Communication_Toolbox')
    error('omnicore:MissingToolbox', 'fhss_transceiver requires Communications Toolbox');
end

opt = struct('Simulate', false, 'Serial', '', 'Frequencies', 2.404e9:12e6:2.488e9, ...
             'HopSequence', [1 5 3 7 2 6 4 8], 'SampleRate', 3.072e6, ...
             'DwellUs', 2000, 'GuardUs', 60, 'RxGain', 35, 'TxGain', 45, ...
             'Message', 'OmniCoreSDR FHSS Link!', 'JammerChannel', 3, ...
             'JammerSirDb', -8, 'SnrDb', 22, 'Plot', true);
opt = parse_options(opt, varargin);

freqs = opt.Frequencies(:).';
hopSeq = opt.HopSequence(:).';
nFreqs = numel(freqs);
nHops = numel(hopSeq);
if nHops < 2 || any(hopSeq < 1) || any(hopSeq > nFreqs) || any(hopSeq ~= round(hopSeq))
    error('omnicore:InvalidArgument', 'HopSequence must contain integer indices in 1..%d', nFreqs);
end

fs = opt.SampleRate;
if ~opt.Simulate && fs < 2.5e6
    error('omnicore:InvalidArgument', 'Hardware SampleRate must be >= 2.5e6 Hz');
end
dwellTicks = round(opt.DwellUs * 1e-6 * fs);
guardTicks = ceil(opt.GuardUs * 1e-6 * fs);

% --- 1. Payload framing, CRC-16, convolutional FEC (K=7, rate 1/2), and cross-hop interleaver ---
msgBytes = uint8(char(opt.Message));
if numel(msgBytes) > 400
    error('omnicore:InvalidArgument', 'Message length must be <= 400 bytes');
end
lenBytes = [uint8(bitshift(numel(msgBytes), -8)); uint8(bitand(numel(msgBytes), 255))];
frameNoCrc = [lenBytes; msgBytes(:)];
crcVal = crc16Ccitt(frameNoCrc);
crcBytes = [uint8(bitshift(crcVal, -8)); uint8(bitand(crcVal, 255))];
txFrameBytes = [frameNoCrc; crcBytes];
txInfoBits = bytesToBits(txFrameBytes);
nInfoBits = numel(txInfoBits);

trellis = poly2trellis(7, [171 133]);
codedBits = convenc([txInfoBits; zeros(6, 1)], trellis);
nCodedBits = numel(codedBits);
padCoded = mod(-nCodedBits, 2 * nHops);
codedBitsPadded = [codedBits; zeros(padCoded, 1)];
codedBitsPerHop = numel(codedBitsPadded) / nHops;
dataSymsPerHop = codedBitsPerHop / 2;

% Row-wise write across hops distributes consecutive coded bits across distinct RF channels.
interleaveMat = reshape(codedBitsPadded, nHops, codedBitsPerHop);

% --- 2. RRC pulse-shaped QPSK burst generation for every hop slot ---
sps = 4;
span = 6;
rolloff = 0.35;
hRrc = rcosdesign(rolloff, span, sps, 'sqrt');

uPre = 3;
nPre = 32;
zcPre = exp(-1j * pi * uPre * (0:nPre - 1).' .* ((0:nPre - 1).' + 1) / nPre);
uPost = 5;
nPost = 16;
zcPost = exp(-1j * pi * uPost * (0:nPost - 1).' .* ((0:nPost - 1).' + 1) / nPost);

preMargin = guardTicks + 32;
activeSpace = dwellTicks - preMargin - 40;
maxSymsFit = floor((activeSpace - span * sps) / sps);
if nPre + dataSymsPerHop + nPost > maxSymsFit
    error('omnicore:InvalidArgument', ...
          'DwellUs (%g us) too short for %d data symbols/hop; increase DwellUs or SampleRate', ...
          opt.DwellUs, dataSymsPerHop);
end
fillSymsLen = max(0, min(maxSymsFit - (nPre + dataSymsPerHop + nPost), 256));
rng(4001);
fillSyms = pskmod(randi([0 3], fillSymsLen, 1), 4, pi/4, 'gray');
nBurstSyms = nPre + dataSymsPerHop + nPost + fillSymsLen;

txHopBursts = complex(zeros(dwellTicks, nHops));
txDataSymsRef = complex(zeros(dataSymsPerHop, nHops));
for h = 1:nHops
    hopBits = interleaveMat(h, :).';
    symIdx = 2 * hopBits(1:2:end) + hopBits(2:2:end);
    dataSyms = pskmod(symIdx, 4, pi/4, 'gray');
    txDataSymsRef(:, h) = dataSyms;
    txSyms = [zcPre; dataSyms; zcPost; fillSyms];
    wave = upfirdn(txSyms, hRrc, sps, 1);
    wave = 0.55 * wave / max(1, max(abs(wave)) / 0.85);
    lenW = numel(wave);
    if preMargin + lenW > dwellTicks
        error('omnicore:InvalidArgument', 'Internal burst length overflow at dwellTicks=%d', dwellTicks);
    end
    txHopBursts(preMargin + (1:lenW), h) = wave;
end
txCycleWave = reshape(txHopBursts, [], 1);

% --- 3. Hardware execution or simulated FHSS channel ---
completedHops = 0;
rxCycleWave = complex(zeros(numel(txCycleWave), 1));
specPower = zeros(nHops, 256);

if opt.Simulate
    rng(707);
    sigPower = mean(abs(txHopBursts(preMargin + 1:end, 1)).^2);
    noiseStd = sqrt(sigPower * 10^(-opt.SnrDb / 10) / 2);
    if ~isempty(opt.JammerChannel)
        jamAmp = sqrt(sigPower * 10^(-opt.JammerSirDb / 10));
    else
        jamAmp = 0;
    end
    rxHopsMat = complex(zeros(dwellTicks, nHops));
    tHop = (0:dwellTicks - 1).' / fs;
    for h = 1:nHops
        ch = hopSeq(h);
        phi = 2 * pi * rand();
        cfoHz = 220 * (2 * rand() - 1);
        sig = txHopBursts(:, h) .* exp(1j * (phi + 2 * pi * cfoHz * tHop));
        sig = sig + noiseStd * complex(randn(dwellTicks, 1), randn(dwellTicks, 1));
        if ~isempty(opt.JammerChannel) && ch == opt.JammerChannel
            fJam = 0.08 * fs;
            sig = sig + jamAmp * exp(1j * (2 * pi * fJam * tHop + 2 * pi * rand()));
        end
        rxHopsMat(:, h) = sig;
    end
    rxCycleWave = reshape(rxHopsMat, [], 1);
    completedHops = nHops * 3;
else
    dev = omnicore.Device(opt.Serial, 'SampleRate', opt.SampleRate, 'RxChannels', 1, ...
                          'TxChannels', 1, 'RxBandwidth', min(56e6, 0.8 * opt.SampleRate), ...
                          'TxBandwidth', min(56e6, 0.8 * opt.SampleRate), ...
                          'RxGainMode', 'manual', 'RxGain', opt.RxGain, 'TxGain', opt.TxGain);
    cleanupDev = onCleanup(@() delete(dev)); %#ok<NASGU>
    cleanupHop = onCleanup(@() safeHopStop(dev)); %#ok<NASGU>
    fs = dev.SampleRate;

    steps = repmat(struct('RxIndex', 1, 'TxIndex', 1), 1, nHops);
    for h = 1:nHops
        steps(h).RxIndex = hopSeq(h);
        steps(h).TxIndex = hopSeq(h);
    end
    dict = hopPrepare(dev, 'RxFrequencies', freqs, 'TxFrequencies', freqs, ...
                      'RxGains', opt.RxGain, 'TxGains', opt.TxGain, 'Steps', steps, ...
                      'DwellUs', opt.DwellUs, 'GuardUs', opt.GuardUs, 'Loop', true);
    dwellTicks = dict.DwellTicks;
    guardTicks = dict.GuardTicks;
    if dwellTicks ~= size(txHopBursts, 1)
        error('omnicore:InvalidArgument', ...
              'Actual hardware SampleRate %.0f Hz yielded dwellTicks=%d != expected %d', ...
              fs, dwellTicks, size(txHopBursts, 1));
    end

    if ~status(dev).TimeValid
        dev.TimeSource = 'internal';
        setTime(dev, 0, 'AtNextPPS', true);
        tWait = tic;
        while ~status(dev).TimeValid && toc(tWait) < 1.5
            pause(0.05);
        end
    end

    cycleLen = numel(txCycleWave);
    nCycles = max(3, ceil(70000 / cycleLen));
    txFull = repmat(single(txCycleWave), nCycles, 1);

    rx = rxStream(dev, 'BufferBytes', 64 * 2^20, 'Timeout', 2);
    tx = txStream(dev, 'Timeout', 2);
    tArmTicks = double(timeTicks(dev)) + round(0.18 * fs);
    tArmSec = tArmTicks / fs;

    start(rx, 'StartTime', tArmSec);
    write(tx, txFull, 'StartTime', tArmSec, 'EndBurst', true);
    hopArm(dev, 'StartTicks', uint64(tArmTicks));

    needSamples = nCycles * cycleLen;
    rxFull = complex(zeros(needSamples, 1));
    got = 0;
    while got < needSamples
        want = min(65536, needSamples - got);
        [blk, meta] = read(rx, want);
        if got == 0 && double(meta.TimeTicks) > tArmTicks
            skip = double(meta.TimeTicks) - tArmTicks;
            got = min(needSamples, skip);
        end
        nTake = min(size(blk, 1), needSamples - got);
        rxFull(got + (1:nTake)) = double(blk(1:nTake));
        got = got + nTake;
    end

    stPre = hopStatus(dev);
    completedHops = double(stPre.CompletedHops);
    st = hopStop(dev);
    completedHops = max(completedHops, double(st.CompletedHops));
    stop(tx);
    stop(rx);

    % Use cycle 2 (or last cycle if nCycles == 1) to avoid any cycle-1 start transient
    pickCycle = min(2, nCycles);
    rxCycleWave = rxFull((pickCycle - 1) * cycleLen + (1:cycleLen));
end

% --- 4. Per-hop matched filter, timing/phase recovery, QPSK demod & spectrogram ---
rxHops = reshape(rxCycleWave, dwellTicks, nHops);
rxInterleaveMat = zeros(nHops, codedBitsPerHop);
perHopEvmDb = nan(1, nHops);
perHopRawBer = nan(1, nHops);
eqConstClean = [];
eqConstJam = [];
nFft = 256;
winFft = 0.5 * (1 - cos(2 * pi * (0:nFft - 1).' / (nFft - 1)));
preWave = upfirdn(zcPre, hRrc, sps, 1);
halfFilterDelay = (numel(hRrc) - 1) / 2;

for h = 1:nHops
    rxHop = rxHops(guardTicks + 1:end, h);

    % Active hop PSD slice for time-frequency plot
    mid = floor(numel(rxHop) / 2);
    segBeg = max(1, mid - nFft / 2 + 1);
    if segBeg + nFft - 1 <= numel(rxHop)
        X = fftshift(fft(rxHop(segBeg:segBeg + nFft - 1) .* winFft, nFft));
        specPower(h, :) = 10 * log10(abs(X(:).').^2 + 1e-18);
    end

    % Locate ZC preamble directly via correlation against pulse-shaped preamble
    [xc, lags] = xcorr(rxHop, preWave);
    validMask = lags >= 0 & lags <= (numel(rxHop) - numel(preWave) - (dataSymsPerHop + nPost) * sps);
    xcValid = abs(xc(validMask));
    lagsValid = lags(validMask);
    [~, pkIdx] = max(xcValid);
    waveStart = lagsValid(pkIdx) + 1;

    % Matched filter whole hop, then sample symbols from aligned start
    rxMf = conv(rxHop, hRrc);
    symZeroOffset = waveStart + 2 * halfFilterDelay;
    idxEnd = symZeroOffset + (nPre + dataSymsPerHop + nPost - 1) * sps;
    if symZeroOffset < 1 || idxEnd > numel(rxMf)
        perHopRawBer(h) = 0.5;
        continue
    end
    sy = rxMf(symZeroOffset:sps:idxEnd);

    rxPre = sy(1:nPre);
    rxData = sy(nPre + (1:dataSymsPerHop));
    rxPost = sy(nPre + dataSymsPerHop + (1:nPost));

    % Linear phase + gain interpolation between ZC preamble and ZC postamble
    hPre = (zcPre' * rxPre) / (zcPre' * zcPre);
    hPost = (zcPost' * rxPost) / (zcPost' * zcPost);
    dPhi = angle(hPost * conj(hPre)) / (nPre + dataSymsPerHop);
    ampEst = 0.5 * (abs(hPre) + abs(hPost));
    tSym = (0:dataSymsPerHop - 1).' + (nPre + 1) / 2;
    hTrack = ampEst * exp(1j * (angle(hPre) + dPhi * tSym));

    eqData = rxData ./ (hTrack + 1e-12);
    evmVal = mean(abs(eqData - txDataSymsRef(:, h)).^2);
    perHopEvmDb(h) = 10 * log10(evmVal + 1e-15);

    symDec = pskdemod(eqData, 4, pi/4, 'gray');
    rxHopBits = reshape([floor(symDec / 2), mod(symDec, 2)].', [], 1);
    rxInterleaveMat(h, :) = rxHopBits.';
    perHopRawBer(h) = mean(rxHopBits ~= interleaveMat(h, :).');

    if opt.Simulate && ~isempty(opt.JammerChannel) && hopSeq(h) == opt.JammerChannel
        eqConstJam = [eqConstJam; eqData]; %#ok<AGROW>
    else
        eqConstClean = [eqConstClean; eqData]; %#ok<AGROW>
    end
end

rawBitsRx = reshape(rxInterleaveMat, [], 1);
rawBitCount = nCodedBits;
rawBitErrors = sum(rawBitsRx(1:nCodedBits) ~= codedBits);
rawBer = rawBitErrors / rawBitCount;

% --- 5. De-interleave & Viterbi FEC decode + CRC-16 check ---
vitBits = vitdec(rawBitsRx(1:nCodedBits), trellis, 34, 'trunc', 'hard');
decInfoBits = vitBits(1:nInfoBits);
codedBitErrors = sum(decInfoBits ~= txInfoBits);
codedBer = codedBitErrors / nInfoBits;

decBytes = uint8(bitsToIntMatrix(decInfoBits, 8));
decLen = double(decBytes(1)) * 256 + double(decBytes(2));
crcOk = false;
recMsg = '';
if numel(decBytes) >= 4 && 2 + decLen + 2 == numel(decBytes)
    crcCalc = crc16Ccitt(decBytes(1:2 + decLen));
    crcRx = double(decBytes(end - 1)) * 256 + double(decBytes(end));
    crcOk = (crcCalc == crcRx);
    recMsg = char(decBytes(3:2 + decLen).');
end

cleanMask = ~isnan(perHopEvmDb);
if opt.Simulate && ~isempty(opt.JammerChannel)
    cleanMask = cleanMask & (hopSeq ~= opt.JammerChannel);
end
meanEvmDb = mean(perHopEvmDb(cleanMask));

if opt.Plot
    hFig = figure('Name', 'OmniCoreSDR FHSS Transceiver');
    subplot(2, 2, 1, 'Parent', hFig);
    tMs = (0:nHops - 1) * opt.DwellUs / 1e3;
    plot(tMs, freqs(hopSeq) / 1e6, '-o', 'LineWidth', 1.4, 'MarkerSize', 6);
    if opt.Simulate && ~isempty(opt.JammerChannel)
        hold on;
        jf = freqs(opt.JammerChannel) / 1e6;
        xl = xlim;
        plot(xl, [jf jf], '--r', 'LineWidth', 1.2);
        text(xl(1) + 0.02 * diff(xl), jf, sprintf(' Jammer Ch %d', opt.JammerChannel), ...
             'Color', 'r', 'VerticalAlignment', 'bottom', 'FontSize', 9);
        hold off;
    end
    grid on; xlabel('Time (ms)'); ylabel('RF Frequency (MHz)');
    title(sprintf('FHSS Hop Pattern (%d channels, %d us dwell)', nFreqs, opt.DwellUs));

    subplot(2, 2, 2, 'Parent', hFig);
    bar(1:nHops, perHopRawBer * 100);
    grid on; xlabel('Hop Slot'); ylabel('Raw Coded BER (%)');
    title(sprintf('Per-Hop Uncoded BER (Overall Raw %.2f%% -> Coded %.2f%%)', ...
                  100 * rawBer, 100 * codedBer));

    subplot(2, 2, 3, 'Parent', hFig);
    if ~isempty(eqConstClean)
        plot(real(eqConstClean), imag(eqConstClean), 'b.');
    end
    if ~isempty(eqConstJam)
        hold on;
        plot(real(eqConstJam), imag(eqConstJam), 'rx');
        hold off;
        legend('Clean Hops', 'Jammed Hop', 'Location', 'best');
    end
    grid on; axis equal; xlim([-2 2]); ylim([-2 2]);
    title(sprintf('Equalized QPSK (Clean Mean EVM %.1f dB)', meanEvmDb));

    subplot(2, 2, 4, 'Parent', hFig);
    fAx = (-nFft/2:nFft/2 - 1) * (fs / nFft) / 1e3;
    imagesc(1:nHops, fAx, specPower.');
    axis xy; colorbar;
    xlabel('Hop Slot'); ylabel('Baseband Offset (kHz)');
    title(sprintf('Per-Hop Baseband PSD | CRC=%d | "%s"', crcOk, recMsg));
end

fprintf('fhss_transceiver: %d hops, raw BER=%.4g (%d/%d), coded BER=%.4g (%d/%d), CRC=%d, msg="%s"\n', ...
        nHops, rawBer, rawBitErrors, rawBitCount, codedBer, codedBitErrors, nInfoBits, crcOk, recMsg);

r = struct('HopFrequenciesHz', freqs(hopSeq), 'HopSequence', hopSeq, 'HopsProcessed', nHops, ...
           'CompletedHops', completedHops, 'RawBitCount', rawBitCount, ...
           'RawBitErrors', rawBitErrors, 'RawBer', rawBer, 'CodedBitCount', nInfoBits, ...
           'CodedBitErrors', codedBitErrors, 'CodedBer', codedBer, ...
           'PerHopEvmDb', perHopEvmDb, 'PerHopRawBer', perHopRawBer, 'MeanEvmDb', meanEvmDb, ...
           'CrcOk', crcOk, 'RecoveredMessage', recMsg, ...
           'JammerChannel', opt.JammerChannel, 'SampleRate', fs);
end

function safeHopStop(dev)
try
    if isOpen(dev)
        st = hopStatus(dev);
        if st.Armed || st.Running
            hopStop(dev);
        end
    end
catch
end
end

function b = bytesToBits(bytes)
b = reshape((dec2bin(bytes(:), 8).' - '0'), [], 1);
end

function vals = bitsToIntMatrix(bits, width)
n = floor(numel(bits) / width);
m = reshape(bits(1:n * width), width, n).';
w = (2 .^ (width - 1:-1:0)).';
vals = m * w;
end

function crc = crc16Ccitt(bytes)
crc = uint16(65535);
poly = uint16(4129); % 0x1021
for k = 1:numel(bytes)
    crc = bitxor(crc, bitshift(uint16(bytes(k)), 8));
    for b = 1:8
        if bitand(crc, uint16(32768)) ~= 0
            crc = bitxor(bitshift(crc, 1), poly);
        else
            crc = bitshift(crc, 1);
        end
    end
end
crc = double(crc);
end
