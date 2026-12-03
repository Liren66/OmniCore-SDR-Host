function results = multiSync(devices, varargin)
%MULTISYNC Synchronize clocks, AD9361 MCS and hardware time across one or more OmniCoreSDR boards.
%   RESULTS = omnicore.multiSync(DEVS, Name, Value) synchronizes the devices in DEVS (an
%   omnicore.Device vector or cell array, with DEVS(1) as the master) and returns an N x 1
%   struct array reporting Locked, Edges, Interval, IntervalError, McsDone, TimeValid,
%   TickRate, TimeAtSync (uint64) and TimeAtSyncSeconds for each board.
%
%   Name-value options:
%     'Mode'               'chain' (default: REF_OUT->10M_EXT + master TRIG->1:N buffer->J1) or
%                          'common' (shared external 10 MHz + PPS; master TRIG->J1 if 'Mcs')
%     'MasterExternalRef'  logical; in 'chain' mode, lock master to its own 10 MHz input
%     'Mcs'                logical; run AD9361 multi-chip sync (default true)
%     'Loopback'           logical; single-board self-test in 'chain' mode using internal TRIG
%     'LockTimeout'        seconds to wait for lock check, default 15
%     'MonitorPeriod'      CHAIN mode periodic TRIG after sync (40 MHz cycles; 0 = off)
%     'StartTime'          time loaded at the sync edge in seconds (default 0)
%     'StartTicks'         uint64 time loaded at the sync edge in sample ticks
%
%   See also omnicore.Device.

if iscell(devices)
    if isempty(devices)
        error('omnicore:InvalidArgument', 'multiSync: DEVS must not be empty');
    end
    ids = zeros(numel(devices), 1, 'uint64');
    for k = 1:numel(devices)
        if ~(isa(devices{k}, 'omnicore.Device') && isscalar(devices{k}))
            error('omnicore:InvalidArgument', 'multiSync: every element of DEVS must be an omnicore.Device');
        end
        ids(k) = devices{k}.handleId();
    end
else
    if ~(isa(devices, 'omnicore.Device') && ~isempty(devices))
        error('omnicore:InvalidArgument', 'multiSync: DEVS must be a non-empty omnicore.Device array');
    end
    ids = zeros(numel(devices), 1, 'uint64');
    for k = 1:numel(devices)
        ids(k) = devices(k).handleId();
    end
end

allowed = {'Mode', 'MasterExternalRef', 'Mcs', 'Loopback', 'LockTimeout', 'MonitorPeriod', 'StartTime', 'StartTicks'};
if mod(numel(varargin), 2) ~= 0
    error('omnicore:InvalidArgument', 'multiSync: expected name-value pairs');
end
opts = struct();
for k = 1:2:numel(varargin)
    nm = varargin{k};
    if ~(ischar(nm) || (isstring(nm) && isscalar(nm)))
        error('omnicore:InvalidArgument', 'multiSync: parameter names must be text');
    end
    m = allowed(strcmpi(allowed, char(nm)));
    if isempty(m)
        error('omnicore:InvalidArgument', 'multiSync: unknown parameter ''%s''', char(nm));
    end
    v = varargin{k + 1};
    if strcmp(m{1}, 'StartTicks')
        if ~isa(v, 'uint64'), v = double(v); end
    elseif isstring(v)
        v = char(v);
    elseif islogical(v) || (isnumeric(v) && ~isa(v, 'double'))
        v = double(v);
    end
    opts.(m{1}) = v;
end

results = omnicore_mex('multi_sync', ids, opts);
end
