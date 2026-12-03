function r = adsb_receiver(varargin)
%ADSB_RECEIVER Mode-S / ADS-B 1090 MHz aircraft beacon receiver using Communications Toolbox.
%   Modeled after MathWorks Communications Toolbox Support Package for Xilinx Zynq-Based Radio
%   "Airplane Tracking Using ADS-B Signals" example. Requires Communications Toolbox.
%
%   Receives 1090 MHz Pulse Position Modulation (PPM) Mode-S Extended Squitter (DF=17) signals
%   at 12 MSPS (6 samples per 0.5 us chip -> 12 samples per 1 us bit), correlates with the 8 us
%   Mode-S preamble, demodulates 112 bits, checks CRC-24 with comm.CRCDetector, and decodes the
%   24-bit ICAO address, callsign (TC 1..4), and altitude (TC 9..18).
%
%   adsb_receiver('Simulate', true) synthesizes realistic DF17 frames with comm.CRCGenerator and
%   comm.AWGNChannel for deterministic verification without a 1090 MHz antenna.
%
%   R = adsb_receiver(Name, Value, ...) accepts:
%     'Simulate'     false (default) | true
%     'Serial'       device serial number (default '')
%     'SampleRate'   Hz, must be even integer MHz >= 2e6 (default 12e6)
%     'RxFrequency'  Hz (default 1090e6)
%     'RxGain'       dB or [] AGC (default 55)
%     'Seconds'      capture duration in seconds (default 2)
%     'Plot'         true (default) | false
%
%   Returns struct R with PacketsDecoded, CrcPassed, Aircraft (struct array with Icao, Callsign,
%   AltitudeFt, TypeCode).
%
%   See also qpsk_transceiver, fm_radio.

if ~license('test', 'Communication_Toolbox')
    error('omnicore:MissingToolbox', 'adsb_receiver requires Communications Toolbox');
end

opt = struct('Simulate', false, 'Serial', '', 'SampleRate', 12e6, 'RxFrequency', 1090e6, ...
             'RxGain', 55, 'Seconds', 2, 'Plot', true);
opt = parse_options(opt, varargin);

sps = round(opt.SampleRate / 2e6); % 0.5 us chips per sample -> 6 at 12 MSPS
if abs(opt.SampleRate - sps * 2e6) > 1 || sps < 1
    error('omnicore:InvalidArgument', 'SampleRate must be a multiple of 2e6 Hz (e.g. 12e6)');
end

% Mode-S 24-bit CRC generator polynomial: 0x1FFF409
poly24 = [1 1 1 1 1 1 1 1 1 1 1 1 1 0 1 0 0 0 0 0 0 1 0 0 1];
crcGen = comm.CRCGenerator('Polynomial', poly24);
crcDet = comm.CRCDetector('Polynomial', poly24);
awgn = comm.AWGNChannel('NoiseMethod', 'Signal to noise ratio (SNR)', 'SNR', 22);

% 8 us Mode-S preamble at 0.5 us chip rate (16 chips): pulses at chips 0, 2, 7, 9
preChips = [1 0 1 0 0 0 0 1 0 1 0 0 0 0 0 0].';
preKernel = repelem(2 * preChips - 1, sps);        % matched filter kernel (+/-1)
preSamples = numel(preKernel);
msgBitsLen = 112;
bitSamples = 2 * sps;
msgSamples = msgBitsLen * bitSamples;

srcFn = [];
if opt.Simulate
    % Build two DF17 packets: TC=4 identification ('OMNICR1 ') and TC=11 altitude (35000 ft)
    simFrame = synthesizeAdsbStream(crcGen, sps);
    srcFn = @(k, ~, ~) adsbSource(k, simFrame);
end

link = sdr_link(struct('Simulate', opt.Simulate, 'Serial', opt.Serial, 'SampleRate', opt.SampleRate, ...
                       'RxFrequency', opt.RxFrequency, 'RxGain', opt.RxGain, 'Tx', false, ...
                       'Stream', true, 'Source', srcFn, ...
                       'Channel', struct('NoiseDb', -58)));
cleanup = onCleanup(link.close);
fs = link.get('SampleRate');

packetsDecoded = 0;
aircraftMap = containers.Map('KeyType', 'char', 'ValueType', 'any');
blockLen = 131072;
nBlocks = max(2, ceil(opt.Seconds * fs / blockLen));

hFig = [];
if opt.Plot
    hFig = figure('Name', 'OmniCoreSDR ADS-B 1090 MHz Receiver');
end

link.start();
for blk = 1:nBlocks
    [rx, ~] = link.read(blockLen);
    if opt.Simulate
        rx = awgn(rx);
    end
    mag = abs(rx);

    % Correlate envelope with zero-mean Mode-S preamble kernel
    score = conv(mag, flipud(preKernel), 'valid');
    noiseFloor = median(mag) + 1e-6;
    thresh = 6.5 * noiseFloor * (sum(preKernel > 0) - sum(preKernel < 0) * 0.2);

    idx = find(score > thresh);
    lastEnd = 0;
    for p = 1:numel(idx)
        pos = idx(p);
        if pos <= lastEnd || pos + preSamples + msgSamples - 1 > numel(mag)
            continue
        end
        % Refine peak locally over +/- sps samples
        winEnd = min(numel(score), pos + sps);
        [~, rel] = max(score(pos:winEnd));
        pos = pos + rel - 1;
        if pos + preSamples + msgSamples - 1 > numel(mag)
            continue
        end

        % Compare preamble pulse vs space contrast before decoding bits
        preSeg = mag(pos:pos + preSamples - 1);
        pulseMean = mean(preSeg(repelem(preChips, sps) == 1));
        spaceMean = mean(preSeg(repelem(preChips, sps) == 0));
        if pulseMean < 2.0 * spaceMean
            continue
        end

        % PPM bit decision: bit = 1 if first 0.5 us chip > second 0.5 us chip
        body = mag(pos + preSamples:pos + preSamples + msgSamples - 1);
        chips = reshape(body, sps, 2, msgBitsLen);
        e0 = squeeze(sum(chips(:, 1, :), 1));
        e1 = squeeze(sum(chips(:, 2, :), 1));
        bits = double(e0(:) > e1(:));

        df = bitsToVal(bits(1:5));
        if df ~= 17 && df ~= 18
            continue
        end
        [dataNoCrc, err] = crcDet(bits);
        if err ~= 0
            continue
        end

        packetsDecoded = packetsDecoded + 1;
        lastEnd = pos + preSamples + msgSamples - 1;
        icao = sprintf('%06X', bitsToVal(dataNoCrc(9:32)));
        me = dataNoCrc(33:88);
        tc = bitsToVal(me(1:5));

        if isKey(aircraftMap, icao)
            entry = aircraftMap(icao);
        else
            entry = struct('Icao', icao, 'Callsign', '', 'AltitudeFt', NaN, 'TypeCodes', []);
        end
        entry.TypeCodes(end + 1) = tc;
        if tc >= 1 && tc <= 4
            entry.Callsign = decodeCallsign(me(9:56));
        elseif tc >= 9 && tc <= 18
            altBits = [me(9:15); me(17:20)]; % 11-bit Q-bit 25-ft encoded altitude
            if me(16) == 1
                nAlt = bitsToVal(altBits);
                entry.AltitudeFt = nAlt * 25 - 1000;
            end
        end
        aircraftMap(icao) = entry;

        if opt.Plot && ~isempty(hFig) && isvalid(hFig)
            plot((0:preSamples + msgSamples - 1) / fs * 1e6, ...
                 mag(pos:pos + preSamples + msgSamples - 1), 'LineWidth', 1.1);
            grid on; xlabel('Time (us)'); ylabel('Envelope |IQ|');
            title(sprintf('Mode-S DF%d ICAO %s (%d packets)', df, icao, packetsDecoded));
            drawnow('limitrate');
        end
    end
end

keysList = keys(aircraftMap);
aircraft = repmat(struct('Icao', '', 'Callsign', '', 'AltitudeFt', NaN, 'TypeCodes', []), numel(keysList), 1);
for i = 1:numel(keysList)
    aircraft(i) = aircraftMap(keysList{i});
end
fprintf('adsb_receiver: decoded %d valid DF17/18 packets from %d aircraft\n', packetsDecoded, numel(aircraft));
r = struct('PacketsDecoded', packetsDecoded, 'Aircraft', aircraft);
end

function out = adsbSource(k, frame)
N = numel(frame);
idx = mod(k, 2 * N) + 1;
out = complex(zeros(numel(k), 1));
mask = idx <= N;
out(mask) = frame(idx(mask));
end

function stream = synthesizeAdsbStream(crcGen, sps)
icaoBits = valToBits(hex2dec('A1B2C3'), 24);
hdr = [valToBits(17, 5); valToBits(5, 3); icaoBits];

% Packet 1: Aircraft Identification TC=4 ('OMNICR1 ')
csStr = 'OMNICR1 ';
csTable = '#ABCDEFGHIJKLMNOPQRSTUVWXYZ##### ###############0123456789######';
csBits = zeros(48, 1);
for i = 1:8
    idx = strfind(csTable, csStr(i)) - 1;
    csBits((i - 1) * 6 + (1:6)) = valToBits(idx(1), 6);
end
me1 = [valToBits(4, 5); zeros(3, 1); csBits];
pkt1 = crcGen([hdr; me1]);

% Packet 2: Airborne Position TC=11, Altitude = 35000 ft -> n = (35000 + 1000)/25 = 1440
altCode = valToBits(1440, 11);
me2 = [valToBits(11, 5); zeros(3, 1); altCode(1:7); 1; altCode(8:11); zeros(36, 1)];
pkt2 = crcGen([hdr; me2]);

stream = [encodePpm(pkt1, sps); zeros(500 * sps, 1); encodePpm(pkt2, sps); zeros(500 * sps, 1)];
end

function w = encodePpm(bits, sps)
pre = [1 0 1 0 0 0 0 1 0 1 0 0 0 0 0 0].';
body = zeros(2 * numel(bits), 1);
body(1:2:end) = bits;
body(2:2:end) = 1 - bits;
w = 0.6 * repelem([pre; body], sps);
end

function cs = decodeCallsign(bits48)
csTable = '#ABCDEFGHIJKLMNOPQRSTUVWXYZ##### ###############0123456789######';
cs = repmat(' ', 1, 8);
for i = 1:8
    code = bitsToVal(bits48((i - 1) * 6 + (1:6))) + 1;
    if code >= 1 && code <= numel(csTable)
        cs(i) = csTable(code);
    end
end
cs = strtrim(cs);
end

function b = valToBits(v, width)
b = double(dec2bin(v, width).' - '0');
end

function v = bitsToVal(bits)
w = 2 .^ (numel(bits) - 1:-1:0);
v = w * double(bits(:));
end
