# 示例

每个文件夹一个主题。所有程序随主工程编译（`OCH_BUILD_EXAMPLES`，默认打开），也可以针对已安装的 OmniCore Host 单独编译（见 [`CMakeLists.txt`](CMakeLists.txt)）。可执行文件以源文件名命名，不带文件夹：`build/sweep`、`build/hop_sweep` ……（Windows 下与 `omnicore.dll` 放在一起）。English: [README.md](README.md)。

| 文件夹 | 程序 | 内容 |
|---|---|---|
| [`basic/`](basic/) | [`receive`](basic/receive.cpp) | 双通道接收 1 秒，阻塞 `recv`，分段边界 |
| | [`transmit`](basic/transmit.cpp) | TX1 发 1 MHz 复正弦，含预填充与整周期缓冲 |
| | [`reconfigure`](basic/reconfigure.cpp) | 一条 RX 流不停，运行中改本振、增益和采样率 |
| | [`duplex_iq8`](basic/duplex_iq8.cpp) | 8bit USB IQ 格式 2T2R 全双工，TX 独立生产者线程 |
| [`sweep/`](sweep/) | [`sweep`](sweep/sweep.cpp) | 70 MHz–6 GHz 频谱与瀑布图，每步一次本振切频（`och_configure`） |
| | [`hop_sweep`](sweep/hop_sweep.cpp) | 同样的扫频改用 FPGA 跳频引擎：默认每秒 10,000 跳（`16.1 ms`），可在 `50–100,000 µs` 之间设置（最高每秒 `20,000` 跳、全频段 `8.05 ms`） |
| | [`sweep_live.py`](sweep/sweep_live.py) + [`sweep_live.html`](sweep/sweep_live.html) + [`sweep_live.zh-CN.html`](sweep/sweep_live.zh-CN.html) | 中英文实时扫频网页（`--zh` 或 `/zh` 进入中文，`/en` 英文），支持硬件跳频对比与在线热切换 |
| | [`sweep_plot.py`](sweep/sweep_plot.py) | 画出 `sweep` 写出的文件 |
| [`hop/`](hop/) | [`hop_benchmark`](hop/hop_benchmark.cpp) | 硬件跳频检查：FDD 表加定时收发、缓存重载、所有通道掩码与采样率、空口单音、`20k` 跳/秒与热切换、停止后恢复 |
| [`sync/`](sync/) | [`sync_rf_check`](sync/sync_rf_check.cpp) · [`sync_tone`](sync/sync_tone.cpp) | `och_multi_sync` 双板射频检查 |
| [`fir/`](fir/) | [`identity16.ftr`](fir/identity16.ftr) | 供 `och fir rx\|tx load` 加载的 FIR 测试文件 |
| [`soapy/`](soapy/) | `*.grc` | SoapySDR 插件的 GNU Radio 流图 |

文档：[扫频瀑布图](../docs/zh-CN/sweep.md) · [硬件跳频](../docs/zh-CN/hopping.md) · [多板同步](../docs/zh-CN/multi-board-sync.md) · [8bit USB IQ](../docs/zh-CN/iq8.md) · [API 参考](../docs/zh-CN/api.md)。

```bash
python3 examples/sweep/sweep_live.py --open      # 实时频谱；切换 “Hardware hopping” 对比两种方式
hop_benchmark                                     # 需要带 hop=1 的固件
```
