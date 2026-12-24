# OmniCoreSDR for MATLAB

**English** | [简体中文](README.zh-CN.md)

Use OmniCoreSDR directly from MATLAB R2018a and later: capture, transmit, timed RX/TX, full duplex, **all-mode 8-bit USB IQ**, **122.88 MSPS 1R1T overclock** (FPGA `0x01030003+`), AD9361 hardware FIR & clock chains, FPGA Fastlock frequency hopping, multi-board sync/MCS, System objects, Simulink, and CH32 bridge firmware utilities. The core API requires no toolboxes. See `docs/matlab.md` in the OmniCore Host documentation for the full guide.

## Installation (release package)

**Direct MATLAB installer (recommended)**: double-click `OmniCoreSDR-<version>.mltbx` in MATLAB (or run `matlab.addons.toolbox.installToolbox('OmniCoreSDR-<version>.mltbx')`) to install the toolbox, `examples/`, and help docs in one step. It bundles Windows x64, Linux x86_64, and Apple Silicon binaries.

**Portable zip archive**: extract `omnicore-matlab-<version>-<platform>.zip` to get the `omnicore-matlab` folder (MEX file, `+omnicore`, runtime libraries, `examples`, `doc`) and run in MATLAB:

```matlab
addpath('<extract-dir>/omnicore-matlab');   % use savepath to keep it permanently
omnicore.version()
omnicore.findDevices()
```

- **Windows**: install the USB driver first with the OmniCore Host installer (`och-driver install`). If you select the "MATLAB" component in the installer, the folder is at `C:\Program Files\OmniCore Host\matlab`.
- **macOS**: Gatekeeper quarantines browser downloads; after extracting (or for the `.mltbx` Add-Ons folder), run `xattr -dr com.apple.quarantine <toolbox-dir>` once.
- **Linux**: requires the udev rule (`packaging/linux/60-omnicore.rules`); see `docs/install.md` in the OmniCore Host documentation.

## Minimal example

```matlab
dev = omnicore.Device('SampleRate', 30.72e6, 'RxFrequency', 2.45e9);
[x, meta] = receive(dev, 1e6);        % 1e6 x 2 complex single
delete(dev)
```

## Help documentation

`doc/` contains complete English and Simplified Chinese (`doc/zh-CN/`) reference pages in MATLAB help format: syntax, description, examples, and arguments for every class, function, and method, plus topics on FIR/clocks, Fastlock hopping, multi-board sync/MCS, power/firmware utilities, sample formats, full duplex, hardware time, Simulink, and error codes.

```matlab
omnicore.doc                  % start page (follows MATLAB UI language)
omnicore.doc('zh')            % Simplified Chinese start page
omnicore.doc('en')            % English start page
omnicore.doc('fir', 'zh')     % FIR & clocks topic in Chinese
omnicore.doc('hopping')       % FPGA Fastlock hopping
```

Every HTML page includes a breadcrumb toggle (`简体中文` / `English`), and when the folder is on the path, both language trees also appear under "Supplemental Software" on the Help browser start page.

## Examples

- **Base MATLAB application examples** (`'Simulate', true` runs offline): `fm_radio.m`, `fm_loopback.m`, `video_link.m`, `sdr_scope.m`, `fmcw_radar_demo.m`, `tx_rx_sweep_characterization.m`
- **Base MATLAB basic examples**: `rx_spectrum.m`, `tx_tone_repeat.m`, `duplex_system_objects.m`, `timed_burst_loopback.m`, `simulink_duplex_example.m`
- **Communications, WLAN, 5G & LTE Toolbox examples** (Zynq-Based Radio style & hardware features, `'Simulate', true` supported): `qpsk_transceiver.m`, `freq_offset_calibration.m`, `ofdm_transceiver.m`, `adsb_receiver.m`, `fir_filter_demo.m`, `hop_wideband_sweep.m`, `two_channel_doa.m`, `fhss_transceiver.m`, `lte_image_transceiver.m`, `wlan_beacon_transceiver.m`, `nr5g_dl_transceiver.m`

## Building from source

- CMake: `cmake -S . -B build -DOCH_BUILD_MATLAB=ON [-DMatlab_ROOT_DIR=<MATLAB-dir>]`. After building, you can `addpath` `build/bindings/matlab/toolbox` directly; `cmake --build build --target omnicore_matlab_zip` creates the release package.
- With only MATLAB and an installed OmniCore Host: `build_omnicore_mex('<OCH-install-dir>')` (needs a C++ compiler configured with `mex -setup`).
