# Examples

Each folder is one topic. All programs build with the main project (`OCH_BUILD_EXAMPLES`, on by default) or on their own against an installed OmniCore Host (see [`CMakeLists.txt`](CMakeLists.txt)). Executables are named after the source file without the folder: `build/sweep`, `build/hop_sweep`, … (on Windows next to `omnicore.dll`). 中文说明见 [README.zh-CN.md](README.zh-CN.md).

| Folder | Program | What it shows |
|---|---|---|
| [`basic/`](basic/) | [`receive`](basic/receive.cpp) | Dual-channel RX for one second, blocking `recv`, segment boundaries |
| | [`transmit`](basic/transmit.cpp) | A 1 MHz complex tone on TX1 with prefill and a whole-period buffer |
| | [`reconfigure`](basic/reconfigure.cpp) | LO, gain and sample-rate changes while one RX stream keeps running |
| | [`duplex_iq8`](basic/duplex_iq8.cpp) | 2T2R full duplex in the 8-bit USB IQ format with a separate TX producer |
| [`sweep/`](sweep/) | [`sweep`](sweep/sweep.cpp) | 70 MHz–6 GHz spectrum and waterfall, one LO retune (`och_configure`) per step |
| | [`hop_sweep`](sweep/hop_sweep.cpp) | The same sweep with the FPGA hop engine: 10,000 hops/s default (`16.1 ms`), configurable `50–100,000 µs` (up to `20,000 hops/s`, `8.05 ms` full sweep) |
| | [`sweep_live.py`](sweep/sweep_live.py) + [`sweep_live.html`](sweep/sweep_live.html) + [`sweep_live.zh-CN.html`](sweep/sweep_live.zh-CN.html) | Live browser view (EN `/en` & 中文 `/zh` or `--zh`) with a **Hardware hopping** switch and live dwell/guard hot-switching |
| | [`sweep_plot.py`](sweep/sweep_plot.py) | Plots the files written by `sweep` |
| [`hop/`](hop/) | [`hop_benchmark`](hop/hop_benchmark.cpp) | Hardware hopping checks: FDD table with timed streaming, cached reload, every channel mask and rate, OTA tones, 20k hops/s + live hot-switching, recovery |
| [`sync/`](sync/) | [`sync_rf_check`](sync/sync_rf_check.cpp) · [`sync_tone`](sync/sync_tone.cpp) | Two-board RF check of `och_multi_sync` |
| [`fir/`](fir/) | [`identity16.ftr`](fir/identity16.ftr) | Loadable FIR test file for `och fir rx\|tx load` |
| [`soapy/`](soapy/) | `*.grc` | GNU Radio flowgraphs for the SoapySDR plugin |

Documentation: [Sweep Waterfall](../docs/sweep.md) · [Hardware Frequency Hopping](../docs/hopping.md) · [Multi-Board Sync](../docs/multi-board-sync.md) · [8-bit USB IQ](../docs/iq8.md) · [API Reference](../docs/api.md).

```bash
python3 examples/sweep/sweep_live.py --open      # live spectrum; flip "Hardware hopping" to compare
hop_benchmark                                     # needs firmware with hop=1
```
