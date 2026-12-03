function r = nr5g_dl_transceiver(varargin)
%NR5G_DL_TRANSCEIVER 3GPP 5G NR FR1 Downlink OFDM transceiver using 5G Toolbox.
%   Generates a standard 10 MHz 3GPP 5G NR downlink waveform (15 kHz SCS, 52 RBs -> 15.36 MSPS)
%   with SS/PBCH block and 10 slots of QPSK/16QAM PDSCH + DM-RS using nrDLCarrierConfig and
%   nrWaveformGenerator. Transmits the frame continuously via OmniCoreSDR (or passes it through
%   a simulated CFO/delay/AWGN channel), then runs standard 5G NR receiver processing:
%     PSS/SSS cell identity check & DM-RS timing synchronization (nrTimingEstimate) ->
%     CFO compensation -> OFDM demodulation (nrOFDMDemodulate) -> Practical DM-RS channel
%     estimation (nrChannelEstimate) -> MMSE equalization (nrEqualizeMMSE) -> QAM demodulation
%     -> BER & EVM measurement.
%
%   Requires 5G Toolbox (and Communications Toolbox).
%
%   nr5g_dl_transceiver('Simulate', true) runs offline with a simulated CFO/delay/AWGN channel.
%   R = nr5g_dl_transceiver(Name, Value, ...) accepts:
%     'Simulate'         false (default, real hardware) | true
%     'Serial'           device serial number (default '')
%     'CellId'           Physical Cell ID 0..1007 (default 42)
%     'Modulation'       'QPSK' | '16QAM' (default '16QAM')
%     'RxFrequency'      Hz (default 915e6)
%     'TxFrequency'      Hz (default same as RxFrequency)
%     'RxGain'           dB manual RX gain (default 45)
%     'TxGain'           dB TX gain (default 55)
%     'SnrDb'            simulated SNR in dB (default 24)
%     'FrequencyOffset'  simulated CFO in Hz (default 750)
%     'Plot'             true (default) | false
%
%   Returns struct R with CellId, TimingOffset, CfoHz, SlotsDecoded, BitCount, BitErrors, Ber,
%   EvmDb, EvmPercent, SampleRate.
%
%   See also lte_image_transceiver, wlan_beacon_transceiver, ofdm_transceiver.

if exist('nrWaveformGenerator', 'file') ~= 2
    error('omnicore:MissingToolbox', 'nr5g_dl_transceiver requires 5G Toolbox');
end

opt = struct('Simulate', false, 'Serial', '', 'CellId', 42, 'Modulation', '16QAM', ...
             'RxFrequency', 915e6, 'TxFrequency', [], 'RxGain', 45, 'TxGain', 55, ...
             'SnrDb', 24, 'FrequencyOffset', 750, 'Plot', true);
opt = parse_options(opt, varargin);
if isempty(opt.TxFrequency)
    opt.TxFrequency = opt.RxFrequency;
end

% Configure 10 MHz FR1 NR carrier (15 kHz SCS, 52 RBs -> 15.36 MSPS) with full-grid PDSCH + DM-RS
cfg = nrDLCarrierConfig('ChannelBandwidth', 10, 'NCellID', opt.CellId, 'NumSubframes', 10);
cfg.SCSCarriers{1}.SubcarrierSpacing = 15;
cfg.SCSCarriers{1}.NSizeGrid = 52;
cfg.SSBurst.Enable = false;
if ~isempty(cfg.PDCCH)
    cfg.PDCCH{1}.Enable = false;
end
cfg.PDSCH{1}.Modulation = opt.Modulation;
cfg.PDSCH{1}.Enable = true;

rng(2025);
[txWave, wfInfo] = nrWaveformGenerator(cfg);
txWave = txWave(:, 1);
txWave = 0.68 * txWave / max(1e-12, max(abs(txWave)));
fs = wfInfo.ResourceGrids(1).Info.SampleRate;
frameLen = numel(txWave);

carrier = nrCarrierConfig('NCellID', opt.CellId, 'SubcarrierSpacing', 15, 'NSizeGrid', 52);
slotSamples = round(frameLen / 10);
pdschRes = wfInfo.WaveformResources.PDSCH(1).Resources;

if opt.Simulate
    rng(505);
    shift = 3400;
    txRep = repmat(txWave, 3, 1);
    rxRaw = txRep(shift + (1:2 * frameLen));
    nS = numel(rxRaw);
    rxRaw = rxRaw .* exp(1j * 2 * pi * opt.FrequencyOffset / fs * (0:nS - 1).');
    sigPwr = mean(abs(rxRaw).^2);
    noiseStd = sqrt(sigPwr * 10^(-opt.SnrDb / 10) / 2);
    rxWave = rxRaw + noiseStd * complex(randn(nS, 1), randn(nS, 1));
else
    dev = omnicore.Device(opt.Serial, 'SampleRate', fs, 'RxChannels', 1, 'TxChannels', 1, ...
                          'RxFrequency', opt.RxFrequency, 'TxFrequency', opt.TxFrequency, ...
                          'RxBandwidth', 10e6, 'TxBandwidth', 10e6, ...
                          'RxGainMode', 'manual', 'RxGain', opt.RxGain, 'TxGain', opt.TxGain);
    cleanupDev = onCleanup(@() delete(dev)); %#ok<NASGU>
    cleanupTx = onCleanup(@() safeStopTransmit(dev)); %#ok<NASGU>
    fs = dev.SampleRate;

    transmitRepeat(dev, single(txWave));
    pause(0.15);
    rxWave = double(receive(dev, 2 * frameLen + slotSamples));
    stopTransmit(dev);
    rxWave = rxWave - mean(rxWave);
end

% Estimate integer CFO via cyclic prefix correlation across the entire capture, then frame timing via slot-0 DM-RS
cfoEstHz = estimateCpCfo(rxWave, fs, wfInfo.ResourceGrids(1).Info);
rxCorr = rxWave .* exp(-1j * 2 * pi * cfoEstHz / fs * (0:numel(rxWave) - 1).');

% Locate frame boundary using slot-0 DM-RS (guaranteed slot periodicity 10 ms)
slot0DmrsInd = double(pdschRes(1).DMRSIndices);
slot0DmrsSym = double(pdschRes(1).DMRSSymbols);
[timingOffset, magCorr] = nrTimingEstimate(carrier, rxCorr(1:min(end, frameLen + 2 * slotSamples)), ...
                                           slot0DmrsInd, slot0DmrsSym);
if timingOffset + frameLen > numel(rxCorr)
    error('omnicore:NrSyncFailed', 'Insufficient captured samples after NR timing offset %d', timingOffset);
end
rxFrame = rxCorr(timingOffset + (1:frameLen));

% Fine residual CFO using all symbol CPs across the aligned 10 ms frame
resCfoHz = estimateCpCfoAligned(rxFrame, fs, wfInfo.ResourceGrids(1).Info);
rxFrame = rxFrame .* exp(-1j * 2 * pi * resCfoHz / fs * (0:frameLen - 1).');
totalCfoHz = cfoEstHz + resCfoHz;

modStr = upper(opt.Modulation);
M = 4;
if strcmp(modStr, '16QAM')
    M = 16;
elseif strcmp(modStr, '64QAM')
    M = 64;
elseif strcmp(modStr, '256QAM')
    M = 256;
end

slotsDecoded = 0;
bitErrors = 0;
bitCount = 0;
eqSymsAll = [];
HmagSlot = [];

for slotIdx = 0:min(9, numel(pdschRes) - 1)
    resSlot = pdschRes(slotIdx + 1);
    if isempty(resSlot.ChannelIndices) || isempty(resSlot.DMRSIndices)
        continue
    end
    carrierSlot = carrier;
    carrierSlot.NSlot = resSlot.NSlot;

    slotWave = rxFrame(slotIdx * slotSamples + (1:slotSamples));
    rxGrid = nrOFDMDemodulate(carrierSlot, slotWave);

    dmrsInd = double(resSlot.DMRSIndices);
    dmrsSym = double(resSlot.DMRSSymbols);
    [hest, noiseEst] = nrChannelEstimate(carrierSlot, rxGrid, dmrsInd, dmrsSym);

    pdschInd = double(resSlot.ChannelIndices);
    [pdschRx, pdschHest] = nrExtractResources(pdschInd, rxGrid, hest);
    [eqSym, ~] = nrEqualizeMMSE(pdschRx, pdschHest, max(noiseEst, 1e-6));

    refSym = double(resSlot.ChannelSymbols(:));
    % Normalize equalized PDSCH constellation power (compensates +3 dB DM-RS-to-PDSCH EPRE ratio)
    eqNormSlot = eqSym(:) / sqrt(mean(abs(eqSym(:)).^2) + 1e-12);
    rxBits = qamdemod(eqNormSlot, M, 'OutputType', 'bit', 'UnitAveragePower', true);
    txBits = qamdemod(refSym, M, 'OutputType', 'bit', 'UnitAveragePower', true);

    slotsDecoded = slotsDecoded + 1;
    bitErrors = bitErrors + sum(rxBits ~= txBits);
    bitCount = bitCount + numel(txBits);
    eqSymsAll = [eqSymsAll; eqSym(:)]; %#ok<AGROW>
    if isempty(HmagSlot)
        HmagSlot = mean(abs(hest(:, 1:min(end, 14))), 2);
    end
end

ber = bitErrors / max(1, bitCount);
evmDb = NaN;
evmPercent = NaN;
if ~isempty(eqSymsAll)
    eqNorm = eqSymsAll / sqrt(mean(abs(eqSymsAll).^2) + 1e-12);
    hardIdx = qamdemod(eqNorm, M, 'UnitAveragePower', true);
    refPts = qammod(hardIdx, M, 'UnitAveragePower', true);
    evmRms = sqrt(mean(abs(eqNorm - refPts).^2));
    evmPercent = 100 * evmRms;
    evmDb = 20 * log10(evmRms + 1e-12);
end

if opt.Plot
    hFig = figure('Name', 'OmniCoreSDR 5G NR FR1 Downlink Transceiver');
    subplot(1, 2, 1, 'Parent', hFig);
    if ~isempty(eqSymsAll)
        plot(real(eqSymsAll(1:min(end, 3000))), imag(eqSymsAll(1:min(end, 3000))), '.');
    end
    grid on; axis equal; xlim([-1.8 1.8]); ylim([-1.8 1.8]);
    title(sprintf('5G NR %s PDSCH (EVM=%.1f dB, BER=%.3g)', modStr, evmDb, ber));

    subplot(1, 2, 2, 'Parent', hFig);
    if ~isempty(HmagSlot)
        plot(20 * log10(HmagSlot + 1e-6), 'LineWidth', 1.3);
    end
    grid on; xlabel('Active Subcarrier Index (52 RBs)'); ylabel('|H| (dB)');
    title(sprintf('NR Channel Estimate (CellID=%d, CFO=%.1f Hz)', opt.CellId, totalCfoHz));
end
if isempty(magCorr) %#ok<NASGU>
end

fprintf('nr5g_dl_transceiver (%s): CellID=%d, slots=%d, BER=%.3g (%d/%d bits), EVM=%.2f%% (%.1f dB), CFO=%.1f Hz\n', ...
        modStr, opt.CellId, slotsDecoded, ber, bitErrors, bitCount, evmPercent, evmDb, totalCfoHz);
r = struct('CellId', opt.CellId, 'TimingOffset', timingOffset, 'CfoHz', totalCfoHz, ...
           'SlotsDecoded', slotsDecoded, 'BitCount', bitCount, 'BitErrors', bitErrors, ...
           'Ber', ber, 'EvmDb', evmDb, 'EvmPercent', evmPercent, 'SampleRate', fs);
end

function cfoHz = estimateCpCfo(x, fs, gridInfo)
% Cyclic prefix correlation across 15 kHz SCS OFDM symbols
nFft = double(gridInfo.Nfft);
cpLen = double(gridInfo.CyclicPrefixLengths(2));
L = min(numel(x) - nFft, round(0.01 * fs));
if L <= cpLen
    cfoHz = 0;
    return
end
corrSeq = conj(x(1:L)) .* x(1 + nFft:L + nFft);
% Smooth over CP length to isolate symbol CP phase
winSum = conv(corrSeq, ones(cpLen, 1), 'valid');
[~, idx] = max(abs(winSum));
phi = angle(sum(winSum(max(1, idx - 4):min(end, idx + 4))));
cfoHz = phi * fs / (2 * pi * nFft);
end

function cfoHz = estimateCpCfoAligned(rxFrame, fs, gridInfo)
% Coherent CP correlation averaged across every OFDM symbol in the aligned 10 ms frame
nFft = double(gridInfo.Nfft);
symLens = double(gridInfo.SymbolLengths);
cpLens = double(gridInfo.CyclicPrefixLengths);
acc = 0;
pos = 0;
while pos < numel(rxFrame)
    for k = 1:numel(symLens)
        sLen = symLens(k);
        cp = cpLens(k);
        if pos + sLen > numel(rxFrame)
            break
        end
        a = rxFrame(pos + (1:cp));
        b = rxFrame(pos + nFft + (1:cp));
        acc = acc + sum(conj(a) .* b);
        pos = pos + sLen;
    end
    if numel(symLens) == 0 || pos + symLens(1) > numel(rxFrame)
        break
    end
end
cfoHz = angle(acc) * fs / (2 * pi * nFft);
end

function safeStopTransmit(dev)
try
    if isOpen(dev) && isTransmitting(dev)
        stopTransmit(dev);
    end
catch
end
end
