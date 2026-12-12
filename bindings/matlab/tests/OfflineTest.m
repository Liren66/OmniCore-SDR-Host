classdef OfflineTest < matlab.unittest.TestCase
    %OFFLINETEST Checks that need the MEX file but no device.
    %   Put the staged toolbox folder (MEX file + +omnicore) on the path, then:
    %       results = runtests('OfflineTest')

    methods (TestClassSetup)
        function nothingOpen(tc)
            tc.assumeEqual(omnicore_mex('count'), 0, 'close every omnicore.Device before running the tests');
        end
    end

    methods (Test)
        function versionMatchesHeader(tc)
            v = omnicore.version();
            tc.verifyEqual(v.Abi, 1);
            tc.verifyEqual(v.Library, v.Header, 'MEX file built against a different OmniCore Host');
        end

        function listReturnsStructArray(tc)
            for args = {{}, {'Probe', false}}
                d = omnicore.findDevices(args{1}{:});
                tc.verifyTrue(isstruct(d));
                tc.verifyEqual(size(d, 2), 1);
                tc.verifyTrue(all(isfield(d, {'Serial', 'Name', 'Firmware', 'UsbDriver', 'UsbSpeedMbps', ...
                                              'RxChannelCount', 'TxChannelCount'})));
            end
        end

        function unknownCommand(tc)
            tc.verifyError(@() omnicore_mex('no_such_command'), 'omnicore:InvalidArgument');
            tc.verifyError(@() omnicore_mex(42), 'omnicore:InvalidArgument');
            tc.verifyError(@() omnicore_mex(), 'omnicore:InvalidArgument');
        end

        function invalidHandles(tc)
            tc.verifyError(@() omnicore_mex('info', uint64(987654321)), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('config', 1), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('status', uint64([1 2])), 'omnicore:InvalidHandle');
            % Closing an unknown handle is harmless (objects deleted twice).
            omnicore_mex('close', uint64(987654321));
            tc.verifyEqual(omnicore_mex('count'), 0);
        end

        function badRequestStruct(tc)
            tc.verifyError(@() omnicore_mex('open', '', struct('NoSuchField', 1)), 'omnicore:InvalidArgument');
            tc.verifyError(@() omnicore_mex('open', '', struct('SampleRate', 'fast')), 'omnicore:InvalidArgument');
            tc.verifyError(@() omnicore_mex('open', 7), 'omnicore:InvalidArgument');
            tc.verifyEqual(omnicore_mex('count'), 0);
        end

        function deviceRejectsUnknownParameters(tc)
            % Checked before anything is opened.
            tc.verifyError(@() omnicore.Device('NoSuchParameter', 1), 'omnicore:InvalidArgument');
            tc.verifyError(@() omnicore.Device('SERIAL', 'SampleRate'), 'omnicore:InvalidArgument');
            tc.verifyError(@() omnicore.Device(42), 'omnicore:InvalidArgument');
            tc.verifyEqual(omnicore_mex('count'), 0);
        end

        function rxCommandsCheckHandles(tc)
            bad = uint64(987654321);
            tc.verifyError(@() omnicore_mex('receive', bad, 100), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('rx_create', bad), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('rx_start', bad), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('rx_read', bad, 100, 1), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('rx_running', bad), 'omnicore:InvalidHandle');
            omnicore_mex('rx_destroy', bad); % harmless, like close
        end

        function rxStreamNeedsDevice(tc)
            tc.verifyError(@() omnicore.RxStream(42), 'omnicore:InvalidArgument');
            tc.verifyError(@() omnicore.RxStream([]), 'omnicore:InvalidArgument');
        end

        function missingDeviceIsNotFound(tc)
            tc.verifyError(@() omnicore.Device('OmniCoreDOESNOTEXIST'), 'omnicore:NOT_FOUND');
            tc.verifyEqual(omnicore_mex('count'), 0);
            tc.verifyFalse(mislocked('omnicore_mex'));
        end

        function newMexCommandsCheckHandlesAndArgs(tc)
            bad = uint64(987654321);
            tc.verifyError(@() omnicore_mex('fir_get', bad, 'rx'), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('fir_enable', bad, 1, 0), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('clock_get', bad), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('test_reference', bad), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('hop_prepare', bad, struct('RxFrequencies', 2.4e9)), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('hop_arm', bad), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('hop_stop', bad), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('hop_status', bad), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('hop_set_timing', bad, 100, 20), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('hop_get_timing', bad), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('sync_status', bad), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('sync_set', bad, struct('RefOut', 1)), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('sync_trigger', bad, 'now'), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('sync_clear', bad), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('mcs_step', bad, 0), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('multi_sync', bad), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('multi_sync', uint64([])), 'omnicore:InvalidArgument');
            tc.verifyError(@() omnicore_mex('power_status', bad), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('command', bad, 'system_info?'), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('firmware_info', bad), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('rx_command', bad, struct('Now', 1)), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('rx_stats', bad), 'omnicore:InvalidHandle');
            tc.verifyError(@() omnicore_mex('tx_stats', bad), 'omnicore:InvalidHandle');
        end

        function firFtrAndQuantizeOffline(tc)
            root = fileparts(fileparts(fileparts(fileparts(mfilename('fullpath')))));
            ftrPath = fullfile(root, 'examples', 'fir', 'identity16.ftr');
            tc.assertTrue(logical(isfile(ftrPath)), sprintf('missing test fixture: %s', ftrPath));
            f = omnicore.readFtr(ftrPath);
            tc.verifyEqual(f.Rx.TapCount, 16);
            tc.verifyEqual(f.Tx.TapCount, 16);
            tc.verifyEqual(f.Rx.Factor, 1);
            tc.verifyEqual(f.Rx.GainDb, 0);
            tc.verifyEqual(f.Rx.Coefficients(1), int16(32767));
            tc.verifyEmpty(f.IgnoredProfileFields);

            % Quantize normalized floating-point filter taps (padded to multiple of 16)
            h = ones(1, 21) / 21;
            q = omnicore.quantizeFir(h, 'Direction', 'rx', 'Factor', 1);
            tc.verifyClass(q.Coefficients, 'int16');
            tc.verifyEqual(q.TapCount, 32);
            tc.verifyEqual(numel(q.Coefficients), 32);
            tc.verifyEqual(q.QuantizedGain, 1.0, 'AbsTol', 0.02);

            % TX factor 1 enforces <= 64 taps; >64 taps throws InvalidArgument
            tc.verifyError(@() omnicore.quantizeFir(ones(1, 70), 'Direction', 'tx', 'Factor', 1), ...
                           'omnicore:InvalidArgument');
            tc.verifyError(@() omnicore.readFtr('nonexistent_filter_file.ftr'), 'omnicore:InvalidArgument');
        end

        function firmwareAndSyncValidationOffline(tc)
            tc.verifyError(@() omnicore.firmwareReadImage('does_not_exist.ocfw'), 'omnicore:NOT_FOUND');
            tc.verifyError(@() omnicore.firmwareReadImage(''), 'omnicore:InvalidArgument');
            tc.verifyError(@() omnicore.firmwareQuery('OmniCoreDOESNOTEXIST'), 'omnicore:NOT_FOUND');
            tc.verifyError(@() omnicore.firmwareUpdate('does_not_exist.ocfw', 'Serial', 'OmniCoreDOESNOTEXIST'), ...
                           'omnicore:NOT_FOUND');
            tc.verifyError(@() omnicore.multiSync([]), 'omnicore:InvalidArgument');
            tc.verifyError(@() omnicore.TxStream(42), 'omnicore:InvalidArgument');
        end
    end
end
