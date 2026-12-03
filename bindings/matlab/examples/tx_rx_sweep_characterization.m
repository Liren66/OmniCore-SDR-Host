function r = tx_rx_sweep_characterization(varargin)
%TX_RX_SWEEP_CHARACTERIZATION Base-MATLAB TX gain sweep, SNR, SFDR and compression test.
%   Uses only base MATLAB (no extra toolboxes required). Sweeps TX gain across a range of levels
%   using a clean complex baseband tone (+300 kHz), captures RX samples at each step, and computes
%   received tone power (dBFS), SNR (dB), spurious-free dynamic range (SFDR, dBc), residual DC LO
%   leakage (dBc), gain linearity slope, and ADC clipping detection.
%
%   tx_rx_sweep_characterization('Simulate', true) runs with a simulated soft-compression channel.
%   R = tx_rx_sweep_characterization(Name, Value, ...) accepts:
%     'Simulate'     false (default, real hardware) | true
%     'Serial'       device serial number (default '')
%     'SampleRate'   Hz (default 15.36e6)
%     'RxFrequency'  Hz (default 915e6)
%     'TxFrequency'  Hz (default same as RxFrequency)
%     'ToneHz'       baseband probe tone offset in Hz (default 300e3)
%     'TxGainList'   vector of TX gains in dB (default 20:5:60)
%     'RxGain'       dB manual RX gain (default 35)
%     'Plot'         true (default) | false
%
%   Returns struct R with TxGainDb, RxToneDbfs, SnrDb, SfdrDb, LoLeakageDbc, Clipped,
%   LinearSlopeDbPerDb, SampleRate.
%
%   See also freq_offset_calibration, fmcw_radar_demo, sdr_scope.

opt = struct('Simulate', false, 'Serial', '', 'SampleRate', 15.36e6, 'RxFrequency', 915e6, ...
             'TxFrequency', [], 'ToneHz', 300e3, 'TxGainList', 20:5:60, 'RxGain', 35, ...
             'Plot', true);
opt = parse_options(opt, varargin);
if isempty(opt.TxFrequency)
    opt.TxFrequency = opt.RxFrequency;
end

gains = opt.TxGainList(:).';
nPts = numel(gains);
nSamples = 32768;

if opt.Simulate
    fs = opt.SampleRate;
else
    dev = omnicore.Device(opt.Serial, 'SampleRate', opt.SampleRate, 'RxChannels', 1, 'TxChannels', 1, ...
                          'RxFrequency', opt.RxFrequency, 'TxFrequency', opt.TxFrequency, ...
                          'RxBandwidth', 10e6, 'TxBandwidth', 10e6, ...
                          'RxGainMode', 'manual', 'RxGain', opt.RxGain, 'TxGain', gains(1));
    cleanupDev = onCleanup(@() delete(dev)); %#ok<NASGU>
    cleanupTx = onCleanup(@() safeStopTransmit(dev)); %#ok<NASGU>
    fs = dev.SampleRate;
end

% Coherent tone integer-cycles over 65536 samples so transmitRepeat wraps with zero phase jump
nTx = 65536;
kTone = round(opt.ToneHz / fs * nTx);
toneHz = kTone * fs / nTx;
txWave = single(0.45 * exp(1j * 2 * pi * kTone * (0:nTx - 1).' / nTx));

if ~opt.Simulate
    rxStreamObj = rxStream(dev, 'BufferBytes', 32 * 2^20, 'Timeout', 2);
    cleanupRx = onCleanup(@() safeStopStream(rxStreamObj)); %#ok<NASGU>
    start(rxStreamObj);
    transmitRepeat(dev, txWave);
    pause(0.10);
end

rxToneDbfs = zeros(1, nPts);
snrDb = zeros(1, nPts);
sfdrDb = zeros(1, nPts);
loLeakDbc = zeros(1, nPts);
clipped = false(1, nPts);

% Exact Hann coherent gain compensation for dBFS accuracy
win = 0.5 * (1 - cos(2 * pi * (0:nSamples - 1).' / (nSamples - 1)));
winCoherentGain = sum(win);

for idx = 1:nPts
    gTx = gains(idx);
    if opt.Simulate
        % Simulate soft saturation + 3rd-order IM spur + DC LO leakage + thermal noise
        tVec = (0:nSamples - 1).' / fs;
        amp = 10^((gTx + opt.RxGain - 112) / 20);
        s = amp * exp(1j * 2 * pi * toneHz * tVec);
        sComp = s .* (1 - 0.12 * abs(s).^2) + 0.008 * abs(s).^2 .* s; % soft compression + IM3
        sLeak = 0.0015 + 1.5e-4 * complex(randn(nSamples, 1), randn(nSamples, 1));
        rx = sComp + sLeak;
        rx = complex(min(max(real(rx), -1), 1), min(max(imag(rx), -1), 1));
    else
        dev.TxGain = gTx;
        % Drain ~60 ms of older buffered samples so each capture reflects the updated TxGain
        pause(0.04);
        flushSamples = max(nSamples, round(0.06 * fs));
        read(rxStreamObj, flushSamples);
        rx = double(read(rxStreamObj, nSamples));
    end

    clipped(idx) = any(abs(real(rx)) >= 0.999 | abs(imag(rx)) >= 0.999);

    % Spectrum without subtracting DC first so DC leakage can be measured directly
    X = fftshift(fft(rx .* win, nSamples)) / (winCoherentGain / 2);
    Pdb = 20 * log10(abs(X) + 1e-12);
    fAx = (-nSamples / 2:nSamples / 2 - 1).' * (fs / nSamples);

    dcMask = abs(fAx) <= 3 * fs / nSamples;
    sigMask = abs(fAx - toneHz) <= 4 * fs / nSamples;

    rxToneDbfs(idx) = max(Pdb(sigMask));
    dcDb = max(Pdb(dcMask));
    loLeakDbc(idx) = dcDb - rxToneDbfs(idx);

    noiseMask = ~(dcMask | sigMask);
    noiseFloor = median(Pdb(noiseMask));
    % Exclude 5 bins around median noise floor or just peak spur outside DC and fundamental
    spurPeakDb = max(Pdb(noiseMask));
    sfdrDb(idx) = rxToneDbfs(idx) - spurPeakDb;

    sigLin = sum(abs(X(sigMask)).^2);
    noiseLin = mean(abs(X(noiseMask)).^2) * nSamples;
    snrDb(idx) = 10 * log10(sigLin / max(1e-18, noiseLin));
    if idx == 1 && opt.Simulate && noiseFloor < -200 %#ok<NASGU>
    end
end

if ~opt.Simulate
    stop(rxStreamObj);
    stopTransmit(dev);
end

% Estimate linear gain slope over middle unclipped region
linMask = ~clipped;
if sum(linMask) >= 2
    p = polyfit(gains(linMask), rxToneDbfs(linMask), 1);
    slope = p(1);
else
    slope = NaN;
end

if opt.Plot
    hFig = figure('Name', 'OmniCoreSDR TX-RX Linearity & SFDR Sweep');
    subplot(1, 2, 1, 'Parent', hFig);
    plot(gains, rxToneDbfs, '-o', 'LineWidth', 1.4);
    grid on; xlabel('TxGain (dB)'); ylabel('RX Tone Power (dBFS)');
    title(sprintf('Gain Linearity (slope %.2f dB/dB @ %.1f MHz)', slope, opt.RxFrequency / 1e6));

    subplot(1, 2, 2, 'Parent', hFig);
    plot(gains, snrDb, '-s', gains, sfdrDb, '-^', 'LineWidth', 1.3);
    grid on; xlabel('TxGain (dB)'); ylabel('Ratio (dB)');
    legend('SNR (dB)', 'SFDR (dBc)', 'Location', 'best');
    title(sprintf('Dynamic Range vs TxGain (RxGain=%d dB)', opt.RxGain));
end

fprintf('tx_rx_sweep_characterization: %d steps (%.0f..%.0f dB), slope=%.2f dB/dB, maxSNR=%.1f dB, maxSFDR=%.1f dBc\n', ...
        nPts, gains(1), gains(end), slope, max(snrDb), max(sfdrDb));
r = struct('TxGainDb', gains, 'RxToneDbfs', rxToneDbfs, 'SnrDb', snrDb, ...
           'SfdrDb', sfdrDb, 'LoLeakageDbc', loLeakDbc, 'Clipped', clipped, ...
           'LinearSlopeDbPerDb', slope, 'SampleRate', fs);
end

function safeStopStream(s)
try
    stop(s);
catch
end
end

function safeStopTransmit(dev)
try
    if isOpen(dev) && isTransmitting(dev)
        stopTransmit(dev);
    end
catch
end
end
