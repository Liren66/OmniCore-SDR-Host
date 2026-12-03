function firmwareEnterBootloader(serial)
%FIRMWAREENTERBOOTLOADER Reboot the CH32 USB bridge into its USB bootloader.
%   omnicore.firmwareEnterBootloader() or omnicore.firmwareEnterBootloader(SERIAL) switches
%   the bridge to bootloader mode without writing flash. The device must NOT be open.
%
%   See also omnicore.firmwareStartApp, omnicore.firmwareUpdate, omnicore.firmwareQuery.

if nargin < 1
    serial = '';
else
    if ~(ischar(serial) || (isstring(serial) && isscalar(serial)))
        error('omnicore:InvalidArgument', 'firmwareEnterBootloader: SERIAL must be text');
    end
    serial = char(serial);
end
omnicore_mex('firmware_enter_bootloader', serial);
end
