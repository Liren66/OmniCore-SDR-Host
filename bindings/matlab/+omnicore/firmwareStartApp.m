function firmwareStartApp(serial)
%FIRMWARESTARTAPP Leave the CH32 USB bootloader and boot the bridge application image.
%   omnicore.firmwareStartApp() or omnicore.firmwareStartApp(SERIAL). The device must NOT be open.
%
%   See also omnicore.firmwareEnterBootloader, omnicore.firmwareQuery, omnicore.firmwareUpdate.

if nargin < 1
    serial = '';
else
    if ~(ischar(serial) || (isstring(serial) && isscalar(serial)))
        error('omnicore:InvalidArgument', 'firmwareStartApp: SERIAL must be text');
    end
    serial = char(serial);
end
omnicore_mex('firmware_start_app', serial);
end
