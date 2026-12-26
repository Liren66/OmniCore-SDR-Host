# MATLAB 工具箱

`bindings/matlab` 让 MATLAB 直接使用 OmniCoreSDR，不经过 SoapySDR，也不依赖任何工具箱。它由两部分组成：

- **MEX 网关** `omnicore_mex`：只调用公共 C ABI（`och.h`），和 `och` 命令行用同一套库。
- **MATLAB 包** `+omnicore`：在网关之上提供 `Device`、`RxStream`、`TxStream` 三个句柄类，以及 `Receiver`、`Transmitter` 两个 System object（Simulink 中作为 MATLAB System 模块使用）。

支持 MATLAB R2018a 及以后版本。代码不用 `arguments` 块，也不用 `Name=Value` 写法；R2021a 起你自己的代码当然可以用 `Name=Value`。测试在 `bindings/matlab/tests/`（`OfflineTest` 不接设备，`*HardwareTest` 需要设备）。

| 状态 | 内容 |
|---|---|
| 已实机验证（macOS R2024b Apple Silicon；Windows 11 R2025a MSVC） | 设备与射频参数、单次采集与连续接收（含丢样报告与 `RxStream.command` 定时多突发）、突发 / 定时 / 循环发射、全双工、System object、Simulink、全模式 8bit（`0x01030003`）、`122.88 MSPS` `1R1T` 超频、8bit 2T2R 61.44 MSPS、内部 PPS 对时、AD9361 硬件 FIR + `.ftr` + 6 级时钟链、FPGA Fastlock 跳频（10k/20k hops/s + 在线 `hopSetTiming` 热切）、单板环回 `multiSync`、流 `stats`、`powerStatus`、原始 SDK `command`、`firmwareInfo` / `firmwareQuery` |
| 已实现、待专用硬件环境验证 | Linux、外部 10 MHz + PPS 线缆实测、物理多板级联/共源线缆同步（`omnicore.multiSync` 多机组）、CH32 EP0 实机写入（`firmwareUpdate` / 切 Bootloader）、Ctrl+C 打断长调用（`OCH_MATLAB_CTRL_C`）、R2018a 实际加载 |
| 不支持 | Simulink 代码生成 |

## 安装

### 方式一：直接安装包（`.mltbx`，推荐）

发布页提供全平台合一的 MATLAB 附加功能安装包 **`OmniCoreSDR-<版本>.mltbx`**（内含 Windows x64、Linux x86_64、Apple Silicon macOS 三平台二进制、`+omnicore`、示例与中英文帮助文档）：

- 在 MATLAB“当前文件夹”中直接双击 **`OmniCoreSDR-<版本>.mltbx`** 即可安装（也可在命令行执行）：

```matlab
matlab.addons.toolbox.installToolbox('OmniCoreSDR-1.1.2.mltbx');
omnicore.version()                      % Library、Header 版本一致
omnicore.findDevices()                  % 列出已连接的设备
```

安装后会自动把工具箱与 `examples/` 加入 MATLAB 路径并注册帮助浏览器文档，之后可在 **主页 → 附加功能 → 管理附加功能** 中升级或卸载。

### 方式二：免安装压缩包（`.zip`）

发布页同时提供分平台压缩包：`omnicore-matlab-<版本>-<平台>.zip`，平台为 `win64`、`maca64`（Apple Silicon，MATLAB R2023b+）或 `glnxa64`。解压得到文件夹 `omnicore-matlab`，不需要另装 OmniCore Host。

```matlab
addpath('<解压目录>/omnicore-matlab');   % 用 savepath 永久保存
omnicore.version()                      % Library、Header 版本一致
omnicore.findDevices()                  % 列出已连接的设备
```

- **Windows**：USB 驱动仍需安装一次：装 OmniCore Host 安装包并运行 `och-driver install`。安装包里勾选 “Install the MATLAB toolbox” 时，同样的文件夹会装到 `C:\Program Files\OmniCore Host\matlab`，`addpath` 这个目录即可。
- **macOS**：从浏览器下载的文件会被 Gatekeeper 隔离，MEX 文件会被拒绝加载。解压后（或对 `.mltbx` 的附加功能安装目录）运行一次：`xattr -dr com.apple.quarantine <工具箱目录>`。
- **Linux**：需要 udev 规则，见 [Linux 与 macOS 安装](install.md)。发布包里的 `libomnicore.so.1` 静态链接了 libstdc++，以避开 MATLAB 自带的旧版 libstdc++（见[排错](#排错)）。

设备同一时间只能被一个进程打开：MATLAB 持有设备时，`och`、GNU Radio 等其他程序打不开它，反之亦然。

### 从源码编译

```bash
cmake -S . -B build -DOCH_BUILD_MATLAB=ON              # 多个 MATLAB 时加 -DMatlab_ROOT_DIR=<MATLAB 目录>
cmake --build build -j
```

`build/bindings/matlab/toolbox` 可以直接 `addpath`。`cmake --build build --target omnicore_matlab_zip` 生成和发布包相同的 zip。已安装 OmniCore Host 时，可以只编 MATLAB 部分：`cmake -S bindings/matlab -B build-matlab -DCMAKE_PREFIX_PATH=<OCH 安装目录>`。

没有 CMake 时，在 MATLAB 里用 `mex` 编译（先 `mex -setup C++` 配好编译器；Windows 用 MSVC，需要安装包自带的 `lib\omnicore.lib`）：

```matlab
addpath('<仓库>/bindings/matlab');
build_omnicore_mex('<OCH 安装目录>', 'OutputDir', 'omnicore-matlab');
```

`mex` 只认它发布时已有的 Visual Studio 版本：比如 R2023b 不认 Visual Studio 2026，会报 “Supported compiler not detected”。这时装一个 Visual Studio 2022（Build Tools 即可），或者换用更新的 MATLAB。发布包的 MEX 用 R2023b + Visual Studio 2022 编译。

## 快速上手

```matlab
dev = omnicore.Device();                          % 只连了一台时自动选择
configure(dev, 'SampleRate', 30.72e6, 'RxFrequency', 2.45e9, 'RxBandwidth', 20e6);
dev.RxGainMode = 'manual';
dev.RxGain = [40 40];

[x, meta] = receive(dev, 1e6);                    % 1e6 x 2 complex single，±1
if meta.Overflow, disp(meta.Gaps), end

delete(dev)                                       % 或 clear dev：关闭设备
```

## 参考文档

工具箱带有 MATLAB 帮助格式的参考页面（`doc/`，英文；中文版在 `doc/zh-CN/`，首页顶部有切换链接）：每个类、函数和方法都有语法、说明、示例、参数和提示，另有样点格式、流与全双工、硬件时间、Simulink、错误与警告等主题页。

```matlab
omnicore.doc                  % 首页
omnicore.doc('receive')       % 某个函数、方法或主题
help omnicore                 % 包内容列表
```

工具箱文件夹在路径上时，这些页面也出现在帮助浏览器首页的“补充软件”（Supplemental Software）中，由文件夹里的 `info.xml` 注册。

## 版本与平台兼容性

MATLAB 工具箱代码保持 **R2018a+** 语法兼容（不使用 `arguments` 块、`Name=Value` 或 `yline` 等新特性），MEX 网关采用 `-R2018a` 交错复数 C API。

| 维度 | 兼容范围 | 说明 |
|---|---|---|
| 核心接口（`+omnicore`、Simulink、基础例程） | **MATLAB R2018a+** | 无需任何附加工具箱即可运行。 |
| 预编译 `.mltbx` / `.zip` | **Windows x64 / Linux x86_64：** R2023b–R2025a+ 实测通过（通常兼容到 R2018a；老系统若遇运行库差异可运行 `build_omnicore_mex` 本机重编）<br>**macOS Apple Silicon (`maca64`)：** **R2023b+** | CI 使用 MATLAB R2023b + VS2022（Win64）/ Ubuntu 22.04 `glibc 2.35`（Linux）/ Apple Silicon（macOS）构建。不支持 Intel macOS 与 MATLAB Online。 |
| 进阶通信/标准例程依赖 | `Communication_Toolbox`（9 个通信/硬件例程）、`LTE_Toolbox`（`lte_image_transceiver`）、`WLAN_System_Toolbox`（`wlan_beacon_transceiver`）、`5G_Toolbox`（`nr5g_dl_transceiver`） | 所有例程均带 `'Simulate', true` 软模拟信道，可先不接设备跑通算法再上板卡实测。 |
| 从旧版升级 | 请在 **主页 → 附加功能 → 管理附加功能** 中卸载早期测试版 **`OmniCore SDR Support for MATLAB`** | 若未卸载，旧版 `+omnicore/Device.m` 在路径上会遮盖新版工具箱，导致报 `SampleRate 为无法识别的参数`。 |

## 示例

`examples/` 中的所有应用与射频测试例程都支持 `'Simulate', true` 离线仿真与实机运行。进行单板 `TX1` → `RX1` 自发自收时，请串联 **20–30 dB 固定衰减器**（或接短距天线）；多数数字环回例程默认中心频率为 `915e6` Hz（`fm_loopback` / `video_link` 默认 `433.92e6` Hz），以避开室内 2.4 GHz Wi-Fi 突发干扰。

### 基础 MATLAB 例程与射频测试工具（零附加工具箱）

| 文件 | 内容 | `OMNICORE68AA950A`（R2025a）实测 |
|---|---|---|
| `fm_radio.m` | 调频广播收音机：偏置调谐、多相抽取、鉴相解调、去加重，实时播放并显示射频与 MPX 频谱 | 仿真与实机通过 |
| `fm_loopback.m` | FM 自发自收：同一循环全双工收发，结束时对齐收发音频，报告端到端延迟与音频信噪比 | 仿真与实机通过 |
| `video_link.m` | 数字视频传输：JPEG 帧装入 QPSK 突发（`433.92 MHz`），Zadoff-Chu 同步、频偏与导频相位跟踪 | 仿真与实机通过 |
| `sdr_scope.m` | 简易示波器与频谱仪：边沿触发、I/Q / 幅度 / 相位、平均与峰值保持，界面实时调参 | 仿真与实机通过 |
| `fmcw_radar_demo.m` | 线性调频（FMCW）脉冲压缩雷达（20 MHz 扫频，32 组 chirp）：去斜频匹配滤波测回环延迟（样点/纳秒）、距离旁瓣与二维距离-多普勒谱 | 延迟 `39.0 samp`（`1269.5 ns`），SNR `69.9 dB` |
| `tx_rx_sweep_characterization.m` | 单 `RxStream` + `transmitRepeat` 扫 `TxGain`（`20:5:60` dB）：实测接收 dBFS、增益斜率、SNR、SFDR 与本振泄漏 | `9` 档，斜率 `0.95 dB/dB`，maxSNR `32.9 dB`，maxSFDR `37.5 dBc` |
| `rx_spectrum.m` / `tx_tone_repeat.m` / `duplex_system_objects.m` / `timed_burst_loopback.m` / `simulink_duplex_example.m` | 单功能入门脚本：频谱采集、背景单音循环发射、System object 全双工、定时突发测延迟、Simulink 脚本建库运行 | 仿真与实机通过 |

### Communications、LTE、WLAN 与 5G NR 标准及硬件特性例程

参考 MathWorks *Communications Toolbox Support Package for Xilinx Zynq-Based Radio* 设计，结合 OmniCoreSDR 硬件能力：

| 文件 | 所需工具箱 | 内容 | `OMNICORE68AA950A`（R2025a）实测 |
|---|---|---|---|
| `qpsk_transceiver.m` | Communications | 端到端 QPSK：`transmitRepeat` 连续发、Barker-13 帧头、RRC 滤波、Gardner/PLL 同步、四相模糊消除、CRC-16 | `21479` 帧全解，**BER = 0**（309 万比特），EVM `-14.2 dB` |
| `freq_offset_calibration.m` | Communications | 复单音测收发载波频偏（Hz 与 ppm）、SNR、6 级时钟链及参考锁定状态 | 频偏 `-0.03 Hz`，SNR `34.9 dB` |
| `ofdm_transceiver.m` | Communications | 导频辅助 CP-OFDM（`QPSK` / `16QAM`）、Schmidl-Cox 同步、LS 信道均衡与导频相位跟踪 | `6/6` 帧全解，**BER = 0**，EVM `-19.7 dB`，CFO `14.8 Hz` |
| `adsb_receiver.m` | Communications | 1090 MHz Mode-S DF17 PPM 解码（12 MSPS）：CRC-24 校验、ICAO、航班号与高度解析 | 仿真解码 `337` 包 |
| `fir_filter_demo.m` | Communications（仿真另需 DSP） | 设计 RRC、解析 `.ftr`、`omnicore.quantizeFir` 量化并加载进 AD9361 硬件 FIR，实测对比阻带抑制 | 阻带抑制提升 `27.1 dB`，64 抽头 |
| `hop_wideband_sweep.m` | Communications | FPGA Fastlock 宽带高速扫频（`hopPrepare` + `RxRaw` 缓存秒复载）、PPS 定时对齐拼接、`hopSetTiming` 热切 | `111` 跳，冷 `0.10 s` / 缓存 `0.04 s` |
| `two_channel_doa.m` | Communications | 2 通道 RX1/RX2 相干校准与 Bartlett / MUSIC 到达角空间谱估计 | Bartlett `-61.0°`，MUSIC `-61.0°` |
| `fhss_transceiver.m` | Communications | TX/RX 同步 Fastlock 跳频扩频（8 信道）、Zadoff-Chu 跟踪、跨跳交织、Viterbi FEC 抗窄带干扰 | `8` 跳，**译码 BER = 0**，CRC `1`（2.4 GHz 实测第 3 跳遇真实 Wi-Fi 干扰仍零误码恢复） |
| `lte_image_transceiver.m` | LTE + Comm | 3GPP LTE 下行图像收发（`lteRMCDLTool`、小区搜索、PBCH/MIB、PDSCH 与 Turbo 译码） | CellID `17`，BLER `0`，**BER = 0**，EVM `2.39%`，`PSNR = Inf dB` |
| `wlan_beacon_transceiver.m` | WLAN + Comm | IEEE 802.11a/g Non-HT `CBW20`（20 MSPS）：L-STF/L-LTF 同步、相干校验、信道估计与 `wlanNonHTDataRecover` | `12` 包，**BER = 0**，EVM `-22.3 dB`，CFO `-24.0 Hz` |
| `nr5g_dl_transceiver.m` | 5G + Comm | 3GPP 5G NR FR1 10 MHz 下行（`15 kHz` SCS，52 RB，`16QAM`）：全符号 CP-CFO、DM-RS 定时与 MMSE 均衡 | CellID `42`，`10` 时隙，**BER = 0**（32.4 万比特），EVM `1.86%` |

```matlab
% 建议先用 'Simulate', true 离线跑通，再接 20–30 dB 衰减器或天线实机测试：
fmcw_radar_demo('Simulate', true);
fmcw_radar_demo('RxFrequency', 915e6, 'Bandwidth', 20e6);

tx_rx_sweep_characterization('RxFrequency', 915e6, 'TxGainList', 20:5:60, 'RxGain', 35);
fhss_transceiver('DwellUs', 2000, 'GuardUs', 60, 'RxGain', 45, 'TxGain', 55);
lte_image_transceiver('Rmc', 'R.3', 'RxFrequency', 915e6, 'RxGain', 45, 'TxGain', 55);
wlan_beacon_transceiver('RxFrequency', 915e6, 'Mcs', 3, 'RxGain', 45, 'TxGain', 55);
nr5g_dl_transceiver('RxFrequency', 915e6, 'Modulation', '16QAM', 'RxGain', 45, 'TxGain', 55);
```

### 实机运行截图（`OMNICORE68AA950A` + MATLAB R2025a）

![5G NR FR1 下行实测](../images/matlab-hw-nr5g.png)

![LTE 下行图像传输实测](../images/matlab-hw-lte-image.png)

![IEEE 802.11a/g Non-HT OFDM 实测](../images/matlab-hw-wlan.png)

![FHSS Fastlock 硬件跳频抗干扰实测](../images/matlab-hw-fhss.png)

![FMCW 脉冲压缩雷达与延迟实测](../images/matlab-hw-fmcw-radar.png)

![TX-RX 增益线性度与 SFDR 扫描实测](../images/matlab-hw-rf-sweep.png)

## 设备

```matlab
dev = omnicore.Device();                          % 唯一一台
dev = omnicore.Device('OmniCore62AF4C85');        % 指定序列号
dev = omnicore.Device('IQBits', 8);               % 打开时就设好参数
```

打开时先套用 OmniCore Host 默认配置（30.72 MSPS、1 GHz、RX `[1 2]`、无 TX、AGC slow），再叠加构造参数，一次下发。同一个 MATLAB 会话里再次打开同一台设备，会得到指向同一设备的第二个对象，最后一个对象删除时才关闭设备。

**配置属性**（每次赋值下发一次配置；读回的是设备实际值）：

| 属性 | 范围 |
|---|---|
| `SampleRate` | 2.5e6 – 61.44e6 Hz（`1R1T` 超频最高 122.88e6 Hz），RX/TX 共用。超过 61.44e6 Hz 要求单通道 `1R1T` 模式（`overclock_122m=1`、FIR 旁路、宽带 BBF、禁用跳频）。时钟链做不到的速率取最近的整 Hz 值，读回属性可得实际值 |
| `RxFrequency`、`TxFrequency` | 47e6 – 6.2e9 Hz（内部 LO，需固件 `v2026.12.26+`） |
| `RxBandwidth`、`TxBandwidth` | 200e3 – 56e6 Hz |
| `RxGain` | dB，1×2（标量设两个通道）。下限 −3；上限随 RX 本振频段：≤ 1.3 GHz 为 73，≤ 4 GHz 为 71，更高为 62。超过时压到上限并给 `omnicore:GainLimited` 警告；改频率后原增益超限也一样 |
| `RxGainMode` | `'manual'`、`'fast'`、`'slow'`、`'hybrid'`；`RxGain` 只在 manual 下起作用 |
| `TxGain` | dB，1×2，0 – 89.75，步进 0.25，等于 89.75 − 衰减（与 SoapySDR 插件、Pluto 一致）。只读的 `TxAttenuation` 给出对应衰减 |
| `RxChannels`、`TxChannels` | `1`、`2`、`[1 2]` 或 `[]`（关闭该方向）。有流时不能改 |
| `IQBits` | 12（默认）或 8。FPGA `0x01030003+` 支持全部通道模式（`1R/1T/2R/2T/1T1R/2R1T/2T1R/2T2R`），旧固件要求 RX、TX 都为 `[1 2]`；见 [8bit USB IQ](iq8.md) |

超出范围的值报 `omnicore:InvalidArgument`，配置保持不变。同时改多个参数用 `configure(dev, Name, Value, ...)`：只下发一次，改采样率和带宽时流只暂停一次。

**状态与板级设置**：`info(dev)`（序列号、固件、USB 速度、通道数）、`status(dev)`（温度、参考 / PPS / VCXO 锁定、时间是否有效、RSSI）。属性 `ClockSource`、`TimeSource`、`RxLOSource`、`TxLOSource`、`PpsEnable`、`RssiEnable`、`RgbEnable`、`FanEnable`、`RxDCCorrection`、`RxIQCorrection`。

## 接收

### 一次性采集

```matlab
[x, meta] = receive(dev, N);
[x, meta] = receive(dev, N, 'OutputDataType', 'int16', 'StartTime', t0 + 0.5);
```

`x` 是 N × `numel(dev.RxChannels)` 的复数数组，每个通道一列：

| `OutputDataType` | 类型与范围 | 每样点每通道 |
|---|---|---|
| `'single'`（默认） | complex single，±1 | 8 字节 |
| `'double'` | complex double，±1 | 16 字节 |
| `'int16'` | complex int16，12bit 样点左对齐（低 4 位为 0） | 4 字节 |
| `'int8'` | complex int8，只在 `IQBits = 8` 时可用 | 2 字节 |

内存按此估算：1e8 样点双通道 single 为 1.6 GB，int16 为 0.8 GB。其他选项：`'Timeout'`（等待每块数据的秒数，默认 1）、`'BufferBytes'`（主机环形缓冲，默认 64 MiB）。

`meta` 字段：

| 字段 | 含义 |
|---|---|
| `Time` | 第一个样点的硬件时间，秒（未知时为 NaN） |
| `TimeTicks` | 同上，`uint64` 样点数，不丢精度 |
| `Overflow` | 是否丢过样点 |
| `Gaps` | K × 2：`[丢样后第一个样点的行号, 丢失样点数]`；数量未知时为 NaN |
| `Late` | 定时开始时，开始时间已经过去 |
| `Reconfigured` | 期间设备改过参数 |

丢失的样点不补零：`x` 只包含实际收到的样点，`receive` 丢样时返回的行数少于 N。丢失数量由每块数据头里的硬件时间算出，是精确值。

### 连续接收

```matlab
rx = rxStream(dev, 'OutputDataType', 'single', 'BufferBytes', 256*2^20);
start(rx);                                 % 或 start(rx, 'StartTime', t)
for k = 1:1000
    [x, meta] = read(rx, 65536);           % 每次 65536 × 通道数
end
stop(rx);
```

两次 `read` 之间，设备继续把数据写进主机环形缓冲；MATLAB 处理跟不上、缓冲满了才会丢样，丢在两次 `read` 之间的样点记在下一次的 `meta.Gaps` 第 1 行。缓冲按线路格式存（12bit 每个复样点 3 字节，8bit 为 2 字节）：64 MiB 在双通道 30.72 MSPS 下约 0.36 s。高速率、处理又慢时，建议用 `receive` 一次采完再处理，或加大 `BufferBytes`。

`read` 等不满 N 个样点时返回已收到的部分；一个都没等到则报 `omnicore:TIMEOUT`（等待时间由 `rx.Timeout` 决定）。

每台设备只有一个 RX 流：`RxStream` 运行时，`receive` 和第二个流会报 `omnicore:BUSY`。

## 发射

TX 的输入是 N × `numel(dev.TxChannels)` 的数组：single / double 复数按 ±1 缩放（超出部分限幅，给 `omnicore:TxClipped` 警告；实数视为 Q = 0），int16 为 12bit 左对齐，int8 只在 8bit 模式下可用。单通道时行向量也可以。

```matlab
dev = omnicore.Device('TxChannels', 1, 'TxFrequency', 2.45e9, 'TxGain', 40);
x = single(0.5 * exp(1j*2*pi*1e6/dev.SampleRate*(0:30719).'));

s = transmit(dev, x);                          % 一个突发；设备报告突发结束后返回
s = transmit(dev, x, 'StartTime', time(dev) + 0.5);   % 定时突发

transmitRepeat(dev, x);                        % 后台循环发射，立即返回
...                                            % MATLAB 可以做别的事
s = stopTransmit(dev);

tx = txStream(dev);                            % 分段写入
write(tx, x1, 'StartTime', t);                 % 带时间的写入开始一个新突发
write(tx, x2);
write(tx, x3, 'EndBurst', true);
s = status(tx);
stop(tx);
```

`transmit`、`stopTransmit` 和 `status` 返回的事件统计：

| 字段 | 含义 |
|---|---|
| `Underflow` | 设备发射时样点用完（射频欠流） |
| `Starved` | 突发进行中主机队列空了。定时突发等待开始时间时也会出现，此时无害 |
| `Late` | 定时突发的开始时间已经过去（`transmit` 另给 `omnicore:TxLate` 警告） |
| `BurstAck`、`AckTime`、`AckTicks` | 设备确认的突发结束次数，以及每次确认的硬件时间 |
| `Errors`、`LastError`、`Dropped` | 设备报告的 TX 错误、最后一条错误信息、事件队列满时丢掉的事件数 |

设备在队列里至少有一个 USB 传输（单通道 65472、双通道 32736 样点）或一个突发结束后才开始发射。分段写入时，在一个突发之内要以不低于采样率的速度喂数据，否则会欠流。改 TX 本振时 core 会暂停 TX 并丢弃已排队的样点；改 TX 增益不会。

每台设备只有一个 TX 流：`transmitRepeat` 或 `TxStream` 活动时，`transmit` 会报 `omnicore:BUSY`。

### 全双工时的流启停

RX、TX 可以同时运行，但有一条 core 的限制：任何一个流停下之后，只有在**两个方向都停止**时才能再开新流（core 要在两边都停时复位 USB 管道）。所以 TX 在发时，RX 可以开始一次，却不能停了再开，反过来也一样；违反时报 `omnicore:BUSY`（“stop both directions before reopening a stream”）。实际用法：

- 全双工测量用一个一直运行的 `RxStream`（或 `Receiver`）配一个 `TxStream`（或 `Transmitter`），不要每次测量都调用 `receive`。`examples/timed_burst_loopback.m` 就是这样在运行着的 RX 流里按时间戳找到每个定时突发。
- 需要换一种方式时，先停掉两个方向（`stop`、`stopTransmit`、`release`）。

## System object 与 Simulink

```matlab
dev = omnicore.Device('RxChannels', 1, 'TxChannels', 1, 'RxFrequency', 2.45e9, 'TxFrequency', 2.45e9);
rx = omnicore.Receiver('Device', dev, 'SamplesPerFrame', 30720);
tx = omnicore.Transmitter('Device', dev, 'Gain', 30);
for k = 1:1000
    [y, valid, overflow] = rx();
    underflow = tx(process(y));
end
release(rx); release(tx);
```

- `Receiver`：`[y, valid, overflow] = rx()`。属性 `SamplesPerFrame`、`OutputDataType`、`ChannelMapping`、`SampleRate`、`BufferBytes`、`Timeout`；可调属性 `CenterFrequency`、`Gain`、`GainMode`。一帧没收满时 `valid` 为 false，缺的部分补零。
- `Transmitter`：`underflow = tx(x)`。属性 `ChannelMapping`、`SampleRate`、`Latency`、`BufferBytes`、`Timeout`；可调属性 `CenterFrequency`、`Gain`。各帧连起来是一个不断开的突发。
- 数值属性为 `NaN`（`GainMode` 为 `''`）时保持设备当前值。可调属性的修改在**下一次调用**时生效，不中断接收。
- 不传 `Device` 时按 `SerialNumber` 自己打开设备（同一序列号的对象共用一台设备），`release` 时关闭；传入的 `Device` 不会被关闭。
- **全双工**：通道在有流时不能改，所以要么把同一个 `Device`（打开时设好 `RxChannels` 和 `TxChannels`）传给两个对象，要么先 `setup(rx); setup(tx, x)` 再开始调用。Simulink 会在仿真开始前初始化所有模块，所以两个模块用同一 `SerialNumber` 就能直接全双工。
- **`Latency`**：`Transmitter` 第一次调用时先发这么长的零（默认 0.1 s），让设备落后于写入。和 RX 同速、一帧对一帧地发送时，这就是 MATLAB 可以停顿多久而不欠流的余量。

**Simulink**：添加 *MATLAB System* 模块，System object 名填 `omnicore.Receiver` 或 `omnicore.Transmitter`，以“解释执行”方式运行（不支持代码生成）。`SampleRate` 设定时，`Receiver` 的采样时间为 `SamplesPerFrame / SampleRate`；仿真速度由 `Receiver` 等待每一帧决定，也就是实时运行。`examples/simulink_duplex_example.m` 用脚本搭好一个全双工模型并运行；`save_system('omnicore_duplex')` 可以保存下来。

已知现象：

- 启动 MATLAB 后第一次运行 Simulink 模型时，编译会造成一次超过 0.2 s 的停顿，`Transmitter` 可能报一次欠流；之后的运行没有。
- R2024b 对两个 mixin（`Propagates`、`SampleTime`）给出“已不推荐”警告；为了支持 R2018a 保留。
- Simulink 不允许字符参数可调，所以 `GainMode` 在 Simulink 里只能在仿真前设定。

## 硬件时间与 PPS

硬件时间是 64 位样点计数（1 tick = 1 样点），详见 [硬件时间戳](timestamps.md)。

```matlab
t = time(dev);              % 秒；timeTicks(dev) 为 uint64 样点数
dev.TimeSource = 'external';   % 'none'、'external'（PPS 输入）、'internal'（板上 PPS）、'sync'
setTime(dev, 0, 'AtNextPPS', true);     % 下一个 PPS 沿的样点时间为 0
[tp, ticks] = lastPPS(dev);             % 最近一个 PPS 沿的时间
dev.ClockSource = 'external';           % 外部 10 MHz 参考，见 [参考时钟](reference-lo.md)
```

- `setTime` 之后，`receive`、`transmit`、`write`、`start` 的 `'StartTime'` 都按这个时间计；整秒的 `StartTime` 落在 PPS 沿上。
- PPS 和采样时钟不同步，所以 PPS 沿锁存的时间有 ±1 样点抖动：对时后 `lastPPS` 可能读到整秒减 1。
- 改采样率会让硬件时间重新开始。时间设过时，给 `omnicore:TimeInvalidated` 警告。硬件时间的“有效”状态在关闭、重新打开设备后仍然保留。

**事件**：`e = events(dev)` 取出设备事件（最多保留最近 256 条），字段为 `Type`、`Message`、`HwTime`、`HwTicks`、`Count`、`HostTime`。USB 传输错误还会在下一次调用返回时，合并成一条 `omnicore:Transport` 警告。

## AD9361 硬件 FIR 与时钟链

从 0.9.0 起 AD9361 硬件 FIR 默认旁路关闭。MATLAB 支持直接读回、上传（支持 `.ftr` 文件或通过 `omnicore.quantizeFir` 自动量化浮点数滤波器）、原子性联合开关以及 6 级时钟链查询/设置：

```matlab
c = clock(dev);                                   % ReferenceHz、Rx [6]、Tx [6]
h = rcosdesign(0.25, 12, 4, 'sqrt');
q = omnicore.quantizeFir(h, 'Direction', 'rx', 'Factor', 1);
s = setFir(dev, 'rx', q.Coefficients, 'Factor', 1, 'GainDb', q.GainDb, 'Enable', true);

% 直接加载 ADI .ftr 文件（支持 'rx'、'tx' 或 'both'）：
sb = setFir(dev, 'both', 'examples/fir/identity16.ftr', 'Enable', true);
setFirEnabled(dev, false, false);                 % 原子性开关收发两路 FIR
dev.RxFirEnable = true;                           % 单向开关（保留另一方向当前状态）
r = testReference(dev);                           % ADF4002 闪烁 D5 自检
```

## 硬件高速跳频（OC_HOP_ENGINE_AXI）

固件支持 `OC_HOP_ENGINE_AXI`（`SDK_CMD_1.3`+）时，FPGA 可按样点精确边界控制 AD9361 Fastlock 跳频，最高 20,000 hops/s（单向）或 10,000 hops/s（FDD）：

```matlab
dict = hopPrepare(dev, 'RxFrequencies', [2.40e9 2.42e9 2.44e9 2.46e9], ...
                  'RxGains', 35, 'DwellUs', 500, 'GuardUs', 30, 'Loop', true);
% 后续可直接复用校准好的 32 字节 RxRaw 缓存，跳过 VCO 校准秒级装载：
dict2 = hopPrepare(dev, 'RxFrequencies', [2.40e9 2.42e9 2.44e9 2.46e9], ...
                   'RxGains', 35, 'RxRaw', dict.RxRaw, 'DwellUs', 500, 'GuardUs', 30);

hopArm(dev);                                      % 或 hopArm(dev, 'StartTime', t)
tm = hopSetTiming(dev, 800, 30);                  % 不停流/不停跳频热切换速度
st = hopStop(dev);
```

## 多板同步与 MCS

调用多板同步前需将所有板卡设为相同配置并停止所有流（`devs(1)` 为主机）：

```matlab
res = omnicore.multiSync([dev1 dev2], 'Mode', 'chain', 'Mcs', true, 'StartTime', 0);
% 单板无外接线缆环回自检：
res1 = omnicore.multiSync(dev1, 'Mode', 'chain', 'Loopback', true, 'Mcs', false);
% 底层单板控制与手动 MCS：
ss = syncStatus(dev1);
setSync(dev1, 'RefOut', true, 'TrigOut', true, 'TrigWidth', 80);
syncTrigger(dev1, 'now'); syncClear(dev1); mcsStep(dev1, 0);
```

## 定时多突发 RX 与流统计

- 单 `RxStream` 连续执行多次定时采集：`start(rx, 'Timed', true)` 后，反复调用 `command(rx, 'StartTime', t, 'NumSamples', N)` 与 `read(rx, N)`（突发结尾 `meta.EndOfBurst` 为 true）。
- 可在 `receive`、`transmit`、`transmitRepeat`、`rxStream`、`txStream` 中传入 `'TransferBytes'`（16384 的倍数，16384..1048576）和 `'UsbQueueDepth'`（2..128）。
- 用 `stats(rx)` / `stats(tx)` 读取 USB 字节数、队列峰值、溢出/欠流与耗时（`stop` 后仍保留最终快照）。

## 供电状态、原始 SDK 命令与桥接固件

```matlab
p = powerStatus(dev);                             % USB-C HD3SS3220 3A 能力查询
reply = command(dev, 'system_info?');             % 发送原始 SDK 命令
fwOpen = firmwareInfo(dev);                       % 当前打开设备缓存的 CH32 固件信息
delete(dev);                                      % 以下 USB EP0 固件工具须先关闭设备

fw = omnicore.firmwareQuery();                    % 查询实时版本与 Bootloader 状态
img = omnicore.firmwareReadImage('bridge.ocfw');  % 校验 .ocfw 文件头与 CRC32
% omnicore.firmwareUpdate('bridge.ocfw', 'Progress', true);
% omnicore.firmwareEnterBootloader(); omnicore.firmwareStartApp();
```

## 错误、中断与卸载

- 错误标识统一为 `omnicore:<原因>`：`BUSY`（设备或流被占用）、`NOT_FOUND`、`TIMEOUT`、`InvalidArgument`、`InvalidHandle`（对象对应的设备已关闭）、`IO` 等，消息是 OmniCore Host 的错误说明。可以用 `try ... catch err, switch err.identifier` 处理。
- **Ctrl+C**：MATLAB 只在两次 MEX 调用之间响应 Ctrl+C，所以一次很长的 `receive` 要等它返回。打断后对象仍然完好，`stop(rx)` 或 `delete(dev)` 即可。用 CMake 选项 `-DOCH_MATLAB_CTRL_C=ON`（或 `build_omnicore_mex(..., 'CtrlC', true)`）编译时，长调用在 0.1 s 内停下并报 `omnicore:Interrupted`。这个选项用了 MATLAB 未公开的函数，所以默认不开。
- 有设备打开时，MEX 文件会锁住，`clear mex` 不会卸载它；`clear all` 会先删除对象、关闭设备，然后才卸载。退出 MATLAB 时会自动关闭所有设备。
- 对象在 `delete` 时关闭设备或流；出错只给警告，不报错。

## 排错

| 现象 | 原因与处理 |
|---|---|
| `omnicore:BUSY`，`device already owned by another OmniCore Host process` | 其他程序（`och`、GNU Radio、另一个 MATLAB）开着设备 |
| `omnicore:NOT_FOUND` | 没连设备，或驱动 / udev 规则没装好；先用 `och find` 检查 |
| Windows：`omnicore:LibraryNotFound` | MEX 旁边缺 `omnicore.dll` / `libusbK.dll`，或者它们没在 PATH 上 |
| macOS：MEX 文件“无法打开，因为无法验证开发者” | 运行 `xattr -dr com.apple.quarantine omnicore-matlab` |
| Linux：`GLIBCXX_3.4.xx not found` | MEX 文件或 `libomnicore` 用较新的 GCC 编译，而 MATLAB 先加载了自带的旧 libstdc++。MEX 文件在 Linux 上总是静态链接 C++ 运行库；`libomnicore` 要加 `-DOCH_STATIC_LIBSTDCXX=ON`（发布包已加）。也可以临时用 `LD_PRELOAD=/usr/lib/x86_64-linux-gnu/libstdc++.so.6 matlab` 启动 |
| 连续接收时 `meta.Overflow` 频繁 | MATLAB 处理太慢：加大 `BufferBytes`、减少每帧处理，或改用 `receive` 一次采完 |
| `Transmitter` 偶尔欠流 | 加大 `Latency`；不要在循环里画图或打印 |
| 改了 `RxChannels` 报 `omnicore:BUSY` | 先 `stop` 或 `release` 所有流 |
