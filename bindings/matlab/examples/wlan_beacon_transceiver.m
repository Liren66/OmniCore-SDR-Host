function r = wlan_beacon_transceiver(varargin)
%WLAN_BEACON_TRANSCEIVER IEEE 802.11a/g Non-HT OFDM transceiver using WLAN Toolbox.
%   Generates standard IEEE 802.11 Non-HT (CBW20, 20 MSPS) OFDM frames carrying a deterministic
%   PSDU byte payload with CRC-16, transmits them repeatedly via OmniCoreSDR (or a simulated
%   multipath/CFO/AWGN channel), and runs the standard WLAN Toolbox receiver pipeline:
%     wlanPacketDetect -> wlanCoarseCFOEstimate -> wlanSymbolTimingEstimate ->
%     wlanFineCFOEstimate -> wlanLLTFDemodulate -> wlanLLTFChannelEstimate -> wlanNonHTDataRecover
%   to recover and verify the transmitted PSDU bits, BER, EVM, and CFO.
%
%   Requires WLAN Toolbox (and Communications Toolbox).
%
%   wlan_beacon_transceiver('Simulate', true) runs offline with a simulated CFO/AWGN channel.
%   R = wlan_beacon_transceiver(Name, Value, ...) accepts:
%     'Simulate'         false (default, real hardware) | true
%     'Serial'           device serial number (default '')
%     'Mcs'              Non-HT MCS index 0..7 (default 3 = 16-QAM, rate 1/2)
%     'RxFrequency'      Hz (default 915e6 to avoid 2.4 GHz Wi-Fi interference; e.g. 2.412e9)
%     'TxFrequency'      Hz (default same as RxFrequency)
%     'RxGain'           dB manual RX gain (default 45)
%     'TxGain'           dB TX gain (default 55)
%     'SnrDb'            simulated SNR in dB (default 24)
%     'FrequencyOffset'  simulated CFO in Hz (default 1800)
%     'Plot'             true (default) | false
%
%   Returns struct R with PacketsDecoded, BitCount, BitErrors, Ber, EvmDb, CfoHz, Mcs, SampleRate.
%
%   See also ofdm_transceiver, nr5g_dl_transceiver, qpsk_transceiver.

if exist('wlanWaveformGenerator', 'file') ~= 2
    error('omnicore:MissingToolbox', 'wlan_beacon_transceiver requires WLAN Toolbox');
end

opt = struct('Simulate', false, 'Serial', '', 'Mcs', 3, 'RxFrequency', 915e6, ...
             'TxFrequency', [], 'RxGain', 45, 'TxGain', 55, 'SnrDb', 24, ...
             'FrequencyOffset', 1800, 'Plot', true);
opt = parse_options(opt, varargin);
if isempty(opt.TxFrequency)
    opt.TxFrequency = opt.RxFrequency;
end

cbw = 'CBW20';
psduBytes = 128;
cfg = wlanNonHTConfig('ChannelBandwidth', cbw, 'MCS', opt.Mcs, 'PSDULength', psduBytes);
fs = wlanSampleRate(cfg); % 20e6 Hz for CBW20
indRaw = wlanFieldIndices(cfg);
ind = struct();
for f = fieldnames(indRaw).'
    ind.(f{1}) = double(indRaw.(f{1}));
end

rng(2025);
txBits = randi([0 1], cfg.PSDULength * 8, 1);
idleTime = 20e-6;
pktSingle = wlanWaveformGenerator(txBits, cfg, 'NumPackets', 1, 'IdleTime', idleTime);
pktLen = numel(pktSingle);
nRep = max(40, ceil(80000 / pktLen));
txWave = repmat(pktSingle, nRep, 1);
txWave = 0.65 * txWave / max(1e-12, max(abs(txWave)));

if opt.Simulate
    rng(314);
    shift = 650;
    nCap = 8 * pktLen;
    rxRaw = [zeros(shift, 1); txWave(1:nCap - shift)];
    rxRaw = rxRaw .* exp(1j * 2 * pi * opt.FrequencyOffset / fs * (0:nCap - 1).');
    sigPwr = mean(abs(rxRaw).^2);
    noiseStd = sqrt(sigPwr * 10^(-opt.SnrDb / 10) / 2);
    rxWave = rxRaw + noiseStd * complex(randn(nCap, 1), randn(nCap, 1));
else
    dev = omnicore.Device(opt.Serial, 'SampleRate', fs, 'RxChannels', 1, 'TxChannels', 1, ...
                          'RxFrequency', opt.RxFrequency, 'TxFrequency', opt.TxFrequency, ...
                          'RxBandwidth', 20e6, 'TxBandwidth', 20e6, ...
                          'RxGainMode', 'manual', 'RxGain', opt.RxGain, 'TxGain', opt.TxGain);
    cleanupDev = onCleanup(@() delete(dev)); %#ok<NASGU>
    cleanupTx = onCleanup(@() safeStopTransmit(dev)); %#ok<NASGU>
    fs = dev.SampleRate;

    transmitRepeat(dev, single(txWave));
    pause(0.15);
    rxWave = double(receive(dev, max(16 * pktLen, 65536)));
    stopTransmit(dev);
    rxWave = rxWave - mean(rxWave);
end

% Receiver packet search & Non-HT OFDM demodulation
packetsDecoded = 0;
bitErrors = 0;
bitCount = 0;
cfoList = [];
eqSymsAll = [];
searchIdx = 1;
maxIdx = numel(rxWave) - ind.NonHTData(2);

while searchIdx <= maxIdx && packetsDecoded < 12
    pktOffset = wlanPacketDetect(rxWave, cbw, double(searchIdx - 1), 0.88);
    if isempty(pktOffset)
        break
    end
    candStart = searchIdx + pktOffset;
    if candStart + ind.NonHTData(2) - 1 > numel(rxWave)
        break
    end

    % Locate exact packet start first (handle early/late L-STF detection cleanly), then estimate coarse CFO on aligned L-STF
    rxSpanEnd = min(numel(rxWave), candStart + ind.LSIG(2) + 160);
    rxSpan = rxWave(candStart:rxSpanEnd);
    symOff = wlanSymbolTimingEstimate(rxSpan, cbw);
    if isempty(symOff)
        searchIdx = candStart + 16;
        continue
    end

    pktStart = candStart + symOff;
    if pktStart < 1 || pktStart + ind.NonHTData(2) - 1 > numel(rxWave)
        searchIdx = candStart + 16;
        continue
    end
    pktRaw = rxWave(pktStart:pktStart + ind.NonHTData(2) - 1);
    coarseCfo = wlanCoarseCFOEstimate(pktRaw(ind.LSTF(1):ind.LSTF(2)), cbw);
    pktWave = frequencyCorrect(pktRaw, fs, -coarseCfo);

    % Fine CFO estimation from aligned L-LTF
    lltf = pktWave(ind.LLTF(1):ind.LLTF(2));
    fineCfo = wlanFineCFOEstimate(lltf, cbw);
    pktWave = frequencyCorrect(pktWave, fs, -fineCfo);
    totalCfo = coarseCfo + fineCfo;

    % L-LTF channel estimation & noise variance estimation; reject false triggers in Data/idle regions
    lltfDemod = wlanLLTFDemodulate(pktWave(ind.LLTF(1):ind.LLTF(2)), cbw);
    lltfCoh = abs(sum(conj(lltfDemod(:, 1)) .* lltfDemod(:, 2))) / ...
              max(1e-12, sqrt(sum(abs(lltfDemod(:, 1)).^2) * sum(abs(lltfDemod(:, 2)).^2)));
    if lltfCoh < 0.90
        searchIdx = candStart + 16;
        continue
    end
    chanEst = wlanLLTFChannelEstimate(lltfDemod, cbw);
    noiseVar = max(1e-6, helperNoiseEstimate(lltfDemod));

    % Recover L-SIG & Non-HT data PSDU bits + equalized constellation symbols
    lsig = pktWave(ind.LSIG(1):ind.LSIG(2));
    [~, failCheck] = wlanLSIGRecover(lsig, chanEst, noiseVar, cbw);
    if failCheck
        searchIdx = candStart + 16;
        continue
    end

    dataWave = pktWave(ind.NonHTData(1):ind.NonHTData(2));
    [rxBits, eqSym] = wlanNonHTDataRecover(dataWave, chanEst, noiseVar, cfg);

    packetsDecoded = packetsDecoded + 1;
    bitErrors = bitErrors + sum(double(rxBits(:)) ~= txBits(:));
    bitCount = bitCount + numel(txBits);
    cfoList(end + 1) = totalCfo; %#ok<AGROW>
    eqSymsAll = [eqSymsAll; eqSym(:)]; %#ok<AGROW>

    searchIdx = pktStart + ind.NonHTData(2) + 1;
end

ber = NaN;
if bitCount > 0
    ber = bitErrors / bitCount;
end
cfoHz = NaN;
if ~isempty(cfoList)
    cfoHz = mean(cfoList);
end
evmDb = NaN;
if ~isempty(eqSymsAll)
    modOrders = [2 2 4 4 16 16 64 64];
    M = modOrders(opt.Mcs + 1);
    eqNorm = eqSymsAll / sqrt(mean(abs(eqSymsAll).^2) + 1e-12);
    if M == 2
        refPts = sign(real(eqNorm));
        refPts(refPts == 0) = 1;
    else
        hardIdx = qamdemod(eqNorm, M, 'UnitAveragePower', true);
        refPts = qammod(hardIdx, M, 'UnitAveragePower', true);
    end
    evmDb = 20 * log10(sqrt(mean(abs(eqNorm - refPts).^2)) + 1e-12);
end

if opt.Plot
    hFig = figure('Name', 'OmniCoreSDR IEEE 802.11a/g Non-HT Transceiver');
    subplot(1, 2, 1, 'Parent', hFig);
    if ~isempty(eqSymsAll)
        plot(real(eqSymsAll(1:min(end, 1500))), imag(eqSymsAll(1:min(end, 1500))), '.');
    end
    grid on; axis equal; xlim([-1.8 1.8]); ylim([-1.8 1.8]);
    title(sprintf('WLAN MCS %d Constellation (%d pkts, BER=%.3g)', opt.Mcs, packetsDecoded, ber));

    subplot(1, 2, 2, 'Parent', hFig);
    nF = 1024;
    win = 0.5 * (1 - cos(2 * pi * (0:nF - 1).' / (nF - 1)));
    seg = rxWave(1:min(end, nF));
    if numel(seg) < nF, seg(nF) = 0; end
    Pdb = 20 * log10(abs(fftshift(fft(seg .* win, nF))) + 1e-12);
    fAx = (-nF / 2:nF / 2 - 1) * (fs / nF) / 1e6;
    plot(fAx, Pdb - max(Pdb), 'LineWidth', 1.2);
    grid on; xlabel('Baseband Frequency (MHz)'); ylabel('Normalized Power (dB)');
    title(sprintf('WLAN CBW20 Spectrum (EVM=%.1f dB, CFO=%.1f Hz)', evmDb, cfoHz));
end

fprintf('wlan_beacon_transceiver (MCS %d): pkts=%d, BER=%.3g (%d/%d bits), EVM=%.1f dB, CFO=%.1f Hz\n', ...
        opt.Mcs, packetsDecoded, ber, bitErrors, bitCount, evmDb, cfoHz);
r = struct('PacketsDecoded', packetsDecoded, 'BitCount', bitCount, 'BitErrors', bitErrors, ...
           'Ber', ber, 'EvmDb', evmDb, 'CfoHz', cfoHz, 'Mcs', opt.Mcs, 'SampleRate', fs);
end

function y = frequencyCorrect(x, fs, fHz)
y = x .* exp(1j * 2 * pi * fHz / fs * (0:numel(x) - 1).');
end

function nv = helperNoiseEstimate(lltfDemod)
% LLTF repeats twice along symbol dimension 2; half-difference yields noise variance
diffSym = lltfDemod(:, 1) - lltfDemod(:, 2);
nv = real(mean(abs(diffSym).^2) / 2);
end

function safeStopTransmit(dev)
try
    if isOpen(dev) && isTransmitting(dev)
        stopTransmit(dev);
    end
catch
end
end
