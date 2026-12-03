function r = two_channel_doa(varargin)
%TWO_CHANNEL_DOA Coherent 2-channel RX calibration and Angle-of-Arrival (DOA) estimation.
%   Captures coherent IQ on RX1 and RX2 (single AD9361 2R2T device, or optionally after
%   running omnicore.multiSync across boards), compensates inter-channel gain/phase offset, and
%   computes Bartlett and MUSIC spatial spectra for a 2-element half-wavelength uniform linear
%   array (ULA).
%
%   two_channel_doa('Simulate', true, 'TrueDoaDeg', 25) simulates a plane wave from +25 deg.
%   R = two_channel_doa(Name, Value, ...) accepts:
%     'Simulate'    false (default) | true
%     'Serial'      device serial number (default '')
%     'SampleRate'  Hz (default 30.72e6)
%     'RxFrequency' Hz (default 2.45e9)
%     'RxGain'      dB (default [35 35])
%     'TrueDoaDeg'  simulated source DOA in degrees [-80..80] (default 25)
%     'CalVector'   complex scalar or [1 1] correction for RX2 vs RX1 (default 1)
%     'Plot'        true (default) | false
%
%   Returns struct R with EstimatedDoaDeg, MusicDoaDeg, PhaseDiffDeg, ThetaDeg, SpectrumDb.
%
%   See also omnicore.multiSync, qpsk_transceiver.

if ~license('test', 'Communication_Toolbox')
    error('omnicore:MissingToolbox', 'two_channel_doa requires Communications Toolbox');
end

opt = struct('Simulate', false, 'Serial', '', 'SampleRate', 30.72e6, 'RxFrequency', 2.45e9, ...
             'RxGain', [35 35], 'TrueDoaDeg', 25, 'CalVector', 1, 'Plot', true);
opt = parse_options(opt, varargin);

nCap = 65536;
if opt.Simulate
    fs = opt.SampleRate;
    t = (0:nCap - 1).' / fs;
    % 2-element ULA with d = lambda/2 -> inter-element phase shift = pi * sind(theta)
    s0 = 0.4 * exp(2j * pi * 200e3 * t);
    phiTrue = pi * sind(opt.TrueDoaDeg);
    steering = [1, exp(-1j * phiTrue)];
    X = s0 * steering + 5e-3 * complex(randn(nCap, 2), randn(nCap, 2));
else
    dev = omnicore.Device(opt.Serial, 'SampleRate', opt.SampleRate, 'RxChannels', [1 2], ...
                          'TxChannels', [], 'RxFrequency', opt.RxFrequency, ...
                          'RxBandwidth', 20e6, 'RxGainMode', 'manual', 'RxGain', opt.RxGain);
    cleanupDev = onCleanup(@() delete(dev)); %#ok<NASGU>
    X = double(receive(dev, nCap, 'Timeout', 2));
end

% Apply inter-channel calibration factor to RX2 relative to RX1
X(:, 2) = X(:, 2) * opt.CalVector;

% Remove DC and compute 2x2 snapshot covariance matrix Rxx = E{x * x^H} where rows of X are snapshots
X = X - mean(X, 1);
Rxx = (X.' * conj(X)) / size(X, 1);
phaseDiffDeg = rad2deg(angle(Rxx(2, 1)));

% Scan spatial angles -90..+90 deg with Bartlett & 2-element MUSIC pseudospectrum
thetaDeg = (-90:0.5:90).';
phiGrid = pi * sind(thetaDeg);
[V, D] = eig(Rxx);
[~, order] = sort(diag(real(D)), 'ascend');
noiseVec = V(:, order(1)); % 1D noise subspace for single narrowband source

bartlettPwr = zeros(size(thetaDeg));
musicPwr = zeros(size(thetaDeg));
for k = 1:numel(thetaDeg)
    a = [1; exp(-1j * phiGrid(k))];
    bartlettPwr(k) = real(a' * Rxx * a);
    denom = abs(a' * noiseVec)^2 + 1e-12;
    musicPwr(k) = 1 / denom;
end
specDb = 10 * log10(bartlettPwr / max(bartlettPwr) + 1e-12);
musicDb = 10 * log10(musicPwr / max(musicPwr) + 1e-12);

[~, bIdx] = max(specDb);
[~, mIdx] = max(musicDb);
estDoaDeg = thetaDeg(bIdx);
musicDoaDeg = thetaDeg(mIdx);

if opt.Plot
    figure('Name', 'OmniCoreSDR 2-Channel Coherent DOA');
    plot(thetaDeg, specDb, 'b', 'LineWidth', 1.2); hold on;
    plot(thetaDeg, musicDb, 'r--', 'LineWidth', 1.2);
    grid on; xlabel('Angle of Arrival \theta (deg)'); ylabel('Normalized Spatial Spectrum (dB)');
    legend('Bartlett Beamformer', 'MUSIC Pseudospectrum');
    title(sprintf('2-Channel ULA DOA: Bartlett = %.1f deg, MUSIC = %.1f deg (Phase %.1f deg)', ...
                  estDoaDeg, musicDoaDeg, phaseDiffDeg));
end

fprintf('two_channel_doa: PhaseDiff = %.2f deg, Bartlett = %.1f deg, MUSIC = %.1f deg\n', ...
        phaseDiffDeg, estDoaDeg, musicDoaDeg);
r = struct('EstimatedDoaDeg', estDoaDeg, 'MusicDoaDeg', musicDoaDeg, ...
           'PhaseDiffDeg', phaseDiffDeg, 'ThetaDeg', thetaDeg, ...
           'SpectrumDb', specDb, 'MusicDb', musicDb);
end
