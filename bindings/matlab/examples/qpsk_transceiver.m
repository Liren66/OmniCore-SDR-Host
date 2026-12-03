function r = qpsk_transceiver(varargin)
%QPSK_TRANSCEIVER End-to-end QPSK transmitter and receiver using Communications Toolbox.
%   Modeled after MathWorks Communications Toolbox Support Package for Xilinx Zynq-Based Radio
%   QPSK Transmitter / Receiver examples. Requires Communications Toolbox.
%
%   Frames carry a Barker-13 preamble, a 16-bit sequence number, ASCII payload bytes
%   ("Hello world 000!"), and CRC-16 checksum bits. The transmitter uses comm.QPSKModulator and
%   comm.RaisedCosineTransmitFilter; the receiver uses comm.RaisedCosineReceiveFilter,
%   comm.CoarseFrequencyCompensator, comm.SymbolSynchronizer, comm.CarrierSynchronizer,
%   comm.PreambleDetector, four-way phase ambiguity resolution, comm.QPSKDemodulator, and
%   comm.CRCDetector.
%
%   qpsk_transceiver('Simulate', true) runs with a simulated channel (LO offset, noise, delay).
%   R = qpsk_transceiver(Name, Value, ...) accepts:
%     'Simulate'     false (default, real hardware) | true
%     'Serial'       device serial number (default '')
%     'SampleRate'   Hz (default 4e6; symbol rate = SampleRate / SamplesPerSymbol)
%     'SamplesPerSymbol'  integer >= 2 (default 4 -> 1 MSym/s)
%     'RxFrequency'  Hz (default 915e6 to avoid 2.4 GHz Wi-Fi interference)
%     'TxFrequency'  Hz (default same as RxFrequency)
%     'RxGain'       dB manual or [] AGC (default 45)
%     'TxGain'       dB (default 55)
%     'Seconds'      run duration in seconds (default 2)
%     'Plot'         true (default) | false
%     'Channel'      simulation channel struct (Delay, Loss, NoiseDb, FrequencyOffset)
%
%   Returns struct R with SentFrames, FramesDecoded, BitCount, BitErrors, Ber, EvmDb, Messages.
%
%   See also ofdm_transceiver, freq_offset_calibration, fm_loopback.

if ~license('test', 'Communication_Toolbox')
    error('omnicore:MissingToolbox', 'qpsk_transceiver requires Communications Toolbox');
end

opt = struct('Simulate', false, 'Serial', '', 'SampleRate', 4e6, 'SamplesPerSymbol', 4, ...
             'RxFrequency', 915e6, 'TxFrequency', [], 'RxGain', 45, 'TxGain', 55, ...
             'Seconds', 2, 'Plot', true, 'Channel', struct('Delay', 400, 'Loss', 20, ...
             'NoiseDb', -65, 'FrequencyOffset', 650));
opt = parse_options(opt, varargin);
if isempty(opt.TxFrequency), opt.TxFrequency = opt.RxFrequency; end

sps = opt.SamplesPerSymbol;
rolloff = 0.5;
span = 10;

% --- Framing constants: Barker-13 (26 bits) + 16-bit seq + 16*8 payload bits + 16-bit CRC ---
barkerGen = comm.BarkerCode('Length', 13, 'SamplesPerFrame', 13);
barkerBits = double(barkerGen() > 0);
preambleBits = kron(barkerBits, [1; 1]);                 % 26 bits -> 13 identical-phase QPSK symbols
payloadStr = 'Hello world ';
msgLenBits = (numel(payloadStr) + 4) * 8;                % e.g. 'Hello world 000!'
crcGen = comm.CRCGenerator('Polynomial', 'z^16 + z^12 + z^5 + 1');
crcDet = comm.CRCDetector('Polynomial', 'z^16 + z^12 + z^5 + 1');

% Gray-coded pi/4-QPSK modulation/demodulation (no deprecation warnings across releases)
qpskMod = @(b) pskmod(2 * b(1:2:end) + b(2:2:end), 4, pi/4, 'gray');
qpskDemod = @(s) reshape([floor(pskdemod(s, 4, pi/4, 'gray') / 2), ...
                          mod(pskdemod(s, 4, pi/4, 'gray'), 2)].', [], 1);
txFilter = comm.RaisedCosineTransmitFilter('RolloffFactor', rolloff, 'FilterSpanInSymbols', span, ...
                                           'OutputSamplesPerSymbol', sps);
rxFilter = comm.RaisedCosineReceiveFilter('RolloffFactor', rolloff, 'FilterSpanInSymbols', span, ...
                                          'InputSamplesPerSymbol', sps, 'DecimationFactor', 1);

% Reference preamble symbols for frame sync and 4-quadrant phase resolution
refPreambleSym = qpskMod(preambleBits);

frameBitsLen = numel(preambleBits) + 16 + msgLenBits + 16; % 26 + 16 + 128 + 16 = 186 bits = 93 sym
frameSyms = frameBitsLen / 2;
framesPerBlock = 60;
samplesPerBlock = framesPerBlock * frameSyms * sps;        % 22320 samples/block

hFig = [];
if opt.Plot
    hFig = figure('Name', 'OmniCoreSDR QPSK Transceiver');
    hConst = subplot(1, 2, 1, 'Parent', hFig);
    hSpec = subplot(1, 2, 2, 'Parent', hFig);
end

expectedBitsMap = containers.Map('KeyType', 'double', 'ValueType', 'any');
sentFrames = 0;
framesDecoded = 0;
bitErrors = 0;
bitCount = 0;
evmSumSq = 0;
evmN = 0;
messages = {};

if opt.Simulate
    link = sdr_link(struct('Simulate', true, 'Serial', opt.Serial, 'SampleRate', opt.SampleRate, ...
                           'RxFrequency', opt.RxFrequency, 'TxFrequency', opt.TxFrequency, ...
                           'RxGain', opt.RxGain, 'TxGain', opt.TxGain, 'Tx', true, 'Stream', true, ...
                           'Channel', opt.Channel));
    cleanup = onCleanup(link.close); %#ok<NASGU>
    fs = link.get('SampleRate');
    rxBlocks = {};
else
    dev = omnicore.Device(opt.Serial, 'SampleRate', opt.SampleRate, 'RxChannels', 1, 'TxChannels', 1, ...
                          'RxFrequency', opt.RxFrequency, 'TxFrequency', opt.TxFrequency, ...
                          'RxBandwidth', max(200e3, 0.8 * opt.SampleRate), ...
                          'TxBandwidth', max(200e3, 0.8 * opt.SampleRate), ...
                          'TxGain', opt.TxGain);
    if isempty(opt.RxGain)
        dev.RxGainMode = 'slow';
    else
        configure(dev, 'RxGainMode', 'manual', 'RxGain', opt.RxGain);
    end
    cleanupDev = onCleanup(@() delete(dev)); %#ok<NASGU>
    cleanupTx = onCleanup(@() safeStopTransmit(dev)); %#ok<NASGU>
    fs = dev.SampleRate;

    % Build seamless periodic super-frame (>= 65472 samples so TX stays continuous via transmitRepeat)
    nCycFrames = 180;
    cycBits = [];
    for f = 1:nCycFrames
        seq = f - 1;
        msgText = sprintf('%s%03d!', payloadStr, mod(seq, 1000));
        seqBits = intToBits(seq, 16);
        payloadCrc = crcGen([seqBits; bytesToBits(uint8(msgText))]);
        cycBits = [cycBits; preambleBits; payloadCrc]; %#ok<AGROW>
        expectedBitsMap(seq) = [seqBits; bytesToBits(uint8(msgText))];
    end
    cycSym = qpskMod(cycBits);
    cycFilt = 0.55 * txFilter([cycSym; cycSym]);
    cycLen = numel(cycSym) * sps;
    txWave = cycFilt(cycLen + (1:cycLen));
    txWave = txWave / max(1, max(abs(txWave)) / 0.8);

    nCap = max(2 * cycLen, round(opt.Seconds * fs));
    sentFrames = ceil(nCap / (frameSyms * sps));
    transmitRepeat(dev, single(txWave));
    pause(0.15);
    rxAll = double(receive(dev, nCap));
    stopTransmit(dev);
    rxAll = rxAll - mean(rxAll);

    nFullBlocks = floor(numel(rxAll) / samplesPerBlock);
    rxBlocks = cell(nFullBlocks, 1);
    for bIdx = 1:nFullBlocks
        rxBlocks{bIdx} = rxAll((bIdx - 1) * samplesPerBlock + (1:samplesPerBlock));
    end
end

coarseFreq = comm.CoarseFrequencyCompensator('Modulation', 'QPSK', 'SampleRate', fs, ...
                                             'FrequencyResolution', 5);
symSync = comm.SymbolSynchronizer('SamplesPerSymbol', sps, 'TimingErrorDetector', 'Gardner (non-data-aided)');
carrierSync = comm.CarrierSynchronizer('Modulation', 'QPSK', 'SamplesPerSymbol', 1, ...
                                       'DampingFactor', 0.707, 'NormalizedLoopBandwidth', 0.005);
preambleDet = comm.PreambleDetector(refPreambleSym, 'Threshold', 8);

carrySym = complex(zeros(0, 1));
blockIdx = 0;
tWall = [];

if opt.Simulate
    link.start();
    t0 = link.now() + round(0.15 * fs);
    txNext = t0;
    rxCursor = t0;
    minBlocks = 5;
    tWall = [];
end

while (opt.Simulate && (isempty(tWall) || blockIdx < minBlocks || toc(tWall) < opt.Seconds)) || ...
      (~opt.Simulate && blockIdx < numel(rxBlocks))
    blockIdx = blockIdx + 1;
    if opt.Simulate
        txBits = [];
        for f = 1:framesPerBlock
            seq = sentFrames;
            sentFrames = sentFrames + 1;
            msgText = sprintf('%s%03d!', payloadStr, mod(seq, 1000));
            msgBits = bytesToBits(uint8(msgText));
            seqBits = intToBits(seq, 16);
            payloadCrc = crcGen([seqBits; msgBits]);
            txBits = [txBits; preambleBits; payloadCrc]; %#ok<AGROW>
            expectedBitsMap(seq) = [seqBits; msgBits];
        end
        txSym = qpskMod(txBits);
        txWave = 0.55 * txFilter(txSym);
        txWave = txWave / max(1, max(abs(txWave)) / 0.8);

        if blockIdx == 1
            link.write(txWave, txNext);
        else
            link.write(txWave, []);
        end
        txNext = txNext + numel(txWave);

        if blockIdx == 1
            continue
        end

        [rxRaw, ~] = link.window(rxCursor, samplesPerBlock);
        rxCursor = rxCursor + samplesPerBlock;
    else
        rxRaw = rxBlocks{blockIdx};
    end

    % Baseband Rx processing chain (Zynq Radio QPSK Receiver architecture)
    rxFilt = rxFilter(rxRaw);
    [rxCoarse, estCfo] = coarseFreq(rxFilt); %#ok<ASGLU>
    rxTimed = symSync(rxCoarse);
    normGain = sqrt(mean(abs(rxTimed).^2) + 1e-12);
    rxTimed = rxTimed / normGain;
    rxLocked = carrierSync(rxTimed);

    % Start wall-clock timer after first-block System object setup/JIT compile
    if isempty(tWall)
        tWall = tic;
    end

    buf = [carrySym; rxLocked];
    [idx, detMetric] = preambleDet(buf); %#ok<ASGLU>
    lastConsumed = 0;
    for m = 1:numel(idx)
        endPreamble = idx(m);
        startPreamble = endPreamble - numel(refPreambleSym) + 1;
        if startPreamble < 1 || startPreamble + frameSyms - 1 > numel(buf)
            continue
        end
        if startPreamble <= lastConsumed
            continue
        end
        candFrame = buf(startPreamble:startPreamble + frameSyms - 1);
        % Resolve 4-way carrier phase ambiguity using known Barker-13 symbols
        bestRot = 1;
        bestCorr = -1;
        for q = 0:3
            rot = exp(-1j * pi / 2 * q);
            angMatch = real(sum(candFrame(1:numel(refPreambleSym)) * rot .* conj(refPreambleSym)));
            if angMatch > bestCorr
                bestCorr = angMatch;
                bestRot = rot;
            end
        end
        aligned = candFrame * bestRot;
        rxBits = double(qpskDemod(aligned(numel(refPreambleSym) + 1:end)));
        [rxData, crcErr] = crcDet(rxBits);
        if crcErr == 0
            framesDecoded = framesDecoded + 1;
            seqDec = bitsToInt(rxData(1:16));
            bytes = uint8(bitsToIntMatrix(rxData(17:end), 8));
            if numel(messages) < 20
                messages{end + 1} = char(bytes.'); %#ok<AGROW>
            end
            if isKey(expectedBitsMap, seqDec)
                refData = expectedBitsMap(seqDec);
                bitErrors = bitErrors + sum(rxData ~= refData);
                bitCount = bitCount + numel(refData);
            end
            % Measure constellation EVM against ideal unit-power QPSK points (skip initial loop transient)
            if framesDecoded > 40
                phaseTrim = angle(sum(aligned(1:numel(refPreambleSym)) .* conj(refPreambleSym)));
                alignedNorm = aligned * exp(-1j * phaseTrim);
                alignedNorm = alignedNorm / sqrt(mean(abs(alignedNorm).^2));
                refSyms = qpskMod([preambleBits; crcGen(rxData)]);
                evmSumSq = evmSumSq + sum(abs(alignedNorm - refSyms).^2);
                evmN = evmN + numel(alignedNorm);
            end
        end
        lastConsumed = startPreamble + frameSyms - 1;
    end
    if lastConsumed > 0 && lastConsumed < numel(buf)
        carrySym = buf(lastConsumed + 1:end);
    elseif numel(buf) > frameSyms
        carrySym = buf(end - frameSyms + 1:end);
    else
        carrySym = buf;
    end

    if opt.Plot && ~isempty(hFig) && isvalid(hFig)
        plot(hConst, real(rxLocked(max(1, end-600):end)), imag(rxLocked(max(1, end-600):end)), '.');
        grid(hConst, 'on'); axis(hConst, 'equal'); xlim(hConst, [-1.8 1.8]); ylim(hConst, [-1.8 1.8]);
        title(hConst, sprintf('QPSK Constellation (decoded %d frames)', framesDecoded));
        [pDb, fAx] = psd_db(rxRaw, fs, 2048);
        plot(hSpec, fAx / 1e6, pDb);
        grid(hSpec, 'on'); xlabel(hSpec, 'Baseband Frequency (MHz)'); ylabel(hSpec, 'Power (dB)');
        title(hSpec, sprintf('RX Baseband Spectrum (%.2f MSPS)', fs / 1e6));
        drawnow('limitrate');
    end
end

ber = NaN;
if bitCount > 0, ber = bitErrors / bitCount; end
evmDb = NaN;
if evmN > 0, evmDb = 10 * log10(evmSumSq / evmN); end

fprintf('qpsk_transceiver: sent %d frames, decoded %d, BER = %.3g (%d/%d bits), EVM = %.1f dB\n', ...
        sentFrames, framesDecoded, ber, bitErrors, bitCount, evmDb);
r = struct('SentFrames', sentFrames, 'FramesDecoded', framesDecoded, ...
           'BitCount', bitCount, 'BitErrors', bitErrors, 'Ber', ber, ...
           'EvmDb', evmDb, 'Messages', {messages});
end

function b = bytesToBits(bytes)
b = reshape((dec2bin(bytes(:), 8).' - '0'), [], 1);
end

function b = intToBits(val, width)
b = double(dec2bin(val, width).' - '0');
end

function v = bitsToInt(bits)
w = 2 .^ (numel(bits) - 1:-1:0);
v = w * double(bits(:));
end

function vals = bitsToIntMatrix(bits, width)
M = reshape(double(bits), width, []);
w = 2 .^ (width - 1:-1:0);
vals = (w * M).';
end

function safeStopTransmit(dev)
try
    if isOpen(dev) && isTransmitting(dev)
        stopTransmit(dev);
    end
catch
end
end
