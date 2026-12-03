function fw = firmwareQuery(serial)
%FIRMWAREQUERY Query CH32 USB bridge firmware version and bootloader status without opening RF.
%   FW = omnicore.firmwareQuery() queries the only connected OmniCoreSDR (in app or bootloader
%   mode). FW = omnicore.firmwareQuery(SERIAL) selects by serial number.
%   The device must NOT currently be open in MATLAB or another process.
%
%   See also omnicore.firmwareReadImage, omnicore.firmwareUpdate, omnicore.Device.firmwareInfo.

if nargin < 1
    serial = '';
else
    if ~(ischar(serial) || (isstring(serial) && isscalar(serial)))
        error('omnicore:InvalidArgument', 'firmwareQuery: SERIAL must be text');
    end
    serial = char(serial);
end
fw = omnicore_mex('firmware_query', serial);
end
