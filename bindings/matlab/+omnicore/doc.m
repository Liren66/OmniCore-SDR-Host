function file = doc(varargin)
%DOC Open the OmniCoreSDR documentation in the help browser.
%   omnicore.doc opens the start page using the current MATLAB UI language
%   (Simplified Chinese when MATLAB runs in a zh locale, otherwise English).
%   omnicore.doc(TOPIC) opens the page for a class, function, method or
%   topic, for example 'Device', 'omnicore.RxStream', 'receive', 'setTime',
%   'examples', 'errors', 'streaming', 'time', 'formats' or 'simulink'
%   (case-insensitive).
%   omnicore.doc('zh') / omnicore.doc('en') opens the start page in Chinese
%   or English.
%   omnicore.doc(TOPIC, LANG) or omnicore.doc(..., 'Language', LANG) selects
%   'auto', 'en', or 'zh'.
%   FILE = omnicore.doc(...) returns the page's file name without opening it.
%
%   With the toolbox folder on the MATLAB path the pages are also listed under
%   Supplemental Software on the help browser's start page (registered by
%   info.xml).
%
%   See also omnicore.Device, omnicore.findDevices.

[topic, lang] = parse_args(varargin{:});
root = fullfile(fileparts(fileparts(mfilename('fullpath'))), 'doc');
page = page_for(topic);
if strcmp(lang, 'zh')
    target = fullfile(root, 'zh-CN', page);
else
    target = fullfile(root, page);
end
if ~exist(target, 'file')
    error('omnicore:InvalidArgument', 'No OmniCoreSDR documentation at %s', target);
end
if nargout > 0
    file = target;
    return
end
web(target, '-helpbrowser');
end

function [topic, lang] = parse_args(varargin)
topic = '';
langOpt = 'auto';
args = varargin;
if numel(args) >= 2 && is_text(args{end-1}) && strcmpi(char(args{end-1}), 'Language')
    langOpt = require_text(args{end}, 'Language');
    args = args(1:end-2);
end
if numel(args) == 1
    arg1 = require_text(args{1}, 'topic');
    if isempty(args) || (~isempty(arg1) && is_lang_token(arg1) && numel(varargin) == 1)
        langOpt = arg1;
    else
        topic = lower(arg1);
    end
elseif numel(args) == 2 && numel(varargin) == 2
    topic = lower(require_text(args{1}, 'topic'));
    langOpt = require_text(args{2}, 'language');
elseif numel(args) > 1
    error('omnicore:InvalidArgument', 'Usage: omnicore.doc([topic], [lang]) or omnicore.doc(..., ''Language'', ''auto|en|zh'')');
end
lang = normalize_lang(langOpt);
end

function tf = is_text(v)
tf = (ischar(v) && (isrow(v) || isempty(v))) || (isstring(v) && isscalar(v));
end

function s = require_text(v, name)
if ~is_text(v)
    error('omnicore:InvalidArgument', '%s must be a character vector or string scalar', name);
end
s = char(v);
end

function tf = is_lang_token(s)
tf = any(strcmpi(s, {'auto', 'en', 'en-us', 'en_us', 'english', 'zh', 'zh-cn', 'zh_cn', 'cn', 'chinese'}));
end

function lang = normalize_lang(s)
s = lower(s);
if strcmp(s, 'auto')
    if strncmpi(get(0, 'Language'), 'zh', 2)
        lang = 'zh';
    else
        lang = 'en';
    end
elseif any(strcmp(s, {'zh', 'zh-cn', 'zh_cn', 'cn', 'chinese'}))
    lang = 'zh';
elseif any(strcmp(s, {'en', 'en-us', 'en_us', 'english'}))
    lang = 'en';
else
    error('omnicore:InvalidArgument', 'Unsupported documentation language ''%s''; use ''auto'', ''en'', or ''zh''', s);
end
end

function page = page_for(topic)
topic = regexprep(topic, '^omnicore\.', '');
pages = { ...
    {'', 'index', 'home'}, 'index.html'; ...
    {'start', 'getting_started', 'gettingstarted', 'install'}, 'getting_started.html'; ...
    {'examples', 'example', 'demos'}, 'examples.html'; ...
    {'functions', 'reference', 'contents'}, 'functions.html'; ...
    {'device'}, 'omnicore.Device.html'; ...
    {'configure', 'device.configure'}, 'omnicore.Device.configure.html'; ...
    {'receive', 'device.receive'}, 'omnicore.Device.receive.html'; ...
    {'transmit', 'device.transmit'}, 'omnicore.Device.transmit.html'; ...
    {'transmitrepeat', 'stoptransmit', 'istransmitting'}, 'omnicore.Device.transmitRepeat.html'; ...
    {'time', 'timeticks', 'settime', 'lastpps', 'pps'}, 'omnicore.Device.time.html'; ...
    {'info', 'status', 'events'}, 'omnicore.Device.status.html'; ...
    {'fir', 'setfir', 'setfienabled', 'setfirenabled', 'rxfirenable', 'txfirenable', 'clock', 'setclock', ...
     'setsamplerate', 'testreference', 'readftr', 'quantizefir', 'fir_clock'}, 'fir_clock.html'; ...
    {'hop', 'hopping', 'hopprepare', 'hoparm', 'hopstop', 'hopstatus', 'hoptiming', 'hopsettiming'}, 'hopping.html'; ...
    {'sync', 'multisync', 'multi_sync', 'syncstatus', 'setsync', 'synctrigger', 'syncclear', 'mcsstep', 'mcs'}, ...
     'multi_sync.html'; ...
    {'power', 'powerstatus', 'command', 'firmware', 'firmwareinfo', 'firmwarequery', 'firmwarereadimage', ...
     'firmwareupdate', 'firmwareenterbootloader', 'firmwarestartapp', 'firmware_power'}, 'firmware_power.html'; ...
    {'rxstream', 'read', 'start', 'stats'}, 'omnicore.RxStream.html'; ...
    {'txstream', 'write'}, 'omnicore.TxStream.html'; ...
    {'receiver'}, 'omnicore.Receiver.html'; ...
    {'transmitter'}, 'omnicore.Transmitter.html'; ...
    {'finddevices'}, 'omnicore.findDevices.html'; ...
    {'version'}, 'omnicore.version.html'; ...
    {'doc'}, 'omnicore.doc.html'; ...
    {'formats', 'data_formats', 'scaling'}, 'data_formats.html'; ...
    {'streaming', 'duplex', 'overflow'}, 'streaming.html'; ...
    {'time_pps', 'timestamps'}, 'time_pps.html'; ...
    {'simulink'}, 'simulink.html'; ...
    {'errors', 'warnings', 'error'}, 'errors.html'};
for k = 1:size(pages, 1)
    if any(strcmp(topic, pages{k, 1}))
        page = pages{k, 2};
        return
    end
end
error('omnicore:InvalidArgument', 'No OmniCoreSDR documentation page for ''%s''; try omnicore.doc', topic);
end
