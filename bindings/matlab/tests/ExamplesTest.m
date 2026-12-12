classdef ExamplesTest < matlab.unittest.TestCase
    %EXAMPLESTEST The application examples in simulation, and the documentation pages. No device.
    %   Put the staged toolbox folder on the path (the examples folder is found next to the MEX
    %   file), then:
    %       results = runtests('ExamplesTest')

    properties
        Folder
    end

    methods (TestClassSetup)
        function addExamples(tc)
            root = fileparts(which('omnicore_mex'));
            tc.assumeNotEmpty(root, 'omnicore_mex is not on the path');
            tc.Folder = fullfile(root, 'examples');
            tc.applyFixture(matlab.unittest.fixtures.PathFixture(tc.Folder));
            tc.addTeardown(@() close(findall(0, 'Type', 'figure')));
        end
    end

    methods (Test)
        function fmRadioRecoversTheStation(tc)
            a = fm_radio(98.7e6, 'Simulate', true, 'Seconds', 1.5, 'Audio', false, 'Plot', false);
            tc.verifyEqual(numel(a), 38 * 1920);       % whole 40 ms blocks: 1.5 s -> 38 blocks at 48 kHz
            s = load('handel.mat');
            ref = interp1((0:numel(s.y) - 1).' / s.Fs, s.y, (0:numel(a) - 1).' / 48e3, 'linear', 0);
            seg = 30001:numel(a);
            c = arrayfun(@(lag) ExamplesTest.correlation(a(seg), ref(seg - lag)), 0:40);
            tc.verifyGreaterThan(max(c), 0.95, 'demodulated audio does not match the source');
        end

        function fmLoopbackMeasuresTheLink(tc)
            r = fm_loopback('Simulate', true, 'Seconds', 2, 'Audio', false, 'Plot', false);
            tc.verifyEqual(r.DelaySeconds, 0.2, 'AbsTol', 0.01);  % the 200 ms TX margin
            tc.verifyGreaterThan(r.SnrDb, 15);
            tc.verifyEqual(r.Lost, 0);
        end

        function videoLinkDecodesEveryFrame(tc)
            r = video_link('Simulate', true, 'Seconds', 2, 'Plot', false, 'Video', '');
            % The loop runs for wall-clock 'Seconds', so a slow CI runner sends fewer frames;
            % only require enough frames to exercise the link, then check every one decoded.
            tc.verifyGreaterThanOrEqual(r.Sent, 2);
            tc.verifyEqual(r.Received, r.Sent);
            tc.verifyEqual(r.CfoHz, 300, 'AbsTol', 20);         % the simulated LO offset
            tc.verifyEqual(r.DelaySamples, 3000);                % the simulated channel delay
            tc.verifyLessThan(r.EvmDb, -20);
        end

        function videoLinkRejectsCorruptFrames(tc)
            r = video_link('Simulate', true, 'Seconds', 1, 'Plot', false, 'Video', '', ...
                           'Channel', struct('Loss', 68));
            tc.verifyEqual(r.Received, 0);
            f = struct2cell(r.Failed);
            tc.verifyEqual(sum([f{:}]), r.Sent, 'every lost frame is counted under one reason');
        end

        function scopeRuns(tc)
            sdr_scope('Simulate', true, 'Seconds', 1);
            tc.verifyEmpty(findall(0, 'Type', 'figure', 'Name', 'OmniCoreSDR scope (simulated)'));
        end

        function fmcwRadarExtractsRangeAndDelay(tc)
            r = fmcw_radar_demo('Simulate', true, 'Plot', false);
            tc.verifyEqual(r.DelaySamples, 24, 'AbsTol', 2.0);
            tc.verifyEqual(r.PeakRangeM, 117.1, 'AbsTol', 10.0);
            tc.verifyGreaterThan(r.SnrDb, 30);
        end

        function txRxSweepMeasuresLinearity(tc)
            r = tx_rx_sweep_characterization('Simulate', true, 'Plot', false);
            tc.verifyEqual(numel(r.TxGainDb), 9);
            tc.verifyEqual(r.LinearSlopeDbPerDb, 1.0, 'AbsTol', 0.12);
            tc.verifyGreaterThan(max(r.SnrDb), 40);
            tc.verifyGreaterThan(max(r.SfdrDb), 60);
        end

        function examplesNeedOnlyMatlab(tc)
            for name = {'fm_radio', 'fm_loopback', 'video_link', 'sdr_scope', ...
                        'fmcw_radar_demo', 'tx_rx_sweep_characterization'}
                [~, products] = matlab.codetools.requiredFilesAndProducts(fullfile(tc.Folder, [name{1}, '.m']));
                tc.verifyEqual({products.Name}, {'MATLAB'}, name{1});
            end
        end

        function docPagesExist(tc)
            for topic = {'', 'Device', 'omnicore.RxStream', 'receive', 'setTime', 'examples', 'errors', ...
                         'fir', 'clock', 'hopping', 'multiSync', 'firmware', 'power', 'findDevices', 'doc'}
                for lang = {'en', 'zh'}
                    if isempty(topic{1})
                        f = omnicore.doc(lang{1});
                    else
                        f = omnicore.doc(topic{1}, lang{1});
                    end
                    tc.verifyEqual(exist(f, 'file'), 2, [topic{1} ' (' lang{1} ')']);
                    html = fileread(f);
                    if strcmp(lang{1}, 'en')
                        tc.verifyFalse(isempty(regexp(html, '<div class="crumbs">.*href="zh-CN/[^"]*">[^<]+</a></div>', 'once')), f);
                    else
                        tc.verifyFalse(isempty(regexp(html, '<div class="crumbs">.*href="\.\./[^"]*">English</a></div>', 'once')), f);
                    end
                end
            end
            tc.verifyEqual(exist(omnicore.doc(), 'file'), 2);
            tc.verifyEqual(omnicore.doc('Language', 'zh'), omnicore.doc('index', 'zh'));
            tc.verifyEqual(omnicore.doc('examples', 'Language', 'zh'), omnicore.doc('examples', 'zh'));
            tc.verifyEqual(omnicore.doc('zh'), omnicore.doc('index', 'zh'));
            tc.verifyError(@() omnicore.doc('no_such_page'), 'omnicore:InvalidArgument');
            tc.verifyError(@() omnicore.doc('examples', 'fr'), 'omnicore:InvalidArgument');
            tc.verifyEqual(exist(fullfile(fileparts(which('omnicore_mex')), 'info.xml'), 'file'), 2);
        end
    end

    methods (Static)
        function c = correlation(a, b)
            c = abs(a' * b) / sqrt((a' * a) * (b' * b));
        end
    end
end
