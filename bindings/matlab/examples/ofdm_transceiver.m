function r = ofdm_transceiver(varargin)
%OFDM_TRANSCEIVER Pilot-assisted CP-OFDM transmit and receive using Communications Toolbox.
%   Uses comm.OFDMModulator and comm.OFDMDemodulator with QPSK or 16-QAM data subcarriers,
%   4 comb pilots for phase tracking, a two-half Schmidl-Cox short training preamble for
%   packet synchronization & fractional CFO estimation, and a long training symbol for LS
%   channel equalization.
%
%   ofdm_transceiver('Simulate', true) runs with simulated multipath/CFO/AWGN channel.
%   R = ofdm_transceiver(Name, Value, ...) accepts:
%     'Simulate'     false (default) | true
%     'Serial'       device serial number (default '')
%     'SampleRate'   Hz (default 4e6)
%     'RxFrequency'  Hz (default 915e6 to avoid 2.4 GHz Wi-Fi interference)
%     'TxFrequency'  Hz (default same as RxFrequency)
%     'RxGain'       dB (default 35)
%     'TxGain'       dB (default 55)
%     'Modulation'   'QPSK' (default) | '16QAM'
%     'Seconds'      run duration in seconds (default 1.5)
%     'Plot'         true (default) | false
%     'Channel'      simulation channel struct
%
%   Returns struct R with FramesDecoded, BitCount, BitErrors, Ber, EvmDb, CfoHz.
%
%   See also qpsk_transceiver, two_channel_doa.

if ~license('test', 'Communication_Toolbox')
    error('omnicore:MissingToolbox', 'ofdm_transceiver requires Communications Toolbox');
end

opt = struct('Simulate', false, 'Serial', '', 'SampleRate', 4e6, 'RxFrequency', 915e6, ...
             'TxFrequency', [], 'RxGain', 45, 'TxGain', 55, 'Modulation', 'QPSK', ...
             'Seconds', 1.5, 'Plot', true, ...
             'Channel', struct('Delay', 500, 'Loss', 24, 'NoiseDb', -60, 'FrequencyOffset', 950));
opt = parse_options(opt, varargin);
if isempty(opt.TxFrequency), opt.TxFrequency = opt.RxFrequency; end

M = 4;
if strcmpi(opt.Modulation, '16QAM'), M = 16; end
kBits = log2(M);

nFFT = 64;
cpLen = 16;
nSym = 12;
pilotIdx = [12; 26; 40; 54]; % inside active range [7..32, 34..59]
ofdmMod = comm.OFDMModulator('FFTLength', nFFT, 'NumGuardBandCarriers', [6; 5], ...
                             'InsertDCNull', true, 'PilotInputPort', true, ...
                             'PilotCarrierIndices', pilotIdx, 'CyclicPrefixLength', cpLen, ...
                             'NumSymbols', nSym);
ofdmDemod = comm.OFDMDemodulator(ofdmMod);
infoOfdm = info(ofdmMod);
nData = infoOfdm.DataInputSize(1);  % 48 data carriers
nPilots = infoOfdm.PilotInputSize(1);

% Single-symbol OFDM modulator for deterministic Long Training Field (LTF) channel estimation
ltfMod = comm.OFDMModulator('FFTLength', nFFT, 'NumGuardBandCarriers', [6; 5], ...
                            'InsertDCNull', true, 'PilotInputPort', true, ...
                            'PilotCarrierIndices', pilotIdx, 'CyclicPrefixLength', cpLen, ...
                            'NumSymbols', 1);
ltfDemod = comm.OFDMDemodulator(ltfMod);

% Build Short Training Preamble (2 identical 64-sample halves via Zadoff-Chu sequence)
u = 5;
zcHalf = exp(-1j * pi * u * (0:nFFT - 1).' .* ((0:nFFT - 1).' + 1) / nFFT);
stfWave = [zcHalf; zcHalf];                               % 128 samples -> 64-sample repeat

% Two identical Long Training Symbols (160 samples) averaged for low-noise LS channel estimate
rng(2026);
ltfDataSym = (2 * randi([0 1], nData, 1) - 1 + 1j * (2 * randi([0 1], nData, 1) - 1)) / sqrt(2);
ltfPilots = ones(nPilots, 1);
ltfSingle = ltfMod(ltfDataSym, ltfPilots);                % 80 samples
ltfWave = [ltfSingle; ltfSingle];

pilots = repmat([1; 1; -1; 1], 1, nSym);
txBitsRef = randi([0 1], nData * kBits * nSym, 1);
txDataSym = qammod(txBitsRef, M, 'InputType', 'bit', 'UnitAveragePower', true);
txDataGrid = reshape(txDataSym, nData, nSym);
payloadWave = ofdmMod(txDataGrid, pilots);

% Match RMS amplitude between STF, LTF, and OFDM payload (since ifft scales by 1/sqrt(N) internally)
targetRms = 0.22;
stfWave = stfWave / sqrt(mean(abs(stfWave).^2)) * targetRms;
ltfWave = ltfWave / sqrt(mean(abs(ltfWave).^2)) * targetRms;
payloadWave = payloadWave / sqrt(mean(abs(payloadWave).^2)) * targetRms;

frameWave = [zeros(64, 1); stfWave; ltfWave; payloadWave; zeros(64, 1)];
peakScale = max(1, max(abs(frameWave)) / 0.85);
frameWave = frameWave / peakScale;
frameLen = numel(frameWave);

link = sdr_link(struct('Simulate', opt.Simulate, 'Serial', opt.Serial, 'SampleRate', opt.SampleRate, ...
                       'RxFrequency', opt.RxFrequency, 'TxFrequency', opt.TxFrequency, ...
                       'RxGain', opt.RxGain, 'TxGain', opt.TxGain, 'Tx', true, 'Stream', true, ...
                       'Channel', opt.Channel));
cleanup = onCleanup(link.close);
fs = link.get('SampleRate');

hFig = [];
if opt.Plot
    hFig = figure('Name', 'OmniCoreSDR OFDM Transceiver');
    hConst = subplot(1, 2, 1, 'Parent', hFig);
    hChan = subplot(1, 2, 2, 'Parent', hFig);
end

link.start();
t0 = link.now() + round(0.15 * fs);
nBursts = max(3, round(opt.Seconds * 4));
framesDecoded = 0;
bitErrors = 0;
bitCount = 0;
evmAcc = 0;
cfoEstList = [];

for b = 1:nBursts
    tb = t0 + (b - 1) * round(0.08 * fs);
    link.write(frameWave, tb);
    rx = link.window(tb, frameLen + 2000);
    rx = rx - mean(rx);

    % 1) Timing acquisition via matched filter against known STF
    [xc, lags] = xcorr(rx, stfWave);
    [~, pk] = max(abs(xc(lags >= 0)));
    stfStart = lags(find(lags >= 0, 1) + pk - 1) + 1;
    if stfStart < 1 || stfStart + numel(stfWave) + numel(ltfWave) + numel(payloadWave) - 1 > numel(rx)
        continue
    end

    % 2) Joint CFO estimation from two identical 64-sample STF halves (and refined on two 80-sample LTF halves)
    h1 = rx(stfStart:stfStart + nFFT - 1);
    h2 = rx(stfStart + nFFT:stfStart + 2 * nFFT - 1);
    cfoRadPerSample = angle(sum(conj(h1) .* h2)) / nFFT;

    % Apply coarse CFO compensation across LTF + payload, then refine residual CFO using LTF repeat
    rxSync = rx(stfStart + numel(stfWave):end);
    nComp = numel(ltfWave) + numel(payloadWave);
    rxCompCoarse = rxSync(1:nComp) .* exp(-1j * cfoRadPerSample * (0:nComp - 1).');
    lLen = numel(ltfSingle);
    resRadPerSample = angle(sum(conj(rxCompCoarse(1:lLen)) .* rxCompCoarse(lLen + 1:2 * lLen))) / lLen;
    cfoRadTotal = cfoRadPerSample + resRadPerSample;
    cfoHz = cfoRadTotal * fs / (2 * pi);
    cfoEstList(end + 1) = cfoHz; %#ok<AGROW>
    rxComp = rxSync(1:nComp) .* exp(-1j * cfoRadTotal * (0:nComp - 1).');

    % 3) Averaged LS channel estimation from both LTF symbols
    [ltfRxData1, ltfRxPilots1] = ltfDemod(rxComp(1:lLen));
    [ltfRxData2, ltfRxPilots2] = ltfDemod(rxComp(lLen + 1:2 * lLen));
    Hdata = (0.5 * (ltfRxData1 + ltfRxData2)) ./ ltfDataSym;
    Hpilots = (0.5 * (ltfRxPilots1 + ltfRxPilots2)) ./ ltfPilots;

    % 4) Demodulate payload symbols, equalize & track common pilot phase error
    [rxDataGrid, rxPilotGrid] = ofdmDemod(rxComp(numel(ltfWave) + 1:end));
    eqData = rxDataGrid ./ repmat(Hdata, 1, nSym);
    eqPilots = rxPilotGrid ./ repmat(Hpilots, 1, nSym);
    cpe = angle(sum(conj(pilots) .* eqPilots, 1));
    eqData = eqData .* exp(-1j * repmat(cpe, nData, 1));

    rxBits = qamdemod(eqData(:), M, 'OutputType', 'bit', 'UnitAveragePower', true);
    framesDecoded = framesDecoded + 1;
    bitErrors = bitErrors + sum(rxBits ~= txBitsRef);
    bitCount = bitCount + numel(txBitsRef);
    evmAcc = evmAcc + mean(abs(eqData(:) - txDataSym(:)).^2);

    if opt.Plot && ~isempty(hFig) && isvalid(hFig)
        plot(hConst, real(eqData(:)), imag(eqData(:)), '.');
        grid(hConst, 'on'); axis(hConst, 'equal'); xlim(hConst, [-1.8 1.8]); ylim(hConst, [-1.8 1.8]);
        title(hConst, sprintf('Equalized %s OFDM (EVM %.1f dB)', upper(opt.Modulation), ...
                              10 * log10(evmAcc / framesDecoded)));
        plot(hChan, 20 * log10(abs(Hdata) + 1e-6), 'LineWidth', 1.2);
        grid(hChan, 'on'); xlabel(hChan, 'Data Subcarrier Index'); ylabel(hChan, '|H| (dB)');
        title(hChan, sprintf('Estimated Channel (CFO %.1f Hz)', cfoHz));
        drawnow('limitrate');
    end
end

ber = NaN;
if bitCount > 0, ber = bitErrors / bitCount; end
evmDb = NaN;
if framesDecoded > 0, evmDb = 10 * log10(evmAcc / framesDecoded); end
meanCfo = NaN;
if ~isempty(cfoEstList), meanCfo = mean(cfoEstList); end

fprintf('ofdm_transceiver (%s): decoded %d/%d frames, BER = %.3g, EVM = %.1f dB, CFO = %.1f Hz\n', ...
        upper(opt.Modulation), framesDecoded, nBursts, ber, evmDb, meanCfo);
r = struct('FramesDecoded', framesDecoded, 'BitCount', bitCount, 'BitErrors', bitErrors, ...
           'Ber', ber, 'EvmDb', evmDb, 'CfoHz', meanCfo);
end
