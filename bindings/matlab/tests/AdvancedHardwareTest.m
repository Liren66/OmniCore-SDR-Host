classdef (TestTags = {'Hardware'}) AdvancedHardwareTest < matlab.unittest.TestCase
    %ADVANCEDHARDWARETEST Hardware verification for FIR, clock chain, Fastlock hopping,
    %   multi-board sync (single-board loopback), timed multi-burst RX commands, stream stats,
    %   power status, raw SDK commands, and bridge firmware query on a live OmniCoreSDR.
    %   No RF cable required. Skipped when no device is connected. Run with:
    %       results = runtests('AdvancedHardwareTest')

    properties
        Serial = ''
    end

    methods (TestClassSetup)
        function findDevice(tc)
            tc.assumeEqual(omnicore_mex('count'), 0, 'close every omnicore.Device before running the tests');
            devices = omnicore.findDevices();
            tc.assumeNotEmpty(devices, 'no OmniCoreSDR connected');
            tc.Serial = getenv('OMNICORE_TEST_SERIAL');
            if isempty(tc.Serial)
                tc.Serial = devices(1).Serial;
            end
        end
    end

    methods (TestMethodTeardown)
        function closeAll(~)
            omnicore_mex('close_all');
        end
    end

    methods (Test)
        function firAndClockRoundTrip(tc)
            dev = omnicore.Device(tc.Serial, 'SampleRate', 30.72e6);
            tc.addTeardown(@() safeDisableFir(dev));

            clk = clock(dev);
            tc.verifyEqual(clk.ReferenceHz, 40e6);
            tc.verifyEqual(numel(clk.Rx), 6);
            tc.verifyEqual(numel(clk.Tx), 6);
            tc.verifyEqual(clk.Rx(6), 30.72e6);

            % Verify default FIR status (off in 0.9.x firmware)
            f0 = fir(dev, 'rx');
            tc.verifyFalse(f0.Enabled);
            tc.verifyFalse(dev.RxFirEnable);

            % Load quantized low-pass filter on RX & TX, verify readback & CRC, then toggle enables
            h = ones(1, 21) / 21;
            qRx = omnicore.quantizeFir(h, 'Direction', 'rx', 'Factor', 1);
            qTx = omnicore.quantizeFir(h, 'Direction', 'tx', 'Factor', 1);
            sRx = setFir(dev, 'rx', qRx.Coefficients, 'Factor', 1, 'GainDb', qRx.GainDb, 'Enable', true);
            tc.verifyTrue(sRx.Enabled);
            tc.verifyTrue(sRx.Verified);
            tc.verifyGreaterThan(sRx.Crc32, 0);
            tc.verifyEqual(sRx.Coefficients, qRx.Coefficients);
            tc.verifyTrue(dev.RxFirEnable);

            sTx = setFir(dev, 'tx', qTx.Coefficients, 'Factor', 1, 'GainDb', qTx.GainDb, 'Enable', true);
            tc.verifyTrue(sTx.Verified);
            tc.verifyTrue(dev.TxFirEnable);
            tc.verifyTrue(dev.RxFirEnable, 'enabling TX FIR must preserve RX FIR');

            % Explicit setFirEnabled + FTR loading
            setFirEnabled(dev, false, false);
            tc.verifyFalse(dev.RxFirEnable);
            tc.verifyFalse(dev.TxFirEnable);

            % Load identity16.ftr
            repoFtr = fullfile(fileparts(fileparts(fileparts(fileparts(mfilename('fullpath'))))), ...
                               'examples', 'fir', 'identity16.ftr');
            tc.assertTrue(logical(isfile(repoFtr)), sprintf('missing test fixture: %s', repoFtr));
            sb = setFir(dev, 'both', repoFtr, 'Enable', true);
            tc.verifyTrue(sb.Rx.Enabled);
            tc.verifyTrue(sb.Tx.Enabled);
            tc.verifyEqual(sb.Rx.TapCount, 16);
            setFirEnabled(dev, false, false);

            % setSampleRate & explicit setClock round-trip
            clk2 = setSampleRate(dev, 15.36e6);
            tc.verifyEqual(clk2.Rx(6), 15.36e6);
            tc.verifyEqual(dev.SampleRate, 15.36e6);
            clk3 = setClock(dev, clk.Rx, clk.Tx);
            tc.verifyEqual(clk3.Rx(6), 30.72e6);
            tc.verifyEqual(dev.SampleRate, 30.72e6);
        end

        function hardwareFrequencyHoppingAndHotSwitch(tc)
            dev = omnicore.Device(tc.Serial, 'SampleRate', 30.72e6, 'RxChannels', 1, ...
                                  'RxGainMode', 'manual', 'RxGain', 35);
            tc.addTeardown(@() safeStopHop(dev));

            st0 = hopStatus(dev);
            tc.assumeTrue(st0.Capable, 'Firmware does not report hop capability (OC_HOP_ENGINE_AXI)');

            freqs = [2.40e9 2.42e9 2.44e9 2.46e9];
            dict = hopPrepare(dev, 'RxFrequencies', freqs, 'RxGains', 35, ...
                              'DwellUs', 500, 'GuardUs', 30, 'Loop', true);
            tc.verifySize(dict.RxRaw, [numel(freqs) 32]);
            tc.verifyClass(dict.RxRaw, 'uint8');
            tc.verifyEqual(dict.StepCount, numel(freqs));

            % Re-prepare using pre-calibrated RxRaw cache
            dict2 = hopPrepare(dev, 'RxFrequencies', freqs, 'RxGains', 35, 'RxRaw', dict.RxRaw, ...
                               'DwellUs', 500, 'GuardUs', 30, 'Loop', true);
            tc.verifyEqual(dict2.RxRaw, dict.RxRaw);

            hopArm(dev); % immediate OCH_HOP_ARM_NOW
            pause(0.05);
            st1 = hopStatus(dev);
            tc.verifyTrue(st1.Running);
            tc.verifyGreaterThan(double(st1.CompletedHops), 10);
            tc.verifyEqual(st1.SpiUnderruns, 0);
            tc.verifyEqual(st1.RadioUnderruns, 0);

            % Glitch-free live hot-switching of dwell_us
            tm = hopSetTiming(dev, 800, 30);
            tc.verifyTrue(tm.Running);
            tc.verifyGreaterThan(tm.DwellTicks, dict2.DwellTicks);
            tmRead = hopTiming(dev);
            tc.verifyEqual(tmRead.DwellTicks, tm.DwellTicks);

            finalSt = hopStop(dev);
            tc.verifyGreaterThan(double(finalSt.CompletedHops), double(st1.CompletedHops));
            stAfter = hopStatus(dev);
            tc.verifyFalse(stAfter.Running);
        end

        function syncLoopbackAndStatus(tc)
            dev = omnicore.Device(tc.Serial, 'SampleRate', 30.72e6);
            ss = syncStatus(dev);
            tc.assumeTrue(ss.Capable, 'Firmware does not report sync capability (OC_SYNC_AXI)');
            tc.verifyTrue(ss.Ref40Present);

            % Configure and clear sync counters
            ss2 = setSync(dev, 'Loopback', true);
            tc.verifyTrue(ss2.Loopback);
            syncClear(dev);

            % Run single-board CHAIN loopback multiSync
            res = omnicore.multiSync(dev, 'Mode', 'chain', 'Loopback', true, 'Mcs', false, 'StartTime', 2.0);
            tc.verifySize(res, [1 1]);
            tc.verifyTrue(res.Locked);
            tc.verifyTrue(res.TimeValid);
            tc.verifyEqual(res.TimeAtSyncSeconds, 2.0, 'AbsTol', 1e-6);

            syncTrigger(dev, 'disarm');
            setSync(dev, 'RefOut', false, 'TrigOut', false, 'TrigPeriod', 0, 'Loopback', false);
        end

        function timedMultiBurstRxAndStreamStats(tc)
            dev = omnicore.Device(tc.Serial, 'SampleRate', 30.72e6, 'RxChannels', 1);
            fs = dev.SampleRate;
            rx = rxStream(dev, 'TransferBytes', 131072, 'UsbQueueDepth', 16, 'Timeout', 2);
            tc.verifyEqual(rx.TransferBytes, 131072);
            tc.verifyEqual(rx.UsbQueueDepth, 16);

            % Arm timed RX stream idle, then issue two separate timed bursts on the same stream
            start(rx, 'Timed', true);
            tc.verifyTrue(rx.IsRunning);
            t1 = time(dev) + 0.08;
            t2 = t1 + 0.06;
            nBurst = 32768;

            command(rx, 'StartTime', t1, 'NumSamples', nBurst);
            [x1, m1] = read(rx, nBurst);
            tc.verifySize(x1, [nBurst 1]);
            tc.verifyTrue(m1.EndOfBurst);
            tc.verifyFalse(m1.Overflow);
            tc.verifyEqual(m1.Time, t1, 'AbsTol', 2 / fs);

            command(rx, 'StartTime', t2, 'NumSamples', nBurst);
            [x2, m2] = read(rx, nBurst);
            tc.verifySize(x2, [nBurst 1]);
            tc.verifyTrue(m2.EndOfBurst);
            tc.verifyEqual(double(m2.TimeTicks - m1.TimeTicks) / fs, 0.06, 'AbsTol', 2 / fs);

            stLive = stats(rx);
            tc.verifyTrue(stLive.Running);
            tc.verifyGreaterThan(stLive.UsbBytes, 0);
            tc.verifyGreaterThanOrEqual(stLive.Samples, 2 * nBurst);
            tc.verifyEqual(stLive.DeviceOverflows, 0);

            stop(rx);
            stStopped = stats(rx);
            tc.verifyFalse(stStopped.Running);
            tc.verifyGreaterThanOrEqual(stStopped.Samples, 2 * nBurst);
        end

        function txStreamStatsAndTuning(tc)
            dev = omnicore.Device(tc.Serial, 'SampleRate', 30.72e6, 'RxChannels', [], 'TxChannels', 1, 'TxGain', 10);
            tx = txStream(dev, 'TransferBytes', 131072, 'UsbQueueDepth', 16, 'Timeout', 2);
            tc.verifyEqual(tx.TransferBytes, 131072);
            tc.verifyEqual(tx.UsbQueueDepth, 16);
            x = complex(zeros(65536, 1, 'single'));
            write(tx, x, 'EndBurst', true);
            stLive = stats(tx);
            tc.verifyGreaterThan(stLive.Samples, 0);
            stop(tx);
            stAfter = stats(tx);
            tc.verifyFalse(stAfter.Running);
            tc.verifyGreaterThan(stAfter.UsbBytes, 0);
        end

        function powerCommandAndFirmwareInfo(tc)
            dev = omnicore.Device(tc.Serial);
            p = powerStatus(dev);
            tc.verifyTrue(isfield(p, 'SnapshotValid'));
            tc.verifyTrue(isfield(p, 'Supports3A'));

            reply = command(dev, 'system_info?');
            tc.verifyTrue(ischar(reply) && ~isempty(reply));

            fwOpen = firmwareInfo(dev);
            tc.verifyEqual(fwOpen.Serial, tc.Serial);
            tc.verifyTrue(any(strcmp(fwOpen.Mode, {'app', 'legacy', 'bootloader'})));

            delete(dev);
            fwClosed = omnicore.firmwareQuery(tc.Serial);
            tc.verifyEqual(fwClosed.Serial, tc.Serial);
            tc.verifyEqual(fwClosed.RunningVersion, fwOpen.RunningVersion);
        end
    end
end

function safeDisableFir(dev)
try
    if isOpen(dev)
        setFirEnabled(dev, false, false);
    end
catch
end
end

function safeStopHop(dev)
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
