function ftr = readFtr(path, varargin)
%READFTR Parse an Analog Devices AD9361 .ftr coefficient file.
%   FTR = omnicore.readFtr(PATH) parses an ADI FTR text file following OmniCore Host's rules:
%     - Headers before coefficients: 'RX <mask> GAIN <-12|-6|0|6> DEC <1|2|4>' and/or
%       'TX <mask> GAIN <-6|0> INT <1|2|4>' (channel mask must be 3)
%     - Single-column coefficients match the declared direction; two-column 'tx, rx' matches
%       TX first column and RX second column when both TX and RX headers are present
%     - Signed 16-bit integer coefficients (-32768..32767), 16..128 taps in multiples of 16
%       (at most 64 taps for TX INT 1)
%     - Clock/bandwidth profile lines (RTX, RRX, BWTX, BWRX) are rejected by default unless
%       'CoefficientsOnly', true is specified, because loading only coefficients does not
%       apply those clocks/bandwidths automatically.
%
%   FTR = omnicore.readFtr(PATH, 'CoefficientsOnly', true) allows ignoring RTX/RRX/BWTX/BWRX
%   and records them in FTR.IgnoredProfileFields.
%
%   Returns struct FTR with fields: Rx, Tx (each [] if absent, or struct with ChannelMask,
%   GainDb, Factor, TapCount, Coefficients [1 x N int16]), and IgnoredProfileFields.
%
%   See also omnicore.quantizeFir, omnicore.Device.

if ~(ischar(path) || (isstring(path) && isscalar(path)))
    error('omnicore:InvalidArgument', 'readFtr: PATH must be a file name');
end
path = char(path);
opts = nameValueStruct({'CoefficientsOnly'}, varargin, 'readFtr');
coeffOnly = isfield(opts, 'CoefficientsOnly') && logical(opts.CoefficientsOnly);

if ~isfile(path)
    error('omnicore:InvalidArgument', 'readFtr: file not found: %s', path);
end
info = dir(path);
if info.bytes > 262144
    error('omnicore:InvalidArgument', 'readFtr: file exceeds 256 KiB limit');
end

rawText = fileread(path);
if ~isempty(rawText) && any(double(rawText) == 0)
    error('omnicore:InvalidArgument', 'readFtr: binary content is not allowed');
end
if strncmp(rawText, char([239 187 191]), 3)
    rawText = rawText(4:end); % strip UTF-8 BOM if present
end
lines = regexp(rawText, '\r?\n', 'split');

rxHdr = [];
txHdr = [];
col1 = [];
col2 = [];
numCols = 0;
seenCoeffs = false;
ignored = {};

for k = 1:numel(lines)
    ln = lines{k};
    if numel(ln) > 4096
        error('omnicore:InvalidArgument', 'readFtr: line %d exceeds 4096 bytes', k);
    end
    hashPos = strfind(ln, '#');
    if ~isempty(hashPos)
        ln = ln(1:hashPos(1)-1);
    end
    ln = strtrim(ln);
    if isempty(ln)
        continue
    end
    tokens = strsplit(ln);
    kw = tokens{1};
    if strcmp(kw, 'RX') || strcmp(kw, 'TX')
        if seenCoeffs
            error('omnicore:InvalidArgument', 'readFtr: header on line %d after coefficients', k);
        end
        hdr = parseHeaderLine(kw, tokens, k);
        if strcmp(kw, 'RX')
            if ~isempty(rxHdr)
                error('omnicore:InvalidArgument', 'readFtr: duplicate RX header');
            end
            rxHdr = hdr;
        else
            if ~isempty(txHdr)
                error('omnicore:InvalidArgument', 'readFtr: duplicate TX header');
            end
            txHdr = hdr;
        end
    elseif any(strcmp(kw, {'RTX', 'RRX', 'BWTX', 'BWRX'}))
        if seenCoeffs
            error('omnicore:InvalidArgument', 'readFtr: profile field on line %d after coefficients', k);
        end
        validateProfileLine(kw, tokens, k);
        ignored{end + 1} = kw; %#ok<AGROW>
    else
        % Coefficient line: integer or integer, integer
        seenCoeffs = true;
        parts = strsplit(ln, ',');
        if numel(parts) > 2
            error('omnicore:InvalidArgument', 'readFtr: line %d has more than two columns', k);
        end
        if numCols == 0
            numCols = numel(parts);
        elseif numel(parts) ~= numCols
            error('omnicore:InvalidArgument', 'readFtr: line %d mixes 1- and 2-column coefficients', k);
        end
        v1 = parseInt16Coeff(strtrim(parts{1}), k);
        col1(end + 1) = v1; %#ok<AGROW>
        if numCols == 2
            v2 = parseInt16Coeff(strtrim(parts{2}), k);
            col2(end + 1) = v2; %#ok<AGROW>
        end
    end
end

if ~isempty(ignored) && ~coeffOnly
    error('omnicore:InvalidArgument', ...
          'readFtr: file contains %s clock/bandwidth profile fields; pass ''CoefficientsOnly'', true to load taps only', ...
          strjoin(unique(ignored), ', '));
end

if isempty(rxHdr) && isempty(txHdr)
    error('omnicore:InvalidArgument', 'readFtr: file contains neither RX nor TX header');
end
if numCols == 0
    error('omnicore:InvalidArgument', 'readFtr: file contains no coefficients');
elseif numCols == 1
    if ~isempty(rxHdr) && ~isempty(txHdr)
        error('omnicore:InvalidArgument', 'readFtr: single column cannot satisfy both RX and TX headers');
    end
elseif isempty(rxHdr) || isempty(txHdr)
    error('omnicore:InvalidArgument', 'readFtr: two-column file must declare both TX and RX headers');
end

nTaps = numel(col1);
if nTaps < 16 || nTaps > 128 || mod(nTaps, 16) ~= 0
    error('omnicore:InvalidArgument', 'readFtr: tap count %d must be 16..128 in multiples of 16', nTaps);
end

rxOut = [];
txOut = [];
if ~isempty(txHdr)
    taps = col1;
    if txHdr.Factor == 1 && nTaps > 64
        error('omnicore:InvalidArgument', 'readFtr: TX INT 1 permits at most 64 taps');
    end
    txOut = struct('ChannelMask', txHdr.ChannelMask, 'GainDb', txHdr.GainDb, ...
                   'Factor', txHdr.Factor, 'TapCount', nTaps, 'Coefficients', int16(taps));
end
if ~isempty(rxHdr)
    if numCols == 2
        taps = col2;
    else
        taps = col1;
    end
    rxOut = struct('ChannelMask', rxHdr.ChannelMask, 'GainDb', rxHdr.GainDb, ...
                   'Factor', rxHdr.Factor, 'TapCount', nTaps, 'Coefficients', int16(taps));
end

ftr = struct('Rx', rxOut, 'Tx', txOut, 'IgnoredProfileFields', {unique(ignored)});
end

function hdr = parseHeaderLine(kw, tokens, lineNo)
factorKw = 'DEC';
validGains = [-12 -6 0 6];
if strcmp(kw, 'TX')
    factorKw = 'INT';
    validGains = [-6 0];
end
if numel(tokens) ~= 6 || ~strcmp(tokens{3}, 'GAIN') || ~strcmp(tokens{5}, factorKw)
    error('omnicore:InvalidArgument', 'readFtr: malformed %s header on line %d', kw, lineNo);
end
mask = parseStrictInt(tokens{2}, lineNo);
if mask ~= 3
    error('omnicore:InvalidArgument', 'readFtr: channel mask on line %d must be 3', lineNo);
end
gain = parseStrictInt(tokens{4}, lineNo);
if ~any(gain == validGains)
    error('omnicore:InvalidArgument', 'readFtr: unsupported %s GAIN %d on line %d', kw, gain, lineNo);
end
fac = parseStrictInt(tokens{6}, lineNo);
if ~any(fac == [1 2 4])
    error('omnicore:InvalidArgument', 'readFtr: unsupported %s %s %d on line %d', kw, factorKw, fac, lineNo);
end
hdr = struct('ChannelMask', mask, 'GainDb', gain, 'Factor', fac);
end

function validateProfileLine(kw, tokens, lineNo)
expected = 2;
if strcmp(kw, 'RTX') || strcmp(kw, 'RRX')
    expected = 7;
end
if numel(tokens) ~= expected
    error('omnicore:InvalidArgument', 'readFtr: %s on line %d must have %d positive integers', kw, lineNo, expected - 1);
end
for j = 2:expected
    v = parseStrictInt(tokens{j}, lineNo);
    if v <= 0 || v > 4294967295
        error('omnicore:InvalidArgument', 'readFtr: %s entry out of uint32 range on line %d', kw, lineNo);
    end
end
end

function v = parseInt16Coeff(tok, lineNo)
v = parseStrictInt(tok, lineNo);
if v < -32768 || v > 32767
    error('omnicore:InvalidArgument', 'readFtr: coefficient %d on line %d outside int16 range', v, lineNo);
end
end

function v = parseStrictInt(tok, lineNo)
if isempty(regexp(tok, '^[+-]?\d+$', 'once'))
    error('omnicore:InvalidArgument', 'readFtr: invalid integer ''%s'' on line %d', tok, lineNo);
end
v = str2double(tok);
if ~isfinite(v)
    error('omnicore:InvalidArgument', 'readFtr: integer overflow ''%s'' on line %d', tok, lineNo);
end
end
