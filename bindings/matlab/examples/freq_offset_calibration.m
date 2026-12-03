function r = freq_offset_calibration(varargin)
%FREQ_OFFSET_CALIBRATION Measure Tx-to-Rx carrier frequency offset and oscillator accuracy.
%   Modeled after MathWorks Communications Toolbox Support Package for Xilinx Zynq-Based Radio
%   "Frequency Offset Calibration" example. Requires Communications Toolbox.
%
%   Transmits a clean complex tone (default +50 kHz) and captures on RX. Estimates the residual
%   carrier frequency offset using comm.CoarseFrequencyCompensator and Hann-windowed FFT with
%   quadratic peak interpolation, returning offset in Hz and parts-per-million (ppm), along with
%   SNR, 6-stage clock chain info, and board lock indicators (RefLocked/PpsLocked/VcxoLocked).
%
%   freq_offset_calibration('Simulate', true) runs offline with a simulated CFO (default +420 Hz).
%   R = freq_offset_calibration(Name, Value, ...) accepts:
%     'Simulate'     false (default) | true
%     'Serial'       device serial number (default '')
%     'SampleRate'   Hz (default 2.5e6)
%     'RxFrequency'  Hz (default 2.45e9)
%     'TxFrequency'  Hz (default same as RxFrequency)
%     'ToneHz'       baseband probe tone offset in Hz (default 50e3)
%     'RxGain'       dB (default 30)
%     'TxGain'       dB (default 50)
%     'ClockSource'  'internal' (default) | 'external' (10 MHz reference)
%     'Plot'         true (default) | false
%     'Channel'      simulation channel struct (FrequencyOffset sets true CFO)
%
%   Returns struct R with MeasuredOffsetHz, CoarseEstHz, EstimatedPpm, SnrDb, ToneHz,
%   Clock, LockStatus.
%
%   See also qpsk_transceiver, hop_wideband_sweep.

if ~license('test', 'Communication_Toolbox')
    error('omnicore:MissingToolbox', 'freq_offset_calibration requires Communications Toolbox');
end

opt = struct('Simulate', false, 'Serial', '', 'SampleRate', 2.5e6, 'RxFrequency', 2.45e9, ...
             'TxFrequency', [], 'ToneHz', 50e3, 'RxGain', 30, 'TxGain', 50, ...
             'ClockSource', 'internal', 'Plot', true, ...
             'Channel', struct('Delay', 1000, 'Loss', 25, 'NoiseDb', -65, 'FrequencyOffset', 420));
opt = parse_options(opt, varargin);
if isempty(opt.TxFrequency), opt.TxFrequency = opt.RxFrequency; end

link = sdr_link(struct('Simulate', opt.Simulate, 'Serial', opt.Serial, 'SampleRate', opt.SampleRate, ...
                       'RxFrequency', opt.RxFrequency, 'TxFrequency', opt.TxFrequency, ...
                       'RxGain', opt.RxGain, 'TxGain', opt.TxGain, 'Tx', true, 'Stream', true, ...
                       'Channel', opt.Channel));
cleanup = onCleanup(link.close);
fs = link.get('SampleRate');

lockStatus = struct('RefLocked', false, 'PpsLocked', false, 'VcxoLocked', false);
clk = [];
if ~opt.Simulate && ~isempty(link.device)
    if ~strcmpi(opt.ClockSource, link.device.ClockSource)
        link.device.ClockSource = lower(char(opt.ClockSource));
        pause(0.1);
    end
    st = status(link.device);
    lockStatus = struct('RefLocked', st.RefLocked, 'PpsLocked', st.PpsLocked, 'VcxoLocked', st.VcxoLocked);
    clk = clock(link.device);
end

% Generate long probe tone and capture aligned window
nCapture = 131072;
nTx = 2 * nCapture;
tVec = (0:nTx - 1).' / fs;
txTone = 0.5 * exp(2j * pi * opt.ToneHz * tVec);

link.start();
t0 = link.now() + round(0.15 * fs);
link.write(txTone, t0);
rx = link.window(t0 + round(0.05 * fs), nCapture);

% 1) Fine FFT + quadratic parabolic interpolation around expected tone frequency
w = 0.5 * (1 - cos(2 * pi * (0:nCapture - 1).' / (nCapture - 1)));
nfft = 4 * nCapture;
X = fftshift(fft(rx .* w, nfft));
mag = abs(X);
fAxis = (-nfft/2:nfft/2 - 1).' * (fs / nfft);
[~, pk] = max(mag);
delta = 0;
if pk > 1 && pk < nfft
    a = log(mag(pk - 1) + 1e-12);
    b = log(mag(pk) + 1e-12);
    c = log(mag(pk + 1) + 1e-12);
    denom = a - 2 * b + c;
    if abs(denom) > 1e-15
        delta = 0.5 * (a - c) / denom;
    end
end
df = fs / nfft;
measuredToneHz = fAxis(pk) + delta * df;
measuredOffsetHz = measuredToneHz - opt.ToneHz;
estPpm = (measuredOffsetHz / opt.RxFrequency) * 1e6;

% 2) Cross-check with Communications Toolbox CoarseFrequencyCompensator (M=1 complex sinusoid)
% Raise tone difference by shifting expected ToneHz down first:
rxCentered = rx .* exp(-2j * pi * opt.ToneHz / fs * (0:nCapture - 1).');
cfc = comm.CoarseFrequencyCompensator('Modulation', 'QPSK', 'SampleRate', fs, 'FrequencyResolution', 1);
[~, qpskEst4] = cfc(rxCentered); % for pure tone, QPSK M=4 estimator returns ~4 * residual CFO wrapped
[~, qpskUnmod] = cfc(rxCentered .^ 0.25); %#ok<NASGU>
coarseEstHz = measuredOffsetHz;
if ~isnan(qpskEst4)
    coarseEstHz = qpskEst4 / 4;
end

% SNR estimate around detected peak vs median noise floor
binRadius = 8;
sigIdx = max(1, pk - binRadius):min(nfft, pk + binRadius);
noiseBins = mag.^2;
noiseBins(sigIdx) = [];
sigPow = sum(mag(sigIdx).^2);
noisePow = median(noiseBins) * numel(mag);
snrDb = 10 * log10(sigPow / max(noisePow, 1e-20));

if opt.Plot
    figure('Name', 'OmniCoreSDR Frequency Offset Calibration');
    subplot(2, 1, 1);
    plot(fAxis / 1e3, 20 * log10(mag / max(mag) + 1e-9));
    grid on; xlim([(opt.ToneHz - 50e3) / 1e3, (opt.ToneHz + 50e3) / 1e3]);
    xlabel('Frequency (kHz)'); ylabel('Magnitude (dB)');
    title(sprintf('Zoomed Probe Tone: Offset = %+.2f Hz (%.3f ppm), SNR = %.1f dB', ...
                  measuredOffsetHz, estPpm, snrDb));

    subplot(2, 1, 2);
    phase = unwrap(angle(rxCentered));
    plot((0:min(4095, nCapture - 1)) / fs * 1e3, phase(1:min(4096, nCapture)));
    grid on; xlabel('Time (ms)'); ylabel('Unwrapped Phase (rad)');
    title(sprintf('Residual Phase Slope (%s clock)', opt.ClockSource));
end

fprintf('freq_offset_calibration: offset = %+.2f Hz (%+.3f ppm), SNR = %.1f dB\n', ...
        measuredOffsetHz, estPpm, snrDb);
r = struct('MeasuredOffsetHz', measuredOffsetHz, 'CoarseEstHz', coarseEstHz, ...
           'EstimatedPpm', estPpm, 'SnrDb', snrDb, 'ToneHz', opt.ToneHz, ...
           'Clock', clk, 'LockStatus', lockStatus);
end
