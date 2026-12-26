# Hardware Frequency Hopping

Requires firmware with the capability `hop=1`: Zynq `SDK_CMD_1.3_20261202_HOP` with the FPGA hop engine `OC_HOP_ENGINE_AXI` v1.1 (and `CH32H417_IP` 1.3 as before). Without it, the hop functions return `OCH_UNSUPPORTED` and everything else works as usual.

The FPGA hop engine steps the AD9361 RX and TX LOs on exact sample ticks of the [hardware time base](timestamps.md). The host only loads a table and arms it; after that no host or processor command is involved in a hop. The default is 10,000 hops/s (100 µs per hop, 20 µs guard), configurable from **50 µs to 100 ms** (up to 20,000 hops/s) in single-direction RX or TX mode and **100 µs to 100 ms** (up to 10,000 hops/s) in dual-direction FDD mode, and modifiable live on hop boundaries without stopping streaming. Coverage is 47 MHz–6.2 GHz (with firmware `v2026.12.26+`; previously 70 MHz–6 GHz), with up to 1024 RX + 1024 TX frequencies and an 8192-step sequence across any channel mask and sample rate.

![Hardware frequency hopping: FPGA hop engine and AD9361 fastlock](images/hopping.svg)

## How it works

1. **Dictionary** — `och_hop_channel` entries: a frequency and an RX gain or TX attenuation each. `och_hop_prepare` tunes every entry once, reads back its AD9361 fastlock profile (VCO and synthesizer settings), the manual gain index and a TX quadrature anchor, and stores 32 bytes per entry in FPGA block RAM. `rx_dict_out` / `tx_dict_out` return these records (`has_raw = 1`); passing them back in a later plan skips the calibration.
2. **Sequence** — `och_hop_step` entries: an RX and a TX dictionary index, an optional dwell, and flags. `OCH_HOP_SKIP_ID` leaves that side on its current frequency. With `OCH_HOP_LOOP` the sequence repeats until `och_hop_stop`.
3. **Arming** — `och_hop_arm(dev, t0, …)` hands the AD9361 SPI and the `CTRL_IN` pins to the FPGA. While a hop runs, the engine writes the next entry into a free fastlock profile over its own SPI (25 MHz with `spi_div = 4`); at the hop boundary it recalls that profile with the `CTRL_IN` pins, so the switch itself costs no SPI time.
4. **Guard** — the first `guard_ticks` (default 20 µs, configurable up to 1 ms) of every hop cover PLL settling and the AD9361 digital filter delay. `OCH_HOP_BLANK_TX` sends zeros to the DAC during the guard; `OCH_HOP_LOCK_MON` watches the RX/TX PLL lock outputs and counts unlocks.
5. **Live timing hot-switch** — `och_hop_set_timing(dev, dwell_us, guard_us, &applied)` updates the hop dwell and guard on the fly while RX/TX streams keep running. The FPGA latches the new schedule at the exact next hop boundary and reports `effective_time_ticks` and `effective_hop_index` so stream consumers stay sample-aligned.
6. **Stop** — `och_hop_stop` stops the engine, hands the SPI back to the processor and restores the LOs, gain mode and RX corrections from before arming.

Dwell and guard are given in sample ticks, the same unit as RX block timestamps: a sample stamped `t` belongs to hop `(t - t0) / dwell`. A timed RX stream that starts at `t0` therefore lines up with the hops sample by sample, through any number of USB transfers.

## Code

```cpp
#include <omnicore/och.hpp>

och::device dev;
auto cfg = och::default_config();
cfg.sample_rate = 30720000;
cfg.rx_mask = cfg.tx_mask = 3;
dev.configure(cfg);

std::vector<och_hop_channel> rx(16), tx(16);         // frequencies and gains, struct_size set
std::vector<och_hop_step> seq(16);                    // {rx_id, tx_id, dwell_ticks (0 = default), flags}
// ... fill rx[i].frequency_hz / gain_or_atten_db, tx[i] likewise, seq[i].rx_id / tx_id ...

auto plan = och::default_hop_plan();
plan.rx_channels = rx.data(); plan.rx_channel_count = rx.size();
plan.tx_channels = tx.data(); plan.tx_channel_count = tx.size();
plan.steps = seq.data();      plan.step_count = seq.size();
och::set_hop_plan_timing(plan, cfg.sample_rate, 100.0, 20.0); // FDD 100..100000 us; single-dir 50..100000 us
dev.hop_prepare(plan);                                // calibrate and load block RAM (once)

och_set_time(dev.native_handle(), 0, 0);
och_time_status t{sizeof t}; och_get_time(dev.native_handle(), &t);
const uint64_t t0 = t.now + cfg.sample_rate / 2;      // start in 0.5 s
dev.hop_arm(t0);                                      // flags/dwell/guard/spi_div from the plan
// ... timed RX at t0 (OCH_RX_TIMED) and/or timed TX bursts ...
auto sw = dev.set_hop_timing(500.0, 20.0);            // live hot-switch at sw.effective_time_ticks
auto fin = dev.hop_stop();                            // completed_hops, underruns, unlocks
```

The C functions are `och_default_hop_plan`, `och_hop_plan_set_timing`, `och_hop_prepare`, `och_hop_arm`, `och_hop_set_timing`, `och_hop_get_timing`, `och_hop_get_status` and `och_hop_stop`; see [API: frequency hopping](api.md#10k20k-hopss-fdd-frequency-hopping). While hopping, `och_configure` returns `OCH_BUSY`: the hop engine owns the AD9361 SPI, so stop first.

| Flag | Meaning |
|---|---|
| `OCH_HOP_LOOP` | Repeat the sequence until `och_hop_stop` |
| `OCH_HOP_RX_EN` / `OCH_HOP_TX_EN` | Hop the RX / TX LO (either or both) |
| `OCH_HOP_TRIM_GHZ` | Also apply each entry's RX gain and TX attenuation / quadrature trim |
| `OCH_HOP_BLANK_TX` | Zero DAC samples during the guard of every hop |
| `OCH_HOP_LOCK_MON` | Monitor the RX/TX PLL lock outputs and count unlocks |
| `OCH_HOP_ARM_NOW` | Start immediately instead of at `start_ticks` |

`och_hop_status` reports `armed`, `running`, `spi_owned_pl`, live `rx_lock` / `tx_lock`, `completed_hops`, `spi_underruns` (the next entry was not loaded in time), `radio_underruns`, `rx_unlocks` / `tx_unlocks`, and the maximum and last relock times in 10 ns units. All counters should stay 0.

## Examples

- [`examples/hop/hop_benchmark.cpp`](../examples/hop/hop_benchmark.cpp) — eight checks on a connected board: SPI link test of the hop engine, a 16-frequency FDD table with timed RX/TX streaming, reloading cached dictionaries, every channel mask and sample rate, an over-the-air tone check with four antennas, single-direction RX at 50 µs (20,000 hops/s) with continuous-stream hot-switching (`100 -> 50 -> 200 -> 1000 -> 50 µs`), FDD hot-switching (`100 -> 500 -> 100 µs`) and bounds checks, plus normal streaming after `och_hop_stop`.
- [`examples/sweep/hop_sweep.cpp`](../examples/sweep/hop_sweep.cpp) — a 70 MHz–6 GHz spectrum sweep with the hop engine, and the live web page that switches between hopping and LO retuning and hot-switches hop dwell/guard live; see [Sweep Waterfall: hardware hopping](sweep.md#hardware-hopping-mode).

## Measured results (2026-12-02)

Windows 11, USB 3.0, Zynq `SDK_CMD_1.3_20261202_HOP`, `OC_HOP_ENGINE_AXI` v1.1, CH32 bridge 1.0.1, `hop_benchmark` with PL SPI at 25 MHz (`spi_div = 4`), default 100 µs (FDD) / 50–1000 µs hot-switch, guard 20 µs.

| Check | Result |
|---|---|
| 16 RX + 16 TX frequencies, 433 MHz–5.8 GHz, 30.72 MSPS 2T2R, timed RX and TX streaming (100 µs) | 7,137 hops; SPI / radio underruns 0, RX / TX unlocks 0; first RX sample exactly at `t0`; RX discontinuities 0, overflows 0, TX underflows 0 |
| Calibration and table upload / reload from cached `raw[]` | 661 ms (initial cold) / 43 ms (cached) |
| 61.44 MSPS 1T1R · 40.96 MSPS RX2/TX1 · 30.72 MSPS RX1/TX2 · 20 MSPS 2R1T · 15.36 MSPS 1R2T · 30.72 MSPS 2T2R 8-bit | 2,122 / 2,029 / 2,015 / 2,131 / 2,178 / 2,145 hops; underruns 0, unlocks 0 in every case |
| Single-dir RX 61.44 MSPS live hot-switch (`100 -> 50 -> 200 -> 1000 -> 50 µs`, 20 µs guard) | 11,072 hops, 54,940,175 RX samples; sample-exact hop boundaries, RX discontinuities 0, overflows 0, underruns 0, unlocks 0 |
| FDD 30.72 MSPS 2T2R live hot-switch (`100 -> 500 -> 100 µs`) | 2,905 hops; SPI / radio underruns 0, RX / TX unlocks 0 |
| `hop_sweep`, 161 RX frequencies 88–5983 MHz, 61.44 MSPS (`--dwell-us 50 / 100 / 1000 --guard-us 20`) | 8.05 ms / 16.10 ms / 161.00 ms per full sweep; 32,217 / 16,111 / 808 hops; unlocks 0, underruns 0, RX gaps 0; calibration 192–195 ms |

## Notes

- Keep `spi_div = 4` (25 MHz). At `spi_div = 3` (33.3 MHz) the engine's SPI read-back test fails on this board (`hop_spi_test` reads `0x05` instead of the AD9361 product ID `0x0A`), so `och_hop_arm` refuses to start.
- The AD9361 selects the fastlock profile with `CTRL_IN[3:1]`, not `CTRL_IN[2:0]` as UG-570 suggests; the engine drives the pins accordingly. This matters only if you write your own FPGA logic.
- Calibration takes about 0.2 s for 16 to 161 entries. Applications that reuse a table should keep `rx_dict_out` / `tx_dict_out` and pass the records back (`has_raw = 1`).
- `och_close` stops hopping that is still running. If a process is killed while hopping, the engine keeps the SPI until the next `och_open`, which stops it before anything else.
- The AD9361 FIR is off by default since 0.9.0 (it is switched off when a handle first configures the device); `och_set_fir` / `och_set_fir_enabled` still enable it for that handle.
