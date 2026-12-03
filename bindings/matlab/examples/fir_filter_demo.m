function r = fir_filter_demo(varargin)
%FIR_FILTER_DEMO Design and load a custom AD9361 hardware FIR filter onto OmniCoreSDR.
%   Demonstrates designing a linear-phase low-pass FIR filter using Communications / Signal
%   Processing Toolbox functions, quantizing it to AD9361 16-bit taps (omnicore.quantizeFir),
%   inspecting ADI .ftr files (omnicore.readFtr), checking the 6-stage AD9361 clock chain
%   (clock(dev)), loading the taps into hardware (setFir / setFirEnabled), and measuring the
%   before/after passband and stopband response.
%
%   fir_filter_demo('Simulate', true) runs offline using dsp.FIRFilter with the quantized
%   AD9361 hardware coefficients. Requires Communications Toolbox (and DSP System Toolbox).
%
%   R = fir_filter_demo(Name, Value, ...) accepts:
%     'Simulate'     false (default) | true
%     'Serial'       device serial number (default '')
%     'SampleRate'   Hz (default 30.72e6)
%     'RxFrequency'  Hz (default 2.45e9)
%     'TxFrequency'  Hz (default same as RxFrequency)
%     'Factor'       hardware FIR decimation/interpolation factor 1 (default) | 2 | 4
%     'CutoffNorm'   normalized low-pass cutoff (0.20 default -> 0.20 * Fs/2)
%     'Plot'         true (default) | false
%
%   Returns struct R with PassbandDeltaDb, StopbandImprovementDb, FirStatus, Clock, Quantized.
%
%   See also omnicore.Device, omnicore.quantizeFir, omnicore.readFtr.

if ~license('test', 'Communication_Toolbox')
    error('omnicore:MissingToolbox', 'fir_filter_demo requires Communications Toolbox');
end

opt = struct('Simulate', false, 'Serial', '', 'SampleRate', 30.72e6, 'RxFrequency', 2.45e9, ...
             'TxFrequency', [], 'Factor', 1, 'CutoffNorm', 0.20, 'Plot', true);
opt = parse_options(opt, varargin);
if isempty(opt.TxFrequency), opt.TxFrequency = opt.RxFrequency; end

% 1. Also demonstrate reading an ADI .ftr text file shipped in examples/fir/identity16.ftr
repoRoot = fileparts(fileparts(fileparts(fileparts(mfilename('fullpath')))));
repoFtr = fullfile(repoRoot, 'examples', 'fir', 'identity16.ftr');
if isfile(repoFtr)
    ftrInfo = omnicore.readFtr(repoFtr);
    fprintf('Parsed reference FTR (%s): %d taps, Factor=%d\n', ...
            repoFtr, ftrInfo.Rx.TapCount, ftrInfo.Rx.Factor);
end

% 2. Design 49-tap root-raised-cosine low-pass filter and quantize to 64 AD9361 int16 taps
hFloat = rcosdesign(0.25, 12, 4, 'sqrt');
if opt.CutoffNorm ~= 0.25
    % Windowed sinc scaled cleanly for user-specified normalized bandwidth (no external toolbox assumptions)
    nHalf = 24;
    k = (-nHalf:nHalf);
    fc = opt.CutoffNorm / 2;
    x = 2 * fc * k;
    sincVals = ones(size(x));
    nz = x ~= 0;
    sincVals(nz) = sin(pi * x(nz)) ./ (pi * x(nz));
    hIdeal = 2 * fc * sincVals;
    win = 0.54 - 0.46 * cos(2 * pi * (0:numel(k) - 1) / (numel(k) - 1));
    hFloat = hIdeal .* win;
    hFloat = hFloat / sum(hFloat);
end
q = omnicore.quantizeFir(hFloat, 'Direction', 'rx', 'Factor', opt.Factor);

nCap = 65536;
firStatus = struct();
clk = [];

if opt.Simulate
    fs = opt.SampleRate;
    t = (0:nCap - 1).' / fs;
    % Two-tone probe: passband tone at 0.08 * Fs, out-of-band blocker at 0.38 * Fs + AWGN
    fPass = 0.08 * fs;
    fStop = 0.38 * fs;
    xTest = 0.35 * exp(2j * pi * fPass * t) + 0.35 * exp(2j * pi * fStop * t) + ...
            1e-3 * complex(randn(nCap, 1), randn(nCap, 1));
    xOff = xTest;
    firModel = dsp.FIRFilter('Numerator', double(q.Coefficients) / sum(double(q.Coefficients)));
    xOn = firModel(xTest);
    firStatus = struct('Direction', 'rx', 'Factor', opt.Factor, 'TapCount', q.TapCount, ...
                       'GainDb', q.GainDb, 'Enabled', true, 'Verified', true);
else
    dev = omnicore.Device(opt.Serial, 'SampleRate', opt.SampleRate, 'RxChannels', 1, ...
                          'TxChannels', 1, 'RxFrequency', opt.RxFrequency, ...
                          'TxFrequency', opt.TxFrequency, 'RxBandwidth', 28e6, 'TxBandwidth', 28e6, ...
                          'RxGainMode', 'manual', 'RxGain', 25, 'TxGain', 55);
    cleanupDev = onCleanup(@() delete(dev));
    cleanupFir = onCleanup(@() safeDisableFir(dev)); %#ok<NASGU>
    fs = dev.SampleRate;
    clk = clock(dev);

    fPass = 0.08 * fs;
    fStop = 0.38 * fs;
    t = (0:nCap - 1).' / fs;
    txProbe = single(0.35 * exp(2j * pi * fPass * t) + 0.35 * exp(2j * pi * fStop * t));

    % Baseline capture with FIR disabled
    setFirEnabled(dev, false, false);
    rx = rxStream(dev, 'Timeout', 2);
    tx = txStream(dev, 'Timeout', 2);
    start(rx);
    tStart = time(dev) + 0.12;
    write(tx, txProbe, 'StartTime', tStart, 'EndBurst', true);
    pause(0.14);
    xOff = double(read(rx, nCap));

    % Load custom quantized FIR onto RX and enable it live
    firStatus = setFir(dev, 'rx', q.Coefficients, 'Factor', opt.Factor, 'GainDb', q.GainDb, 'Enable', true);
    pause(0.05);
    tStart2 = time(dev) + 0.12;
    write(tx, txProbe, 'StartTime', tStart2, 'EndBurst', true);
    pause(0.14);
    xOn = double(read(rx, nCap));

    stop(rx);
    stop(tx);
end

[pOff, fAx] = psd_db(xOff, fs, 2048);
[pOn, ~] = psd_db(xOn, fs, 2048);
passMask = abs(fAx - fPass) < 0.01 * fs;
stopMask = abs(fAx) > 0.30 * fs;
passbandDeltaDb = max(pOn(passMask)) - max(pOff(passMask));
stopbandImprovementDb = mean(pOff(stopMask)) - mean(pOn(stopMask));

if opt.Plot
    figure('Name', 'OmniCoreSDR AD9361 Hardware FIR Response');
    plot(fAx / 1e6, pOff, 'Color', [0.6 0.6 0.6], 'LineWidth', 1.0); hold on;
    plot(fAx / 1e6, pOn, 'b', 'LineWidth', 1.3);
    grid on; xlabel('Baseband Frequency (MHz)'); ylabel('PSD (dB)');
    legend('FIR Disabled (Bypass)', sprintf('AD9361 FIR Enabled (%d taps, Factor %d)', q.TapCount, opt.Factor));
    title(sprintf('AD9361 Hardware FIR: Stopband Suppression Gain = %.1f dB', stopbandImprovementDb));
end

fprintf('fir_filter_demo: %d taps, GainDb=%d, PassbandDelta=%.2f dB, StopbandImprovement=%.1f dB\n', ...
        q.TapCount, q.GainDb, passbandDeltaDb, stopbandImprovementDb);
r = struct('PassbandDeltaDb', passbandDeltaDb, 'StopbandImprovementDb', stopbandImprovementDb, ...
           'FirStatus', firStatus, 'Clock', clk, 'Quantized', q);
end

function safeDisableFir(dev)
try
    if isOpen(dev)
        setFirEnabled(dev, false, false);
    end
catch
end
end
