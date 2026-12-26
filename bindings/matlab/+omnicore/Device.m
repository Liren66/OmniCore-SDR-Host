classdef Device < handle
    %DEVICE An open OmniCoreSDR (AD9361, 2RX + 2TX, 47 MHz - 6.2 GHz).
    %   DEV = omnicore.Device() opens the only connected device.
    %   DEV = omnicore.Device(SERIAL) opens the device with that serial number.
    %   DEV = omnicore.Device(..., Name, Value) also sets any configuration property, for
    %   example omnicore.Device('IQBits', 8) or omnicore.Device(SERIAL, 'TxChannels', 1).
    %
    %   Opening applies the OmniCore Host defaults (30.72 MSPS, 1 GHz, RX channels [1 2], no TX)
    %   plus the given values in one step. The device is held exclusively until the object is
    %   deleted (delete(DEV) or clear DEV); other programs, such as the och tool, cannot open it
    %   meanwhile. Opening the same device again in this MATLAB session returns a second object for
    %   the same open device; it is closed when the last such object is deleted.
    %
    %   Configuration properties (settable; each assignment reconfigures the device once):
    %     SampleRate   Hz, 2.5e6 to 61.44e6 (up to 122.88e6 in single-channel 1R1T overclock mode,
    %                  with FIR bypassed and wideband BBF), shared by RX, TX and both channels. The
    %                  device rounds to its clock chain; read the property back for the applied value.
    %     RxFrequency  Hz, 47e6 to 6.2e9, one LO for both RX channels.  TxFrequency likewise for TX.
    %     RxBandwidth  Hz, 200e3 to 56e6.  TxBandwidth likewise.
    %     RxGain       dB, 1x2 (one per channel; a scalar sets both), -3 up to 73 / 71 / 62 dB for
    %                  an RX LO up to 1.3 GHz / up to 4 GHz / above. Higher values are lowered to
    %                  the band maximum with warning omnicore:GainLimited.
    %     RxGainMode   'manual', 'fast', 'slow' (default) or 'hybrid'. RxGain applies in 'manual'.
    %     TxGain       dB, 1x2, 0 to 89.75 in 0.25 dB steps; TxGain = 89.75 - attenuation.
    %     RxChannels   [1], [2], [1 2] or [] (receiver off).  TxChannels likewise.
    %                  Change only while no stream exists.
    %     IQBits       12 (default) or 8. 8 reduces USB wire size to 2 B/sample across all channel
    %                  modes (1R/1T/2R/2T/1T1R/2R1T/2T1R/2T2R) on FPGA 0x01030003+ (legacy: 2T2R only).
    %   Use configure(DEV, Name, Value, ...) to change several at once with a single
    %   reconfiguration (a sample-rate and bandwidth change then pauses streams only once).
    %
    %   Clock and time: ClockSource ('internal' 40 MHz oscillator / 'external' 10 MHz input),
    %   TimeSource ('none', 'external' PPS input, 'internal' PPS generated on the board, 'sync'
    %   shared TRIG of several boards). See time, setTime, lastPPS.
    %
    %   Board settings: RxLOSource, TxLOSource ('internal' / 'external'), PpsEnable, RssiEnable,
    %   RgbEnable, FanEnable, RxDCCorrection, RxIQCorrection, RxFirEnable, TxFirEnable (logical).
    %
    %   Read only: Serial, TxAttenuation.
    %
    %   Methods:
    %     Configuration & diagnostics: configure, info, status, events, powerStatus, command,
    %                                  firmwareInfo
    %     Streaming & bursts:          receive, rxStream, transmit, transmitRepeat, stopTransmit,
    %                                  isTransmitting, txStream
    %     Time & PPS:                  time, timeTicks, setTime, lastPPS
    %     AD9361 FIR & clock chain:    fir, setFir, setFirEnabled, clock, setClock, setSampleRate,
    %                                  testReference
    %     Hardware frequency hopping:  hopPrepare, hopArm, hopStop, hopStatus, hopTiming,
    %                                  hopSetTiming
    %     Multi-board sync & MCS:      syncStatus, setSync, syncTrigger, syncClear, mcsStep
    %                                  (see also omnicore.multiSync)
    %     Lifecycle:                   isOpen, delete
    %
    %   Receiving:
    %       [x, meta] = receive(DEV, N) captures N samples per enabled RX channel: an N x numel(
    %       RxChannels) complex single array scaled to +-1. meta.Time is the hardware time of the
    %       first sample and meta.Gaps lists lost samples; see help omnicore.Device.receive.
    %       For continuous reception use RX = rxStream(DEV); see omnicore.RxStream.
    %
    %   Transmitting (TxChannels must be set, for example omnicore.Device('TxChannels', 1)):
    %       transmit(DEV, X) sends X (one column per TX channel) as one burst and returns once
    %       the device reports its end. transmitRepeat(DEV, X) repeats X in the background until
    %       stopTransmit(DEV). For streaming writes use TX = txStream(DEV); see omnicore.TxStream.
    %
    %   Hardware time: time(DEV) is the device sample clock in seconds (timeTicks(DEV) in
    %   samples). receive and transmit take 'StartTime' in the same seconds, for example
    %       t0 = time(DEV);
    %       transmit(DEV, x, 'StartTime', t0 + 0.5);
    %   To align it to PPS: DEV.TimeSource = 'external'; setTime(DEV, 0, 'AtNextPPS', true).
    %   Changing SampleRate restarts the time (warning omnicore:TimeInvalidated once it was set).
    %
    %   Errors have identifiers omnicore:<reason>, for example omnicore:BUSY when the device is in
    %   use by another program, omnicore:NOT_FOUND, omnicore:InvalidArgument.
    %
    %   Example:
    %       dev = omnicore.Device();
    %       configure(dev, 'SampleRate', 30.72e6, 'RxFrequency', 2.45e9, 'RxBandwidth', 20e6);
    %       dev.RxGainMode = 'manual';
    %       dev.RxGain = [40 40];
    %       status(dev)
    %
    %   See also omnicore.findDevices.

    properties (Dependent)
        SampleRate
        RxFrequency
        TxFrequency
        RxBandwidth
        TxBandwidth
        RxGain
        RxGainMode
        TxGain
        RxChannels
        TxChannels
        IQBits

        ClockSource
        TimeSource
        RxLOSource
        TxLOSource
        PpsEnable
        RssiEnable
        RgbEnable
        FanEnable
        RxDCCorrection
        RxIQCorrection
        RxFirEnable
        TxFirEnable
    end

    properties (Dependent, SetAccess = private)
        Serial
        TxAttenuation
    end

    properties (Access = private)
        Id = uint64(0)
        RepeatId = uint64(0)
        CachedSerial = ''
    end

    properties (Constant, Hidden)
        ConfigFields = {'SampleRate', 'RxFrequency', 'TxFrequency', 'RxBandwidth', 'TxBandwidth', 'RxGain', ...
                        'RxGainMode', 'TxGain', 'RxChannels', 'TxChannels', 'IQBits'}
        TxAttenuationMax = 89.75
    end

    methods
        function obj = Device(varargin)
            serial = '';
            args = varargin;
            if mod(numel(args), 2) == 1
                serial = args{1};
                if ~(ischar(serial) || (isstring(serial) && isscalar(serial)))
                    error('omnicore:InvalidArgument', 'Device: the serial number must be text');
                end
                serial = char(serial);
                args = args(2:end);
            end
            request = nameValueStruct(omnicore.Device.ConfigFields, args, 'Device');
            obj.Id = omnicore_mex('open', serial, request);
            obj.CachedSerial = obj.info().Serial;
        end

        function delete(obj)
            if obj.RepeatId ~= 0
                try
                    omnicore_mex('tx_destroy', obj.RepeatId);
                catch
                end
                obj.RepeatId = uint64(0);
            end
            if obj.Id ~= 0
                try
                    omnicore_mex('close', obj.Id);
                catch err
                    warning('omnicore:CloseFailed', 'Closing %s: %s', obj.CachedSerial, err.message);
                end
                obj.Id = uint64(0);
            end
        end

        function configure(obj, varargin)
            %CONFIGURE Set several configuration properties with one reconfiguration.
            %   configure(DEV, 'SampleRate', 61.44e6, 'RxBandwidth', 56e6, 'TxBandwidth', 56e6)
            request = nameValueStruct(omnicore.Device.ConfigFields, varargin, 'configure');
            omnicore_mex('configure', obj.requireId(), request);
        end

        function s = info(obj)
            %INFO Identification: Serial, Name, Firmware, UsbDriver, UsbSpeedMbps, channel counts,
            %   HardwareTimestamps, MaxSampleRate and LibraryVersion.
            s = omnicore_mex('info', obj.requireId());
        end

        function s = status(obj)
            %STATUS Live status: Temperature (degC, NaN if unavailable), RefLocked, PpsLocked,
            %   VcxoLocked, TimeValid, UsbSpeedMbps and RxRssi (relative dB per channel, NaN while
            %   not receiving or RssiEnable is off). Locks read false when unknown.
            s = omnicore_mex('status', obj.requireId());
        end

        function [x, meta] = receive(obj, n, varargin)
            %RECEIVE Capture N samples per enabled RX channel in one finite burst.
            %   [X, META] = receive(DEV, N) returns X, an N x numel(DEV.RxChannels) complex array (one
            %   column per channel), and META, a struct:
            %     Time          hardware time of the first sample, seconds (NaN if unknown)
            %     TimeTicks     the same in samples (uint64), without rounding
            %     Overflow      true if samples were lost (X then has fewer than N rows)
            %     Gaps          K x 2, [row of the first sample after a loss, samples lost];
            %                   the count is NaN when unknown
            %     Late          a timed start was already past
            %     Reconfigured  the device was reconfigured during the capture
            %   [X, META] = receive(DEV, N, Name, Value) with
            %     'OutputDataType'  'single' (default, +-1), 'double', 'int16' (12-bit samples
            %                       left-aligned, +-32768) or 'int8' (IQBits 8 only)
            %     'StartTime'       hardware time of the first sample, seconds (see time); default now
            %     'Timeout'         seconds to wait for each block, default 1
            %     'BufferBytes'     host ring buffer, default 64 MiB
            %     'TransferBytes'   USB transfer block bytes (multiple of 16384, 16384..1048576)
            %     'UsbQueueDepth'   in-flight USB transfers (2..128)
            %   Memory: N x channels x 8 bytes for single, 16 for double, 4 for int16, 2 for int8;
            %   1e8 samples on two channels in single take 1.6 GB.
            %
            %   Example:
            %       dev.SampleRate = 30.72e6;
            %       [x, meta] = receive(dev, 1e6);
            %       pwelch(x(:, 1), [], [], [], dev.SampleRate, 'centered')
            if ~(isnumeric(n) && isscalar(n))
                error('omnicore:InvalidArgument', 'receive: N must be a numeric scalar');
            end
            opts = nameValueStruct({'OutputDataType', 'StartTime', 'Timeout', 'BufferBytes', ...
                                    'TransferBytes', 'UsbQueueDepth'}, varargin, 'receive');
            if nargout > 1
                [x, meta] = omnicore_mex('receive', obj.requireId(), double(n), opts);
            else
                x = omnicore_mex('receive', obj.requireId(), double(n), opts);
            end
        end

        function rx = rxStream(obj, varargin)
            %RXSTREAM A continuous RX stream on this device; see omnicore.RxStream.
            %   RX = rxStream(DEV, 'OutputDataType', 'int16', 'BufferBytes', 256*2^20, 'Timeout', 2)
            rx = omnicore.RxStream(obj, varargin{:});
        end

        function s = transmit(obj, x, varargin)
            %TRANSMIT Send X as one burst and wait until the device has sent it.
            %   transmit(DEV, X) with X an N x numel(DEV.TxChannels) array (a row or column vector
            %   for one channel): complex single or double scaled to +-1 (values beyond are limited,
            %   warning omnicore:TxClipped; real X has Q = 0), int16 (12-bit samples left-aligned),
            %   or int8 (IQBits 8 only).
            %   transmit(DEV, X, Name, Value) with
            %     'StartTime'      hardware time of the first sample, seconds (see time)
            %     'Timeout'        seconds without progress before omnicore:TIMEOUT, default 1
            %     'BufferBytes'    host ring buffer, default 64 MiB
            %     'TransferBytes'  USB transfer block bytes (multiple of 16384, 16384..1048576)
            %     'UsbQueueDepth'  in-flight USB transfers (2..128)
            %   S = transmit(...) returns the TX events of the burst: Underflow (device ran out of
            %   samples while sending), Starved (host queue ran empty inside the burst; harmless while
            %   a timed burst waits for its start), Late, BurstAck (counts), AckTime / AckTicks (end of the burst, hardware time), Errors, LastError and
            %   Dropped. Late and underflows also raise warnings omnicore:TxLate / omnicore:TxUnderflow.
            opts = nameValueStruct({'StartTime', 'Timeout', 'BufferBytes', 'TransferBytes', 'UsbQueueDepth'}, ...
                                   varargin, 'transmit');
            s = omnicore_mex('transmit', obj.requireId(), x, opts);
        end

        function transmitRepeat(obj, x, varargin)
            %TRANSMITREPEAT Send X over and over in the background until stopTransmit.
            %   transmitRepeat(DEV, X) returns at once; X is copied, so it can be changed or cleared
            %   afterwards. Calling it again replaces the waveform. Types as for transmit.
            %   transmitRepeat(DEV, X, 'BufferBytes', B) sets stream options.
            opts = nameValueStruct({'BufferBytes', 'TransferBytes', 'UsbQueueDepth'}, varargin, 'transmitRepeat');
            obj.stopTransmit();
            sid = omnicore_mex('tx_create', obj.requireId(), opts);
            try
                omnicore_mex('tx_repeat', sid, x);
            catch err
                omnicore_mex('tx_destroy', sid);
                rethrow(err);
            end
            obj.RepeatId = sid;
        end

        function s = stopTransmit(obj)
            %STOPTRANSMIT Stop transmitRepeat. S = stopTransmit(DEV) returns the TX events since it
            %   started (fields as for transmit); underflows mean the host could not keep up.
            s = [];
            if obj.RepeatId ~= 0
                sid = obj.RepeatId;
                obj.RepeatId = uint64(0);
                cleanup = onCleanup(@() omnicore_mex('tx_destroy', sid));
                omnicore_mex('tx_stop', sid);
                s = omnicore_mex('tx_status', sid);
            end
        end

        function tf = isTransmitting(obj)
            %ISTRANSMITTING True while transmitRepeat runs.
            tf = false;
            if obj.RepeatId ~= 0
                try
                    st = omnicore_mex('tx_state', obj.RepeatId);
                    tf = st.Repeating;
                catch
                end
            end
        end

        function tx = txStream(obj, varargin)
            %TXSTREAM A TX stream for streaming writes and timed bursts; see omnicore.TxStream.
            tx = omnicore.TxStream(obj, varargin{:});
        end

        function t = time(obj)
            %TIME Hardware time of the device in seconds: the sample clock (1 tick = 1 sample).
            %   A sample-rate change restarts it.
            s = omnicore_mex('time', obj.requireId());
            t = s.Time;
        end

        function setTime(obj, t, varargin)
            %SETTIME Set the hardware time to T seconds.
            %   setTime(DEV, T) sets it now. setTime(DEV, T, 'AtNextPPS', true) sets it at the next
            %   PPS edge of TimeSource (which must not be 'none'): the edge's sample gets time T, so
            %   whole seconds of hardware time then fall on PPS edges.
            opts = nameValueStruct({'AtNextPPS'}, varargin, 'setTime');
            atPps = isfield(opts, 'AtNextPPS') && opts.AtNextPPS;
            if ~(isnumeric(t) && isscalar(t))
                error('omnicore:InvalidArgument', 'setTime: T must be a numeric scalar (seconds)');
            end
            omnicore_mex('set_time', obj.requireId(), double(t), double(atPps));
        end

        function [t, ticks] = lastPPS(obj)
            %LASTPPS Hardware time latched at the last PPS edge: T in seconds, TICKS in samples.
            s = omnicore_mex('time', obj.requireId());
            t = s.LastPps;
            ticks = s.LastPpsTicks;
        end

        function e = events(obj)
            %EVENTS Device events since the last call (the latest 256), oldest first: a struct
            %   array with Type ('device', 'transport', 'tx_underflow', 'rx_gap', 'reconfigured',
            %   'time_invalidated', ...), Message, HwTime / HwTicks (hardware time for timed
            %   events, NaN / 0 otherwise), Count (device events it stands for) and HostTime
            %   (host monotonic clock, seconds).
            e = omnicore_mex('events', obj.requireId());
        end

        function t = timeTicks(obj)
            %TIMETICKS Hardware time in samples (uint64).
            s = omnicore_mex('time', obj.requireId());
            t = s.TimeTicks;
        end

        % --- AD9361 FIR filter and clock chain ------------------------------------------------
        function s = fir(obj, direction)
            %FIR Read the AD9361 hardware FIR configuration for DIRECTION ('rx' or 'tx').
            %   S = fir(DEV, 'rx') returns a struct with Direction, ChannelMask, Factor,
            %   TapCount, GainDb, Enabled, Verified, Crc32 and Coefficients (1 x TapCount int16).
            if nargin < 2
                direction = 'rx';
            end
            s = omnicore_mex('fir_get', obj.requireId(), char(direction));
        end

        function s = setFir(obj, direction, tapsOrFile, varargin)
            %SETFIR Load coefficients into the AD9361 hardware RX or TX FIR filter.
            %   S = setFir(DEV, DIRECTION, TAPS, Name, Value) loads TAPS for DIRECTION ('rx' or
            %   'tx'). TAPS may be:
            %     - An int16 vector (or exact integers in -32768..32767), length 16..128 in
            %       multiples of 16 (at most 64 for TX with Factor 1)
            %     - A normalized double impulse response (quantized automatically via
            %       omnicore.quantizeFir unless exact integers are supplied)
            %     - The path to an ADI .ftr file (uses omnicore.readFtr); DIRECTION can then also
            %       be 'both' when the file defines both TX and RX filters, returning a struct
            %       with fields Rx and Tx.
            %   Name-value options:
            %     'Factor'            decimation/interpolation factor: 1 (default), 2 or 4
            %     'GainDb'            RX: -12, -6, 0 (default), 6; TX: -6, 0 (default)
            %     'ChannelMask'       3 (both channels, default)
            %     'Enable'            logical; enable (or disable) this FIR after loading while
            %                         preserving the other direction's enable state
            %     'CoefficientsOnly'  when loading a .ftr file that contains clock/bandwidth
            %                         fields (RTX/RRX/BWTX/BWRX), ignore them explicitly
            if ~(ischar(direction) || (isstring(direction) && isscalar(direction)))
                error('omnicore:InvalidArgument', 'setFir: DIRECTION must be ''rx'', ''tx'' or ''both''');
            end
            dir = lower(char(direction));
            if ischar(tapsOrFile) || (isstring(tapsOrFile) && isscalar(tapsOrFile))
                opts = nameValueStruct({'Enable', 'CoefficientsOnly'}, varargin, 'setFir');
                co = isfield(opts, 'CoefficientsOnly') && opts.CoefficientsOnly;
                ftr = omnicore.readFtr(char(tapsOrFile), 'CoefficientsOnly', co);
                if strcmp(dir, 'both')
                    if isempty(ftr.Tx) || isempty(ftr.Rx)
                        error('omnicore:InvalidArgument', 'setFir(''both'', file): .ftr file must define both TX and RX');
                    end
                    rxReq = struct('Coefficients', ftr.Rx.Coefficients, 'Factor', ftr.Rx.Factor, ...
                                   'GainDb', ftr.Rx.GainDb, 'ChannelMask', ftr.Rx.ChannelMask);
                    txReq = struct('Coefficients', ftr.Tx.Coefficients, 'Factor', ftr.Tx.Factor, ...
                                   'GainDb', ftr.Tx.GainDb, 'ChannelMask', ftr.Tx.ChannelMask);
                    sRx = omnicore_mex('fir_set', obj.requireId(), 'rx', rxReq);
                    sTx = omnicore_mex('fir_set', obj.requireId(), 'tx', txReq);
                    if isfield(opts, 'Enable')
                        en = logical(opts.Enable);
                        omnicore_mex('fir_enable', obj.requireId(), double(en), double(en));
                        sRx = obj.fir('rx');
                        sTx = obj.fir('tx');
                    end
                    s = struct('Rx', sRx, 'Tx', sTx);
                    return
                elseif strcmp(dir, 'rx') || strcmp(dir, 'tx')
                    entry = ftr.Rx;
                    if strcmp(dir, 'tx'), entry = ftr.Tx; end
                    if isempty(entry)
                        error('omnicore:InvalidArgument', 'setFir: .ftr file does not define a %s filter', upper(dir));
                    end
                    req = struct('Coefficients', entry.Coefficients, 'Factor', entry.Factor, ...
                                 'GainDb', entry.GainDb, 'ChannelMask', entry.ChannelMask);
                    if isfield(opts, 'Enable'), req.Enable = opts.Enable; end
                    s = omnicore_mex('fir_set', obj.requireId(), dir, req);
                    return
                else
                    error('omnicore:InvalidArgument', 'setFir: DIRECTION must be ''rx'', ''tx'' or ''both''');
                end
            end

            if ~(strcmp(dir, 'rx') || strcmp(dir, 'tx'))
                error('omnicore:InvalidArgument', 'setFir: DIRECTION must be ''rx'' or ''tx'' for coefficient vectors');
            end
            if ~isnumeric(tapsOrFile) || isempty(tapsOrFile)
                error('omnicore:InvalidArgument', 'setFir: TAPS must be a numeric vector or .ftr file path');
            end
            opts = nameValueStruct({'Factor', 'GainDb', 'ChannelMask', 'Enable'}, varargin, 'setFir');
            factor = 1;
            if isfield(opts, 'Factor'), factor = opts.Factor; end

            isExactInt = isa(tapsOrFile, 'int16') || ...
                (isreal(tapsOrFile) && all(isfinite(tapsOrFile(:))) && all(tapsOrFile(:) == fix(tapsOrFile(:))) && ...
                 any(abs(tapsOrFile(:)) > 1));
            if isExactInt
                taps = double(tapsOrFile(:).');
                if any(taps < -32768 | taps > 32767)
                    error('omnicore:InvalidArgument', 'setFir: integer taps must lie in -32768..32767');
                end
                opts.Coefficients = int16(taps);
            else
                qArgs = {'Direction', dir, 'Factor', factor};
                if isfield(opts, 'GainDb'), qArgs = [qArgs, {'GainDb', opts.GainDb}]; end
                q = omnicore.quantizeFir(tapsOrFile, qArgs{:});
                opts.Coefficients = q.Coefficients;
                if ~isfield(opts, 'GainDb'), opts.GainDb = q.GainDb; end
            end
            s = omnicore_mex('fir_set', obj.requireId(), dir, opts);
        end

        function setFirEnabled(obj, rxEnable, txEnable)
            %SETFIRENABLED Enable or disable both AD9361 FIR filters in one transaction.
            %   setFirEnabled(DEV, RXENABLE, TXENABLE) is needed for FIR decimation/interpolation
            %   combinations that the AD9361 clock chain only admits when RX and TX change together.
            omnicore_mex('fir_enable', obj.requireId(), double(logical(rxEnable)), double(logical(txEnable)));
        end

        function s = clock(obj)
            %CLOCK Read the AD9361 reference and 6-stage RX/TX clock chain (Hz).
            %   S = clock(DEV) returns ReferenceHz, Rx [BBPLL ADC R2 R1 RF SampleRate], Tx
            %   [BBPLL DAC T2 T1 TF SampleRate], RxStageNames and TxStageNames.
            s = omnicore_mex('clock_get', obj.requireId());
        end

        function s = setClock(obj, rxChain, txChain)
            %SETCLOCK Explicitly program the 6-stage AD9361 RX and TX clock chains (Hz).
            %   S = setClock(DEV, RXCHAIN, TXCHAIN) programs [BBPLL ADC R2 R1 RF SampleRate] and
            %   [BBPLL DAC T2 T1 TF SampleRate]. Returns the verified readback clock struct.
            if ~(isnumeric(rxChain) && isnumeric(txChain))
                error('omnicore:InvalidArgument', 'setClock: RXCHAIN and TXCHAIN must be 6-element numeric vectors');
            end
            s = omnicore_mex('clock_set', obj.requireId(), double(rxChain(:).'), double(txChain(:).'));
        end

        function s = setSampleRate(obj, sampleRateHz)
            %SETSAMPLERATE Set the shared sample rate and return the verified 6-stage clock chain.
            %   S = setSampleRate(DEV, RATEHZ) applies the nearest achievable rate and returns the
            %   full clock() readback struct.
            if ~(isnumeric(sampleRateHz) && isscalar(sampleRateHz))
                error('omnicore:InvalidArgument', 'setSampleRate: RATEHZ must be a numeric scalar');
            end
            s = omnicore_mex('set_sample_rate', obj.requireId(), double(sampleRateHz));
        end

        function r = testReference(obj)
            %TESTREFERENCE Self-test the ADF4002 10 MHz external reference PLL (flashes LED D5).
            %   R = testReference(DEV) returns GpioVerified, ChipVerified and
            %   VisualConfirmationRequired.
            r = omnicore_mex('test_reference', obj.requireId());
        end

        % --- Hardware Fastlock frequency hopping (OC_HOP_ENGINE_AXI) --------------------------
        function dict = hopPrepare(obj, varargin)
            %HOPPREPARE Upload and calibrate a hardware Fastlock frequency-hopping table.
            %   DICT = hopPrepare(DEV, PLAN) or DICT = hopPrepare(DEV, Name, Value, ...) accepts:
            %     'RxFrequencies'  vector of RX RF frequencies in Hz (47e6..6.2e9)
            %     'RxGains'        scalar or vector of RX manual gains in dB (-3..76 integer)
            %     'RxRaw'          optional N x 32 uint8 pre-calibrated Fastlock cache
            %     'TxFrequencies'  vector of TX RF frequencies in Hz (47e6..6.2e9)
            %     'TxAttenuations' scalar or vector of TX attenuations in dB (0..89.75, 0.25 step)
            %     'TxGains'        alternative to TxAttenuations (89.75 - attenuation)
            %     'TxRaw'          optional M x 32 uint8 pre-calibrated Fastlock cache
            %     'Steps'          optional struct array with RxIndex, TxIndex (1-based or 0 skip),
            %                      and optional DwellTicks, Flags
            %     'DwellUs'        dwell per hop in us (50..100000 single-dir, 100..100000 FDD)
            %     'GuardUs'        PLL settle guard time in us (0 = 20 us default, max 1000 us)
            %     'DwellTicks' / 'GuardTicks'  explicit sample-tick timing
            %     'Loop'           repeat step table cyclically (default true)
            %     'TrimGhz'        per-channel MGC/IQ/atten trim (default true)
            %     'BlankTx'        blank DAC during guard_ticks (default true)
            %     'LockMon'        monitor RFPLL lock signals (default true)
            %     'RxEnable' / 'TxEnable'  direction enables (default matched to frequency lists)
            %     'SpiDiv'         PL SPI clock divider (default 4 -> 25 MHz)
            %   Returns DICT with calibrated RxRaw / TxRaw matrices for fast reuse.
            plan = omnicore.Device.buildHopStruct(varargin, true);
            dict = omnicore_mex('hop_prepare', obj.requireId(), plan);
        end

        function hopArm(obj, varargin)
            %HOPARM Arm the FPGA hardware frequency-hopping engine.
            %   hopArm(DEV) starts hopping immediately (OCH_HOP_ARM_NOW) with the prepared plan.
            %   hopArm(DEV, 'StartTime', T, ...) schedules hopping at hardware time T (seconds).
            %   Optional overrides: 'StartTicks', 'Now', 'DwellUs', 'GuardUs', 'DwellTicks',
            %   'GuardTicks', 'SpiDiv', 'Loop', 'TrimGhz', 'BlankTx', 'LockMon', 'RxEnable', 'TxEnable'.
            opts = omnicore.Device.buildHopStruct(varargin, false);
            omnicore_mex('hop_arm', obj.requireId(), opts);
        end

        function s = hopStop(obj)
            %HOPSTOP Stop hardware frequency hopping and restore pre-hop RF state.
            %   S = hopStop(DEV) returns final hop counters and lock statistics.
            s = omnicore_mex('hop_stop', obj.requireId());
        end

        function s = hopStatus(obj)
            %HOPSTATUS Query hardware frequency-hopping engine status, lock monitors and counters.
            s = omnicore_mex('hop_status', obj.requireId());
        end

        function t = hopTiming(obj)
            %HOPTIMING Query active/configured hardware hop timing in ticks, microseconds and hops/s.
            t = omnicore_mex('hop_get_timing', obj.requireId());
        end

        function t = hopSetTiming(obj, dwellUs, guardUs)
            %HOPSETTIMING Update dwell and guard timing, taking effect atomically while hopping.
            %   T = hopSetTiming(DEV, DWELLUS) uses the default guard time (20 us).
            %   T = hopSetTiming(DEV, DWELLUS, GUARDUS) sets both on the next hop boundary.
            if nargin < 3 || isempty(guardUs)
                guardUs = 0;
            end
            if ~(isnumeric(dwellUs) && isscalar(dwellUs) && isnumeric(guardUs) && isscalar(guardUs))
                error('omnicore:InvalidArgument', 'hopSetTiming: DWELLUS and GUARDUS must be numeric scalars');
            end
            t = omnicore_mex('hop_set_timing', obj.requireId(), double(dwellUs), double(guardUs));
        end

        % --- Multi-board synchronization and AD9361 MCS ---------------------------------------
        function s = syncStatus(obj)
            %SYNCSTATUS Query OC_SYNC_AXI status, 40 MHz clock presence, TRIG and MCS state.
            s = omnicore_mex('sync_status', obj.requireId());
        end

        function s = setSync(obj, varargin)
            %SETSYNC Configure per-board REF_OUT / TRIG outputs and loopback.
            %   S = setSync(DEV, Name, Value, ...) accepts 'RefOut', 'TrigOut', 'TrigFalling',
            %   'TrigWidth', 'TrigPeriod' and 'Loopback'. Unspecified fields keep current values.
            opts = nameValueStruct({'RefOut', 'TrigOut', 'TrigFalling', 'TrigWidth', 'TrigPeriod', 'Loopback'}, ...
                                   varargin, 'setSync');
            s = omnicore_mex('sync_set', obj.requireId(), opts);
        end

        function syncTrigger(obj, mode)
            %SYNCTRIGGER Issue a TRIG pulse: MODE is 'now' (default), 'at_pps' or 'disarm'.
            if nargin < 2
                mode = 'now';
            end
            omnicore_mex('sync_trigger', obj.requireId(), char(mode));
        end

        function syncClear(obj)
            %SYNCCLEAR Clear latched FPGA AD9361_SYNC and TRIG edge counters.
            omnicore_mex('sync_clear', obj.requireId());
        end

        function mcsStep(obj, step)
            %MCSSTEP Execute one manual AD9361 Multi-Chip Sync (MCS) step 0..5 (streams stopped).
            if ~(isnumeric(step) && isscalar(step))
                error('omnicore:InvalidArgument', 'mcsStep: STEP must be an integer in 0..5');
            end
            omnicore_mex('mcs_step', obj.requireId(), double(step));
        end

        % --- Power, raw SDK commands and bridge firmware info ---------------------------------
        function s = powerStatus(obj, varargin)
            %POWERSTATUS Read USB Type-C CC source advertisement (HD3SS3220) / 3 A capability.
            %   S = powerStatus(DEV) queries live (timeout 0.2 s).
            %   S = powerStatus(DEV, 'Timeout', T) sets timeout in 0..2 seconds (0 = cached).
            opts = nameValueStruct({'Timeout'}, varargin, 'powerStatus');
            t = 0.2;
            if isfield(opts, 'Timeout'), t = opts.Timeout; end
            s = omnicore_mex('power_status', obj.requireId(), t);
        end

        function reply = command(obj, cmd, varargin)
            %COMMAND Send a raw SDK text query or command over the serialized control link.
            %   REPLY = command(DEV, CMD) or command(DEV, CMD, 'Timeout', 5).
            %   Mutating commands require streams to be stopped; call configure() afterwards.
            if ~(ischar(cmd) || (isstring(cmd) && isscalar(cmd)))
                error('omnicore:InvalidArgument', 'command: CMD must be text');
            end
            opts = nameValueStruct({'Timeout'}, varargin, 'command');
            t = 5;
            if isfield(opts, 'Timeout'), t = opts.Timeout; end
            reply = omnicore_mex('command', obj.requireId(), char(cmd), t);
        end

        function fw = firmwareInfo(obj)
            %FIRMWAREINFO Read the CH32 USB bridge firmware info cached when the device opened.
            fw = omnicore_mex('firmware_info', obj.requireId());
        end

        function tf = isOpen(obj)
            %ISOPEN True until the object is deleted.
            tf = isvalid(obj) && obj.Id ~= 0;
        end

        function disp(obj)
            if ~isscalar(obj)
                builtin('disp', obj);
                return
            end
            if ~obj.isOpen()
                fprintf('  omnicore.Device (closed)\n\n');
                return
            end
            c = omnicore_mex('config', obj.Id);
            fprintf('  omnicore.Device %s\n\n', obj.CachedSerial);
            fprintf('      SampleRate: %.6g Hz\n', c.SampleRate);
            fprintf('     RxFrequency: %.6g Hz      TxFrequency: %.6g Hz\n', c.RxFrequency, c.TxFrequency);
            fprintf('     RxBandwidth: %.6g Hz      TxBandwidth: %.6g Hz\n', c.RxBandwidth, c.TxBandwidth);
            fprintf('          RxGain: [%s] dB (%s)\n', num2str(c.RxGain), c.RxGainMode);
            fprintf('          TxGain: [%s] dB\n', num2str(c.TxGain));
            fprintf('      RxChannels: [%s]     TxChannels: [%s]     IQBits: %d\n\n', ...
                    num2str(c.RxChannels), num2str(c.TxChannels), c.IQBits);
        end

        % --- configuration properties ---------------------------------------------------------
        function v = get.SampleRate(obj),  v = obj.config('SampleRate');  end
        function v = get.RxFrequency(obj), v = obj.config('RxFrequency'); end
        function v = get.TxFrequency(obj), v = obj.config('TxFrequency'); end
        function v = get.RxBandwidth(obj), v = obj.config('RxBandwidth'); end
        function v = get.TxBandwidth(obj), v = obj.config('TxBandwidth'); end
        function v = get.RxGain(obj),      v = obj.config('RxGain');      end
        function v = get.RxGainMode(obj),  v = obj.config('RxGainMode');  end
        function v = get.TxGain(obj),      v = obj.config('TxGain');      end
        function v = get.RxChannels(obj),  v = obj.config('RxChannels');  end
        function v = get.TxChannels(obj),  v = obj.config('TxChannels');  end
        function v = get.IQBits(obj),      v = obj.config('IQBits');      end
        function v = get.TxAttenuation(obj), v = omnicore.Device.TxAttenuationMax - obj.config('TxGain'); end
        function v = get.Serial(obj),      v = obj.CachedSerial;          end

        function set.SampleRate(obj, v),  obj.configure('SampleRate', v);  end
        function set.RxFrequency(obj, v), obj.configure('RxFrequency', v); end
        function set.TxFrequency(obj, v), obj.configure('TxFrequency', v); end
        function set.RxBandwidth(obj, v), obj.configure('RxBandwidth', v); end
        function set.TxBandwidth(obj, v), obj.configure('TxBandwidth', v); end
        function set.RxGain(obj, v),      obj.configure('RxGain', v);      end
        function set.RxGainMode(obj, v),  obj.configure('RxGainMode', v);  end
        function set.TxGain(obj, v),      obj.configure('TxGain', v);      end
        function set.RxChannels(obj, v),  obj.configure('RxChannels', v);  end
        function set.TxChannels(obj, v),  obj.configure('TxChannels', v);  end
        function set.IQBits(obj, v),      obj.configure('IQBits', v);      end

        % --- board settings -------------------------------------------------------------------
        function v = get.ClockSource(obj),    v = obj.getSetting('ClockSource');    end
        function v = get.TimeSource(obj),     v = obj.getSetting('TimeSource');     end
        function v = get.RxLOSource(obj),     v = obj.getSetting('RxLOSource');     end
        function v = get.TxLOSource(obj),     v = obj.getSetting('TxLOSource');     end
        function v = get.PpsEnable(obj),      v = obj.getSetting('PpsEnable');      end
        function v = get.RssiEnable(obj),     v = obj.getSetting('RssiEnable');     end
        function v = get.RgbEnable(obj),      v = obj.getSetting('RgbEnable');      end
        function v = get.FanEnable(obj),      v = obj.getSetting('FanEnable');      end
        function v = get.RxDCCorrection(obj), v = obj.getSetting('RxDCCorrection'); end
        function v = get.RxIQCorrection(obj), v = obj.getSetting('RxIQCorrection'); end
        function v = get.RxFirEnable(obj),    v = obj.getSetting('RxFirEnable');    end
        function v = get.TxFirEnable(obj),    v = obj.getSetting('TxFirEnable');    end

        function set.ClockSource(obj, v),    obj.setSetting('ClockSource', v);    end
        function set.TimeSource(obj, v),     obj.setSetting('TimeSource', v);     end
        function set.RxLOSource(obj, v),     obj.setSetting('RxLOSource', v);     end
        function set.TxLOSource(obj, v),     obj.setSetting('TxLOSource', v);     end
        function set.PpsEnable(obj, v),      obj.setSetting('PpsEnable', v);      end
        function set.RssiEnable(obj, v),     obj.setSetting('RssiEnable', v);     end
        function set.RgbEnable(obj, v),      obj.setSetting('RgbEnable', v);      end
        function set.FanEnable(obj, v),      obj.setSetting('FanEnable', v);      end
        function set.RxDCCorrection(obj, v), obj.setSetting('RxDCCorrection', v); end
        function set.RxIQCorrection(obj, v), obj.setSetting('RxIQCorrection', v); end
        function set.RxFirEnable(obj, v),    obj.setSetting('RxFirEnable', v);    end
        function set.TxFirEnable(obj, v),    obj.setSetting('TxFirEnable', v);    end
    end

    methods (Hidden)
        function id = handleId(obj)
            id = obj.requireId();
        end
    end

    methods (Access = {?omnicore.RxStream, ?omnicore.TxStream})
        function id = requireId(obj)
            if obj.Id == 0
                error('omnicore:InvalidHandle', 'The OmniCore device was closed; create a new omnicore.Device');
            end
            id = obj.Id;
        end
    end

    methods (Static, Access = private)
        function plan = buildHopStruct(args, isPrepare)
            %BUILDHOPSTRUCT Convert struct or Name-Value hop options while preserving uint8/uint64.
            if numel(args) == 1 && isstruct(args{1})
                in = args{1};
                if ~isscalar(in)
                    error('omnicore:InvalidArgument', 'hop options must be a scalar struct');
                end
                plan = struct();
                fn = fieldnames(in);
                for k = 1:numel(fn)
                    plan.(fn{k}) = omnicore.Device.normalizeHopVal(fn{k}, in.(fn{k}));
                end
                return
            end
            if isPrepare
                allowed = {'RxFrequencies', 'RxGains', 'RxRaw', 'TxFrequencies', 'TxAttenuations', 'TxGains', ...
                           'TxRaw', 'Steps', 'DwellUs', 'GuardUs', 'DwellTicks', 'GuardTicks', 'Loop', 'TrimGhz', ...
                           'BlankTx', 'LockMon', 'RxEnable', 'TxEnable', 'SpiDiv'};
                ctx = 'hopPrepare';
            else
                allowed = {'StartTime', 'StartTicks', 'Now', 'DwellUs', 'GuardUs', 'DwellTicks', 'GuardTicks', ...
                           'SpiDiv', 'Loop', 'TrimGhz', 'BlankTx', 'LockMon', 'RxEnable', 'TxEnable'};
                ctx = 'hopArm';
            end
            if mod(numel(args), 2) ~= 0
                error('omnicore:InvalidArgument', '%s: expected name-value pairs or a plan struct', ctx);
            end
            plan = struct();
            for k = 1:2:numel(args)
                nm = args{k};
                if ~(ischar(nm) || (isstring(nm) && isscalar(nm)))
                    error('omnicore:InvalidArgument', '%s: parameter names must be text', ctx);
                end
                m = allowed(strcmpi(allowed, char(nm)));
                if isempty(m)
                    error('omnicore:InvalidArgument', '%s: unknown parameter ''%s''', ctx, char(nm));
                end
                plan.(m{1}) = omnicore.Device.normalizeHopVal(m{1}, args{k + 1});
            end
        end

        function v = normalizeHopVal(name, v)
            if strcmp(name, 'RxRaw') || strcmp(name, 'TxRaw')
                if isa(v, 'uint8'), return; end
                error('omnicore:InvalidArgument', '%s must be an N x 32 uint8 matrix', name);
            elseif strcmp(name, 'StartTicks')
                if isa(v, 'uint64'), return; end
                v = double(v);
            elseif strcmp(name, 'Steps') && isstruct(v)
                for i = 1:numel(v)
                    sf = fieldnames(v(i));
                    for j = 1:numel(sf)
                        if islogical(v(i).(sf{j})) || (isnumeric(v(i).(sf{j})) && ~isa(v(i).(sf{j}), 'double'))
                            v(i).(sf{j}) = double(v(i).(sf{j}));
                        end
                    end
                end
            elseif isstring(v)
                v = char(v);
            elseif islogical(v) || (isnumeric(v) && ~isa(v, 'double'))
                v = double(v);
            end
        end
    end

    methods (Access = private)
        function v = config(obj, field)
            c = omnicore_mex('config', obj.requireId());
            v = c.(field);
        end

        function v = getSetting(obj, name)
            v = omnicore_mex('get', obj.requireId(), name);
        end

        function setSetting(obj, name, v)
            if isstring(v)
                v = char(v);
            elseif islogical(v) || (isnumeric(v) && ~isa(v, 'double'))
                v = double(v);
            end
            omnicore_mex('set', obj.requireId(), name, v);
        end
    end
end
