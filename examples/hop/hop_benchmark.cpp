// SPDX-License-Identifier: GPL-3.0-or-later
// Live hardware verification & benchmark for 10,000 hops/s (100 us/hop)
// ultra-wideband FDD synchronous frequency hopping on OmniCore-SDR.
#include <omnicore/och.hpp>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <iomanip>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
    struct RateMaskCase {
        uint32_t sample_rate;
        uint32_t rx_mask;
        uint32_t tx_mask;
        uint32_t iq_bits;
        const char *label;
    };

    void check_spi_test(och::device &dev, uint32_t div) {
        const std::string reply = dev.command("hop_spi_test? " + std::to_string(div));
        std::cout << "  " << reply;
        if (reply.find("ok=1") == std::string::npos || reply.find("0x0a") == std::string::npos)
            throw std::runtime_error("PL SPI read test failed for div=" + std::to_string(div));
    }

    std::vector<och_hop_channel> build_uwb_rx_channels() {
        const uint64_t freqs[16] = {
                433000000ULL,  750000000ULL,  915000000ULL,  1280000000ULL,
                1450000000ULL, 1800000000ULL, 2150000000ULL, 2450000000ULL,
                2800000000ULL, 3300000000ULL, 3600000000ULL, 4100000000ULL,
                4500000000ULL, 5150000000ULL, 5500000000ULL, 5800000000ULL,
        };
        const double gains[16] = {20, 24, 28, 30, 32, 34, 36, 38, 40, 36, 34, 30, 28, 26, 24, 22};
        std::vector<och_hop_channel> ch(16);
        for (size_t i = 0; i < 16; ++i) {
            ch[i] = {};
            ch[i].struct_size = sizeof(och_hop_channel);
            ch[i].frequency_hz = freqs[i];
            ch[i].gain_or_atten_db = gains[i];
        }
        return ch;
    }

    std::vector<och_hop_channel> build_uwb_tx_channels() {
        const uint64_t freqs[16] = {
                5750000000ULL, 5400000000ULL, 4900000000ULL, 4300000000ULL,
                3900000000ULL, 3450000000ULL, 3100000000ULL, 2600000000ULL,
                2300000000ULL, 1950000000ULL, 1600000000ULL, 1350000000ULL,
                1090000000ULL, 868000000ULL,  650000000ULL,  450000000ULL,
        };
        const double attens[16] = {10.0, 12.5, 15.0, 10.0, 10.5, 11.25, 14.0, 10.0,
                                   12.0, 15.0, 10.0, 13.75, 10.0, 12.0, 10.0, 11.0};
        std::vector<och_hop_channel> ch(16);
        for (size_t i = 0; i < 16; ++i) {
            ch[i] = {};
            ch[i].struct_size = sizeof(och_hop_channel);
            ch[i].frequency_hz = freqs[i];
            ch[i].gain_or_atten_db = attens[i];
        }
        return ch;
    }

    std::vector<och_hop_step> build_fdd_steps(size_t step_count, size_t n_rx, size_t n_tx) {
        std::vector<och_hop_step> steps(step_count);
        for (size_t i = 0; i < step_count; ++i) {
            steps[i] = {};
            steps[i].rx_id = static_cast<uint16_t>((i * 5) % n_rx);
            steps[i].tx_id = static_cast<uint16_t>((i * 7 + 3) % n_tx);
        }
        return steps;
    }

    void run_fdd_10k_with_streams(och::device &dev, uint32_t spi_div, std::vector<och_hop_channel> &rx_cache,
                                  std::vector<och_hop_channel> &tx_cache) {
        std::cout << "\n[2] 16-freq UWB FDD 10,000 hops/s (433 MHz..5.8 GHz) + timed RX/TX USB3 streaming (spi_div="
                  << spi_div << ")\n";
        auto cfg = och::default_config();
        cfg.sample_rate = 30720000;
        cfg.rx_mask = 3;
        cfg.tx_mask = 3;
        cfg.rx_agc = 0;
        cfg.rx_gain[0] = cfg.rx_gain[1] = 30;
        cfg.tx_attenuation[0] = cfg.tx_attenuation[1] = 10;
        dev.configure(cfg);

        const uint32_t rate = dev.config().sample_rate;
        const uint32_t dwell_ticks = rate / 10000u;              // 3072 ticks = 100.0 us
        const uint32_t guard_ticks = (rate * 25ULL) / 1000000ULL; // 768 ticks = 25.0 us

        auto rx_ch = build_uwb_rx_channels();
        auto tx_ch = build_uwb_tx_channels();
        auto steps = build_fdd_steps(64, rx_ch.size(), tx_ch.size());

        auto plan = och::default_hop_plan();
        plan.rx_channels = rx_ch.data();
        plan.rx_channel_count = rx_ch.size();
        plan.tx_channels = tx_ch.data();
        plan.tx_channel_count = tx_ch.size();
        plan.steps = steps.data();
        plan.step_count = steps.size();
        plan.default_dwell_ticks = dwell_ticks;
        plan.guard_ticks = guard_ticks;
        plan.spi_div = spi_div;

        rx_cache.resize(rx_ch.size());
        tx_cache.resize(tx_ch.size());
        const auto t_cal0 = std::chrono::steady_clock::now();
        dev.hop_prepare(plan, rx_cache.data(), tx_cache.data());
        const auto cal_ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t_cal0).count();
        std::cout << "  Calibration + BRAM upload took " << cal_ms << " ms\n";

        och::check(och_set_time(dev.native_handle(), 0, 0));
        och_time_status ts{};
        ts.struct_size = sizeof(ts);
        och::check(och_get_time(dev.native_handle(), &ts));
        if (!ts.capable || !ts.valid) throw std::runtime_error("HW time base not valid");
        const uint64_t t_start = ts.now + rate / 2; // 500 ms in the future

        // Timed RX stream
        auto rx_args = och::stream_args(OCH_RX);
        rx_args.format = OCH_SC16;
        rx_args.transfer_bytes = 16384; // 1 block for crisp timed boundary
        rx_args.start_flags = OCH_RX_TIMED;
        rx_args.num_samples = 0; // continuous
        rx_args.start_time_lo = static_cast<uint32_t>(t_start & 0xFFFFFFFFULL);
        rx_args.start_time_hi = static_cast<uint32_t>(t_start >> 32);
        och::stream rx(dev, rx_args);

        // Timed TX stream
        auto tx_args = och::stream_args(OCH_TX);
        tx_args.format = OCH_SC16;
        och::stream tx(dev, tx_args);

        const size_t tx_chunk = 4096 * 2 * 2; // 4096 frames * 2 ch * 2 int16
        std::vector<int16_t> tx_buf(tx_chunk, 0);
        for (size_t i = 0; i < 4096; ++i) {
            const double ph = 2.0 * 3.14159265358979323846 * static_cast<double>(i) / 32.0;
            const auto iv = static_cast<int16_t>(std::lround(std::cos(ph) * 8000.0));
            const auto qv = static_cast<int16_t>(std::lround(std::sin(ph) * 8000.0));
            tx_buf[i * 4 + 0] = iv;
            tx_buf[i * 4 + 1] = qv;
            tx_buf[i * 4 + 2] = iv;
            tx_buf[i * 4 + 3] = qv;
        }
        // Prefill > 1 full TX transfer (196608 B = 32768 samples @ 2ch 12-bit)
        for (int b = 0; b < 16; ++b) {
            och_tx_metadata tm{};
            tm.struct_size = sizeof(tm);
            if (b == 0) {
                tm.flags = OCH_TX_HAS_TIME | OCH_TX_START_OF_BURST;
                tm.time_ticks = t_start;
            }
            size_t acc = 0;
            och::check(och_send_burst(tx.native_handle(), tx_buf.data(), 4096, &tm, &acc, 1000));
        }

        // Arm hop engine on exact same t_start sample tick BEFORE starting streams
        dev.hop_arm(t_start);

        rx.start();
        tx.start();

        std::atomic<bool> stop_tx{false};
        std::exception_ptr tx_err;
        std::thread tx_thr([&] {
            try {
                while (!stop_tx) {
                    size_t acc = 0;
                    const int rc = tx.send(tx_buf.data(), 4096, acc, 100);
                    if (rc != OCH_TIMEOUT) och::check(rc);
                }
            } catch (...) {
                tx_err = std::current_exception();
                stop_tx = true;
            }
        });

        std::vector<int16_t> rx_buf(32768 * 2 * 2);
        bool got_first = false;
        uint64_t first_rx_time = 0, expected_next_time = 0, rx_total = 0;
        uint64_t rx_discont = 0;
        const auto run_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(1100);
        while (std::chrono::steady_clock::now() < run_until) {
            size_t got = 0;
            och_metadata meta{};
            const int rc = rx.recv(rx_buf.data(), 32768, got, meta, 100);
            if (rc == OCH_TIMEOUT) continue;
            och::check(rc);
            if (!got_first) {
                got_first = true;
                first_rx_time = meta.time_ticks;
                expected_next_time = meta.time_ticks + got;
            } else {
                if ((meta.flags & OCH_META_DISCONTINUITY) || meta.time_ticks != expected_next_time) ++rx_discont;
                expected_next_time = meta.time_ticks + got;
            }
            rx_total += got;
        }

        stop_tx = true;
        tx_thr.join();
        const auto mid_st = dev.hop_status();
        const auto fin = dev.hop_stop();
        tx.stop();
        rx.stop();
        if (tx_err) std::rethrow_exception(tx_err);

        const auto rx_st = rx.stats();
        const auto tx_st = tx.stats();
        std::cout << "  mid: running=" << mid_st.running << " hops=" << mid_st.completed_hops
                  << " rx_lock=" << mid_st.rx_lock << " tx_lock=" << mid_st.tx_lock << '\n';
        std::cout << "  stop: completed_hops=" << fin.completed_hops << " spi_underruns=" << fin.spi_underruns
                  << " radio_underruns=" << fin.radio_underruns << " rx_unlocks=" << fin.rx_unlocks
                  << " tx_unlocks=" << fin.tx_unlocks << " max_rx_lock=" << (fin.max_rx_lock_10ns * 0.01) << " us"
                  << " max_tx_lock=" << (fin.max_tx_lock_10ns * 0.01) << " us\n";
        std::cout << "  stream: first_rx_time=" << first_rx_time << " (t_start=" << t_start
                  << ", delta=" << static_cast<int64_t>(first_rx_time - t_start) << "), rx_total=" << rx_total
                  << ", rx_discont=" << rx_discont << ", rx_ovf=" << rx_st.device_overflows
                  << ", tx_udf=" << tx_st.device_underflows << '\n';

        if (!got_first || first_rx_time != t_start)
            throw std::runtime_error("Timed RX did not start on exact hop t_start boundary");
        if (fin.completed_hops < 4000) throw std::runtime_error("Too few hops executed in 550 ms window");
        if (fin.spi_underruns != 0 || fin.radio_underruns != 0)
            throw std::runtime_error("Hop engine reported underruns!");
        if (fin.rx_unlocks != 0 || fin.tx_unlocks != 0)
            throw std::runtime_error("RFPLL unlock detected during hopping!");
        if (rx_discont != 0 || rx_st.device_overflows != 0)
            throw std::runtime_error("RX discontinuity/overflow during simultaneous hopping + streaming");
    }

    void run_cached_fast_reload(och::device &dev, uint32_t spi_div, const std::vector<och_hop_channel> &rx_cache,
                                const std::vector<och_hop_channel> &tx_cache) {
        std::cout << "\n[3] Cached raw dictionary reload + spi_div=" << spi_div << " ("
                  << std::fixed << std::setprecision(2) << (100.0 / spi_div) << " MHz PL SPI)\n";
        auto steps = build_fdd_steps(64, rx_cache.size(), tx_cache.size());
        const uint32_t rate = dev.config().sample_rate;
        auto plan = och::default_hop_plan();
        plan.rx_channels = rx_cache.data();
        plan.rx_channel_count = rx_cache.size();
        plan.tx_channels = tx_cache.data();
        plan.tx_channel_count = tx_cache.size();
        plan.steps = steps.data();
        plan.step_count = steps.size();
        plan.default_dwell_ticks = rate / 10000u;
        plan.guard_ticks = (rate * 25ULL) / 1000000ULL;
        plan.flags = OCH_HOP_LOOP | OCH_HOP_TRIM_GHZ | OCH_HOP_BLANK_TX | OCH_HOP_LOCK_MON | OCH_HOP_ARM_NOW |
                     OCH_HOP_RX_EN | OCH_HOP_TX_EN;
        plan.spi_div = spi_div;

        const auto t0 = std::chrono::steady_clock::now();
        dev.hop_prepare(plan);
        const auto reload_ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        std::cout << "  Cached BRAM reload took " << reload_ms << " ms\n";

        dev.hop_arm(0);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const auto fin = dev.hop_stop();
        std::cout << "  completed_hops=" << fin.completed_hops << " spi_underruns=" << fin.spi_underruns
                  << " radio_underruns=" << fin.radio_underruns << " rx_unlocks=" << fin.rx_unlocks
                  << " tx_unlocks=" << fin.tx_unlocks << " max_rx_lock=" << (fin.max_rx_lock_10ns * 0.01) << " us"
                  << " max_tx_lock=" << (fin.max_tx_lock_10ns * 0.01) << " us\n";
        if (fin.completed_hops < 2500 || fin.spi_underruns != 0 || fin.radio_underruns != 0 ||
            fin.rx_unlocks != 0 || fin.tx_unlocks != 0)
            throw std::runtime_error("Cached reload test failed at spi_div=" + std::to_string(spi_div));
    }

    void run_variable_rate_mask_matrix(och::device &dev) {
        std::cout << "\n[4] Variable sample rates & arbitrary channel masks at 10,000 hops/s (100 us/hop)\n";
        const std::vector<RateMaskCase> cases = {
                {61440000, 1, 1, 12, "61.44 MS/s 1T1R (RX1/TX1, 12b)"},
                {40960000, 2, 1, 12, "40.96 MS/s 1T1R (RX2/TX1, 12b)"},
                {30720000, 1, 2, 12, "30.72 MS/s 1T1R (RX1/TX2, 12b)"},
                {20000000, 3, 1, 12, "20.00 MS/s 2R1T (RX12/TX1, 12b)"},
                {15360000, 2, 3, 12, "15.36 MS/s 1R2T (RX2/TX12, 12b)"},
                {30720000, 3, 3, 8,  "30.72 MS/s 2R2T (IQ8 8-bit)"},
        };

        auto rx_ch = build_uwb_rx_channels();
        auto tx_ch = build_uwb_tx_channels();
        rx_ch.resize(8);
        tx_ch.resize(8);
        auto steps = build_fdd_steps(32, rx_ch.size(), tx_ch.size());

        for (const auto &c: cases) {
            auto cfg = och::default_config();
            cfg.sample_rate = c.sample_rate;
            cfg.rx_mask = c.rx_mask;
            cfg.tx_mask = c.tx_mask;
            cfg.usb_iq_bits = c.iq_bits;
            cfg.rx_agc = 0;
            cfg.rx_gain[0] = cfg.rx_gain[1] = 30;
            cfg.tx_attenuation[0] = cfg.tx_attenuation[1] = 10;
            dev.configure(cfg);

            const auto applied = dev.config();
            const uint32_t dwell = applied.sample_rate / 10000u;
            const uint32_t guard = (applied.sample_rate * 25ULL) / 1000000ULL;

            auto plan = och::default_hop_plan();
            plan.rx_channels = rx_ch.data();
            plan.rx_channel_count = rx_ch.size();
            plan.tx_channels = tx_ch.data();
            plan.tx_channel_count = tx_ch.size();
            plan.steps = steps.data();
            plan.step_count = steps.size();
            plan.default_dwell_ticks = dwell;
            plan.guard_ticks = guard;
            plan.flags = OCH_HOP_LOOP | OCH_HOP_TRIM_GHZ | OCH_HOP_BLANK_TX | OCH_HOP_LOCK_MON | OCH_HOP_ARM_NOW |
                         OCH_HOP_RX_EN | OCH_HOP_TX_EN;
            plan.spi_div = 4;

            dev.hop_prepare(plan);
            dev.hop_arm(0);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            const auto fin = dev.hop_stop();
            std::cout << "  " << c.label << " (applied=" << applied.sample_rate << ", dwell=" << dwell
                      << "): hops=" << fin.completed_hops << " underruns=" << (fin.spi_underruns + fin.radio_underruns)
                      << " unlocks=" << (fin.rx_unlocks + fin.tx_unlocks)
                      << " max_rx=" << (fin.max_rx_lock_10ns * 0.01) << " us"
                      << " max_tx=" << (fin.max_tx_lock_10ns * 0.01) << " us\n";
            if (fin.completed_hops < 1500 || fin.spi_underruns != 0 || fin.radio_underruns != 0 ||
                fin.rx_unlocks != 0 || fin.tx_unlocks != 0)
                throw std::runtime_error(std::string("Matrix case failed: ") + c.label);
        }
    }

    void run_ota_rf_verification(och::device &dev, bool diag_mode = false) {
        std::cout << "\n[5] 4-Antenna OTA 10,000 hops/s UWB FDD RF Tone & Isolation Check (433 MHz..5.50 GHz)\n";
        auto cfg = och::default_config();
        cfg.sample_rate = 30720000;
        cfg.rx_mask = 3;
        cfg.tx_mask = 3;
        cfg.usb_iq_bits = 12;
        cfg.rx_agc = 0;
        cfg.rx_gain[0] = cfg.rx_gain[1] = 48;
        cfg.tx_attenuation[0] = cfg.tx_attenuation[1] = 0;
        dev.configure(cfg);

        const uint32_t rate = dev.config().sample_rate;
        const uint32_t dwell = rate / 10000u;              // 3072 samples = 100 us
        const uint32_t guard = (rate * 25ULL) / 1000000ULL; // 768 samples = 25 us

        // 8 ultra-wideband frequencies spanning 433 MHz..5.50 GHz (avoids busy 5.75 GHz ambient Wi-Fi bursts)
        const uint64_t ota_freqs[8] = {
                433000000ULL,  915000000ULL,  1450000000ULL, 2150000000ULL,
                2450000000ULL, 3600000000ULL, 4900000000ULL, 5500000000ULL,
        };
        std::vector<och_hop_channel> rx_ch(8), tx_ch(8);
        for (size_t i = 0; i < 8; ++i) {
            rx_ch[i] = {};
            rx_ch[i].struct_size = sizeof(och_hop_channel);
            rx_ch[i].frequency_hz = ota_freqs[i];
            rx_ch[i].gain_or_atten_db = 48.0;
            tx_ch[i] = {};
            tx_ch[i].struct_size = sizeof(och_hop_channel);
            tx_ch[i].frequency_hz = ota_freqs[i];
            tx_ch[i].gain_or_atten_db = 0.0;
        }
        // Even steps: f_TX == f_RX (OTA loopback at each band); Odd steps: separated by >= 1.1 GHz (FDD isolation)
        std::vector<och_hop_step> steps(16);
        for (size_t m = 0; m < 8; ++m) {
            steps[2 * m] = {static_cast<uint16_t>(m), static_cast<uint16_t>(m), 0, 0, {0, 0, 0}};
            steps[2 * m + 1] = {static_cast<uint16_t>(m), static_cast<uint16_t>((m + 4) % 8), 0, 0, {0, 0, 0}};
        }

        auto plan = och::default_hop_plan();
        plan.rx_channels = rx_ch.data();
        plan.rx_channel_count = rx_ch.size();
        plan.tx_channels = tx_ch.data();
        plan.tx_channel_count = tx_ch.size();
        plan.steps = steps.data();
        plan.step_count = steps.size();
        plan.default_dwell_ticks = dwell;
        plan.guard_ticks = guard;
        plan.spi_div = 4;
        dev.hop_prepare(plan);

        och::check(och_set_time(dev.native_handle(), 0, 0));
        och_time_status ts{};
        ts.struct_size = sizeof(ts);
        och::check(och_get_time(dev.native_handle(), &ts));
        const uint64_t t_start = ts.now + rate / 2;

        constexpr size_t n_hops = 64;
        const uint32_t total_capture = static_cast<uint32_t>(n_hops * dwell);

        auto rx_args = och::stream_args(OCH_RX);
        rx_args.format = OCH_SC16;
        rx_args.transfer_bytes = 16384;
        rx_args.start_flags = OCH_RX_TIMED;
        rx_args.num_samples = total_capture;
        rx_args.start_time_lo = static_cast<uint32_t>(t_start & 0xFFFFFFFFULL);
        rx_args.start_time_hi = static_cast<uint32_t>(t_start >> 32);
        och::stream rx(dev, rx_args);

        auto tx_args = och::stream_args(OCH_TX);
        tx_args.format = OCH_SC16;
        och::stream tx(dev, tx_args);

        // Phase-continuous +2.048 MHz (fs/15) baseband CW on both TX1 & TX2
        constexpr size_t tx_frames = 4095; // divisible by 15
        std::vector<int16_t> tx_buf(tx_frames * 4);
        for (size_t i = 0; i < tx_frames; ++i) {
            const double ph = 2.0 * 3.14159265358979323846 * static_cast<double>(i) / 15.0;
            const auto iv = static_cast<int16_t>(std::lround(std::cos(ph) * 18000.0));
            const auto qv = static_cast<int16_t>(std::lround(std::sin(ph) * 18000.0));
            tx_buf[i * 4 + 0] = iv;
            tx_buf[i * 4 + 1] = qv;
            tx_buf[i * 4 + 2] = iv;
            tx_buf[i * 4 + 3] = qv;
        }
        // Prefill > 1 full TX transfer (196608 B = 32768 samples @ 2ch 12-bit)
        for (int b = 0; b < 16; ++b) {
            och_tx_metadata tm{};
            tm.struct_size = sizeof(tm);
            if (b == 0) {
                tm.flags = OCH_TX_HAS_TIME | OCH_TX_START_OF_BURST;
                tm.time_ticks = t_start;
            }
            size_t acc = 0;
            och::check(och_send_burst(tx.native_handle(), tx_buf.data(), tx_frames, &tm, &acc, 1000));
        }

        dev.hop_arm(t_start);
        rx.start();
        tx.start();

        std::atomic<bool> stop_tx{false};
        std::thread tx_thr([&] {
            size_t off = 0;
            while (!stop_tx) {
                size_t acc = 0;
                const int rc = tx.send(tx_buf.data() + off * 4, tx_frames - off, acc, 50);
                off = (off + acc) % tx_frames;
                if (rc != OCH_TIMEOUT && rc != OCH_OK) break;
            }
        });

        std::vector<int16_t> cap;
        cap.reserve(total_capture * 4);
        std::vector<int16_t> tmp(16384 * 4);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (cap.size() / 4 < total_capture && std::chrono::steady_clock::now() < deadline) {
            size_t got = 0;
            och_metadata meta{};
            const int rc = rx.recv(tmp.data(), 16384, got, meta, 100);
            if (rc == OCH_TIMEOUT) continue;
            och::check(rc);
            cap.insert(cap.end(), tmp.begin(), tmp.begin() + static_cast<std::ptrdiff_t>(got * 4));
            if (meta.flags & OCH_META_END_OF_BURST) break;
        }

        stop_tx = true;
        tx_thr.join();
        const auto fin = dev.hop_stop();
        tx.stop();
        rx.stop();

        if (cap.size() / 4 < total_capture)
            throw std::runtime_error("OTA capture incomplete: got " + std::to_string(cap.size() / 4));
        std::cout << "  OTA hop stats: hops=" << fin.completed_hops << " spi_udf=" << fin.spi_underruns
                  << " radio_udf=" << fin.radio_underruns << " rx_unlocks=" << fin.rx_unlocks
                  << " tx_unlocks=" << fin.tx_unlocks << " max_rx_lock=" << (fin.max_rx_lock_10ns * 0.01)
                  << " us max_tx_lock=" << (fin.max_tx_lock_10ns * 0.01) << " us\n";
        if (!diag_mode && (fin.spi_underruns || fin.radio_underruns || fin.rx_unlocks || fin.tx_unlocks))
            throw std::runtime_error("OTA capture reported hop underrun/unlock");

        // Coherent DFT over post-guard window [900..2895) (1995 samples = 133 * 15):
        // Compare exact +2.048 MHz (bin 133) tone power vs adjacent orthogonal guard bins (bins 113 and 153 = +/-308 kHz)
        // AND compare matched (f_TX == f_RX) vs FDD-split (f_TX != f_RX) at identical f_RX.
        constexpr size_t win_off = 900;
        constexpr size_t win_len = 1995;
        auto dft_mag_sq = [&](size_t hop_idx, int ch_idx, double freq_ratio) -> double {
            double re = 0.0, im = 0.0;
            const size_t base = hop_idx * dwell + win_off;
            for (size_t n = 0; n < win_len; ++n) {
                const double i_v = static_cast<double>(cap[(base + n) * 4 + ch_idx * 2 + 0]);
                const double q_v = static_cast<double>(cap[(base + n) * 4 + ch_idx * 2 + 1]);
                const double ph = -2.0 * 3.14159265358979323846 * freq_ratio * static_cast<double>(n);
                const double c = std::cos(ph), s = std::sin(ph);
                re += i_v * c - q_v * s;
                im += i_v * s + q_v * c;
            }
            return (re * re + im * im) / (static_cast<double>(win_len) * static_cast<double>(win_len));
        };

        double min_isolation_db = 1e9;
        double match_sum = 0.0, mismatch_sum = 0.0;
        double match_pwr_db[8][2]{}, split_pwr_db[8][2]{};
        int match_cnt = 0, mismatch_cnt = 0;
        for (size_t s = 0; s < 16; ++s) {
            double pwr[2]{}, ref[2]{};
            int peak[2]{};
            for (size_t rep = 0; rep < 4; ++rep) {
                const size_t h = rep * 16 + s;
                const size_t base = h * dwell + win_off;
                for (size_t n = 0; n < win_len; ++n) {
                    for (int c = 0; c < 2; ++c) {
                        peak[c] = std::max(peak[c], std::abs(static_cast<int>(cap[(base + n) * 4 + c * 2 + 0])));
                        peak[c] = std::max(peak[c], std::abs(static_cast<int>(cap[(base + n) * 4 + c * 2 + 1])));
                    }
                }
                for (int c = 0; c < 2; ++c) {
                    pwr[c] += dft_mag_sq(h, c, 133.0 / 1995.0);
                    ref[c] += 0.5 * (dft_mag_sq(h, c, 113.0 / 1995.0) + dft_mag_sq(h, c, 153.0 / 1995.0));
                }
            }
            const double p_db0 = 10.0 * std::log10(pwr[0] + 1e-6);
            const double p_db1 = 10.0 * std::log10(pwr[1] + 1e-6);
            const double snr0 = 10.0 * std::log10((pwr[0] + 1e-6) / (ref[0] + 1e-6));
            const double snr1 = 10.0 * std::log10((pwr[1] + 1e-6) / (ref[1] + 1e-6));
            const bool is_match = (steps[s].rx_id == steps[s].tx_id);
            const size_t rx_id = steps[s].rx_id;
            if (is_match) {
                match_pwr_db[rx_id][0] = p_db0;
                match_pwr_db[rx_id][1] = p_db1;
            } else {
                split_pwr_db[rx_id][0] = p_db0;
                split_pwr_db[rx_id][1] = p_db1;
            }
            std::cout << "  step " << std::setw(2) << s << " RX=" << std::setw(4)
                      << (ota_freqs[rx_id] / 1000000ULL) << " MHz TX=" << std::setw(4)
                      << (ota_freqs[steps[s].tx_id] / 1000000ULL) << " MHz [" << (is_match ? "OTA_MATCH" : "FDD_SPLIT")
                      << "] RX1=" << std::fixed << std::setprecision(1) << std::setw(5) << snr0
                      << "dB(" << std::setw(5) << p_db0 << ",pk=" << std::setw(5) << peak[0] << ") "
                      << "RX2=" << std::setw(5) << snr1
                      << "dB(" << std::setw(5) << p_db1 << ",pk=" << std::setw(5) << peak[1] << ")\n";
            const double avg = 0.5 * (snr0 + snr1);
            if (is_match) {
                match_sum += avg;
                ++match_cnt;
            } else {
                mismatch_sum += avg;
                ++mismatch_cnt;
            }
        }
        double mean_iso = 0.0;
        for (size_t m = 0; m < 8; ++m) {
            const double iso0 = match_pwr_db[m][0] - split_pwr_db[m][0];
            const double iso1 = match_pwr_db[m][1] - split_pwr_db[m][1];
            const double best_ch_iso = std::max(iso0, iso1);
            min_isolation_db = std::min(min_isolation_db, best_ch_iso);
            mean_iso += 0.5 * (iso0 + iso1);
            std::cout << "  band " << std::setw(4) << (ota_freqs[m] / 1000000ULL)
                      << " MHz OTA_on/FDD_off delta: RX1=" << std::setw(5) << iso0 << " dB, RX2=" << std::setw(5)
                      << iso1 << " dB\n";
        }
        mean_iso /= 8.0;
        const double mean_match = match_sum / match_cnt;
        const double mean_mismatch = mismatch_sum / mismatch_cnt;
        std::cout << "  OTA summary: mean_matched_SNR=" << mean_match << " dB, mean_FDD_split_SNR=" << mean_mismatch
                  << " dB, min_band_FDD_delta=" << min_isolation_db << " dB, mean_FDD_delta=" << mean_iso << " dB\n";
        if (!diag_mode && (min_isolation_db < 8.0 || mean_match < 12.0 || (mean_match - mean_mismatch) < 12.0))
            throw std::runtime_error("4-Antenna OTA UWB 10k hops/s RF tone verification did not meet SNR/isolation margin");
    }

    void run_diagnostics(och::device &dev, uint32_t spi_div) {
        std::cout << "\n=== DIAGNOSTIC MODE ===\n";
        auto cfg = och::default_config();
        cfg.sample_rate = 30720000;
        cfg.rx_mask = cfg.tx_mask = 3;
        cfg.rx_agc = 0;
        cfg.rx_gain[0] = cfg.rx_gain[1] = 30;
        cfg.tx_attenuation[0] = cfg.tx_attenuation[1] = 20;
        dev.configure(cfg);
        const uint32_t rate = dev.config().sample_rate;
        const uint32_t dwell = rate / 10000u; // 3072 ticks = 100 us

        auto rx_ch = build_uwb_rx_channels();
        auto tx_ch = build_uwb_tx_channels();
        auto steps = build_fdd_steps(64, rx_ch.size(), tx_ch.size());
        std::vector<och_hop_channel> rx_cache(rx_ch.size()), tx_cache(tx_ch.size());

        std::cout << "\n[Diag A] Guard-time sweep (16-freq FDD 10k hops/s, 100 ms each)\n";
        const uint32_t guards_us[7] = {20, 25, 30, 35, 40, 50, 70};
        for (size_t gi = 0; gi < 7; ++gi) {
            const uint32_t gticks = (rate * guards_us[gi]) / 1000000u;
            auto plan = och::default_hop_plan();
            plan.rx_channels = gi == 0 ? rx_ch.data() : rx_cache.data();
            plan.rx_channel_count = rx_ch.size();
            plan.tx_channels = gi == 0 ? tx_ch.data() : tx_cache.data();
            plan.tx_channel_count = tx_ch.size();
            plan.steps = steps.data();
            plan.step_count = steps.size();
            plan.default_dwell_ticks = dwell;
            plan.guard_ticks = gticks;
            plan.flags |= OCH_HOP_ARM_NOW;
            plan.spi_div = spi_div;
            if (gi == 0)
                dev.hop_prepare(plan, rx_cache.data(), tx_cache.data());
            else
                dev.hop_prepare(plan);
            dev.hop_arm(0);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            const auto fin = dev.hop_stop();
            std::cout << "  guard=" << std::setw(2) << guards_us[gi] << " us (" << gticks
                      << " ticks): hops=" << fin.completed_hops << " spi_udf=" << fin.spi_underruns
                      << " rad_udf=" << fin.radio_underruns << " rx_unl=" << fin.rx_unlocks
                      << " tx_unl=" << fin.tx_unlocks << " max_rx_lk=" << (fin.max_rx_lock_10ns * 0.01)
                      << "us max_tx_lk=" << (fin.max_tx_lock_10ns * 0.01) << "us\n";
        }

        std::cout << "\n[Diag B] Per-channel RX isolation vs 2400 MHz (guard 25us vs 50us, 50 ms each)\n";
        for (size_t i = 0; i < rx_cache.size(); ++i) {
            std::array<och_hop_channel, 2> pair_rx{};
            pair_rx[0] = rx_cache[i];
            pair_rx[1].struct_size = sizeof(och_hop_channel);
            pair_rx[1].frequency_hz = 2400000000ULL;
            pair_rx[1].gain_or_atten_db = 30.0;
            std::array<och_hop_step, 2> pair_steps{};
            pair_steps[0] = {0, OCH_HOP_SKIP_ID, 0, 0, {0, 0, 0}};
            pair_steps[1] = {1, OCH_HOP_SKIP_ID, 0, 0, {0, 0, 0}};

            uint32_t unl25 = 0, unl50 = 0;
            for (int p = 0; p < 2; ++p) {
                auto plan = och::default_hop_plan();
                plan.rx_channels = pair_rx.data();
                plan.rx_channel_count = 2;
                plan.steps = pair_steps.data();
                plan.step_count = 2;
                plan.default_dwell_ticks = dwell;
                plan.guard_ticks = (p == 0) ? (rate * 25u / 1000000u) : (rate * 50u / 1000000u);
                plan.flags = OCH_HOP_LOOP | OCH_HOP_TRIM_GHZ | OCH_HOP_LOCK_MON | OCH_HOP_ARM_NOW | OCH_HOP_RX_EN;
                plan.spi_div = spi_div;
                dev.hop_prepare(plan);
                dev.hop_arm(0);
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                const auto fin = dev.hop_stop();
                if (p == 0)
                    unl25 = fin.rx_unlocks;
                else
                    unl50 = fin.rx_unlocks;
            }
            std::cout << "  rx[" << std::setw(2) << i << "] " << std::setw(4)
                      << (rx_cache[i].frequency_hz / 1000000ULL) << " MHz: unl@25us=" << std::setw(3) << unl25
                      << " unl@50us=" << std::setw(3) << unl50 << " prof=";
            for (int b = 0; b < 16; ++b)
                std::cout << std::hex << std::setw(2) << std::setfill('0')
                          << static_cast<unsigned>(rx_cache[i].raw[b]);
            std::cout << std::dec << std::setfill(' ')
                      << " (div_b12=0x" << std::hex << static_cast<unsigned>(rx_cache[i].raw[12])
                      << " alc_b15=0x" << static_cast<unsigned>(rx_cache[i].raw[15]) << std::dec << ")\n";
        }

        std::cout << "\n[Diag C] Running Case 5 4-Antenna OTA RF Tone & Isolation Check\n";
        run_ota_rf_verification(dev, true);
    }

    void run_recovery_check(och::device &dev) {
        std::cout << "\n[6] Post-hop recovery: normal configure() + 100 ms RX stream\n";
        auto cfg = och::default_config();
        cfg.sample_rate = 30720000;
        cfg.rx_mask = 3;
        cfg.tx_mask = 0;
        cfg.rx_frequency = 2400000000ULL;
        dev.configure(cfg);

        auto args = och::stream_args(OCH_RX);
        args.format = OCH_SC16;
        och::stream rx(dev, args);
        std::vector<int16_t> buf(32768 * 2 * 2);
        rx.start();
        uint64_t total = 0;
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
        while (std::chrono::steady_clock::now() < until) {
            size_t got = 0;
            och_metadata meta{};
            const int rc = rx.recv(buf.data(), 32768, got, meta, 100);
            if (rc == OCH_TIMEOUT) continue;
            och::check(rc);
            total += got;
        }
        rx.stop();
        std::cout << "  Normal RX recovered: " << total << " samples/channel received\n";
        if (total == 0) throw std::runtime_error("Post-hop normal RX received 0 samples");
    }

    template<class Fn>
    int expect_och_code(Fn &&fn) {
        try {
            fn();
            return OCH_OK;
        } catch (const och::error &e) {
            return e.code;
        }
    }

    void run_rx_20k_and_hot_switch(och::device &dev, uint32_t spi_div, const std::vector<och_hop_channel> &rx_cache) {
        std::cout << "\n[7] Single-dir RX 50 us (20,000 hops/s) + Continuous-Stream Live Hot-Switch (100->50->200->1000->50 us)\n";
        auto cfg = och::default_config();
        cfg.sample_rate = 61440000;
        cfg.rx_mask = 1;
        cfg.tx_mask = 0;
        cfg.rx_agc = 0;
        cfg.rx_gain[0] = 30;
        dev.configure(cfg);
        const uint32_t rate = dev.config().sample_rate;

        std::vector<och_hop_step> steps(rx_cache.size());
        for (size_t i = 0; i < rx_cache.size(); ++i) {
            steps[i] = {};
            steps[i].rx_id = static_cast<uint16_t>(i);
            steps[i].tx_id = OCH_HOP_SKIP_ID;
        }
        auto plan = och::default_hop_plan();
        plan.rx_channels = rx_cache.data();
        plan.rx_channel_count = rx_cache.size();
        plan.steps = steps.data();
        plan.step_count = steps.size();
        plan.flags = OCH_HOP_LOOP | OCH_HOP_TRIM_GHZ | OCH_HOP_LOCK_MON | OCH_HOP_RX_EN;
        plan.spi_div = spi_div;
        const auto t_init = och::set_hop_plan_timing(plan, rate, 100.0, 20.0);
        dev.hop_prepare(plan);

        och::check(och_set_time(dev.native_handle(), 0, 0));
        och_time_status ts{};
        ts.struct_size = sizeof(ts);
        och::check(och_get_time(dev.native_handle(), &ts));
        const uint64_t t_start = ts.now + rate / 4; // 250 ms lead

        auto rx_args = och::stream_args(OCH_RX);
        rx_args.format = OCH_SC16;
        rx_args.transfer_bytes = 65536;
        rx_args.start_flags = OCH_RX_TIMED;
        rx_args.start_time_lo = static_cast<uint32_t>(t_start & 0xFFFFFFFFULL);
        rx_args.start_time_hi = static_cast<uint32_t>(t_start >> 32);
        och::stream rx(dev, rx_args);

        dev.hop_arm(t_start);
        rx.start();

        std::atomic<bool> rx_done{false};
        std::atomic<uint64_t> rx_samples{0}, rx_discont{0}, first_time{0};
        std::exception_ptr rx_err;
        std::thread rx_thr([&] {
            try {
                std::vector<int16_t> buf(32768 * 2);
                bool got_first = false;
                uint64_t exp_t = 0;
                while (!rx_done) {
                    size_t got = 0;
                    och_metadata meta{};
                    const int rc = rx.recv(buf.data(), 32768, got, meta, 50);
                    if (rc == OCH_TIMEOUT) continue;
                    och::check(rc);
                    if (!got) continue;
                    if (!got_first) {
                        got_first = true;
                        first_time = meta.time_ticks;
                    } else if ((meta.flags & OCH_META_DISCONTINUITY) || meta.time_ticks != exp_t) {
                        ++rx_discont;
                    }
                    exp_t = meta.time_ticks + got;
                    rx_samples += got;
                }
            } catch (...) {
                rx_err = std::current_exception();
                rx_done = true;
            }
        });

        // Wait until hopping is running
        const auto wait_end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < wait_end) {
            if (dev.hop_status().running) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

        const std::array<double, 4> seq_us = {50.0, 200.0, 1000.0, 50.0};
        uint64_t prev_eff_t = t_start, prev_eff_h = 0;
        uint32_t prev_dwell = t_init.dwell_ticks;
        for (double dw: seq_us) {
            std::this_thread::sleep_for(std::chrono::milliseconds(120));
            const auto sw = dev.set_hop_timing(dw, 20.0);
            std::cout << "  hot-switch -> " << std::fixed << std::setprecision(1) << sw.actual_dwell_us << " us ("
                      << std::setprecision(0) << sw.hops_per_second << " hops/s), eff_hop=" << sw.effective_hop_index
                      << ", eff_time=" << sw.effective_time_ticks << '\n';
            if (!sw.running || sw.effective_hop_index <= prev_eff_h || sw.effective_time_ticks <= prev_eff_t)
                throw std::runtime_error("Hot-switch effective_hop/time not strictly advancing");
            const uint64_t expected_t = prev_eff_t + (sw.effective_hop_index - prev_eff_h) * prev_dwell;
            if (sw.effective_time_ticks != expected_t)
                throw std::runtime_error("Hot-switch boundary sample mismatch: got " +
                                         std::to_string(sw.effective_time_ticks) + " expected " +
                                         std::to_string(expected_t));
            prev_eff_t = sw.effective_time_ticks;
            prev_eff_h = sw.effective_hop_index;
            prev_dwell = sw.dwell_ticks;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(250)); // sustain 20k hops/s @ 50 us

        rx_done = true;
        rx_thr.join();
        const auto fin = dev.hop_stop();
        rx.stop();
        const auto st = rx.stats();
        if (rx_err) std::rethrow_exception(rx_err);
        std::cout << "  final: hops=" << fin.completed_hops << " rx_samples=" << rx_samples
                  << " rx_discont=" << rx_discont << " ovf=" << st.device_overflows
                  << " spi_udf=" << fin.spi_underruns << " rad_udf=" << fin.radio_underruns
                  << " rx_unlocks=" << fin.rx_unlocks << " max_rx_lock=" << (fin.max_rx_lock_10ns * 0.01) << " us\n";
        if (first_time != t_start) throw std::runtime_error("Timed RX start mismatch in test [7]");
        if (rx_discont != 0 || st.device_overflows != 0)
            throw std::runtime_error("RX discontinuity/overflow during live hot-switch!");
        if (fin.spi_underruns != 0 || fin.radio_underruns != 0 || fin.rx_unlocks != 0)
            throw std::runtime_error("Underrun/unlock during 50 us / 20k hops/s hot-switch!");
    }

    void run_fdd_hot_switch_and_bounds(och::device &dev, uint32_t spi_div, const std::vector<och_hop_channel> &rx_cache,
                                       const std::vector<och_hop_channel> &tx_cache) {
        std::cout << "\n[8] FDD Live Hot-Switch (100->500->100 us) & Range Bounds Check\n";
        auto cfg = och::default_config();
        cfg.sample_rate = 30720000;
        cfg.rx_mask = 3;
        cfg.tx_mask = 3;
        dev.configure(cfg);
        const uint32_t rate = dev.config().sample_rate;
        auto steps = build_fdd_steps(32, rx_cache.size(), tx_cache.size());

        auto plan = och::default_hop_plan();
        plan.rx_channels = rx_cache.data();
        plan.rx_channel_count = rx_cache.size();
        plan.tx_channels = tx_cache.data();
        plan.tx_channel_count = tx_cache.size();
        plan.steps = steps.data();
        plan.step_count = steps.size();
        plan.flags = OCH_HOP_LOOP | OCH_HOP_TRIM_GHZ | OCH_HOP_BLANK_TX | OCH_HOP_LOCK_MON | OCH_HOP_ARM_NOW |
                     OCH_HOP_RX_EN | OCH_HOP_TX_EN;
        plan.spi_div = spi_div;

        // Bounds checks on FDD plan
        if (expect_och_code([&] { och::set_hop_plan_timing(plan, rate, 99.0, 20.0); }) != OCH_INVALID)
            throw std::runtime_error("FDD < 100 us should return OCH_INVALID");
        if (expect_och_code([&] { och::set_hop_plan_timing(plan, rate, 100001.0, 20.0); }) != OCH_INVALID)
            throw std::runtime_error("FDD > 100 ms should return OCH_INVALID");
        och::set_hop_plan_timing(plan, rate, 100000.0, 20.0);
        och::set_hop_plan_timing(plan, rate, 100.0, 20.0);

        dev.hop_prepare(plan);
        dev.hop_arm(0);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (expect_och_code([&] { dev.set_hop_timing(50.0, 20.0); }) != OCH_INVALID)
            throw std::runtime_error("Live FDD hot-switch to 50 us should return OCH_INVALID");
        const auto s500 = dev.set_hop_timing(500.0, 25.0);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        const auto s100 = dev.set_hop_timing(100.0, 20.0);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        const auto fin = dev.hop_stop();
        std::cout << "  FDD 500 us eff_hop=" << s500.effective_hop_index << " -> 100 us eff_hop="
                  << s100.effective_hop_index << ", hops=" << fin.completed_hops << " spi_udf=" << fin.spi_underruns
                  << " rad_udf=" << fin.radio_underruns << " rx_unl=" << fin.rx_unlocks << " tx_unl=" << fin.tx_unlocks
                  << '\n';
        if (s100.effective_hop_index <= s500.effective_hop_index || fin.spi_underruns || fin.radio_underruns ||
            fin.rx_unlocks || fin.tx_unlocks)
            throw std::runtime_error("FDD hot-switch check failed!");

        // Final boundary check for single-direction: 49 us rejected, 50 us accepted
        plan.tx_channels = nullptr;
        plan.tx_channel_count = 0;
        plan.flags = OCH_HOP_LOOP | OCH_HOP_RX_EN;
        for (auto &s: steps) s.tx_id = OCH_HOP_SKIP_ID;
        if (expect_och_code([&] { och::set_hop_plan_timing(plan, rate, 49.9, 10.0); }) != OCH_INVALID)
            throw std::runtime_error("Single-dir < 50 us should return OCH_INVALID");
        och::set_hop_plan_timing(plan, rate, 50.0, 20.0);
    }
} // namespace

int main(int argc, char **argv) {
    try {
        std::string serial;
        uint32_t spi_div = 4;
        bool diag = false;
        for (int i = 1; i < argc; ++i) {
            const std::string a = argv[i];
            if (a == "--div" && i + 1 < argc)
                spi_div = static_cast<uint32_t>(std::stoul(argv[++i]));
            else if (a == "--diag")
                diag = true;
            else if (serial.empty() && a.rfind("--", 0) != 0)
                serial = a;
        }

        och::device dev(serial);
        const auto info = dev.info();
        std::cout << "Device: " << info.name << " (" << info.serial << ") fw=" << info.firmware
                  << " usb=" << info.usb_speed_mbps << " Mbps\n";

        const auto st = dev.hop_status();
        std::cout << "[1] Hop engine capable=" << st.capable << "\n";
        if (!st.capable) throw std::runtime_error("FPGA/Firmware does not advertise capability hop=1");
        check_spi_test(dev, 4);
        try {
            check_spi_test(dev, 3);
        } catch (const std::exception &e) {
            std::cout << "  (advisory) div=3 (33.33 MHz) did not meet IO roundtrip timing (" << e.what()
                      << "); using verified 25.00 MHz (div=4)\n";
        }

        if (diag) {
            run_diagnostics(dev, spi_div);
            return 0;
        }

        std::vector<och_hop_channel> rx_cache, tx_cache;
        run_fdd_10k_with_streams(dev, spi_div, rx_cache, tx_cache);
        run_cached_fast_reload(dev, spi_div, rx_cache, tx_cache);
        run_variable_rate_mask_matrix(dev);
        run_ota_rf_verification(dev, false);
        run_recovery_check(dev);
        run_rx_20k_and_hot_switch(dev, spi_div, rx_cache);
        run_fdd_hot_switch_and_bounds(dev, spi_div, rx_cache, tx_cache);
        run_recovery_check(dev);

        std::cout << "\nALL HARDWARE 10K/20K HOPS/S UWB FDD TESTS PASSED!\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
