function q = quantizeFir(h, varargin)
%QUANTIZEFIR Quantize floating-point FIR coefficients to AD9361 16-bit integer taps.
%   Q = omnicore.quantizeFir(H, Name, Value) converts a real FIR impulse response H into
%   signed 16-bit taps aligned to AD9361 requirements:
%     - Length padded symmetrically (or trailing-padded) to a multiple of 16 in 16..128
%       (at most 64 for Direction='tx' with Factor=1)
%     - Scaled without clipping (-32768..32767) and paired with a hardware GainDb setting
%       that preserves passband gain as closely as possible.
%
%   Name-value options:
%     'Direction'  'rx' (default) or 'tx'
%     'Factor'     decimation / interpolation factor 1 (default), 2 or 4
%     'GainDb'     override hardware FIR gain (-12,-6,0,6 for RX; -6,0 for TX)
%     'MaxTaps'    explicit tap count multiple of 16 (default: next valid multiple >= numel(H))
%
%   Returns struct Q with fields:
%     Coefficients    1 x TapCount int16
%     TapCount        integer tap count (16..128)
%     GainDb          chosen AD9361 FIR gain in dB
%     Scale           scale factor applied to H before rounding
%     QuantizedGain   DC / sum(Coefficients) * 10^(GainDb/20) normalized relative to sum(H)
%
%   See also omnicore.readFtr, omnicore.Device.

if ~(isnumeric(h) && isreal(h) && isvector(h) && ~isempty(h))
    error('omnicore:InvalidArgument', 'quantizeFir: H must be a non-empty real numeric vector');
end
h = double(h(:).');
if any(~isfinite(h)) || max(abs(h)) == 0
    error('omnicore:InvalidArgument', 'quantizeFir: H must be finite and non-zero');
end

opts = nameValueStruct({'Direction', 'Factor', 'GainDb', 'MaxTaps'}, varargin, 'quantizeFir');
dir = 'rx';
if isfield(opts, 'Direction'), dir = lower(char(opts.Direction)); end
if ~any(strcmp(dir, {'rx', 'tx'}))
    error('omnicore:InvalidArgument', 'quantizeFir: Direction must be ''rx'' or ''tx''');
end
factor = 1;
if isfield(opts, 'Factor'), factor = opts.Factor; end
if ~any(factor == [1 2 4])
    error('omnicore:InvalidArgument', 'quantizeFir: Factor must be 1, 2 or 4');
end

maxAllowed = 128;
if strcmp(dir, 'tx') && factor == 1
    maxAllowed = 64;
end
if numel(h) > maxAllowed
    error('omnicore:InvalidArgument', ...
          'quantizeFir: H has %d taps, exceeding AD9361 limit %d for %s Factor %d', ...
          numel(h), maxAllowed, upper(dir), factor);
end

if isfield(opts, 'MaxTaps')
    nTaps = opts.MaxTaps;
    if nTaps < numel(h) || nTaps > maxAllowed || mod(nTaps, 16) ~= 0
        error('omnicore:InvalidArgument', ...
              'quantizeFir: MaxTaps must be a multiple of 16 in %d..%d', numel(h), maxAllowed);
    end
else
    nTaps = max(16, 16 * ceil(numel(h) / 16));
end

% Pad evenly on both sides when padding by an even count to keep linear phase symmetry.
padTotal = nTaps - numel(h);
if padTotal > 0
    padLeft = floor(padTotal / 2);
    padRight = padTotal - padLeft;
    h = [zeros(1, padLeft), h, zeros(1, padRight)];
end

% In AD9361, RX/TX FIR normalizes coefficients by 2^15 (32768) or hardware gain staging.
% Normalize so the peak coefficient fits within int16 headroom without clipping, preferring
% unity DC gain when GainDb is selected automatically.
validGains = [-12 -6 0 6];
if strcmp(dir, 'tx')
    validGains = [-6 0];
end
dc = sum(h);
peak = max(abs(h));
maxScale = 32767 / peak;

if isfield(opts, 'GainDb')
    gainDb = opts.GainDb;
    if ~any(gainDb == validGains)
        error('omnicore:InvalidArgument', 'quantizeFir: unsupported GainDb %g for %s', gainDb, upper(dir));
    end
    scale = maxScale;
    if abs(dc) > 1e-12
        unityScale = 32768 / (abs(dc) * 10^(gainDb / 20));
        if unityScale <= maxScale
            scale = unityScale;
        end
    end
else
    % Choose GainDb so AD9361 hardware output gain + 16-bit dynamic range maximize SNR cleanly.
    gainDb = 0;
    if abs(dc) > 1e-12
        bestErr = inf;
        for g = validGains
            sTry = 32768 / (abs(dc) * 10^(g / 20));
            if sTry <= maxScale && sTry >= 8192 / peak
                err = abs(log2(sTry * peak / 32767));
                if err < bestErr
                    bestErr = err;
                    gainDb = g;
                end
            end
        end
        scale = min(maxScale, 32768 / (abs(dc) * 10^(gainDb / 20)));
    else
        scale = maxScale;
    end
end

taps = int16(max(-32768, min(32767, round(h * scale))));
qGain = NaN;
if abs(dc) > 1e-12
    qGain = (sum(double(taps)) * 10^(gainDb / 20)) / (scale * dc);
end

q = struct('Coefficients', taps, 'TapCount', nTaps, 'GainDb', gainDb, ...
           'Scale', scale, 'QuantizedGain', qGain);
end
