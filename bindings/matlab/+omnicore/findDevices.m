function devices = findDevices(varargin)
%FINDDEVICES  List connected OmniCore SDR devices.
%   DEVICES = omnicore.findDevices() returns a struct array describing every
%   connected OmniCore SDR device, sorted by serial number, including cached or
%   probed Firmware and UsbSpeedMbps fields when available.
%
%   DEVICES = omnicore.findDevices('Probe', false) performs fast USB descriptor
%   enumeration only, leaving Firmware empty and UsbSpeedMbps at 0 for
%   unopened devices.
%
%   See also omnicore.Device, omnicore.doc.

p = inputParser;
p.FunctionName = 'omnicore.findDevices';
addParameter(p, 'Probe', true, @(x) (islogical(x) || isnumeric(x)) && isscalar(x));
parse(p, varargin{:});

devices = omnicore_mex('list', logical(p.Results.Probe));
end
