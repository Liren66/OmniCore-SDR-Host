# Changelog

Features added in each release. For matching firmware versions see [Firmware Compatibility](docs/firmware-compatibility.md); for measured data see [Benchmarks](docs/benchmarks.md). The C ABI has been 1 throughout: new fields are always appended to the end of a struct or take over a previously reserved slot, and stay compatible with older callers through `struct_size`. New functions need a library that includes those exports.

## 1.1.3 (2026-12-29)

- **Automatic decimation/interpolation RX+TX FIR selection (`<= 61.44 MSPS`)**:
  - Added 4 symmetric linear-phase Kaiser low-pass FIR tiers in `src/core/auto_fir.hpp` and integrated automatic selection into `Device::apply_config()` (`src/core/configuration.cpp`, `rf.cpp`, `internal.hpp`) whenever firmware advertises `fir_upload=1` and `clock_config=1`:
    - `<= 20 MSPS`: 128 taps, `4×` (raises `ADC_CLK` / Σ-Δ OSR up to `32×`, also unlocks low rates down to `521 kSPS`; `rx_gain=-6 dB`, `tx_gain=0 dB`)
    - `20–40 MSPS`: 128 taps, `2×` (`OSR = 16×`)
    - `40–53.33 MSPS`: 96 taps, `2×` (`OSR = 12×`)
    - `53.33–61.44 MSPS`: 64 taps, `2×` (`OSR = 8×`)
    - `> 61.44 MSPS` overclock: FIR bypassed, preserving `v1.1.1` wideband BBF ordering (`rx/tx_rf_bandwidth=` before `clock_sample_rate=`).
  - Stages both RX and TX with `enabled=0` before issuing an atomic `fir_enable=1,1` and checks CRC32/metadata first to skip redundant uploads when the tier filter is already loaded.
  - Explicit `och_set_fir()` / `och_set_fir_enabled()` calls switch the handle to manual policy so subsequent `och_configure()` calls preserve user overrides (except when entering `> 61.44 MSPS` overclock).
- **Verification**:
  - `ctest` 13/13 PASS (including new `test_auto_fir_policy` in `tests/fake_link_test.cpp`).
  - Live hardware (`OMNICORE1972907D`, `LO=1500 MHz`, `Gain=0 dB`): low-gain spectral shoulder reduced from `+16.9 / +16.0 / +16.1 dB` to `+0.2 / +0.7 / +3.5 dB` at `20 / 30.72 / 50 MSPS` (RX unity gain delta `-0.10 .. -0.76 dB` vs FIR-off); `1.00 MSPS` verified flat (`+0.0 dB`).
  - `och selftest` PASS; `och bench` PASS (`30.72M 2T2R 12-bit 5s` `184.0/184.0 MB/s`, `122.88M 1R1T 8-bit 3s`, `61.44M 2T2R 8-bit 3s` `243.7/244.8 MB/s`, all `0` faults).

## 1.1.2 (2026-12-26)

- **Extended AD9361 internal LO range (`47 MHz – 6.2 GHz`)**:
  - Updated internal LO bounds across core configuration (`src/core/configuration.cpp`), readback validation (`src/core/rf.cpp`), hardware hopping (`src/core/hop.cpp`), CLI (`apps/och/commands.hpp`, `apps/och/main.cpp`), shared bindings mapping (`bindings/common/Mapping.hpp`, covering SoapySDR and MATLAB), and sweep examples (`examples/sweep/sweep.cpp`, `hop_sweep.cpp`).
  - External LO (`EXT_LO`) remains strictly guarded to `70 MHz – 4 GHz` per UG-570.
  - Pair with firmware **[v2026.12.26](https://github.com/Liren66/OmniCore-SDR-Firmware/releases/tag/v2026.12.26)** (includes RFPLL divider/LUT/gain-table/timeout-rollback fixes).
- **Verification**:
  - Added offline LO boundary unit tests in `bindings/common/tests/config_request_test.cpp` and `tests/fake_link_test.cpp` (`47 MHz` / `6200 MHz` accepted; `46.9 MHz` / `6200.1 MHz` rejected).
  - Live hardware verified on `OMNICORE1972907D`: `47 MHz` and `6200 MHz` clean lock (`0x247=0x02`, `0x287=0x02`), `46 MHz` / `6250 MHz` and `EXT_LO@47M` cleanly rejected, `och rx` (`10 MS/s`) and 2 s `och bench` (`122.88 MS/s 1R1T 8-bit`) at `47 MHz` (`244.01/243.89 MB/s`) and `6200 MHz` (`243.89/244.02 MB/s`) with 0 OVF/UDF/ERR, `och selftest` PASS.

## 1.1.1 (2026-12-25)

- **Preserve wideband analog BBF during 122.88 MSPS `1R1T` overclock**:
  - Updated `Device::apply_config()` (`src/core/configuration.cpp`) to send `rx_rf_bandwidth=` / `tx_rf_bandwidth=` **before** `clock_sample_rate=` when entering or staying above `61.44 MSPS`, preventing trailing bandwidth commands from overwriting the widened AD9361 analog BBF / TIA / TX secondary filter (works with both `v2026.12.25` and `v2026.12.25.1` firmware).
  - Added command ordering assertion in `tests/fake_link_test.cpp` (`ctest` 13/13 PASS) and live hardware register/PSD verification at `122.88 MSPS`.

## 1.1.0 (2026-12-25)

- **All-mode USB 3.0 8-bit IQ (`1R/1T/2R/2T/1T1R/2R1T/2T1R/2T2R`)**:
  - Relaxed 8-bit wire restriction across host core (`src/core/configuration.cpp`), CLI (`och bench --iq-bits 8` across all channel masks), MATLAB (`omnicore.Device` / `ConfigRequest`), and SoapySDR (`iq_bits=8` + native `CS8` format) when firmware reports `iq8_all_modes=1` (`CH32H417_IP 1.3 0x01030003`, `SDK_CMD_1.4_20261225_OC122_IQ8ALL`), with full backwards compatibility for legacy `iq8_2t2r=1` firmware (`scope=2tx2rx`).
- **AD9361 122.88 MSPS `1R1T` overclock (`> 61.44..122.88 MSPS`)**:
  - Added single-channel `1R1T` LVDS DDR overclock support across C/C++, CLI (`--sample-rate` up to `122.88M`), MATLAB (`SampleRate` up to `122.88e6`), and SoapySDR (`getSampleRateRange` up to `122.88e6`), gated by firmware capability `overclock_122m=1` (FIR bypassed, wideband BBF, hopping disabled).
  - Queries live board rate (`get_clock().rx_hz[5] > 61440000`) and drops rate before switching back to dual-channel `2R2T` (`<= 61.44 MSPS`).
- **Verification**:
  - Offline `ctest` 13/13 PASS, plus common & MATLAB `config_request_test` and `tx_convert_test`.
  - Live 16-mode USB 3.0 `och bench` (5 s each, Windows 11, `0x01030003`): 16/16 PASS with 0 overflows / 0 underflows / 0 errors, including `122.88 MSPS` 1R 12-bit (`367.71 MB/s`), 1T 12-bit (`367.69 MB/s`), and 1T1R 8-bit (`245.19 / 245.19 MB/s` full duplex).
  - Live `hw_timestamp_test` PASS at `30.72` and `61.44 MSPS`; `live_verify_all` SC8 BIST loopback PASS across `1T1R/2R1T/2T1R/2T2R` and `80/100/122.88 MSPS`; live MATLAB R2025a MEX suite PASS (`MATLAB_LIVE_VERIFY_ALL_PASS`).

## 1.0.4 (2026-12-13)

- **MATLAB `omnicore.findDevices()` firmware & link speed probing**:
  - `omnicore.findDevices()` now directly populates `Firmware` and `UsbSpeedMbps`: when a device is already open in the current MATLAB session it reuses cached session info via `Registry::find_info` with zero stream disruption; otherwise it performs a non-fatal read-only `och_open` / `och_get_info` / `och_close` probe (falling back silently to empty `''` / `0` if held by another process or in bootloader mode).
  - Added optional `'Probe', false` argument for fast USB descriptor enumeration without opening unopened devices.
- **Complete Chinese MATLAB documentation & bidirectional EN/ZH switcher**:
  - Updated `omnicore.doc` to auto-detect Chinese MATLAB UI locales (`'Language', 'auto'` default) and accept explicit `'zh'` / `'en'` arguments (`omnicore.doc('zh')`, `omnicore.doc('examples', 'zh')`, `omnicore.doc(..., 'Language', lang)`).
  - Added clickable `简体中文` / `English` breadcrumb switcher links across all 27 English and 27 Chinese MATLAB HTML reference pages, a full Simplified Chinese TOC tree in `bindings/matlab/doc/helptoc.xml`, and `bindings/matlab/README.zh-CN.md`.

## 1.0.3 (2026-12-07)

- **Symmetric round-half-to-even 8-bit TX IQ packing (`pack8_fc32`, `pack8_sc16`, `pack8_packed12`)**:
  - Replaced floor truncation (`>> 4` / `>> 8`) in `src/dsp/codec.cpp` with explicit round-half-to-even quantization and saturation to `[-128, 127]`, eliminating the fixed `-15/32 LSB` (`-45.7 dBFS`) DC / LO carrier leakage bias on 8-bit TX transmissions.
  - Added `codec_test` (`tests/codec_test.cpp`) verifying exact rounding, ties-to-even, saturation, NaN handling, and zero-DC symmetry across `fc32`, `sc16`, and `packed12`.
  - Pair with FPGA firmware **[v2026.12.07](https://github.com/Liren66/OmniCore-SDR-Firmware/releases/tag/v2026.12.07)** (`CH32H417_IP` rev16 `round12to8`) for symmetric zero-DC 8-bit full duplex on both RX and TX (`-46.4 dBFS -> -89.0 dBFS` verified on hardware at `44 MS/s` and `0` faults at `61.44 MS/s` 2T2R 8-bit).

## 1.0.2 (2026-12-03)

- **Framed RX ring block alignment (`Stream::ring_block_bytes`)**:
  - Subtract the 16-byte UHSIF frame header per 16 KiB device block (`16368` payload bytes per block, e.g. `196,416 B` instead of `196,608 B` for default transfers) so continuous RX streams publish 1:1 with every completed USB transfer and TX zero prefill aligns to exact frame blocks.
  - Eliminates the 1024-transfer sawtooth stall (~16.76 s periodic ~16 ms delivery pause / ~100.1% apparent rate drift in OnAir and other streaming clients at 4 MSPS) and cuts average RX buffering latency in half.
- **Multi-board sync & MATLAB packaging fixes** (already on `main` since `1.0.1`):
  - Route master `TRIG` through the `1:N` fanout buffer in both chain and common sync modes (`och sync`, examples, and wiring diagrams).
  - Package a single universal `OmniCoreSDR-1.0.2.mltbx` MATLAB Add-On installer covering Linux, macOS, and Windows.

## 1.0.1 (2026-12-03)

- **UHSIF `IDELAYE2` automatic training & RX PRBS-32 verification**:
  - Added C ABI `och_default_uhsif_train_args`, `och_uhsif_get_delay`, `och_uhsif_set_delay`, `och_uhsif_reset_delay`, `och_uhsif_train` (plus `och::device::uhsif_delay`, `set_uhsif_delay`, `reset_uhsif_delay`, `train_uhsif` in `och.hpp`) and CLI `och uhsif-train` (`--status`, `--per-bit`, `--center`, `--dry-run`, `--no-rx-check`, `--blocks`, `--verify-blocks`, `--rx-blocks`, `--set-tap`, `--reset`, `--json`).
  - Sweeps all 32 `IDELAYE2` taps (`0..31`) on the CH32H417 → FPGA TX path globally or per bit (`DATA[0..31]`), keeps the verified power-on default tap `24` unless margin degrades (overridable via `--center`), applies at runtime only without writing Flash, and optionally verifies the FPGA → CH32H417 RX path with hardware PRBS-32. Requires firmware capability `uhsif_train=1` (`CH32H417_IP` 1.3 `0x01030002`); older firmware returns `OCH_UNSUPPORTED`.
- **MATLAB Toolbox feature parity & Communications / LTE Toolbox examples** (see [MATLAB Toolbox](docs/matlab.md)):
  - Exposed full OCH C API parity in `+omnicore`: AD9361 hardware FIR & `.ftr` parser (`setFir`, `setFirEnabled`, `omnicore.readFtr`, `omnicore.quantizeFir`, `RxFirEnable`/`TxFirEnable`), 6-stage clock chain (`clock`), FPGA Fastlock frequency hopping (`hopPrepare`, `hopArm`, `hopStop`, `hopStatus`, `hopTiming`, `hopSetTiming`), multi-board synchronization & MCS (`omnicore.multiSync`, `syncStatus`, `setSync`, `syncTrigger`, `syncClear`, `mcsStep`), timed multi-burst `RxStream.command`, stream `stats` + USB framing options (`TransferBytes`, `UsbQueueDepth`), RX DC/IQ & LO/reference controls, ADF4002 `testReference`, `powerStatus`, raw SDK `command`, and CH32 bridge firmware utilities (`omnicore.firmwareQuery`, `firmwareReadImage`, `firmwareUpdate`, `firmwareEnterBootloader`, `firmwareStartApp`).
  - Added bilingual English & Chinese (`doc/zh-CN/`) MATLAB help documentation pages covering every function and topic.
  - Added 9 Zynq-Based Radio-style simulation + hardware examples in `bindings/matlab/examples/` (plus `CommExamplesTest`): `qpsk_transceiver.m`, `freq_offset_calibration.m`, `ofdm_transceiver.m`, `adsb_receiver.m`, `fir_filter_demo.m`, `hop_wideband_sweep.m`, `two_channel_doa.m`, `fhss_transceiver.m` (FHSS FDD hopping with cross-hop Viterbi FEC anti-jamming), and `lte_image_transceiver.m` (3GPP LTE downlink image transmission & Turbo decoding via LTE Toolbox).

## 0.9.1 (2026-12-02)

- Continuous timed RX streams (`OCH_RX_TIMED` with `num_samples == 0` and an explicit start time or `OCH_RX_NOW`) now honor `args.transfer_bytes` and `args.usb_queue_depth` instead of clamping to `16 KiB × 128` block transfers; finite timed bursts and command-driven RX streams retain `16 KiB` blocks. `hop_sweep` now uses `192 KiB` USB blocks, eliminating intermittent device-side `RX gaps` at 61.44 MSPS, preserves post-hot-switch resync epoch, and logs overflow causes.
- Added a Chinese live sweep web UI (`examples/sweep/sweep_live.zh-CN.html`), `--zh` / `--lang zh` flags and `/zh` / `/en` routes in `examples/sweep/sweep_live.py`, and a one-click language switch link in both pages.

## 0.9.0 (2026-12-02)

- Hardware frequency hopping: `och_hop_prepare`, `och_hop_arm`, `och_hop_set_timing`, `och_hop_get_timing`, `och_hop_plan_set_timing`, `och_hop_get_status`, `och_hop_stop` and the C++ `och::device::*` wrappers. The FPGA hop engine (`OC_HOP_ENGINE_AXI` v1.1) steps the RX and TX LOs on sample-exact boundaries over 70 MHz–6 GHz (100 µs–100 ms in dual-direction FDD, 50 µs–100 ms / up to 20,000 hops/s in single-direction TX/RX, default 100 µs dwell and 20 µs guard), with glitch-free live timing hot-switching without stopping streams. Requires firmware with `hop=1` (`SDK_CMD_1.3_20261202_HOP`). See [Hardware Frequency Hopping](docs/hopping.md).
- `examples/` is grouped by topic (`basic/`, `sweep/`, `hop/`, `sync/`, `fir/`, `soapy/`), with an index in `examples/README.md`. New `hop_sweep` sweeps 70 MHz–6 GHz with the hop engine (default 100 µs / 16.1 ms per sweep, configurable down to 50 µs); the live page `sweep_live.py` gains a **Hardware hopping** switch plus live dwell/guard hot-switching controls that run `sweep` or `hop_sweep` with the same settings and compare both sweep times. New `hop_benchmark` checks hopping on a board. See [Sweep Waterfall](docs/sweep.md).
- The AD9361 FIR is off by default: the first configuration of a handle switches it off (`fir_enable=0,0`), so an FIR left on by another program no longer filters the signal or limits the sample rate. `och_set_fir` / `och_set_fir_enabled` still enable it.
- Windows: `och_poll_event` with a zero timeout returned only after about 15 ms (one timer tick) when no event was queued. It now returns at once; `sweep` takes 0.67 s per full sweep instead of 3.1 s.

## 0.8.1 (2026-11-30)

- With several boards connected, `och info` without `--serial` reads every board in turn instead of failing; `--json` then prints an array. Output for one board, or with `--serial`, is unchanged.
- Board-selection errors list the connected serials, and a mistyped serial reports `no device with serial X` instead of "device not found". This applies to the C API, SoapySDR and MATLAB too. The CLI adds a hint with the command to run next (`hint` in `--json` errors). See [Troubleshooting](docs/troubleshooting.md).

## 0.8.0 (2026-11-13)

- SoapySDR plugin (`bindings/soapy`, driver name `omnicore`): usable directly from GNU Radio, SDR++, SDRangel, and SoapySDR Python / C++. Source builds only. See [SoapySDR Plugin](docs/soapy.md).
- MATLAB toolbox (`bindings/matlab`): `omnicore.Device`, `RxStream` / `TxStream`, `Receiver` / `Transmitter` System objects, and Simulink; one zip per platform, optionally installed by the Windows installer. See [MATLAB Toolbox](docs/matlab.md).
- Both share the parameter mapping and streaming logic in `bindings/common/` and only call the public C interface (enforced by the `bindings_use_public_api` test).

## 0.7.2 (2026-11-11)

- macOS 12+ support (universal binary, libusb statically linked); Linux and macOS share `src/transport/posix`.
- Core refactor: the transport layer is abstracted as `src/transport/link.hpp` (the `core_is_portable` test ensures the core has no platform code), and FakeLink offline tests were added.
- CI and release pipelines (Windows installer, Linux / macOS archives).

## 0.7.1 (2026-11-08)

- With bridge firmware 1.0.1, `och info` / `och power` read the USB-C state live every time (sending `typec?` on EP3 OUT).

## 0.7.0 (2026-11-07)

- Multi-board sync: `och sync` and `och_multi_sync()`, using a daisy chain or a common 10 MHz + PPS, with lock checks, AD9361 MCS, and loading a common time. Requires firmware with `sync=1`. See [Multi-Board Sync](docs/multi-board-sync.md).

## 0.6.2 (2026-11-07)

- `och info` shows the OmniCore SDR wordmark again; the README now uses real terminal screenshots.

## 0.6.1 (2026-11-07)

- `count` appended to the end of `och_event`: when the firmware merges underflow / GAP events during overload, one record stands for several device events.

## 0.6.0 (2026-11-07)

- Framed USB transport becomes the only format: every 16 KiB block carries a 16-byte header and a 64-bit sample time, and the number of samples lost to an overflow is derived exactly from the timestamp gap. Requires FPGA `CH32H417_IP` 1.3; older firmware can only use 0.5.x.
- Hardware timestamps, PPS time alignment, timed RX, timed TX bursts, and events stamped with sample time. See [Hardware Timestamps](docs/timestamps.md).

## 0.5.0 (2026-11-03)

- `och firmware` updates the CH32 bridge firmware over USB (requires bridge firmware 1.0.0+). See [Bridge Firmware Update](docs/firmware-update.md).

## 0.4.x (2026-10)

- 0.4.8: with PPS only, the CH32 PA4 DAC disciplines the 40 MHz oscillator (`clock.vcxo-status`). See [PPS](docs/pps.md).
- 0.4.7: RX RSSI query and on/off switch (`och rssi`); control UART raised to 3.125 MBd.
- 0.4.6: fast tuning: changing only the LO, RX gain, or TX attenuation no longer pauses the stream.
- 0.4.5: license set to GPL-3.0-or-later.
- 0.4.4: Linux libusb backend; sample rates the BBPLL cannot hit exactly are replaced by the nearest whole-Hz rate.
- 0.4.3: measured USB2 settings and CLI reference values.
- 0.4.2: layered terminal output; USB 2.0 High-Speed support.
- 0.4.0: optional 8-bit USB IQ for 2TX2RX. See [8-bit USB IQ](docs/iq8.md).

## 0.3.x

- 0.3.6: compatible with firmware using either of the two RGB default brightness levels (15% / 25%).
- 0.3.5: RGB status LED, temperature-controlled fan, and Zynq temperature. See [Board Control](docs/board-control.md).
- 0.3.4: PPS frequency measurement shown as a ±1 ppm LOCK.
- 0.3.3: PPS frequency monitoring.
- 0.3.2: ADF4002 external 10 MHz reference and independent external LO for RX / TX. See [Reference Clock and External LO](docs/reference-lo.md).
- 0.3.1: switches for RX DC and IQ tracking correction.
- 0.3: runtime reconfiguration: device-coordinated pause, apply, and resume, with stream handles kept valid.

## 0.2.x

- 0.2.1: USB-C power snapshot at startup (`och power`).
- 0.2: AD9361 hardware FIR loading and enable/disable, six-stage clock chain configuration. See [FIR and Clocks](docs/fir.md).
