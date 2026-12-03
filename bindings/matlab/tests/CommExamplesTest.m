classdef CommExamplesTest < matlab.unittest.TestCase
    %COMMEXAMPLESTEST Communications & LTE Toolbox Zynq-Radio-style examples (simulation).
    %   Verifies all 9 toolbox-based examples in offline simulation mode ('Simulate', true, 'Plot', false).
    %   Requires Communications Toolbox (and LTE Toolbox for lteImageTransceiverDecodesImage).
    %   Run with:
    %       results = runtests('CommExamplesTest')

    properties
        Folder
    end

    methods (TestClassSetup)
        function addExamplesAndCheckLicense(tc)
            tc.assumeTrue(logical(license('test', 'Communication_Toolbox')), ...
                          'Communications Toolbox license not available');
            root = fileparts(which('omnicore_mex'));
            tc.assumeNotEmpty(root, 'omnicore_mex is not on the path');
            tc.Folder = fullfile(root, 'examples');
            tc.applyFixture(matlab.unittest.fixtures.PathFixture(tc.Folder));
            tc.addTeardown(@() close(findall(0, 'Type', 'figure')));
        end
    end

    methods (Test)
        function qpskTransceiverDecodesFrames(tc)
            r = qpsk_transceiver('Simulate', true, 'Seconds', 1.5, 'Plot', false);
            tc.verifyGreaterThanOrEqual(r.FramesDecoded, 10);
            tc.verifyEqual(r.BitErrors, 0, 'QPSK loopback simulation must achieve zero bit errors');
            tc.verifyEqual(r.Ber, 0);
            tc.verifyLessThan(r.EvmDb, -15);
            tc.verifyNotEmpty(r.Messages);
            tc.verifyTrue(strncmp(r.Messages{1}, 'Hello world', 11));
        end

        function freqOffsetCalibrationEstimatesCfo(tc)
            targetCfo = 420;
            r = freq_offset_calibration('Simulate', true, 'Plot', false, ...
                                        'Channel', struct('FrequencyOffset', targetCfo));
            tc.verifyEqual(r.MeasuredOffsetHz, targetCfo, 'AbsTol', 20);
            tc.verifyGreaterThan(r.SnrDb, 20);
        end

        function ofdmTransceiverDecodes16QamAndQpsk(tc)
            r1 = ofdm_transceiver('Simulate', true, 'Modulation', 'QPSK', 'Seconds', 1.0, 'Plot', false);
            tc.verifyGreaterThanOrEqual(r1.FramesDecoded, 3);
            tc.verifyEqual(r1.BitErrors, 0);
            tc.verifyLessThan(r1.EvmDb, -20);

            r2 = ofdm_transceiver('Simulate', true, 'Modulation', '16QAM', 'Seconds', 1.0, 'Plot', false);
            tc.verifyGreaterThanOrEqual(r2.FramesDecoded, 3);
            tc.verifyEqual(r2.BitErrors, 0);
            tc.verifyLessThan(r2.EvmDb, -20);
        end

        function adsbReceiverDecodesSimulatedAircraft(tc)
            r = adsb_receiver('Simulate', true, 'Seconds', 0.25, 'Plot', false);
            tc.verifyGreaterThanOrEqual(r.PacketsDecoded, 2);
            tc.verifyGreaterThanOrEqual(numel(r.Aircraft), 1);
            ac = r.Aircraft(1);
            tc.verifyEqual(ac.Icao, 'A1B2C3');
            tc.verifyEqual(ac.Callsign, 'OMNICR1');
            tc.verifyEqual(ac.AltitudeFt, 35000);
        end

        function firFilterDemoImprovesStopband(tc)
            r = fir_filter_demo('Simulate', true, 'Plot', false);
            tc.verifyGreaterThan(r.StopbandImprovementDb, 25);
            tc.verifyEqual(r.PassbandDeltaDb, 0, 'AbsTol', 1.0);
            tc.verifyTrue(r.FirStatus.Enabled);
            tc.verifyTrue(r.FirStatus.Verified);
        end

        function hopWidebandSweepFindsPeak(tc)
            targetPeak = 2.443e9;
            r = hop_wideband_sweep('Simulate', true, 'PeakTestHz', targetPeak, 'Plot', false);
            tc.verifyEqual(r.PeakFrequencyHz, targetPeak, 'AbsTol', 2e5);
            tc.verifyGreaterThan(r.CompletedHops, 0);
            tc.verifyTrue(r.HotSwitchApplied);
        end

        function twoChannelDoaEstimatesAngle(tc)
            r = two_channel_doa('Simulate', true, 'TrueDoaDeg', -32, 'Plot', false);
            tc.verifyEqual(r.EstimatedDoaDeg, -32, 'AbsTol', 2.0);
            tc.verifyEqual(r.MusicDoaDeg, -32, 'AbsTol', 1.5);
        end

        function fhssTransceiverRecoversMessageUnderJammer(tc)
            r = fhss_transceiver('Simulate', true, 'Plot', false);
            tc.verifyGreaterThanOrEqual(r.HopsProcessed, 8);
            tc.verifyGreaterThan(r.RawBitErrors, 0);
            tc.verifyEqual(r.CodedBitErrors, 0);
            tc.verifyEqual(r.CodedBer, 0);
            tc.verifyTrue(r.CrcOk);
            tc.verifyEqual(r.RecoveredMessage, 'OmniCoreSDR FHSS Link!');

            rClean = fhss_transceiver('Simulate', true, 'JammerChannel', [], 'Plot', false);
            tc.verifyEqual(rClean.RawBitErrors, 0);
            tc.verifyEqual(rClean.CodedBitErrors, 0);
            tc.verifyLessThan(rClean.MeanEvmDb, -15);
        end

        function lteImageTransceiverDecodesImage(tc)
            tc.assumeTrue(logical(license('test', 'LTE_Toolbox')), 'LTE Toolbox license not available');
            r = lte_image_transceiver('Simulate', true, 'Plot', false);
            tc.verifyEqual(r.DetectedCellId, 17);
            tc.verifyTrue(r.MibDecoded);
            tc.verifyGreaterThanOrEqual(r.TotalBlocks, 10);
            tc.verifyEqual(r.BlockErrors, 0);
            tc.verifyEqual(r.BitErrors, 0);
            tc.verifyTrue(r.ImageCrcOk);
            tc.verifyTrue(isequal(r.RxImage, r.TxImage));
            tc.verifyLessThan(r.EvmDb, -15);
        end

        function wlanBeaconTransceiverDecodesPackets(tc)
            tc.assumeTrue(exist('wlanWaveformGenerator', 'file') == 2, 'WLAN Toolbox not available');
            r = wlan_beacon_transceiver('Simulate', true, 'Plot', false);
            tc.verifyGreaterThanOrEqual(r.PacketsDecoded, 4);
            tc.verifyEqual(r.BitErrors, 0);
            tc.verifyEqual(r.Ber, 0);
            tc.verifyLessThan(r.EvmDb, -18);
            tc.verifyEqual(r.CfoHz, 1800, 'AbsTol', 250);
        end

        function nr5gDlTransceiverRecoversGrid(tc)
            tc.assumeTrue(exist('nrWaveformGenerator', 'file') == 2, '5G Toolbox not available');
            r = nr5g_dl_transceiver('Simulate', true, 'Plot', false);
            tc.verifyEqual(r.CellId, 42);
            tc.verifyGreaterThanOrEqual(r.SlotsDecoded, 8);
            tc.verifyLessThan(r.Ber, 1e-3);
            tc.verifyLessThan(r.EvmDb, -15);
            tc.verifyEqual(r.CfoHz, 750, 'AbsTol', 50);
        end
    end
end
