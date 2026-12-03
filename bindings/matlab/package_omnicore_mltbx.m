function outFile = package_omnicore_mltbx(toolboxDir, outputFile, varargin)
%PACKAGE_OMNICORE_MLTBX Package a staged OmniCoreSDR MATLAB folder into a direct .mltbx installer.
%   OUTFILE = PACKAGE_OMNICORE_MLTBX(TOOLBOXDIR, OUTPUTFILE) packages a staged omnicore-matlab
%   directory (containing omnicore_mex.*, runtime libraries, +omnicore, examples, doc, info.xml)
%   into a MATLAB Add-On toolbox installer (.mltbx) that can be installed by double-clicking in
%   MATLAB or calling matlab.addons.toolbox.installToolbox(OUTFILE).
%
%   Requires MATLAB R2023a or later (matlab.addons.toolbox.ToolboxOptions). To support multiple
%   OS platforms in one .mltbx, merge the win64, glnxa64, and maca64 staged folders into
%   TOOLBOXDIR before packaging.
%
%   Options:
%     'Version'         semantic version string (default: read from omnicore.version(), else '1.0.1')
%     'MinimumRelease'  minimum MATLAB release string (default: 'R2018a')
%
%   Example:
%       package_omnicore_mltbx('omnicore-matlab', 'OmniCoreSDR-1.0.1.mltbx', 'Version', '1.0.1')

p = inputParser;
p.addRequired('toolboxDir', @(s) ischar(s) || isstring(s));
p.addRequired('outputFile', @(s) ischar(s) || isstring(s));
p.addParameter('Version', '', @(s) ischar(s) || isstring(s));
p.addParameter('MinimumRelease', 'R2018a', @(s) ischar(s) || isstring(s));
p.parse(toolboxDir, outputFile, varargin{:});

toolboxDir = char(java.io.File(char(p.Results.toolboxDir)).getCanonicalPath());
outputFile = char(p.Results.outputFile);
if ~isfolder(toolboxDir)
    error('omnicore:package', 'Toolbox directory does not exist: %s', toolboxDir);
end
if ~isfolder(fullfile(toolboxDir, '+omnicore'))
    error('omnicore:package', 'Missing +omnicore package under %s', toolboxDir);
end

verStr = char(p.Results.Version);
if isempty(verStr)
    addpath(toolboxDir);
    try
        v = omnicore.version();
        verStr = char(v.Library);
    catch
        verStr = '';
    end
    if isempty(verStr)
        error('omnicore:package', 'Could not determine version automatically; pass ''Version'', ''X.Y.Z''');
    end
end

outDir = fileparts(outputFile);
if ~isempty(outDir) && ~isfolder(outDir)
    mkdir(outDir);
end
outputFile = fullfile(char(java.io.File(char(outDirOrDot(outDir))).getCanonicalPath()), ...
                      fileNameWithExt(outputFile));

% Stable UUID so upgrading via Add-On Manager replaces the previous release cleanly.
toolboxId = '7e3a2b1c-8c4f-4d15-9a2e-6f10c3e89b41';
opts = matlab.addons.toolbox.ToolboxOptions(toolboxDir, toolboxId);
opts.ToolboxName = 'OmniCoreSDR';
opts.ToolboxVersion = verStr;
opts.AuthorName = 'OmniCoreSDR';
opts.AuthorCompany = 'OmniCoreSDR';
opts.Summary = 'Direct MATLAB and Simulink support for OmniCoreSDR (AD9361 + Zynq + CH32H417 USB3)';
opts.Description = sprintf(['Direct MATLAB and Simulink interface for OmniCoreSDR hardware via OmniCore Host C ABI.\n\n' ...
    'Features:\n' ...
    '- One-shot receive, continuous RxStream, burst/timed/looped transmit and TxStream, full duplex\n' ...
    '- Simulink / System objects: omnicore.Receiver and omnicore.Transmitter\n' ...
    '- AD9361 hardware FIR (.ftr / quantizeFir) and 6-stage clock chains\n' ...
    '- FPGA Fastlock frequency hopping up to 20k hops/s (hopPrepare, hopArm, hopSetTiming, hopStop)\n' ...
    '- Multi-board sync and AD9361 MCS (omnicore.multiSync), hardware timestamps and PPS\n' ...
    '- Base MATLAB and Communications / LTE Toolbox examples (with offline ''Simulate'', true) + bilingual help docs']);
opts.MinimumMatlabRelease = char(p.Results.MinimumRelease);
opts.OutputFile = outputFile;

% Expose both the top-level toolbox (+omnicore / omnicore_mex) and examples/ on the MATLAB path;
% examples/private remains private to examples/, and doc/ is registered via info.xml.
pathList = string({toolboxDir});
if isfolder(fullfile(toolboxDir, 'examples'))
    pathList(end + 1, 1) = string(fullfile(toolboxDir, 'examples'));
end
opts.ToolboxMatlabPath = pathList;

sp = opts.SupportedPlatforms;
sp.Win64 = logical(isfile(fullfile(toolboxDir, 'omnicore_mex.mexw64')));
sp.Glnxa64 = logical(isfile(fullfile(toolboxDir, 'omnicore_mex.mexa64')));
sp.Maci64 = logical(isfile(fullfile(toolboxDir, 'omnicore_mex.mexmaca64')) || ...
                    isfile(fullfile(toolboxDir, 'omnicore_mex.mexmaci64')));
sp.MatlabOnline = false;
opts.SupportedPlatforms = sp;

matlab.addons.toolbox.packageToolbox(opts);
outFile = outputFile;
fprintf('Packaged %s (version %s, Win64=%d, Linux=%d, macOS=%d)\n', ...
        outFile, verStr, sp.Win64, sp.Glnxa64, sp.Maci64);
end

function d = outDirOrDot(outDir)
if isempty(outDir)
    d = pwd;
else
    d = outDir;
end
end

function name = fileNameWithExt(p)
[~, n, e] = fileparts(p);
name = [n e];
end
