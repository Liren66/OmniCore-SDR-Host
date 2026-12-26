# 硬件跳频

需要固件能力 `hop=1`：Zynq `SDK_CMD_1.3_20261202_HOP`，FPGA 带跳频引擎 `OC_HOP_ENGINE_AXI` v1.1（`CH32H417_IP` 仍为 1.3）。没有这项能力时，跳频函数返回 `OCH_UNSUPPORTED`，其余功能照常。

FPGA 跳频引擎按[硬件时间](timestamps.md)的样点节拍切换 AD9361 的 RX、TX 本振。主机只负责装表和启动，此后每一跳都不再经过主机或处理器命令。默认每秒 10,000 跳（每跳 100 µs，等待稳定 20 µs），单向 RX 或 TX 跳频可配置 **50 µs – 100 ms**（最高 20,000 hops/s），双向 FDD 全双工跳频可配置 **100 µs – 100 ms**（最高 10,000 hops/s），并支持在不断流的情况下运行期热切换跳速。频率覆盖 47 MHz–6.2 GHz（需固件 `v2026.12.26+`，此前为 70 MHz–6 GHz），最多 1024 个 RX + 1024 个 TX 频点、8192 步序列，通道掩码与采样率不限。

![硬件跳频：FPGA 跳频引擎与 AD9361 fastlock](images/zh-CN/hopping.svg)

## 工作方式

1. **频点字典**：`och_hop_channel` 条目，每条一个频率和一个 RX 增益或 TX 衰减。`och_hop_prepare` 把每条频率调一次，读回它的 AD9361 fastlock 配置（VCO 与综合器参数）、手动增益索引和 TX 正交校准锚点，每条 32 字节存入 FPGA 块 RAM。`rx_dict_out` / `tx_dict_out` 返回这些记录（`has_raw = 1`），下次在计划里传回即可跳过校准。
2. **序列**：`och_hop_step` 条目，包含 RX、TX 字典索引、可选驻留时间和标志。`OCH_HOP_SKIP_ID` 表示该方向保持当前频率。带 `OCH_HOP_LOOP` 时序列循环，直到 `och_hop_stop`。
3. **启动**：`och_hop_arm(dev, t0, …)` 把 AD9361 的 SPI 和 `CTRL_IN` 引脚交给 FPGA。一跳进行期间，引擎用自己的 SPI（`spi_div = 4` 时 25 MHz）把下一条写入一个空闲的 fastlock 配置；到跳变边界时用 `CTRL_IN` 引脚调出它，切换本身不占 SPI 时间。
4. **保护时间**：每跳开头的 `guard_ticks`（默认 20 µs，最高 1 ms）用来覆盖 PLL 稳定和 AD9361 数字滤波器延迟。`OCH_HOP_BLANK_TX` 在保护时间内向 DAC 送零；`OCH_HOP_LOCK_MON` 监视 RX/TX PLL 锁定输出并统计失锁。
5. **不停流热切换**：`och_hop_set_timing(dev, dwell_us, guard_us, &applied)` 可以在 RX/TX 流运行期间直接修改单跳周期和等待稳定时间；FPGA 在下一跳边界原子生效，并返回精确生效的样点时间戳 `effective_time_ticks` 与跳号 `effective_hop_index`。
6. **停止**：`och_hop_stop` 停止引擎，把 SPI 交还处理器，并恢复启动前的本振、增益模式和 RX 校正。

驻留与保护时间都以样点为单位，和 RX 数据块时间戳相同：时间戳为 `t` 的样点属于第 `(t - t0) / dwell` 跳。所以从 `t0` 开始的定时 RX 流和跳频逐样点对齐，与 USB 传输多少次无关。

## 代码

```cpp
#include <omnicore/och.hpp>

och::device dev;
auto cfg = och::default_config();
cfg.sample_rate = 30720000;
cfg.rx_mask = cfg.tx_mask = 3;
dev.configure(cfg);

std::vector<och_hop_channel> rx(16), tx(16);         // 频率与增益，已设 struct_size
std::vector<och_hop_step> seq(16);                    // {rx_id, tx_id, dwell_ticks（0 = 默认）, flags}
// ... 填写 rx[i].frequency_hz / gain_or_atten_db、tx[i]，以及 seq[i].rx_id / tx_id ...

auto plan = och::default_hop_plan();
plan.rx_channels = rx.data(); plan.rx_channel_count = rx.size();
plan.tx_channels = tx.data(); plan.tx_channel_count = tx.size();
plan.steps = seq.data();      plan.step_count = seq.size();
och::set_hop_plan_timing(plan, cfg.sample_rate, 100.0, 20.0); // 双向 100..100000 µs，单向 50..100000 µs
dev.hop_prepare(plan);                                // 校准并写入块 RAM（一次）

och_set_time(dev.native_handle(), 0, 0);
och_time_status t{sizeof t}; och_get_time(dev.native_handle(), &t);
const uint64_t t0 = t.now + cfg.sample_rate / 2;      // 0.5 s 后开始
dev.hop_arm(t0);                                      // 标志/驻留/保护/spi_div 取自计划
// ... 在 t0 开始定时 RX（OCH_RX_TIMED）和/或定时 TX 突发 ...
auto sw = dev.set_hop_timing(500.0, 20.0);            // 不停流热切换，在 sw.effective_time_ticks 生效
auto fin = dev.hop_stop();                            // completed_hops、underrun、失锁
```

对应的 C 函数为 `och_default_hop_plan`、`och_hop_plan_set_timing`、`och_hop_prepare`、`och_hop_arm`、`och_hop_set_timing`、`och_hop_get_timing`、`och_hop_get_status` 和 `och_hop_stop`，见 [API：万跳高速全双工跳频](api.md#万跳高速全双工跳频)。跳频期间 `och_configure` 返回 `OCH_BUSY`：SPI 归跳频引擎所有，请先停止。

| 标志 | 含义 |
|---|---|
| `OCH_HOP_LOOP` | 循环执行序列，直到 `och_hop_stop` |
| `OCH_HOP_RX_EN` / `OCH_HOP_TX_EN` | 跳 RX / TX 本振（可任选或同时） |
| `OCH_HOP_TRIM_GHZ` | 同时应用每条的 RX 增益与 TX 衰减 / 正交修正 |
| `OCH_HOP_BLANK_TX` | 每跳保护时间内 DAC 输出零 |
| `OCH_HOP_LOCK_MON` | 监视 RX/TX PLL 锁定输出并统计失锁 |
| `OCH_HOP_ARM_NOW` | 立即开始，不等 `start_ticks` |

`och_hop_status` 给出 `armed`、`running`、`spi_owned_pl`、实时 `rx_lock` / `tx_lock`、`completed_hops`、`spi_underruns`（下一条没能及时装入）、`radio_underruns`、`rx_unlocks` / `tx_unlocks`，以及以 10 ns 为单位的最大和最近一次重锁时间。所有计数应保持为 0。

## 示例

- [`examples/hop/hop_benchmark.cpp`](../../examples/hop/hop_benchmark.cpp)：在已连接的板子上做八项检查：跳频引擎 SPI 链路测试、16 频点 FDD 表加定时 RX/TX 流、缓存字典重载、所有通道掩码与采样率、四天线空口单音检查、单向 RX 50 µs（20,000 hops/s）加连续流不停流热切换（`100 -> 50 -> 200 -> 1000 -> 50 µs`）、FDD 热切换（`100 -> 500 -> 100 µs`）与范围边界检查，以及 `och_hop_stop` 之后恢复正常收发。
- [`examples/sweep/hop_sweep.cpp`](../../examples/sweep/hop_sweep.cpp)：用跳频引擎扫 70 MHz–6 GHz 频谱，以及可在硬件跳频和本振切频之间切换并实时热切换驻留/保护时间的网页，见 [扫频瀑布图：硬件跳频模式](sweep.md#硬件跳频模式)。

## 实测（2026-12-02）

Windows 11，USB 3.0，Zynq `SDK_CMD_1.3_20261202_HOP`，`OC_HOP_ENGINE_AXI` v1.1，CH32 桥接 1.0.1，`hop_benchmark`，PL SPI 25 MHz（`spi_div = 4`），默认 100 µs（双向 FDD）/ 50–1000 µs 热切换，保护时间 20 µs。

| 检查项 | 结果 |
|---|---|
| 16 个 RX + 16 个 TX 频点，433 MHz–5.8 GHz，30.72 MSPS 2T2R，定时 RX 与 TX 流（100 µs） | 7,137 跳；SPI / 射频 underrun 0，RX / TX 失锁 0；第一个 RX 样点恰在 `t0`；RX 间断 0、溢出 0、TX 欠流 0 |
| 校准并装表 / 从缓存 `raw[]` 重载 | 661 ms（初次冷校） / 43 ms（缓存） |
| 61.44 MSPS 1T1R · 40.96 MSPS RX2/TX1 · 30.72 MSPS RX1/TX2 · 20 MSPS 2R1T · 15.36 MSPS 1R2T · 30.72 MSPS 2T2R 8bit | 2,122 / 2,029 / 2,015 / 2,131 / 2,178 / 2,145 跳；每种情况 underrun 0、失锁 0 |
| 单向 RX 61.44 MSPS 不停流热切换（`100 -> 50 -> 200 -> 1000 -> 50 µs`，保护 20 µs） | 11,072 跳、54,940,175 样点；边界样点零偏差、RX 间断 0、溢出 0、underrun 0、失锁 0 |
| FDD 30.72 MSPS 2T2R 不停流热切换（`100 -> 500 -> 100 µs`） | 2,905 跳；SPI / 射频 underrun 0，RX / TX 失锁 0 |
| `hop_sweep`，161 个 RX 频点 88–5983 MHz，61.44 MSPS（`--dwell-us 50 / 100 / 1000 --guard-us 20`） | 全频段每遍 8.05 ms / 16.10 ms / 161.00 ms；32,217 / 16,111 / 808 跳；失锁 0、underrun 0、RX 间断 0；校准 192–195 ms |

## 注意

- 保持 `spi_div = 4`（25 MHz）。`spi_div = 3`（33.3 MHz）时，这块板上引擎的 SPI 回读测试失败（`hop_spi_test` 读到 `0x05`，而不是 AD9361 产品 ID `0x0A`），`och_hop_arm` 会拒绝启动。
- AD9361 用 `CTRL_IN[3:1]` 选择 fastlock 配置，而不是 UG-570 所写的 `CTRL_IN[2:0]`；引擎已按此驱动引脚。只有自己写 FPGA 逻辑时才需要注意。
- 16 到 161 个频点的校准约需 0.2 s。重复使用同一张表的应用应保留 `rx_dict_out` / `tx_dict_out`，下次传回（`has_raw = 1`）。
- `och_close` 会停止仍在运行的跳频。如果进程在跳频中被强行结束，引擎会一直占用 SPI，直到下一次 `och_open` 先把它停下。
- 自 0.9.0 起 AD9361 FIR 默认关闭（句柄第一次配置设备时关闭）；`och_set_fir` / `och_set_fir_enabled` 仍可为该句柄打开。
