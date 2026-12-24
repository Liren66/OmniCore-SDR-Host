# OmniCoreSDR MATLAB 工具箱

[English](README.md) | **简体中文**

在 MATLAB R2018a 及更高版本中直接调用 OmniCoreSDR：支持高吞吐采数与发射、定时收发（RX/TX）、全双工、**全模式 8-bit USB IQ**、**122.88 MSPS 1R1T 超频**（FPGA `0x01030003+`）、AD9361 硬件 FIR 与时钟链、FPGA Fastlock 高速跳频、多板同步 / MCS、System 对象、Simulink 模块以及 CH32 桥接固件管理。核心 API 无需任何附加工具箱；完整指南可参见 OmniCore Host 文档中的 `docs/matlab.md`（或中文版 `docs/zh-CN/matlab.md`）。

## 安装（发布包）

**MATLAB 直接安装包（推荐）**：在 MATLAB 中双击 `OmniCoreSDR-<version>.mltbx`（或运行 `matlab.addons.toolbox.installToolbox('OmniCoreSDR-<version>.mltbx')`）即可一键安装工具箱、`examples/` 示例和离线帮助文档，内置 Windows x64、Linux x86_64 和 Apple Silicon 二进制。

**便携版 zip 压缩包**：解压 `omnicore-matlab-<version>-<platform>.zip` 得到 `omnicore-matlab` 目录（包含 MEX 文件、`+omnicore`、运行时库、`examples`、`doc`），在 MATLAB 中执行：

```matlab
addpath('<解压目录>/omnicore-matlab');   % 如需永久生效请再执行 savepath
omnicore.version()
omnicore.findDevices()
```

- **Windows**：请先运行 OmniCore Host 安装器中的 `och-driver install` 安装 USB 驱动。若安装器勾选了 "MATLAB" 组件，目录位于 `C:\Program Files\OmniCore Host\matlab`。
- **macOS**：浏览器下载的二进制会被 Gatekeeper 隔离；解压后（或对 `.mltbx` Add-Ons 目录）执行一次 `xattr -dr com.apple.quarantine <toolbox-dir>`。
- **Linux**：需配置 udev 规则（`packaging/linux/60-omnicore.rules`），详见 OmniCore Host 文档中的安装指南。

## 最小示例

```matlab
dev = omnicore.Device('SampleRate', 30.72e6, 'RxFrequency', 2.45e9);
[x, meta] = receive(dev, 1e6);        % 1e6 x 2 complex single
delete(dev)
```

## 帮助文档与中英文切换

`doc/` 目录提供完整的英文和简体中文（`doc/zh-CN/`）MATLAB 格式离线帮助文档，涵盖全部类、函数与方法的语法、说明、示例与参数表，以及 FIR/时钟、Fastlock 跳频、多板同步/MCS、供电/固件工具、样点格式、全双工、硬件时间戳、Simulink 与错误码专题。

```matlab
omnicore.doc                  % 打开首页（随 MATLAB 界面语言自动选择中/英文）
omnicore.doc('zh')            % 打开简体中文文档首页
omnicore.doc('en')            % 打开英文文档首页
omnicore.doc('fir', 'zh')     % 直接打开简体中文 FIR 与时钟专题
omnicore.doc('hopping')       % 打开 FPGA Fastlock 跳频专题
```

每篇帮助页面的顶部面包屑栏均提供 `简体中文` / `English` 双向切换链接；工具箱路径加入 MATLAB 后，帮助浏览器首页的“补充软件（Supplemental Software）”中也会同时显示英文与简体中文目录树。

## 内置示例

- **纯 MATLAB 应用示例**（均支持 `'Simulate', true` 离线仿真）：`fm_radio.m`、`fm_loopback.m`、`video_link.m`、`sdr_scope.m`、`fmcw_radar_demo.m`、`tx_rx_sweep_characterization.m`
- **纯 MATLAB 基础功能示例**：`rx_spectrum.m`、`tx_tone_repeat.m`、`duplex_system_objects.m`、`timed_burst_loopback.m`、`simulink_duplex_example.m`
- **Communications / WLAN / 5G / LTE Toolbox 示例**（Zynq-Based Radio 风格与硬件高级特性，支持 `'Simulate', true`）：`qpsk_transceiver.m`、`freq_offset_calibration.m`、`ofdm_transceiver.m`、`adsb_receiver.m`、`fir_filter_demo.m`、`hop_wideband_sweep.m`、`two_channel_doa.m`、`fhss_transceiver.m`、`lte_image_transceiver.m`、`wlan_beacon_transceiver.m`、`nr5g_dl_transceiver.m`

## 从源码构建

- CMake：`cmake -S . -B build -DOCH_BUILD_MATLAB=ON [-DMatlab_ROOT_DIR=<MATLAB根目录>]`。构建完成后可直接将 `build/bindings/matlab/toolbox` 加入 MATLAB 路径；执行 `cmake --build build --target omnicore_matlab_zip` 可生成发布包。
- 仅用 MATLAB 与已安装的 OmniCore Host：运行 `build_omnicore_mex('<OCH安装目录>')`（需先用 `mex -setup` 配置 C++ 编译器）。
