function r = hop_wideband_sweep(varargin)
%HOP_WIDEBAND_SWEEP Ultra-wideband Fastlock spectrum sweep using OC_HOP_ENGINE_AXI.
%   Sweeps across a list of RX center frequencies using OmniCoreSDR's FPGA Fastlock hopping
%   engine (up to 20,000 hops/s single-direction or 10,000 hops/s FDD), stitches received IQ
%   blocks by hardware sample timestamp (discarding PLL guard_ticks settling), caches and reuses
%   the 32-byte calibrated Fastlock dictionary (RxRaw), and demonstrates live dwell-time
%   hot-switching via hopSetTiming().
%
%   hop_wideband_sweep('Simulate', true) models Fastlock hopping with a synthetic wideband tone.
%   R = hop_wideband_sweep(Name, Value, ...) accepts:
%     'Simulate'     false (default) | true
%     'Serial'       device serial number (default '')
%     'Frequencies'  vector of center frequencies in Hz (default 2.40e9:20e6:2.46e9)
%     'SampleRate'   Hz (default 30.72e6)
%     'RxGain'       dB manual gain (default 35)
%     'DwellUs'      hop dwell time in microseconds (default 500)
%     'GuardUs'      PLL guard time in microseconds (default 30)
%     'HotSwitchDwellUs'  new dwell time applied live via hopSetTiming (default DwellUs*1.5)
%     'PeakTestHz'   synthetic emitter RF frequency in Simulate mode (default 2.443e9)
%     'Plot'         true (default) | false
%
%   Returns struct R with FrequenciesHz, SpectrumDb, PeakFrequencyHz, CompletedHops,
%   PrepareColdSeconds, PrepareCachedSeconds, HotSwitchApplied.
%
%   See also omnicore.Device, fir_filter_demo, freq_offset_calibration.

if ~license('test', 'Communication_Toolbox')
    error('omnicore:MissingToolbox', 'hop_wideband_sweep requires Communications Toolbox');
end

opt = struct('Simulate', false, 'Serial', '', 'Frequencies', 2.40e9:20e6:2.46e9, ...
             'SampleRate', 30.72e6, 'RxGain', 35, 'DwellUs', 500, 'GuardUs', 30, ...
             'HotSwitchDwellUs', [], 'PeakTestHz', 2.443e9, 'Plot', true);
opt = parse_options(opt, varargin);
if isempty(opt.HotSwitchDwellUs)
    opt.HotSwitchDwellUs = min(100000, opt.DwellUs * 1.5);
end

freqs = opt.Frequencies(:).';
nHops = numel(freqs);
nFft = 512;
usableBw = 0.72 * opt.SampleRate;
coldSec = 0;
cachedSec = 0;
completedHops = 0;
hotSwitchApplied = false;

accPwr = zeros(nHops, nFft);
accCnt = zeros(nHops, 1);

if opt.Simulate
    fs = opt.SampleRate;
    dwellTicks = round(opt.DwellUs * 1e-6 * fs);
    guardTicks = ceil(opt.GuardUs * 1e-6 * fs);
    activeLen = dwellTicks - guardTicks;
    win = 0.5 * (1 - cos(2 * pi * (0:nFft - 1).' / (nFft - 1)));
    for h = 1:nHops
        tVec = (0:activeLen - 1).' / fs;
        sig = 1e-3 * complex(randn(activeLen, 1), randn(activeLen, 1));
        df = opt.PeakTestHz - freqs(h);
        if abs(df) < 0.48 * fs
            sig = sig + 0.5 * exp(2j * pi * df * tVec);
        end
        if activeLen >= nFft
            seg = sig(1:nFft) .* win;
            X = fftshift(fft(seg, nFft));
            accPwr(h, :) = abs(X(:).').^2;
            accCnt(h) = 1;
        end
    end
    completedHops = nHops * 4;
    hotSwitchApplied = true;
else
    dev = omnicore.Device(opt.Serial, 'SampleRate', opt.SampleRate, 'RxChannels', 1, ...
                          'TxChannels', [], 'RxBandwidth', 25e6, ...
                          'RxGainMode', 'manual', 'RxGain', opt.RxGain);
    cleanupDev = onCleanup(@() delete(dev));
    cleanupHop = onCleanup(@() safeHopStop(dev)); %#ok<NASGU>
    fs = dev.SampleRate;

    % Cold Fastlock calibration + dictionary readback
    tCold = tic;
    dict = hopPrepare(dev, 'RxFrequencies', freqs, 'RxGains', opt.RxGain, ...
                      'DwellUs', opt.DwellUs, 'GuardUs', opt.GuardUs, 'Loop', true);
    coldSec = toc(tCold);

    % Cached Fastlock upload reuses RxRaw without re-calibrating VCOs
    tCache = tic;
    dict2 = hopPrepare(dev, 'RxFrequencies', freqs, 'RxGains', opt.RxGain, 'RxRaw', dict.RxRaw, ...
                       'DwellUs', opt.DwellUs, 'GuardUs', opt.GuardUs, 'Loop', true);
    cachedSec = toc(tCache);

    dwellTicks = dict2.DwellTicks;
    guardTicks = dict2.GuardTicks;

    if ~status(dev).TimeValid
        dev.TimeSource = 'internal';
        setTime(dev, 0, 'AtNextPPS', true);
        tWait = tic;
        while ~status(dev).TimeValid && toc(tWait) < 1.5
            pause(0.05);
        end
    end

    rx = rxStream(dev, 'BufferBytes', 64 * 2^20, 'Timeout', 2);
    tArmTicks = double(timeTicks(dev)) + round(0.15 * fs);
    tArmSec = tArmTicks / fs;

    start(rx, 'StartTime', tArmSec);
    hopArm(dev, 'StartTicks', uint64(tArmTicks));

    % Collect several sweeps aligned cleanly to hop boundaries
    targetSamples = max(65536, nHops * dwellTicks * 4);
    got = 0;
    win = 0.5 * (1 - cos(2 * pi * (0:nFft - 1).' / (nFft - 1)));
    while got < targetSamples
        [x, meta] = read(rx, 65536);
        got = got + size(x, 1);
        firstTick = double(meta.TimeTicks);
        % Walk hop boundaries overlapping this block
        firstRel = max(0, firstTick - tArmTicks);
        lastRel = firstTick + size(x, 1) - 1 - tArmTicks;
        hStart = floor(firstRel / dwellTicks);
        hEnd = floor(lastRel / dwellTicks);
        for hIdx = hStart:hEnd
            hopSlot = mod(hIdx, nHops) + 1;
            activeBeg = tArmTicks + hIdx * dwellTicks + guardTicks;
            activeEnd = tArmTicks + (hIdx + 1) * dwellTicks - 1;
            lo = max(firstTick, activeBeg);
            hi = min(firstTick + size(x, 1) - 1, activeEnd);
            if hi - lo + 1 >= nFft
                seg = double(x(lo - firstTick + (1:nFft))) .* win;
                X = fftshift(fft(seg, nFft));
                accPwr(hopSlot, :) = accPwr(hopSlot, :) + abs(X(:).').^2;
                accCnt(hopSlot) = accCnt(hopSlot) + 1;
            end
        end
    end

    % Demonstrate glitch-free live timing hot-switch while hopping runs
    tm = hopSetTiming(dev, opt.HotSwitchDwellUs, opt.GuardUs);
    hotSwitchApplied = (tm.DwellTicks ~= dwellTicks) || (opt.HotSwitchDwellUs == opt.DwellUs);
    pause(0.05);
    stPre = hopStatus(dev);
    completedHops = double(stPre.CompletedHops);
    st = hopStop(dev);
    completedHops = max(completedHops, double(st.CompletedHops));
    stop(rx);
end

% Stitch usable center bins of every hopped band into one composite wideband spectrum
freqOut = [];
specOut = [];
fBins = (-nFft/2:nFft/2 - 1) * (fs / nFft);
keepMask = abs(fBins) <= usableBw / 2;
for h = 1:nHops
    cnt = max(1, accCnt(h));
    psd = 10 * log10(accPwr(h, keepMask) / cnt + 1e-20);
    freqOut = [freqOut, freqs(h) + fBins(keepMask)]; %#ok<AGROW>
    specOut = [specOut, psd]; %#ok<AGROW>
end

[~, pkIdx] = max(specOut);
peakHz = freqOut(pkIdx);

if opt.Plot
    figure('Name', 'OmniCoreSDR Wideband Fastlock Hop Sweep');
    plot(freqOut / 1e6, specOut, 'LineWidth', 1.2);
    grid on; xlabel('RF Frequency (MHz)'); ylabel('Relative Power (dB)');
    title(sprintf('Wideband Hop Sweep (Peak %.3f MHz, %d hops)', peakHz / 1e6, completedHops));
end

fprintf('hop_wideband_sweep: %d bands, cold=%.2fs cached=%.2fs, hops=%d, peak=%.3f MHz\n', ...
        nHops, coldSec, cachedSec, completedHops, peakHz / 1e6);
r = struct('FrequenciesHz', freqOut, 'SpectrumDb', specOut, 'PeakFrequencyHz', peakHz, ...
           'CompletedHops', completedHops, 'PrepareColdSeconds', coldSec, ...
           'PrepareCachedSeconds', cachedSec, 'HotSwitchApplied', hotSwitchApplied);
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
