function r = lte_image_transceiver(varargin)
%LTE_IMAGE_TRANSCEIVER Image transmission and reception using 3GPP LTE waveform and OmniCoreSDR.
%   Modeled after MathWorks Communications Toolbox Support Package for Xilinx Zynq-Based Radio
%   ("Image Transmission and Reception Using LTE Waveform and SDR"). Encodes an image into 3GPP
%   LTE downlink Reference Measurement Channel (RMC) frames via lteRMCDL / lteRMCDLTool, transmits
%   the LTE baseband waveform repeatedly via OmniCoreSDR (or a simulated channel), performs
%   carrier frequency offset correction, cell search (lteCellSearch), OFDM demodulation, LS+pilot
%   channel estimation (lteDLChannelEstimate), PBCH/MIB decoding, PDSCH equalization, and DL-SCH
%   Turbo decoding to reconstruct and verify the transmitted image.
%
%   Requires LTE Toolbox (and Communications Toolbox for bit error statistics).
%
%   lte_image_transceiver('Simulate', true) runs with a simulated CFO/delay/AWGN channel.
%   R = lte_image_transceiver(Name, Value, ...) accepts:
%     'Simulate'         false (default, real hardware) | true
%     'Serial'           device serial number (default '')
%     'Rmc'              LTE RMC configuration: 'R.2' (15.36 MSPS, 10 MHz QPSK),
%                        'R.3' (default, 15.36 MSPS, 10 MHz 16QAM), 'R.5' (3.84 MSPS, 3 MHz 64QAM),
%                        'R.6' (7.68 MSPS, 5 MHz 64QAM), 'R.7' (15.36 MSPS, 10 MHz 64QAM)
%     'Image'            image file path readable by imread (default 'peppers.png')
%     'MaxDim'           maximum width/height after resizing for compact capture (default 64)
%     'RxFrequency'      Hz (default 915e6; set e.g. 2.45e9 if antenna matches)
%     'TxFrequency'      Hz (default same as RxFrequency)
%     'RxGain'           dB manual RX gain (default 35)
%     'TxGain'           dB TX gain (default 45)
%     'CellId'           Physical Cell Identity 0..503 (default 17)
%     'SnrDb'            simulated SNR in dB (default 22)
%     'FrequencyOffset'  simulated CFO in Hz (default 650)
%     'Delay'            simulated channel sample delay (default 4500)
%     'Plot'             true (default) | false
%
%   Returns struct R with CellId, DetectedCellId, TimingOffset, FrequencyOffsetHz, MibDecoded,
%   TotalBlocks, BlockErrors, Bler, BitCount, BitErrors, Ber, EvmPercent, EvmDb, PsnrDb,
%   ImageCrcOk, TxImage, RxImage, SampleRate, Rmc.
%
%   See also ofdm_transceiver, qpsk_transceiver, fhss_transceiver, video_link.

if ~license('test', 'LTE_Toolbox')
    error('omnicore:MissingToolbox', 'lte_image_transceiver requires LTE Toolbox');
end

opt = struct('Simulate', false, 'Serial', '', 'Rmc', 'R.3', 'Image', 'peppers.png', ...
             'MaxDim', 64, 'RxFrequency', 915e6, 'TxFrequency', [], 'RxGain', 45, ...
             'TxGain', 55, 'CellId', 17, 'SnrDb', 22, 'FrequencyOffset', 650, ...
             'Delay', 4500, 'Plot', true);
opt = parse_options(opt, varargin);
if isempty(opt.TxFrequency)
    opt.TxFrequency = opt.RxFrequency;
end

% --- 1. Load & resize image using base MATLAB only (no Image Processing Toolbox required) ---
txImg = loadAndResizeImage(opt.Image, opt.MaxDim);
[imgH, imgW, imgC] = size(txImg);
pixBytes = txImg(:);
pixCrc = crc16Ccitt(pixBytes);

% Header (16 bytes): magic 'OCLT' (4B), H (u16), W (u16), C (u8), reserved (u8), pixCrc (u16), nPix (u32)
hdrBytes = [uint8('OCLT').'; ...
            uint16ToBytes(imgH); ...
            uint16ToBytes(imgW); ...
            uint8(imgC); uint8(0); ...
            uint16ToBytes(pixCrc); ...
            uint32ToBytes(numel(pixBytes))];
txPayloadBytes = [hdrBytes; pixBytes];
txPayloadBits = bytesToBits(txPayloadBytes);

% --- 2. Configure 3GPP LTE RMC Downlink & generate baseband IQ waveform ---
enb = lteRMCDL(opt.Rmc);
enb.NCellID = opt.CellId;
enb.InitTime = 0;
enb.OCNGPDSCHEnable = 'Off';
enb.PDSCH.RVSeq = 0;
enb.PDSCH.RV = 0;

trBlkSizes = enb.PDSCH.TrBlkSizes(1, :);
bitsPerFrame = sum(trBlkSizes);
if bitsPerFrame <= 0
    error('omnicore:InvalidArgument', 'RMC %s has zero DL-SCH transport block capacity', opt.Rmc);
end

numFrames = max(2, ceil(numel(txPayloadBits) / bitsPerFrame));
enb.TotSubframes = numFrames * 10;
totalCapacityBits = numFrames * bitsPerFrame;
txStreamBits = [txPayloadBits; zeros(totalCapacityBits - numel(txPayloadBits), 1)];

[txWave, ~, rmcOut] = lteRMCDLTool(enb, txStreamBits);
txWave = txWave(:, 1);
fs = rmcOut.SamplingRate;
if ~opt.Simulate && fs < 2.5e6
    error('omnicore:InvalidArgument', ...
          'RMC %s sample rate %.2f MSPS is below OmniCoreSDR minimum (2.5 MSPS); use ''R.5'', ''R.6'', ''R.7'', or ''R.8''', ...
          opt.Rmc, fs / 1e6);
end
txWave = 0.7 * txWave / max(1e-12, max(abs(txWave)));

samplesPerFrame = round(10e-3 * fs);
frameWaveLen = numFrames * samplesPerFrame;

% --- 3. Transmit via OmniCoreSDR hardware or pass through simulated RF channel ---
if opt.Simulate
    rng(909);
    rxRep = repmat(txWave, 4, 1);
    shift = mod(opt.Delay, numel(txWave));
    needRaw = 2 * frameWaveLen + samplesPerFrame;
    if shift > 0
        rxRaw = [rxRep(end - shift + 1:end); rxRep(1:needRaw - shift)];
    else
        rxRaw = rxRep(1:needRaw);
    end
    rxRaw = rxRaw(1:needRaw);
    nS = numel(rxRaw);
    rxRaw = rxRaw .* exp(1j * 2 * pi * opt.FrequencyOffset / fs * (0:nS - 1).');
    sigPwr = mean(abs(rxRaw).^2);
    noiseStd = sqrt(sigPwr * 10^(-opt.SnrDb / 10) / 2);
    rxWave = rxRaw + noiseStd * complex(randn(nS, 1), randn(nS, 1));
else
    dev = omnicore.Device(opt.Serial, 'SampleRate', fs, 'RxChannels', 1, 'TxChannels', 1, ...
                          'RxFrequency', opt.RxFrequency, 'TxFrequency', opt.TxFrequency, ...
                          'RxBandwidth', min(56e6, 0.85 * fs), 'TxBandwidth', min(56e6, 0.85 * fs), ...
                          'RxGainMode', 'manual', 'RxGain', opt.RxGain, 'TxGain', opt.TxGain);
    cleanupDev = onCleanup(@() delete(dev)); %#ok<NASGU>
    cleanupTx = onCleanup(@() safeStopTransmit(dev)); %#ok<NASGU>
    if abs(dev.SampleRate - fs) / fs > 1e-4
        error('omnicore:InvalidArgument', 'Device applied SampleRate %.0f Hz != LTE rate %.0f Hz', ...
              dev.SampleRate, fs);
    end
    transmitRepeat(dev, single(txWave));
    pause(0.15);
    rxWave = double(receive(dev, 2 * frameWaveLen + samplesPerFrame));
    stopTransmit(dev);
end

% --- 4. LTE RX Synchronization: Coarse CFO -> Cell Search -> Frame Align -> Fine CFO ---
enbRx = enb;
enbRx.TotSubframes = numFrames * 10;

cfoCoarse = lteFrequencyOffset(enbRx, rxWave);
rxCorr = lteFrequencyCorrect(enbRx, rxWave, cfoCoarse);

[detectedCellId, timingOffset] = lteCellSearch(enbRx, rxCorr);
if timingOffset + frameWaveLen > numel(rxCorr)
    error('omnicore:LteSyncFailed', 'Insufficient captured samples after timing offset %d', timingOffset);
end
rxAligned = rxCorr(timingOffset + (1:frameWaveLen));

cfoFine = lteFrequencyOffset(enbRx, rxAligned);
rxAligned = lteFrequencyCorrect(enbRx, rxAligned, cfoFine);
totalCfoHz = cfoCoarse + cfoFine;

% --- 5. OFDM Demodulation & Channel Estimation ---
enbRx.NCellID = detectedCellId;
rxGrid = lteOFDMDemodulate(enbRx, rxAligned);
cec = struct('PilotAverage', 'UserDefined', 'FreqWindow', 9, 'TimeWindow', 9, ...
             'InterpType', 'Cubic', 'InterpWindow', 'Centered', 'InterpWinSize', 1);
[hest, nest] = lteDLChannelEstimate(enbRx, cec, rxGrid);

sfSyms = round(size(rxGrid, 2) / enbRx.TotSubframes);

% Decode PBCH / MIB on subframe 0 to obtain frame phase & validate CellRefP
pbchIndices = ltePBCHIndices(enbRx);
[pbchRx, pbchHest] = lteExtractResources(pbchIndices, rxGrid(:, 1:sfSyms, :), hest(:, 1:sfSyms, :));
[~, ~, nfmod4, mib, cellRefP] = ltePBCHDecode(enbRx, pbchRx, pbchHest, nest);
mibDecoded = (cellRefP > 0);
startFrame = 0;
if mibDecoded
    enbMib = lteMIB(mib, enbRx);
    enbRx.NDLRB = enbMib.NDLRB;
    enbRx.PHICHDuration = enbMib.PHICHDuration;
    enbRx.Ng = enbMib.Ng;
    startFrame = mod(double(enbMib.NFrame) + double(nfmod4), numFrames);
end

% --- 6. Subframe-by-subframe PDSCH Equalization & DL-SCH Turbo Decoding ---
modStr = enb.PDSCH.Modulation;
if iscell(modStr), modStr = modStr{1}; end
M = 4;
if strcmpi(modStr, '16QAM'), M = 16; elseif strcmpi(modStr, '64QAM'), M = 64; end

rxFrameBits = cell(numFrames, 1);
for fr = 1:numFrames
    rxFrameBits{fr} = [];
end
totalBlocks = 0;
blockErrors = 0;
eqSymsAll = [];

for sf = 0:(enbRx.TotSubframes - 1)
    frIdx = floor(sf / 10) + 1;
    sfMod = mod(sf, 10);
    trBlkLen = trBlkSizes(sfMod + 1);
    if trBlkLen <= 0
        continue
    end
    symRange = sf * sfSyms + (1:sfSyms);
    rxSf = rxGrid(:, symRange, :);
    heSf = hest(:, symRange, :);

    enbSf = enbRx;
    enbSf.NSubframe = sfMod;
    enbSf.PDSCH.PRBSet = (0:enbSf.NDLRB - 1).';
    [pdschIdx, pdschInfo] = ltePDSCHIndices(enbSf, enbSf.PDSCH, enbSf.PDSCH.PRBSet);
    if isempty(pdschIdx) || pdschInfo.G <= 0
        continue
    end
    [pdschRx, pdschHest] = lteExtractResources(pdschIdx, rxSf, heSf);
    [dlschBits, pdschSym] = ltePDSCHDecode(enbSf, enbSf.PDSCH, pdschRx, pdschHest, nest);
    eqSymsAll = [eqSymsAll; pdschSym{1}(:)]; %#ok<AGROW>

    [decBits, blkErr] = lteDLSCHDecode(enbSf, enbSf.PDSCH, trBlkLen, dlschBits{1});
    totalBlocks = totalBlocks + 1;
    if blkErr ~= 0
        blockErrors = blockErrors + 1;
    end
    rxFrameBits{frIdx} = [rxFrameBits{frIdx}; double(decBits(:))]; %#ok<AGROW>
end

% Reorder wrapped frames using MIB NFrame (with header-magic alignment fallback)
orderedOrder = mod((0:numFrames - 1) - startFrame, numFrames) + 1;
orderedBits = vertcat(rxFrameBits{orderedOrder});
magicBits = bytesToBits(uint8('OCLT').');
if numel(orderedBits) >= numel(magicBits) && any(orderedBits(1:numel(magicBits)) ~= magicBits)
    candIdx = findBitPattern(vertcat(rxFrameBits{:}), magicBits);
    if ~isempty(candIdx)
        allCat = vertcat(rxFrameBits{:});
        orderedBits = [allCat(candIdx(1):end); allCat(1:candIdx(1) - 1)];
    end
end

bitCount = min(numel(txStreamBits), numel(orderedBits));
bitErrors = sum(orderedBits(1:bitCount) ~= txStreamBits(1:bitCount));
ber = bitErrors / max(1, bitCount);
bler = blockErrors / max(1, totalBlocks);

% Measure RMS EVM against nearest constellation point (LTE TS 36.101 unit-power symbols)
if ~isempty(eqSymsAll)
    normGain = sqrt(mean(abs(eqSymsAll).^2) + 1e-12);
    eqNorm = eqSymsAll / normGain;
    hardIdx = qamdemod(eqNorm, M, 'UnitAveragePower', true);
    refPts = qammod(hardIdx, M, 'UnitAveragePower', true);
    evmRms = sqrt(mean(abs(eqNorm - refPts).^2));
    evmPercent = 100 * evmRms;
    evmDb = 20 * log10(evmRms + 1e-12);
else
    evmPercent = NaN;
    evmDb = NaN;
end

% Reconstruct image & check CRC-16
rxImg = zeros(size(txImg), 'uint8');
imageCrcOk = false;
nRecBytes = floor(numel(orderedBits) / 8);
recBytes = uint8(bitsToIntMatrix(orderedBits(1:nRecBytes * 8), 8));
if numel(recBytes) >= numel(hdrBytes) && strcmp(char(recBytes(1:4).'), 'OCLT')
    recH = double(recBytes(5)) * 256 + double(recBytes(6));
    recW = double(recBytes(7)) * 256 + double(recBytes(8));
    recC = double(recBytes(9));
    recCrc = double(recBytes(11)) * 256 + double(recBytes(12));
    recLen = double(recBytes(13)) * 16777216 + double(recBytes(14)) * 65536 + ...
             double(recBytes(15)) * 256 + double(recBytes(16));
    if recH == imgH && recW == imgW && recC == imgC && numel(recBytes) >= 16 + recLen
        pixRx = recBytes(17:16 + recLen);
        rxImg = reshape(pixRx, imgH, imgW, imgC);
        imageCrcOk = (crc16Ccitt(pixRx) == recCrc);
    end
end

mseVal = mean((double(txImg(:)) - double(rxImg(:))).^2);
if mseVal == 0
    psnrDb = Inf;
else
    psnrDb = 10 * log10(255^2 / mseVal);
end

if opt.Plot
    hFig = figure('Name', sprintf('OmniCoreSDR LTE Image Transceiver (%s)', opt.Rmc));
    subplot(2, 2, 1, 'Parent', hFig);
    image(txImg); axis image off;
    title(sprintf('Transmitted Image (%dx%dx%d)', imgW, imgH, imgC));

    subplot(2, 2, 2, 'Parent', hFig);
    image(rxImg); axis image off;
    title(sprintf('Received Image (CRC=%d, PSNR=%.1f dB)', imageCrcOk, psnrDb));

    subplot(2, 2, 3, 'Parent', hFig);
    nShow = min(4000, numel(eqSymsAll));
    if nShow > 0
        plot(real(eqSymsAll(1:nShow)), imag(eqSymsAll(1:nShow)), '.');
    end
    grid on; axis equal; xlim([-1.6 1.6]); ylim([-1.6 1.6]);
    title(sprintf('PDSCH Constellation (%s, EVM=%.2f%%)', modStr, evmPercent));

    subplot(2, 2, 4, 'Parent', hFig);
    [pDb, fAx] = psd_db(rxAligned, fs, 2048);
    plot(fAx / 1e6, pDb);
    grid on; xlabel('Baseband Frequency (MHz)'); ylabel('Power (dB)');
    title(sprintf('LTE Spectrum (CellID=%d, CFO=%.1f Hz)', detectedCellId, totalCfoHz));
end

fprintf('lte_image_transceiver (%s): CellID=%d, CFO=%.1f Hz, BLER=%.4g (%d/%d), BER=%.4g, EVM=%.2f%%, CRC=%d\n', ...
        opt.Rmc, detectedCellId, totalCfoHz, bler, blockErrors, totalBlocks, ber, evmPercent, imageCrcOk);

r = struct('CellId', opt.CellId, 'DetectedCellId', detectedCellId, ...
           'TimingOffset', timingOffset, 'FrequencyOffsetHz', totalCfoHz, ...
           'MibDecoded', logical(mibDecoded), 'TotalBlocks', totalBlocks, ...
           'BlockErrors', blockErrors, 'Bler', bler, 'BitCount', bitCount, ...
           'BitErrors', bitErrors, 'Ber', ber, 'EvmPercent', evmPercent, ...
           'EvmDb', evmDb, 'PsnrDb', psnrDb, 'ImageCrcOk', imageCrcOk, ...
           'TxImage', txImg, 'RxImage', rxImg, 'SampleRate', fs, 'Rmc', opt.Rmc);
end

function img = loadAndResizeImage(pathSpec, maxDim)
img = [];
try
    if ~isempty(pathSpec)
        img = imread(pathSpec);
    end
catch
end
if isempty(img)
    % Deterministic synthetic RGB test pattern (zero external asset dependency)
    [xx, yy] = meshgrid(linspace(0, 1, 64), linspace(0, 1, 48));
    rCh = uint8(round(255 * xx));
    gCh = uint8(round(255 * (1 - yy)));
    bCh = uint8(round(128 + 127 * sin(4 * pi * xx) .* cos(4 * pi * yy)));
    img = cat(3, rCh, gCh, bCh);
end
if ndims(img) == 2
    img = repmat(img, 1, 1, 3);
elseif size(img, 3) > 3
    img = img(:, :, 1:3);
end
img = uint8(img);
[h, w, ~] = size(img);
scale = min(1, maxDim / max(h, w));
if scale < 1
    nh = max(8, round(h * scale));
    nw = max(8, round(w * scale));
    ri = max(1, min(h, round(linspace(1, h, nh))));
    ci = max(1, min(w, round(linspace(1, w, nw))));
    img = img(ri, ci, :);
end
end

function safeStopTransmit(dev)
try
    if isOpen(dev)
        stopTransmit(dev);
    end
catch
end
end

function b = uint16ToBytes(v)
b = uint8([bitand(bitshift(uint32(v), -8), 255); bitand(uint32(v), 255)]);
end

function b = uint32ToBytes(v)
u = uint32(v);
b = uint8([bitand(bitshift(u, -24), 255); bitand(bitshift(u, -16), 255); ...
           bitand(bitshift(u, -8), 255); bitand(u, 255)]);
end

function b = bytesToBits(bytes)
b = reshape((dec2bin(bytes(:), 8).' - '0'), [], 1);
end

function vals = bitsToIntMatrix(bits, width)
n = floor(numel(bits) / width);
m = reshape(bits(1:n * width), width, n).';
w = (2 .^ (width - 1:-1:0)).';
vals = m * w;
end

function idx = findBitPattern(haystack, needle)
idx = [];
n = numel(needle);
if numel(haystack) < n, return; end
for k = 1:numel(haystack) - n + 1
    if all(haystack(k:k + n - 1) == needle)
        idx = k;
        return
    end
end
end

function crc = crc16Ccitt(bytes)
crc = uint16(65535);
poly = uint16(4129); % 0x1021
for k = 1:numel(bytes)
    crc = bitxor(crc, bitshift(uint16(bytes(k)), 8));
    for b = 1:8
        if bitand(crc, uint16(32768)) ~= 0
            crc = bitxor(bitshift(crc, 1), poly);
        else
            crc = bitshift(crc, 1);
        end
    end
end
crc = double(crc);
end
