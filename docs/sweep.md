# Sweep Waterfall Example

[`examples/sweep/sweep.cpp`](../examples/sweep/sweep.cpp) steps the RX LO on a continuously running RX stream, stitches the FFT of each step into a full spectrum (one waterfall row per sweep), and records how long each retune takes. [`examples/sweep/sweep_plot.py`](../examples/sweep/sweep_plot.py) does the plotting. [`examples/sweep/hop_sweep.cpp`](../examples/sweep/hop_sweep.cpp) covers the same grid with the FPGA hop engine instead of retuning; see [Hardware hopping mode](#hardware-hopping-mode).

```bash
sweep --start 70M --stop 6G --sweeps 20 --out scan      # 20 sweeps over the full range
python3 sweep_plot.py scan                              # spectrum + waterfall + timing histogram + retune power trace
python3 sweep_plot.py scan --follow                     # run alongside sweep and refresh live (use with --sweeps 0)
```

## Demo UI

[`examples/sweep/sweep_live.py`](../examples/sweep/sweep_live.py) starts `sweep --stream` (or `hop_sweep --stream`) and serves a local web page ([`sweep_live.html`](../examples/sweep/sweep_live.html) at `/en` and Chinese [`sweep_live.zh-CN.html`](../examples/sweep/sweep_live.zh-CN.html) at `/zh`, or launch with `--zh`), using only the Python standard library:

```bash
python3 examples/sweep/sweep_live.py --open          # finds sweep / hop_sweep in build/; opens http://127.0.0.1:8765
python3 examples/sweep/sweep_live.py --hop --zh --open # start with hardware hopping and Chinese UI (/zh)
python3 examples/sweep/sweep_live.py --sweep build/examples/sweep --hop-sweep build/examples/hop_sweep --hop --open
```

![Live sweep demo: hardware hopping at 50 µs (8.1 ms/sweep vs 623 ms LO retune)](images/sweep-live-hop.png)

- **Hardware hopping switch** (header): off runs `sweep` (one LO retune per step), on runs `hop_sweep` (FPGA hop engine) with the same range, sample rate, gain and kept fraction; "Averages" is replaced by Dwell / Guard in microseconds (`50..100000 µs`, presets from 50 µs to 10 ms), which hot-switches on the next hop boundary without restarting or clearing the waterfall. The page remembers the last time per sweep of each engine for the same range, so after switching once the time-per-sweep card shows both and the ratio. The switch is greyed out when one of the two programs was not found.
- **Top cards**: time per sweep, sweep speed (GHz/s, steps/s), median same-band retune time (also converted to a theoretical maximum retunes/s), retunes that cross gain tables, total time per step, and data integrity (RX discontinuities, dropped samples, re-captures).
- **Spectrum**: live trace and max hold (orange); a light-blue band marks the segment the LO is currently sweeping, and the dashed lines are the 1.3 / 4 GHz gain-table boundaries. Hover to read frequency and level.
- **Waterfall**: the last 150 sweeps, with automatic color scaling that can also be adjusted by hand.
- **Interaction**: pick a range with the presets (full range, FM, cellular, 2.4G, 5G WiFi, L band), or drag a box on the spectrum or waterfall to zoom in, and double-click to return to the full range. Clicking an entry in the "Strongest signals" list zooms to ±20 MHz around that signal. Changes to sample rate, gain, kept fraction per segment, and averaging count take effect after pressing "Apply", which restarts sweep.
- When the whole range fits in a single step, no retuning is needed and it behaves like a fixed-tuned real-time spectrum analyzer: the server limits refresh to 25 frames per second, and the speed card shows "Fixed tuning".
- Whenever a data discontinuity occurs, the log records the sweep, the step, and the LO frequency where it happened.
- The device stays held by sweep while the demo runs. On Ctrl+C (or SIGTERM), sweep stops the stream cleanly and closes the device.

Measured: about 1.0 s per full-range sweep (161 steps of about 5.2 ms each, `--no-bracket`); 2.39–2.5 GHz takes only 3 steps, about 17 ms per sweep, fast enough to see WiFi bursts directly.

Defaults: 61.44 MSPS, 2048-point FFT (30 kHz resolution) × 16 averages, 64 KiB USB transfers (`--transfer-kib`), the middle 60% of FFT bins kept per step (36.84 MHz step, 161 steps for the full range), manual gain 30 dB, and the DC leakage at the LO center smoothed by interpolating from 5 bins on each side. `sweep --help` lists all options. When the range is not a whole number of steps, the grid is shifted back to fit within 70 MHz–6 GHz.

## Determining which samples belong to the new frequency

Fast tuning does not stop the stream, so the `RECONFIGURED` flag on the next block is only an approximate boundary: when `och_configure` returns, the USB queue may still hold a whole queue of old data (library default 32 × 192 KiB, about 68 ms at 30.72 MSPS single-channel). The example uses hardware time to determine the boundary instead:

1. Before retuning, read the device time once as `before` (`och_get_time`, i.e. `time_status?`);
2. `och_configure` changes only `rx_frequency`, taking the fast tuning path;
3. After it returns, read the device time again as `after`. The SDK processes commands in order, so the LO write and the PLL lock wait are guaranteed to have happened before `after`;
4. Only use samples whose timestamp is no earlier than `after + --guard-us` (default 50 µs, covering the AD9361 digital filter delay), regardless of the USB queue depth.

`after - before` is an upper bound on the retune interval measured in sample time, and includes two command round trips. `--no-bracket` skips the first time read, saving about 1.8 ms per step, but then there is no interval or power trace.

## Hardware hopping mode

[`examples/sweep/hop_sweep.cpp`](../examples/sweep/hop_sweep.cpp) uses the same frequency grid, FFT, DC smoothing and dBFS scale as `sweep`, but loads every step into the [FPGA hop engine](hopping.md) once and lets it step the LO on sample ticks: 100 µs per step (10,000 hops/s) by default, configurable from 50 µs (20,000 hops/s) to 100 ms, instead of a host command per step. A timed RX stream starts at the first hop, so every sample is assigned to its hop by its timestamp; the first `--guard-us` (default 20 µs) of each hop are skipped, and the rest is FFT-averaged. Requires firmware with `hop=1`.

```bash
hop_sweep --start 70M --stop 6G --sweeps 100                 # 100 us/hop (~16.1 ms/sweep)
hop_sweep --start 70M --stop 6G --dwell-us 50 --sweeps 200   # 50 us/hop (20,000 hops/s, ~8.05 ms/sweep)
hop_sweep --stream --sweeps 0                                # JSON lines for sweep_live.py; "timing 50 20" or "quit" on stdin
```

Options as in `sweep` (`--start`, `--stop`, `--rate`, `--bandwidth`, `--usable`, `--fft` default auto, `--gain`, `--dc-bins`, `--serial`), plus `--dwell-us` (`50..100000`, default 100), `--guard-us` (`1..1000`, default 20), `--spi-div` (default 4) and `--max-fps` (rows per second with `--stream`, default 25). A full sweep finishes faster than a screen refreshes, so each `--stream` row is the max-hold of all sweeps since the previous row and short bursts are not lost. `--stream` also stops cleanly on `quit` and applies `timing <dwell_us> [guard_us]` live from stdin; the hop engine is always stopped before exit.

![Full-range sweep: LO retune versus hardware hopping](images/sweep-hop.svg)

### Measured results (2026-12-02)

Windows 11, USB 3.0, Zynq `SDK_CMD_1.3_20261202_HOP`, CH32 bridge 1.0.1; 70 MHz–6 GHz, 61.44 MSPS, FFT 2048, 60% kept (161 steps of 36.84 MHz), RX1, gain 30 dB.

| Engine | Per step | Per sweep | Data integrity |
|---|---:|---:|---|
| `sweep --no-bracket`, OCH 0.8.1 | 3.6 ms + ≈15 ms in `och_poll_event` | 3.1 s | RX gaps 0 (10 sweeps) |
| `sweep --no-bracket`, OCH 0.9.0 | 2.36 ms (retune 0.86 ms) | 0.67 s (0.58 s in the live page) | RX gaps 0 (10 sweeps) |
| **`hop_sweep` (default 100 µs)**, OCH 0.9.0 | **100 µs** (guard 20 µs) | **16.10 ms** | 16,111 hops (100 sweeps): unlocks 0, underruns 0, RX gaps 0 |
| **`hop_sweep --dwell-us 50` (20k hops/s)**, OCH 0.9.0 | **50 µs** (guard 20 µs) | **8.05 ms** | 32,217 hops (200 sweeps): unlocks 0, underruns 0, RX gaps 0; live hot-switch `100 -> 50 -> 500 -> 1000 -> 50 µs` in `sweep_live.py` keeps the same `hop_sweep` PID with 0 gaps |

On Windows, `och_poll_event(dev, &e, 0)` in OCH 0.8.1 slept one timer tick (about 15 ms) even with no event queued; `sweep` polls once per step, which cost about 2.4 s per sweep. 0.9.0 returns at once. Calibrating the 161 profiles takes about 195 ms once per start. The hop engine is no longer the limit at this rate: one RX1 stream at 61.44 MSPS carries every sample, and the host computes 20,000 FFTs of 2048 points per second.

## Output files

| File | Contents |
|---|---|
| `PREFIX.json` | Frequency axis (`first_bin_hz`, `bin_hz`, `row_bins`) and parameters; `summary` is written at the end |
| `PREFIX.waterfall.f32` | One row of float32 dBFS per sweep, row length `row_bins` |
| `PREFIX.steps.jsonl` | One line per step: `configure_us` (host-side retune time), `time_reads_us`, `capture_us`, `total_us`, `bracket_us`, `gain_table`, `discarded`, `restarts` |
| `PREFIX.trace.jsonl` | Power trace for each step in the first `--trace-sweeps` sweeps: starting at `before`, one point every 64 samples |

`--stream` writes no files and instead prints JSON line by line on standard output: one `meta` line, one `step` line per step, one `row` line per sweep (where `db` is base64-encoded little-endian float32 data), and a `summary` line at the end. Human-readable messages go to standard error.

dBFS takes a full-scale complex sine as 0 dBFS; it is not calibrated input power.

## Measured results (2026-11-14)

macOS, USB 3.0, Zynq `SDK_CMD_1.2_20261107_SYNC`, CH32 bridge 1.0.1; 70 MHz–6 GHz, single channel. All values are medians over same-band steps.

Transfer size and time reads (30.72 MSPS, 258 steps × 23.04 MHz):

| Configuration | Retune | Time reads | Capture | Per step | Per sweep | RX discontinuities |
|---|---:|---:|---:|---:|---:|---:|
| 192 KiB transfers (library default), two time reads | 3.04 ms | 3.55 ms | 3.36 ms | 10.0 ms | 2.76 s | 0 (20 sweeps) |
| 64 KiB, two time reads | 3.03 ms | 3.53 ms | 0.47 ms | 7.1 ms | — | 0 (5 sweeps) |
| 16 KiB, two time reads | 3.03 ms | 3.52 ms | 0.25 ms | 6.8 ms | — | **1 overflow** (5 sweeps) |
| 64 KiB, `--no-bracket` | 3.02 ms | 1.76 ms | — | 5.3 ms | about 1.45 s | 0 (10 sweeps) |

Sample rate (all with 64 KiB transfers, 0 RX discontinuities):

| Sample rate / FFT / kept fraction | Step | Steps | Per step | Per sweep | Resolution per bin |
|---|---:|---:|---:|---:|---:|
| 30.72 MSPS / 1024 / 0.75, `--no-bracket` | 23.04 MHz | 258 | 5.36 ms | 1.55 s | 30 kHz |
| 61.44 MSPS / 1024 / 0.75, `--no-bracket` | 46.08 MHz | 129 | 5.20 ms | 0.78 s | 60 kHz |
| 61.44 MSPS / 2048 / 0.6, `--no-bracket` | 36.84 MHz | 161 | 5.23 ms | 1.00 s | 30 kHz |
| **61.44 MSPS / 2048 / 0.6 (current default, two time reads)** | 36.84 MHz | 161 | 7.12 ms | 1.31 s (20 sweeps) | 30 kHz |

Time per step barely changes with sample rate: it is dominated by the retune, and capture takes only about 0.5 ms. So doubling the sample rate halves the number of steps and roughly halves the time per sweep. The cost is single-channel USB traffic rising from 92 MB/s to 184 MB/s, still far below the measured limit. Keeping the resolution per bin the same (FFT increased to 2048) keeps the capture time per step the same.

- The median for steps crossing gain tables is 29.6 ms; there are about 4 per sweep, adding up to about 0.12 s per sweep.
- Samples only reach the host once a whole USB transfer is full: 192 KiB at 30.72 MSPS is about 2.1 ms. That is why the example defaults to 64 KiB. 16 KiB has already produced a device overflow and is not recommended.
- One `time_status?` takes about 1.76 ms, much slower than `rx_lo_freq?` (about 0.6 ms), and is the largest cost apart from the retune itself.
- The noise floor at both edges of each segment is higher than in the middle, by up to about 7.6 dB in the 1.3–4 GHz range. Narrowing the analog bandwidth from 27.6 MHz to 20 MHz barely helps (+7.1 dB), so it is not aliasing of signals outside the analog passband. It is more likely noise folding back near Nyquist after the ADC (245.76 MHz) goes through three half-band decimation stages. Comparison (median of 3 sweeps):

  | Settings | Step | Per sweep | Edge rise (<1.3G / 1.3–4G / >4G) | Center residue |
  |---|---:|---:|---|---|
  | `--usable 0.75 --dc-bins 2` (old default) | 23.04 MHz | 1.55 s | +1.8 / +7.6 / +4.8 dB | up to +1.7 dB |
  | `--usable 0.6 --dc-bins 5` | 18.42 MHz | 1.91 s | +0.2 / +2.1 / +0.9 dB | up to +0.9 dB |

  At 61.44 MSPS the edges behave the same: +0.9 / +6.2 / +4.3 dB with 0.75 kept, +0.6 / +1.9 / +0.9 dB with 0.6, and +1.9 / +8.9 / +6.6 dB with 0.85. The example therefore defaults to 61.44 MSPS with `--usable 0.6` and `--dc-bins 5`, which is both faster than the old 30.72 MSPS with 0.75 and cleaner at the edges. A complete fix needs a real low-pass FIR combined with ×2 decimation (ADC at 491.52 MHz). Note: the FIR only acts before decimation, so a ×1 FIR cannot remove noise that has already folded in.

## Notes on reading the results

- Steps with `gain_table=1` cross 1.3 GHz / 4 GHz (or fall within ±1 MHz of them), so the SDK rewrites the gain table, which takes about 25 ms; the first step of each sweep, jumping from 6 GHz back to the start, also falls into this category. The histogram lists them separately.
- Time per step = retune + two time reads + capture (default 2048 × 16 = 32768 samples ≈ 0.53 ms) + FFT. The current per-step bottleneck is the firmware executing `rx_lo_freq=` (the AD9361 driver recalibrates the VCO and waits for lock on every retune). Firmware `SDK_CMD_1.3_20261202_HOP` adds AD9361 fastlock with device-side timed hopping (10,000 hops/s); `hop_sweep` uses it, see below.
- A non-zero `restarts` means a time discontinuity (overflow or dropped samples) occurred while capturing a step, and that step was captured again from the start; `rx_gaps`, `host_dropped_samples`, and `device_overflows` in `summary` should be 0.
- In wideband sweeps, the RX DC / IQ tracking loops do not have time to converge at each step and a center spike may remain; adjust the smoothing width with `--dc-bins`.
