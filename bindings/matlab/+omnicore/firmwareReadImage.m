function img = firmwareReadImage(path)
%FIRMWAREREADIMAGE Validate and inspect a CH32 bridge .ocfw update image file.
%   IMG = omnicore.firmwareReadImage(PATH) verifies the .ocfw header and CRC32 and returns
%   Version, VersionRaw, ImageSize, ImageCrc32, BuildUnix and BuildId.
%
%   See also omnicore.firmwareUpdate, omnicore.firmwareQuery.

if ~(ischar(path) || (isstring(path) && isscalar(path)))
    error('omnicore:InvalidArgument', 'firmwareReadImage: PATH must be text');
end
img = omnicore_mex('firmware_read_image', char(path));
end
