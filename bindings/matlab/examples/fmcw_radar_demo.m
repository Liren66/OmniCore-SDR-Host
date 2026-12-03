function r = fmcw_radar_demo(varargin)
%FMCW_RADAR_DEMO Base-MATLAB full-duplex LFM chirp radar and loopback delay/Doppler demo.
%   Uses only base MATLAB (no extra toolboxes required). Generates a train of linear frequency
%   modulated (LFM / FMCW) chirps, transmits timed TX bursts and captures aligned RX blocks in
%   full duplex (or runs against a multi-target simulated channel), performs de-chirp (stretch)
%   matched filtering per chirp to extract the range profile and loopback delay, and applies a
%   Doppler FFT across chirps to build a 2-D Range-Doppler map.
%
%   fmcw_radar_demo('Simulate', true) runs without a device, modeling two moving targets.
%   R = fmcw_radar_demo(Name, Value, ...) accepts:
%     'Simulate'       false (default, real hardware) | true
%     'Serial'         device serial number (default '')
%     'SampleRate'     Hz (default 30.72e6)
%     'RxFrequency'    Hz (default 915e6)
%     'TxFrequency'    Hz (default same as RxFrequency)
%     'Bandwidth'      chirp sweep bandwidth in Hz (default 20e6)
%     'ChirpSamples'   active chirp length in samples (default 4096 -> 133.3 us @ 30.72 MSPS)
%     'NumChirps'      number of consecutive chirps (default 32)
%     'RxGain'         dB manual RX gain (default 45)
%     'TxGain'         dB TX gain (default 50)
%     'Plot'           true (default) | false
%
%   Returns struct R with DelaySamples, DelayNs, PeakRangeM, SnrDb, RangeAxisM,
%   RangeProfileDb, RangeDopplerDb, VelocityAxisMps, SampleRate.
%
%   See also timed_burst_loopback, tx_rx_sweep_characterization, hop_wideband_sweep.

opt = struct('Simulate', false, 'Serial', '', 'SampleRate', 30.72e6, 'RxFrequency', 915e6, ...
             'TxFrequency', [], 'Bandwidth', 20e6, 'ChirpSamples', 4096, 'NumChirps', 32, ...
             'RxGain', 45, 'TxGain', 50, 'Plot', true);
opt = parse_options(opt, varargin);
if isempty(opt.TxFrequency)
    opt.TxFrequency = opt.RxFrequency;
end

c0 = 299792458;
fs = opt.SampleRate;
B = min(opt.Bandwidth, 0.85 * fs);
Nc = opt.ChirpSamples;
M = opt.NumChirps;

% Single LFM up-chirp with gentle Tukey edge taper to suppress spectral sidelobes
tChirp = (0:Nc - 1).' / fs;
Tchirp = Nc / fs;
kSlope = B / Tchirp;
chirpRef = exp(1j * pi * kSlope * (tChirp - Tchirp / 2).^2);
taperN = min(64, floor(Nc / 16));
wEdge = ones(Nc, 1);
if taperN > 1
    winCos = 0.5 * (1 - cos(pi * (0:taperN - 1).' / taperN));
    wEdge(1:taperN) = winCos;
    wEdge(end - taperN + 1:end) = flipud(winCos);
end
chirpTx = 0.7 * chirpRef .* wEdge;

padHead = 2048;
padGap = 256;
chirpStride = Nc + padGap;
txTrain = zeros(padHead + M * chirpStride + 1024, 1);
for m = 1:M
    idx0 = padHead + (m - 1) * chirpStride;
    txTrain(idx0 + (1:Nc)) = chirpTx;
end

if opt.Simulate
    % Two simulated point targets with round-trip sample delays and Doppler phase slopes
    fc = opt.RxFrequency;
    d1Samples = 24;   % ~117 m monostatic equivalent at 30.72 MSPS
    v1 = 18.0;        % m/s radial velocity
    d2Samples = 58;   % ~283 m
    v2 = -12.0;       % m/s

    nTotal = numel(txTrain) + 512;
    rxFull = 0.004 * complex(randn(nTotal, 1), randn(nTotal, 1));
    tAll = (0:nTotal - 1).' / fs;
    % Add Target 1 & Target 2 echoes + slight direct TX-RX leakage at delay 0
    fd1 = 2 * v1 * fc / c0;
    fd2 = 2 * v2 * fc / c0;
    rxFull(1:numel(txTrain)) = rxFull(1:numel(txTrain)) + 0.08 * txTrain;
    rxFull(d1Samples + (1:numel(txTrain))) = rxFull(d1Samples + (1:numel(txTrain))) + ...
        0.55 * txTrain .* exp(1j * 2 * pi * fd1 * tAll(d1Samples + (1:numel(txTrain))));
    rxFull(d2Samples + (1:numel(txTrain))) = rxFull(d2Samples + (1:numel(txTrain))) + ...
        0.35 * txTrain .* exp(1j * 2 * pi * fd2 * tAll(d2Samples + (1:numel(txTrain))));
    rxBlock = rxFull(1:numel(txTrain));
    hwDelayOffset = 0;
else
    dev = omnicore.Device(opt.Serial, 'SampleRate', fs, 'RxChannels', 1, 'TxChannels', 1, ...
                          'RxFrequency', opt.RxFrequency, 'TxFrequency', opt.TxFrequency, ...
                          'RxBandwidth', min(56e6, max(20e6, 1.1 * B)), ...
                          'TxBandwidth', min(56e6, max(20e6, 1.1 * B)), ...
                          'RxGainMode', 'manual', 'RxGain', opt.RxGain, 'TxGain', opt.TxGain);
    cleanupDev = onCleanup(@() delete(dev)); %#ok<NASGU>
    fs = dev.SampleRate;
    Tchirp = Nc / fs;
    kSlope = B / Tchirp;

    % Pad TX buffer cleanly past one USB transfer (65472 samples) before timed start
    rx = rxStream(dev, 'BufferBytes', 32 * 2^20, 'Timeout', 2);
    tx = txStream(dev, 'Timeout', 2);
    cleanupRx = onCleanup(@() safeStopStream(rx)); %#ok<NASGU>
    cleanupTx = onCleanup(@() safeStopStream(tx)); %#ok<NASGU>

    if ~status(dev).TimeValid
        dev.TimeSource = 'internal';
        setTime(dev, 0, 'AtNextPPS', true);
        tWait = tic;
        while ~status(dev).TimeValid && toc(tWait) < 1.5
            pause(0.05);
        end
    end

    tStartTicks = double(timeTicks(dev)) + round(0.18 * fs);
    tStartSec = tStartTicks / fs;
    nCap = numel(txTrain) + 4096;

    start(rx, 'StartTime', tStartSec);
    write(tx, single([txTrain; zeros(max(0, 70000 - numel(txTrain)), 1)]), ...
          'StartTime', tStartSec, 'EndBurst', true);

    rxAccum = complex(zeros(nCap, 1));
    got = 0;
    while got < nCap
        [blk, ~] = read(rx, min(65536, nCap - got));
        if isempty(blk)
            break
        end
        nTake = min(size(blk, 1), nCap - got);
        rxAccum(got + (1:nTake)) = double(blk(1:nTake));
        got = got + nTake;
    end
    rxBlock = rxAccum(1:numel(txTrain));
    rxBlock = rxBlock - mean(rxBlock);
    hwDelayOffset = 0; %#ok<NASGU>
end

% Matched-filter range compression (per-chirp correlation around expected TX window)
[xcAll, lagsAll] = xcorr(rxBlock(1:padHead + chirpStride + 1024), [zeros(padHead, 1); chirpTx]);
posMask = lagsAll >= -64 & lagsAll <= 2048;
lagsSub = lagsAll(posMask);
xcSub = abs(xcAll(posMask));
[~, pkLagIdx] = max(xcSub);
delaySamples = lagsSub(pkLagIdx);
delayNs = delaySamples / fs * 1e9;

% Align first chirp window and compute Range-Doppler response across all M chirps
nRangeFft = 4096;
nDopplerFft = max(64, 2^nextpow2(M) * 2);
fastMat = complex(zeros(Nc, M));
alignShift = max(0, round(delaySamples));
winRange = 0.5 * (1 - cos(2 * pi * (0:Nc - 1).' / (Nc - 1)));
winDoppler = 0.5 * (1 - cos(2 * pi * (0:M - 1) / max(1, M - 1)));

for m = 1:M
    idx0 = padHead + (m - 1) * chirpStride + alignShift;
    if opt.Simulate
        % In simulation, keep unshifted window from t=0 so multiple delayed targets separate in beat freq
        idx0 = padHead + (m - 1) * chirpStride;
    end
    if idx0 + Nc <= numel(rxBlock)
        rxChirp = rxBlock(idx0 + (1:Nc));
        % Stretch (de-chirp) mixes TX reference with conjugate delayed RX -> positive delay gives +beat freq
        beat = chirpTx .* conj(rxChirp) .* winRange;
        fastMat(:, m) = beat;
    end
end

rangeSpec = fft(fastMat, nRangeFft, 1);
rangeProfile = mean(abs(rangeSpec).^2, 2);
rangeProfileDb = 10 * log10(rangeProfile + 1e-18);
rangeProfileDb = rangeProfileDb - max(rangeProfileDb);

% Monostatic range conversion: f_beat = kSlope * tau = kSlope * 2*R/c -> R = f_beat * c / (2*kSlope)
fBeatAxis = (0:nRangeFft / 2 - 1) * (fs / nRangeFft);
rangeAxisM = fBeatAxis * c0 / (2 * kSlope);
rangeProfileHalfDb = rangeProfileDb(1:nRangeFft / 2);

% Ignore very close bins only when looking for delayed target in simulation
[~, pkRangeIdx] = max(rangeProfileHalfDb);
if opt.Simulate
    % Exclude bin 0 direct leakage (< 40 m) so PeakRangeM tracks primary moving target
    searchMask = rangeAxisM >= 40;
    [~, relPk] = max(rangeProfileHalfDb(searchMask));
    idxList = find(searchMask);
    pkRangeIdx = idxList(relPk);
end
peakRangeM = rangeAxisM(pkRangeIdx);

noiseFloorDb = median(rangeProfileHalfDb);
snrDb = rangeProfileHalfDb(pkRangeIdx) - noiseFloorDb;

% 2-D Range-Doppler FFT across slow-time chirps
winMat = rangeSpec(1:nRangeFft / 2, :) .* repmat(winDoppler, nRangeFft / 2, 1);
rdSpec = fftshift(fft(winMat, nDopplerFft, 2), 2);
rangeDopplerDb = 20 * log10(abs(rdSpec) + 1e-12);
rangeDopplerDb = rangeDopplerDb - max(rangeDopplerDb(:));

prf = fs / chirpStride;
lambda = c0 / opt.RxFrequency;
velAxisMps = (-nDopplerFft / 2:nDopplerFft / 2 - 1) * (prf / nDopplerFft) * (lambda / 2);

if opt.Plot
    hFig = figure('Name', 'OmniCoreSDR FMCW Radar & Loopback Delay');
    subplot(1, 2, 1, 'Parent', hFig);
    maxShowM = min(max(rangeAxisM), 600);
    showR = rangeAxisM <= maxShowM;
    plot(rangeAxisM(showR), rangeProfileHalfDb(showR), 'LineWidth', 1.3);
    grid on; xlabel('Equivalent Monostatic Range (m)'); ylabel('Normalized Power (dB)');
    title(sprintf('Range Profile (Delay=%.1f samp / %.1f ns, SNR=%.1f dB)', ...
                  delaySamples, delayNs, snrDb));

    subplot(1, 2, 2, 'Parent', hFig);
    maxShowIdx = find(rangeAxisM <= maxShowM, 1, 'last');
    imagesc(velAxisMps, rangeAxisM(1:maxShowIdx), rangeDopplerDb(1:maxShowIdx, :));
    axis xy; colorbar; caxis([-45 0]);
    xlabel('Radial Velocity (m/s)'); ylabel('Range (m)');
    title(sprintf('Range-Doppler Map (%d chirps, B=%.1f MHz)', M, B / 1e6));
end

fprintf('fmcw_radar_demo: B=%.1f MHz, %d chirps, delay=%.1f samp (%.1f ns), peakRange=%.1f m, SNR=%.1f dB\n', ...
        B / 1e6, M, delaySamples, delayNs, peakRangeM, snrDb);
r = struct('DelaySamples', delaySamples, 'DelayNs', delayNs, 'PeakRangeM', peakRangeM, ...
           'SnrDb', snrDb, 'RangeAxisM', rangeAxisM, 'RangeProfileDb', rangeProfileHalfDb, ...
           'RangeDopplerDb', rangeDopplerDb, 'VelocityAxisMps', velAxisMps, 'SampleRate', fs);
end

function safeStopStream(s)
try
    stop(s);
catch
end
end
