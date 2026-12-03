function firmwareUpdate(path, varargin)
%FIRMWAREUPDATE Flash a validated .ocfw image to the CH32 USB bridge over USB EP0.
%   omnicore.firmwareUpdate(PATH) updates the only connected OmniCoreSDR.
%   omnicore.firmwareUpdate(PATH, 'Serial', SERIAL, 'Progress', true) selects by serial number
%   and prints stage/byte progress (default true). The device must NOT be open by any handle.
%
%   WARNING: This writes non-volatile bridge flash (~10-20 s). Do not unplug USB during update;
%   if interrupted in bootloader mode, re-run firmwareUpdate().
%
%   See also omnicore.firmwareReadImage, omnicore.firmwareQuery,
%   omnicore.firmwareEnterBootloader, omnicore.firmwareStartApp.

if ~(ischar(path) || (isstring(path) && isscalar(path)))
    error('omnicore:InvalidArgument', 'firmwareUpdate: PATH must be text');
end
opts = nameValueStruct({'Serial', 'Progress'}, varargin, 'firmwareUpdate');
serial = '';
if isfield(opts, 'Serial'), serial = opts.Serial; end
show = true;
if isfield(opts, 'Progress'), show = logical(opts.Progress); end
omnicore_mex('firmware_update', serial, char(path), double(show));
end
