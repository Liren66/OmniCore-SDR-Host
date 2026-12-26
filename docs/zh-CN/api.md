# C/C++ 开发接口

## 链接与 ABI

公共 C 头文件为 omnicore/och.h。Windows 链接 omnicore.dll 的对应工具链导入库；Linux 链接 libomnicore.so.1，macOS 链接 libomnicore.1.dylib（两者的 `och` 程序都用相对 RPATH 找到库）。omnicore/och.hpp 是调用方编译的 C++17 RAII 包装。发行 SDK 同时提供由 DLL 导出表生成的原生 MSVC omnicore.lib，以及 MinGW 的 libomnicore.dll.a；它们不能靠改扩展名互换。

适配器项目可以通过安装包的 CMake 配置选取对应导入库：

~~~cmake
cmake_minimum_required(VERSION 3.20)
project(my_receiver LANGUAGES CXX)
find_package(OmniCoreHost 0.8 CONFIG REQUIRED)
add_executable(my_receiver receive.cpp)
target_compile_features(my_receiver PRIVATE cxx_std_17)
target_link_libraries(my_receiver PRIVATE OmniCore::omnicore)
~~~

配置时将 CMAKE_PREFIX_PATH 指向 OmniCore Host 安装目录。Windows 运行时让安装目录的 bin 在 PATH 中，或把匹配版本的 DLL 放到应用目录。发布流水线用安装包里的 MSVC 导入库编译 MATLAB MEX，这是目前实际验证过的 MSVC 用法。

带 struct_size 的输出结构先清零并设为 sizeof(结构体)；配置/流参数优先调用 och_default_config、och_default_stream_args 初始化。ABI 版本为 OCH_ABI_VERSION，软件版本来自 och_version()。插件不要直接依赖内部结构。

错误返回 och_result。och_last_error() 提供调用线程的失败详情，应立即复制；下一次失败可能覆盖。C++ 控制方法通过 och::check 抛异常，而 recv/send 保留 TIMEOUT/STOPPED 返回值供循环处理。

## 生命周期

1. list 枚举，open 用序列号打开。不指定序列号只选择唯一设备。
2. configure 设置共享采样率、mask、LO、带宽、增益，不隐式发射。
3. create_stream 为方向创建一次性流并分配缓冲。
4. RX：start 后 recv 或 acquire/release。TX：send 预填后 start，再持续 send。
5. TX 最后一个 send 后可 flush；flush 期间不得并发 send。
6. stop，等待应用 IO 线程退出，释放租借，destroy_stream。
7. 所有流销毁后 close；仍存在流时 close 返回 BUSY。

显式 stop 后不可再次 start，要销毁并重建。当前 CH32 缓冲恢复约束要求一方向停止后重开前先停另一方向；若另一方向仍活动则返回 BUSY。0.3 起，运行中的参数修改由设备统一协调，应用无需为每次改参 stop/destroy/create；内部暂停不会使原本运行的流成为一次性终止状态。详见下一节。

device 必须比其 stream 活得更久。示例把 device 声明在 stream 之前，依靠逆序析构。析构清理不用于报告关键错误，正常停止建议显式 stop/close 并处理返回值。

destroy_stream 返回 BUSY 表示仍有租借，句柄保留；OK 或 IO 都已销毁句柄，即使停止硬件时出现 IO 错误也不能再次 destroy。C++ close 已处理该所有权规则。设备 close 的 BUSY 则保留设备对象，待所属流销毁后重试。

get_config 返回该句柄最近一次成功应用的配置请求，仅在该句柄已 configure 时可用。它不是所有射频寄存器的实时回读；例如 LO/时钟的硬件量化、AGC 实际增益变化不会自动反映在此缓存。需要核对实际状态时可查询对应 SDK 命令，不能把请求值当成测量值。

open 会取得设备所有权、确认协议版本、停止旧 USB 数据会话并使用现有 CH32 诊断接口清理跨会话数据。它不是完全无副作用的旁路观察接口。独立 CLI 的 info/get/config 也需要 open；如果已有 OCH 进程持有设备，第二个进程会被拒绝。list/find 仅枚举，不接管数据流。

## 运行中修改参数

在持有设备的**同一进程**中，管理线程可直接调用 och_configure / device.configure，或 typed FIR、clock、sample-rate、RX correction、reference、LO source 设置接口。核心协调暂停 RX/TX、等待当前 IO 操作退出临界区、应用参数、清理跨会话数据，再恢复修改前正在运行的方向。原 och_stream 句柄、格式、USB 请求缓冲和主机大缓冲保持稳定，调用方继续使用同一个流对象。

- 已有任意流对象时，rx_mask、tx_mask 都不能改变；改变通道布局必须先销毁所有流。流格式和缓冲尺寸仍在 create_stream 时确定。
- configure 的有效配置与已成功应用的请求完全相同时直接返回，不中断收发。有变化时只写变更的射频配置，避免无关的时钟/带宽写入和校准；这不承诺每种参数都能无缝修改。
- 仅恢复原本 running 的方向。尚未 start 的流仍未启动；已显式 stop 的流仍保持停止。只接收的应用不会因此自动发射。
- 正在等待的 recv、acquire 或 send 可暂时返回 OCH_TIMEOUT；消费者/生产者保留同一个句柄并重试。重配置期间 TIMEOUT 可能立即返回，重试前建议短暂休眠（例如 1 ms），避免忙循环占用 CPU 和反复争抢 I/O 锁。send 已接受部分样本时仍返回 OCH_OK，必须按 accepted 前进，不能重复提交已接受前缀。
- 有 RX 租借尚未 release 时返回 OCH_BUSY，硬件不变。使用租借的应用应先与消费者协调释放，再重试改参；不能一边持有指针一边等待重配置完成。
- 控制和生命周期调用由一个管理线程串行执行。destroy/close 不得与该设备/流上的任何操作并发；flush 也不应与改参或 send 并发。

RX 重配时丢弃旧队列，已知的本地主机丢样计入 host_dropped_samples。恢复后的第一个成帧块开启新 epoch（单调递增），带 OCH_META_START | OCH_META_DISCONTINUITY | OCH_META_RECONFIGURED（值 32）| OCH_META_HAS_TIME。重配本身不伪装成 DEVICE_OVERFLOW；暂停期间没有采样，`time_ticks` 可给出新段在时间轴上的位置，但改变采样率后硬件时间作废（`OCH_EVENT_TIME_INVALIDATED`）。下游应在该边界清除滤波、同步和解调历史，并使用新配置解释后续数据。

TX 重配时丢弃旧排队数据并取消旧 USB 请求，避免把旧配置下的样本重放到新配置。原本正在 TX 的方向恢复前自动预填 4 个 transfer_bytes 大小的零 IQ 块，样本数计入 tx_padding_samples；新配置与零块提交后，先放行原生产者继续 send，在硬件启动过程中补充队列，再先恢复 RX、最后启动 TX。生产者应在 TIMEOUT 后继续重试，不必等待管理线程的配置调用返回；若恢复失败，核心重新阻止 TX 数据操作并停止双方。尚未启动或已经停止的 TX 不会因此启动。此前 send 接受的样本不保证已从 DAC 发出，也可能在重配中丢弃。

### 快速调谐

如果相对上次成功的配置，只改了 rx_frequency、tx_frequency、rx_gain、tx_attenuation 中的若干项，configure 会**直接下发命令，不暂停流**：不清队列，不重置 USB 传输，不预填 TX 零块，epoch 不变。完成后，下一个 RX 块带 OCH_META_RECONFIGURED | OCH_META_DISCONTINUITY。这个边界是近似的：命令返回时还在 USB 队列里的样本（约 usb_queue_depth × transfer_bytes）可能已是新频率，也可能是 PLL 稳定过程中的数据。需要精确边界的应用应在标记附近丢弃一小段样本。

- 有 TX 流时改 tx_frequency，仍走上面的暂停事务。原因是 TX LO 跳变超过 100 MHz 会触发 TX quad 校准，不宜在发射过程中进行。
- 手动 RX 增益只在 LO 跨越 SDK 增益表频段（1.3 GHz / 4 GHz，边界 ±1 MHz 内按跨越处理）或增益本身变化时重写。
- 快速调谐中途失败时，按重配置失败处理：停止双方，配置缓存失效。
- 成功后发出 OCH_EVENT_RECONFIGURED，消息为 `retune complete streams_continued=1 ...`。
- 能力表（system_info?）在 open 时读取并缓存；外部 LO 选择也会缓存，直到 set_lo_source 或 raw 修改命令使它失效。

实测（USB3，RX 流运行中，控制串口 3.125 MBd）：同频段切频约 4 ms，跨增益表切频约 25 ms（主要是 SPI 写增益表），期间 RX 不中断。时间主要花在控制串口往返和 AD9361 的 VCO 校准与锁定等待上；各命令的往返时间见 [设备协议：控制串口](protocol.md#控制串口)，连续扫频的分项耗时见 [扫频示例](sweep.md#实测2026-11-14)。控制串口还是 115200 波特的旧固件上，同频段切频约 11 ms。

OCH_EVENT_RECONFIGURED（新增值 6）报告成功重配的恢复方向、间断/丢弃及主机测得的耗时，失败通过 OCH_EVENT_TRANSPORT 报告。事件是控制操作的观察记录，IQ 边界以 RX 元数据为准。单通道 RX、零 IQ TX 和双向模式已完成实机改参恢复测试。其中耗时属于主机 API 和观察时间，不是硬件采样间断，也没有固定的毫秒级延迟保证。

硬件变更或恢复失败时，双方流停止，设备配置缓存失效，不自动回滚并重新发射。应用应保留错误详情，停止并等待 IO 线程退出，销毁旧流，在确认设备状态后显式 configure 并重新创建/启动流；若 SDK 报告 rollback=failed / applied=unknown，需按 FIR 说明先完成 rf.reinit。参数校验失败或租借导致的 BUSY 不属于已执行硬件事务失败。

这项能力不提供跨进程控制服务：另开一个 och 进程不能修改正在接收的软件所持设备。原始 och_command 修改仍禁止在存在流对象时执行，不能用 raw 命令绕过协调接口。参见 [持续接收并改参示例](../../examples/basic/reconfigure.cpp)。ABI 仍为 1，已有公共结构布局不变；新语义需匹配 0.3 或更新 DLL，RX correction 新增函数须匹配含这些导出的 DLL。

## RX 直流与 IQ 校正

0.3.1 新增独立 och_rx_correction_config，不扩展 och_config 或 och_device_info。输出先清零并填写 struct_size；dc_enabled 和 iq_enabled 均为 0/1，表示 AD9361 原生跟踪校正的开启状态。

| C 函数 | C++ device 包装 | 用途 |
|---|---|---|
| och_get_rx_correction | rx_correction() | 回读 DC 和 IQ 两个当前状态 |
| och_set_rx_dc_correction | set_rx_dc_correction(bool) | 同时控制 RF 与基带 DC offset tracking |
| och_set_rx_iq_correction | set_rx_iq_correction(bool) | 控制 RX quadrature tracking |

两项设置都作用于两个物理接收通道，不随 rx_mask 选择而变成逐通道开关。它们是芯片的接收跟踪功能，不进行主机 IQ 数据处理，也不触发 TX IQ 校准。0 表示停止持续跟踪更新，不清除已经得到的校正系数；IQ=0 仍保留硬件相位/增益校正路径，并非完全旁路 IQ 校正。1 表示启用跟踪，不表示已测量直流残留或镜像抑制度。

~~~cpp
auto correction = dev.rx_correction();
dev.set_rx_dc_correction(true);
dev.set_rx_iq_correction(true);
~~~

每次先检查 system_info? 的 rx_correction=1，缺失或不是 1 返回 OCH_UNSUPPORTED，已有流继续运行。查询不会暂停流。setter 拒绝非 0/1 值；与设备回读相同的设置直接成功，不清队列、不产生新 epoch。确实需要修改时，使用本节前述协调流程暂停双方；完成后回读两项状态，确认目标值生效且另一项未改变，再恢复原本运行的方向。写入失败或回读不一致会停止双方并使配置缓存失效，应用按重配置失败流程恢复。

正常 configure 不写这两个开关，SDK 的 RF 重建、FIR/时钟操作会恢复最近成功保存的跟踪目标；rf_reinit 也恢复该目标。冷启动默认均为 1，断电/重新下载程序不保留 RAM 中的关闭请求。get_config 不包含它们，应使用专门的 getter 查询。SDK 检测到 RFDC/BBDC 混合状态或 SPI 失败会报错，不把混合状态伪装为 0；如果错误报告 rollback=failed / applied=unknown，需要先 rf_reinit 再重新配置和建流。缺少此能力的旧 SDK 仍可使用原先支持的功能，不应以固件名字替代能力字段判断。新 API 必须配套 0.3.1 或更新的 omnicore.dll 与头文件。

## USB-C 启动电源快照

0.2.1 新增 och_get_power_status(device, &status, timeout_ms)，C++ 为 device.power_status(timeout_ms=500)。och_power_status 先清零并填写 struct_size；0.7.1 起，桥接固件 1.0.1 及以上（有 EP 0x03 OUT）时，函数先读空 EP83，再发送 `typec?` 查询，解析随后的 `HD3SS3220:` 回复，live=1；桥接固件 1.0.0 时读取 EP83 调试日志中的 HD3SS3220 启动寄存器快照，live=0。

timeout_ms=0 只返回当前 device 句柄内的缓存；1..2000 允许在没有流对象时有界读取 EP83。有流对象时只读缓存，不与高速流争用日志端点。设备关闭后缓存销毁，不写磁盘。成功读取会消耗该 USB 调试端点的数据；另一个程序此前读取过日志时可能没有可用快照。

缺日志、没有 EP83 或等候超时均可正常返回 OCH_OK，同时 snapshot_valid=0、supports_3a=-1。返回 OK 只表示查询完成，不保证电源状态已知。snapshot_valid=1 且 conflicting_snapshots=0 后才可解释 raw_08/raw_09/raw_0a、attached_state、current_detected。仅有效 UFP 连接的 supports_3a 可为 0/1，其余为 -1；source_current_ma=-1 表示未知，包括 USB 默认电流公告，不应擅自填成 500/900 mA。

日志没有可靠启动编号或采样时间戳，彼此冲突的快照保持未知。它不是实时电流/电压测量、USB-PD 合约、LED GPIO 读回或电源在负载下的能力测试。CLI 将未知数值转换成 JSON null，并固定标注 source=startup_log、live=false；应用同样应保留这些限制，不能只把非零 supports_3a 当作 true，因为 -1 本身也非零。

调用此新 API 必须匹配 0.2.1 或更新的 DLL。既有 och_device_info 布局不变；och info --json 在原字段之外新增 power 对象，och find 仍只枚举设备。

## FIR 与共享时钟

0.2 新增 och_fir_config、och_clock_config 及对应函数，已有 ABI 1 结构布局保持不变。调用新函数必须使用包含这些导出的 0.2 或更高版本 DLL；头文件升级不能让旧 DLL 自动拥有新能力。

| C 函数 | C++ device 包装 | 用途 |
|---|---|---|
| och_get_fir | fir(direction) | SDK 最近一次 SPI 校验的 FIR 配置快照 |
| och_set_fir | set_fir(config) | 分块事务上传、校验并设置一个方向 |
| och_set_fir_enabled | set_fir_enabled(rx,tx) | 在同一事务内设置两边启停 |
| och_get_clock | clock() | 实际参考钟与两组六级时钟回读 |
| och_set_clock | set_clock(config) | 检查并设置完整 RX/TX 链 |
| och_set_sample_rate | set_sample_rate(hz) | SDK 安全计算并应用共享采样率；无精确时钟方案时改用最近可用速率 |

FIR 配置先清零、填 struct_size、direction、channel_mask=3、factor、tap_count、gain_db、coefficients，再选择 enabled。CLI 的 load 默认 enabled=0；直接 C/C++ API 可明确填写启用状态。verified 和 crc32 为读取结果，设置时由核心计算 CRC 并验证。tap 数为 16 的倍数且最多 128，signed16 系数，RX gain 为 -12/-6/0/6 dB、TX gain 为 -6/0 dB、factor 为 1/2/4；TX factor 1 最多 64 taps，硬件时钟预算还可能降低上限。同方向两个通道使用同一组系数。

clock 的 rx_hz 是 BBPLL/ADC/R2/R1/RF/Fs，tx_hz 是 BBPLL/DAC/T2/T1/TF/Fs，单位均 Hz。reference_hz 读取固定 40 MHz 板级参考钟，写入 0 表示保持。0.3.2 的 `och_set_reference_source` 可通过 ADF4002 启用外部 10 MHz 驯服，但 AD9361 输入仍为 40 MHz，不能通过 `och_set_clock` 改这个值。RX/TX 的 BBPLL 和 Fs 必须一致。合法分频和 FIR 约束由 SDK 验证，不接受隐式降低采样率来满足限制。

**最近可用采样率**：BBPLL 为小数分频（40 MHz 参考，模数 2088960），驱动按最近的小数字编程、回读时向下取整，SDK 要求回读与请求逐 Hz 一致，因此部分速率会被拒绝，例如 11.2 MSPS 需要 716.8 MHz 的 BBPLL。`och_set_sample_rate` 与 `och_configure` 在主机端复现 AD9361 驱动 `ad9361_calculate_rf_clock_chain` 的时钟链选择（按当前 FIR 抽取 / 插值因子）及 BBPLL 舍入，从请求值开始按 +1、−1、+2、−2 Hz…… 找到第一个能精确实现的整 Hz 速率，只向设备提交一次。11.2 MSPS 会变为 11200011 Hz，偏差通常在 20 Hz 以内（全范围建模最大约 33 Hz）。若设备仍拒绝（固件与模型不一致），再在设备上逐 Hz 尝试，最多 ±64 Hz。实际速率写入 `och_get_config` 的 `sample_rate`；同一句柄再次请求原速率时直接沿用。超出时钟或 FIR 范围的速率（如未启用 FIR 抽取时的 1 MSPS）仍按原错误失败。`och_set_clock` 指定的完整时钟链不做替换。

0.3 起，typed FIR/clock 写操作使用上述协调重配置流程，可在已有流时调用；所有管理操作仍应串行执行。硬件写入失败后双方停止，销毁旧流，在必要的 rf.reinit 成功后重新 configure 并创建流；不要把失败前缓存当成已知实际状态。成功的 FIR 修改保留当前 Fs；正常 configure 保留已装载的 FIR。换 Fs 后要重新确认频响。原始命令 och_command 的修改仍要求无流对象，且会使配置缓存失效。

FIR/clock/sample-rate 的能力检查与固定参考钟拒绝在暂停流之前完成，旧 SDK 不支持扩展或 reference_hz 请求与固定板级参考钟不符时，不停止已有流、不清空 IQ 队列。实际写入开始后的失败仍按重配置失败处理。

FTR 解析属于 CLI，公共 C API 接收已经验证的定长系数数组，不依赖文件格式。verified/CRC32 证明配置一致性，不是滤波器频响或 RF 性能测量。详细文件格式和生命周期见 [FIR 与时钟说明](fir.md)。

## ADF4002 参考与外部 LO

参考与 LO API、PPS 频率 LOCK（0.3.4）、外部频率声明和内部频率恢复语义见 [ADF4002 与外部 LO](reference-lo.md)。`och_config` 不包含源选择字段；`configure` 保留独立选择，LO source setter 成功后同步配置里的实际名义频率。默认源由 SDK 启动配置决定，RX/TX 均为内部。

## 样本与格式

recv 的容量/返回数量、send 的输入/接受数量均为**每通道复样本数**，不是标量数或所有通道总数。双通道按时间优先：I1(t0),Q1(t0),I2(t0),Q2(t0),I1(t1),Q1(t1)...。只选通道 2 时仅有该物理通道 I/Q。

| 格式 | 每通道每复样本 | 定义 |
|---|---:|---|
| packed12 | 3 B | I=(b0<<4)\|(b1>>4)，Q=((b1&15)<<8)\|b2；分别符号扩展 12 位 |
| sc16 | 4 B | 小端 int16 I/Q，wire 有符号 12 位值左对齐 4 位 |
| fc32 | 8 B | 小端 float I/Q，wire 值除以 2048 |
| sc8 | 2 B | signed int8 I/Q，仅在 usb_iq_bits=8 下可用 |

双通道 recv 容量 65536 时，sc16 缓冲至少 65536×2×2×sizeof(int16_t) 字节。16 位格式不是未经缩放的 -2048..2047。

TX 的 sc16 会丢弃低 4 位；fc32 按 12 位量化，半步远离零取整，超范围值饱和到 -2048..2047，NaN 映射为零。适配器不应依赖超范围输入保留原值。内部可选择 CPU 支持的向量化实现，公开格式和数值语义保持一致。

`och_config.usb_iq_bits` 使用原首个 reserved 槽，结构仍为 104 字节，ABI 1 不变。0/12 使用上述默认 12bit wire；在 FPGA `CH32H417_IP 0x01030003+`（`iq8_all_modes=1`）上，8 支持全部通道掩码（`1R/1T/2R/2T/1T1R/2R1T/2T1R/2T2R`）。旧位流（仅含 `iq8_2t2r=1`）仍要求 `rx_mask=tx_mask=3`。超过 `61.44e6` 最高至 `122.88e6` 的采样率要求 `overclock_122m=1` 且为单通道 `1R1T` 掩码（FIR 旁路、宽带 BBF、禁用跳频）。任何流对象存在时不能改变 wire 格式，需要先销毁流。详见 [8bit 扩展](iq8.md)。

## RX 元数据和租借

一次 recv/acquire 不混合多个 epoch 或已知间断：

- epoch：流开始、设备 GAP、迟到命令、重配置或任何时间不连续时加 1，不是硬件块序号。
- sample_index：当前 epoch 内每通道位置。
- time_ticks / tick_rate：本批第一个样点的硬件时间（flags 含 HAS_TIME 时有效）与对应采样率，1 tick = 1 个样点。
- flags：START、DISCONTINUITY、HOST_OVERFLOW、DEVICE_OVERFLOW、RECONFIGURED、HAS_TIME、END_OF_BURST、LATE。TIME_UNKNOWN 不再产生。
- host_dropped_samples：已知的主机本地丢样。
- device_dropped_samples：设备溢出丢掉的样点数，由块头时间差得到的精确值。
- host_monotonic_ns：主机观察时刻，不是 ADC 采样时刻；采样时刻用 time_ticks。

数据块与 EVT 从不同 USB 端点到达；EVT 的到达时刻不能替代数据边界。消费者应依据 IQ 元数据重置同步、滤波历史或帧解析。

och_rx_acquire 返回当前 wire 格式的租借，容量单位为字节，与 args.format 无关。12bit 每复样本 3 字节，8bit 每复样本 2 字节；双通道分别为每时间帧 6/4 字节。每流最多一个租借，释放前不得再次 acquire、recv、destroy；运行中重配在存在租借时返回 BUSY。release 后指针立即失效。保持处理时间有界，避免长时间占用核心队列。

## 部分完成与时间

send 可能只接受部分样本；一旦接受了样本就返回 OCH_OK，调用方始终按 accepted 消费对应前缀，再重试剩余部分，不能重发整块。TIMEOUT 表示期限内未接受样本或因协调重配置暂时中断，不等于永久断开。

start 前 send 只预填不发射。停止后不会因为后来提交数据自动开启。flush 对齐补零并等待主机队列与 OUT 完成；补零数量见 tx_padding_samples。连续流的 send/flush 不带时间；需要在指定样点发射或得到播放完成时刻时，使用 `och_send_burst`（HAS_TIME/SOB/EOB），突发完成产生带样点时间的 `OCH_EVENT_TX_BURST_ACK`。硬件时间、PPS 对时与定时 RX 见 [硬件时间戳](timestamps.md)；跨设备 LO 相位相干同步不提供。独立的 PPS 接口为 `och_set_pps_enabled`、`och_get_pps_status` 和 `och_get_vcxo_status`（内部参考时 PPS 经 CH32 PA4 驯服 40 MHz），详见 [PPS API](pps.md)。

有限数据 flush 之后、stop 关闭硬件之前，FIFO 排空可能产生 `tx_underflow` 和 `TX_STARVED`，这些尾部事件原样保留，应与连续供应期间的欠供分开看待，原因见 [架构：TX 的显式启动与停止](architecture.md#tx-的显式启动与停止)。需要精确的 burst 结束点时用 `och_send_burst`，以 `OCH_EVENT_TX_BURST_ACK` 的 `hw_time` 为准。

## 事件与线程

每设备有有界事件队列，och_poll_event 获取设备 EVT、主机溢出、传输故障、TX 欠供、重配置结果，以及 0.6.0 的定时事件（`RX_GAP`、`RX_LATE`、`TX_BURST_ACK`、`TX_LATE`、`TX_UNDERFLOW`、`TX_ERROR`、`TIME_INVALIDATED`；`hw_time`、`code`、`block` 给出样点时间、FPGA 事件码与块序号；0.6.1 起 `count` 为该记录代表的设备事件数，固件合并过载期间的欠流/GAP 时大于 1，见 [硬件时间戳](timestamps.md)）。应用应定期取出，event_drops 增加表示队列未及时处理或事件过密。

RX 与 TX 可并行；同一 RX 仅一个 consumer，同一 TX 仅一个 producer。stop 和协调重配置可与正在进行的收发并行，用于结束或暂时中断等待；destroy/close 不能与该句柄上的任何操作并发。确认 IO 线程退出后再销毁对象。配置与生命周期操作由应用串行管理。

och_command 是 SDK 原始控制入口，修改型命令只允许没有流对象时使用；之后应 configure 重新建立一致配置。插件应优先使用标准配置 API，不单独打开相同 USB 设备与基座竞争。

## 统计口径

- usb_bytes 是该流已完成 USB 请求的字节数；RX 包括 16 B 块头和补零，TX 不包括仅接受进入主机队列但尚未完成 USB 的部分。
- samples 在 RX 表示已交给应用的每通道样本数，在 TX 表示已接受进入主机队列的每通道样本数。两者都不是 RF 测量，尤其 TX 不能用它断言全部样本已经发射。
- host_dropped_samples、headers（已解析的成帧块数）、resyncs（块头校验失败后的重新同步次数，正常为 0）、transfer_errors、tx_starvation_events 属于该流；队列字节和峰值按当前 wire 字节计，12bit 为每复样本 3B，8bit 为 2B。
- device_overflows、device_underflows、event_drops 属于该设备对象的观察期；RX/TX stats 会看到相同设备计数，不要把两份相加。device_overflows 按收到的 GAP 块计数，精确丢样量见 RX 元数据的 device_dropped_samples；device_underflows 按 TX 欠流事件计数（合并记录按 `count` 累加）。
- 最大采样率 61.44 MSPS 是单通道的射频能力，不表示 USB 可同时承载四通道都满速。四通道 61.44 MSPS 总 wire 需求 737.28 MB/s；应按共享 USB 带宽选定双向速率，常用四通道测试使用 30.72 MSPS。

## RX RSSI

`och_get_rx_rssi(device, &rssi)` 返回 `och_rx_rssi`，包含 `enabled`、`usb_rx_mask`、`valid[2]` 和 `rssi_db[2]`；`och_set_rx_rssi_enabled(device, 0|1)` 用于开关。C++ 接口为 `device.rx_rssi()` 和 `device.set_rx_rssi_enabled(bool)`。RSSI 上报在 SDK 冷启动后默认关闭，此时 `enabled=0`，两路都无效。数值是 AD9361 symbol RSSI，单位为相对 dB，越大越强，不是校准过的输入功率。ENSM 不在 RX/FDD 状态时 `valid=0`、`rssi_db=0`；`usb_rx_mask` 只表示 USB 上传掩码，2R2T 下两路接收机都在测量。这是纯查询，可以在 RX/TX 流运行时调用，不会暂停流，实测双通道 30.72 MSPS 接收时无间断。新 SDK（`rssi=1`）使用 `rx_rssi?`；旧 SDK 从 `system_status?` 中解析，同样可用，但较慢。

## 板级 RGB、风扇与温度

`och_get_rgb_status`、`och_set_rgb_enabled`、`och_get_fan_status`、`och_set_fan_enabled`、`och_get_core_temperature`（C++：`rgb_status()`、`fan_status()`、`core_temperature()` 等），能力与用法见 [板级控制](board-control.md)。这些调用不停止 IQ 流。

## 桥接固件

`och_firmware_query`、`och_firmware_read_image`、`och_firmware_update`、`och_firmware_enter_bootloader`、`och_firmware_start_app` 只使用 EP0 厂商请求，不打开 SDK 控制通道，可在 Bootloader 模式下使用；设备被其他句柄占用时返回 `OCH_BUSY`。`och_get_firmware_info` 返回已打开设备的桥接固件信息。设备处于 Bootloader 时 `och_open` 返回 `OCH_UNSUPPORTED`。用法和恢复流程见 [桥接固件升级](firmware-update.md)。

## 硬件时间

| 函数 | 作用 |
|---|---|
| `och_set_time_source(dev, src)` | PPS 源：`OCH_TIME_SOURCE_NONE` / `EXTERNAL`（J6）/ `INTERNAL`（AD9361 40 MHz 分频） |
| `och_set_time(dev, ticks, at_next_pps)` | 立即或在下一个 PPS 沿装载 64 位样点时间 |
| `och_get_time(dev, &status)` | `valid`、`armed`、`now`、`last_pps`、`pps_count`、`tick_rate`、`fpga_version` |
| `och_stream_args.start_flags` | `OCH_RX_TIMED` 在 `start_time_lo/hi` 开始，`num_samples` 为 0 时连续 |
| `och_rx_command(rx, flags, ticks, n)` | 运行中下发 RX 命令：定时、`OCH_RX_NOW` 或 `OCH_RX_STOP` |
| `och_send_burst(tx, samples, n, &md, &accepted, timeout)` | `och_tx_metadata` 带 HAS_TIME / SOB / EOB 与样点时间 |

新增字段均追加在结构末尾或占用原 reserved 位置，按 `struct_size` 兼容旧调用方，C ABI 仍为 1。0.6.1 在 `och_event` 末尾追加 `count`、`reserved_event`，0.6.0 及更早布局的 `struct_size` 仍被接受（读不到 `count`）。时序图与示例见 [硬件时间戳](timestamps.md)。

## 多板同步

需要固件能力 `sync=1`（SDK_CMD_1.2，FPGA 带 OC_SYNC_AXI）。单板接口：`och_get_sync_status`、`och_set_sync`、`och_sync_trigger`、`och_sync_clear`、`och_mcs_step`；`och_set_time_source` 增加 `OCH_TIME_SOURCE_SYNC`；事件 `OCH_EVENT_SYNC_IN`。多板编排：`och_multi_sync(devices, n, &args, results)`，`devices[0]` 为主板，`args.mode` 为 `OCH_SYNC_CHAIN`（菊花链，无需外部参考）或 `OCH_SYNC_COMMON`（公共 10 MHz + PPS）。新结构体都带 `struct_size`，用 `och_default_sync_config` / `och_default_multi_sync_args` 初始化。流程、接线与限制见 [多板同步](multi-board-sync.md)。

## 万跳高速全双工跳频

需要固件能力 `hop=1`（SDK_CMD_1.3，FPGA 带 `OC_HOP_ENGINE_AXI` v1.1）。支持 47 MHz – 6.2 GHz（需固件 `v2026.12.26+`，此前为 70 MHz – 6 GHz）超宽带同节拍同步跳频，最高支持 1024 组 RX + 1024 组 TX 预校准频点字典与 8192 步序列；双向全双工支持 100 µs – 100 ms（最高 10,000 hops/s），单向 RX 或 TX 支持 50 µs – 100 ms（最高 20,000 hops/s），默认每跳 100 µs、等待稳定 20 µs，并支持不停流原子热切换：

| 函数 | 作用 |
|---|---|
| `och_default_hop_plan(&plan)` | 初始化 `och_hop_plan` 默认参数（`OCH_HOP_LOOP \| TRIM_GHZ \| BLANK_TX \| LOCK_MON \| RX_EN \| TX_EN`，`spi_div=4`） |
| `och_hop_plan_set_timing(&plan, rate_hz, dwell_us, guard_us, &applied)` | 按采样率校并换算 `dwell_us`（单向 `50..100000` µs、双向 `100..100000` µs）与 `guard_us`（`0` = 默认 20 µs，上限 1000 µs），写入 `default_dwell_ticks` / `guard_ticks` |
| `och_hop_prepare(dev, &plan, rx_out, tx_out)` | 上传频点字典与序列（带 CRC32 校验），构建统一 MGC 表、VCO/TX Quad 校准写入 PL BRAM，并可选导出 32 B `raw[]` 用于缓存快速重载 |
| `och_hop_arm(dev, start_ticks, flags, dwell, guard, spi_div)` | 将 SPI 与 `CTRL_IN[3:0]` 交由 PL 控制，在指定样点时刻（或 `OCH_HOP_ARM_NOW`）同节拍同步跳频 |
| `och_hop_set_timing(dev, dwell_us, guard_us, &applied)` | 运行期不停流热切换单跳周期与等待稳定时间，在下一跳边界原子生效并返回精确的 `effective_time_ticks` 和 `effective_hop_index` |
| `och_hop_get_timing(dev, &timing)` | 查询当前或待生效的硬件驻留/等待时间及最近一次热切换边界 |
| `och_hop_get_status(dev, &status)` | 查询 PL 实时运行态、锁相状态（`rx_lock`/`tx_lock`）、`completed_hops`、underrun/unlock 计数及最大/最近锁定耗时（`10 ns` 分辨率） |
| `och_hop_stop(dev, &final_stats)` | 停止硬件跳频，将 SPI 交还 PS，并恢复跳频前的 RF/增益配置 |

引擎工作方式、完整示例、标志与实测结果见 [硬件跳频](hopping.md)。

## UHSIF IDELAYE2 自动训练与 RX PRBS-32 校验

需要固件能力 `uhsif_train=1`（`CH32H417_IP` 1.3 `0x01030002`）；旧固件上调用返回 `OCH_UNSUPPORTED`。正常运行时全部 38 路 FPGA `IDELAYE2`（`DATA[0..31]` 与 `CS_n`/`WR_n`/`RD_n`/`OE_n`/`SEL[0..1]`）保持已验证的上电默认值 `24`，训练或手动修改均只在运行时生效、不写 Flash。

| 函数 | 作用 |
|---|---|
| `och_default_uhsif_train_args(&args)` | 初始化 `och_uhsif_train_args` 默认参数（`APPLY \| KEEP_DEFAULT_IF_ALL_PASS \| CHECK_RX`，每 tap 测 32 块、TX/RX 验证各 64 块） |
| `och_uhsif_get_delay(dev, &cfg)` | 查询硬件能力、上电默认 tap（`24`）、全局/逐位模式及全部 38 路当前 tap 值 |
| `och_uhsif_set_delay(dev, &cfg)` | 运行时手动设置全局统一 tap 或逐位 tap（`0..31`） |
| `och_uhsif_reset_delay(dev)` | 将全部 38 路 `IDELAYE2` 恢复为上电默认值（`24`） |
| `och_uhsif_train(dev, &args, &res)` | 全局或逐位（`per_bit=1`）扫描 CH32H417 → FPGA TX 路径 `0..31` tap；全通过时保持默认 tap `24`（除非清除 `KEEP_DEFAULT_IF_ALL_PASS`），存在误码边缘时改用窗口几何中心 `(min + max) / 2` 并校验；支持通过 `OCH_UHSIF_TRAIN_CHECK_RX` 启动 FPGA → CH32H417 硬件 PRBS-32 RX 校验 |

C++ 包装类 `och::device` 提供 `uhsif_delay()`、`set_uhsif_delay()`、`reset_uhsif_delay()` 与 `train_uhsif()`。命令行用法见 [命令行：UHSIF IDELAYE2 自动训练](cli.md#uhsif-idelaye2-自动训练)。
