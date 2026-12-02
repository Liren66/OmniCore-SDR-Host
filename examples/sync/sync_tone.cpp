// SPDX-License-Identifier: GPL-3.0-or-later
// Synchronises two boards with och_multi_sync, then transmits the same tone on TX1 of both,
// starting at the same hardware sample time, for viewing on an oscilloscope.
//
// Wiring: the daisy-chain sync cables (master J13 -> slave J3, master J9 -> 1:2 splitter ->
// J1 of both, equal lengths) and each board's TX1 to one scope channel, with equal cables.
//
// What to expect on the scope, if the boards are synchronised:
//   - Both channels show the same RF frequency (LO + tone) and the phase between them stays
//     constant: it does not roll. Its value is random after every LO tune (AD9361 has no RF
//     phase sync), so a fixed offset is normal.
//   - With --gate (default 1 ms), the tone is switched on and off with the same pattern on both
//     boards; the on/off edges line up in time (within about a sample plus cable/path delay).
//     Trigger the scope on one channel's envelope edge and compare the other.
//
//   sync_tone MASTER SLAVE [--lo 100M] [--tone 1M] [--rate 30.72M] [--att 10]
//             [--amplitude 0.5] [--gate 1m | --gate 0] [--seconds 0] [--no-sync]
//   --gate T     on/off period (50% duty), s / m(s) / u(s) suffix; 0 = continuous tone
//   --seconds N  run time; 0 = until Ctrl+C
#include <omnicore/och.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
    std::atomic<bool> g_stop{false};
    void on_signal(int) { g_stop = true; }

    void ok(int rc, const char *what) {
        if (rc != OCH_OK) throw std::runtime_error(std::string(what) + ": " + och_last_error());
    }
    double number(const std::string &s) {
        char *end = nullptr;
        double v = std::strtod(s.c_str(), &end);
        if (end == s.c_str()) throw std::invalid_argument("bad number: " + s);
        const std::string u = end;
        if (u == "k" || u == "K") v *= 1e3;
        else if (u == "M") v *= 1e6;
        else if (u == "G") v *= 1e9;
        else if (u == "m" || u == "ms") v *= 1e-3; // --gate only
        else if (u == "u" || u == "us") v *= 1e-6;
        else if (!u.empty() && u != "s") throw std::invalid_argument("bad unit in " + s);
        return v;
    }
    uint64_t now_ticks(och_device *d) {
        och_time_status t{};
        t.struct_size = sizeof t;
        ok(och_get_time(d, &t), "get_time");
        if (!t.valid) throw std::runtime_error("time base not valid; the sync did not load a time");
        return t.now;
    }
} // namespace

int main(int argc, char **argv) {
    std::string serial[2];
    double lo = 100e6, tone = 1e6, rate = 30.72e6, att = 10, amplitude = 0.5, gate = 1e-3, seconds = 0;
    bool do_sync = true;
    try {
        int pos = 0;
        for (int i = 1; i < argc; ++i) {
            const std::string a = argv[i];
            auto next = [&]() -> std::string {
                if (i + 1 >= argc) throw std::invalid_argument(a + " needs a value");
                return argv[++i];
            };
            if (a == "--lo") lo = number(next());
            else if (a == "--tone") tone = number(next());
            else if (a == "--rate") rate = number(next());
            else if (a == "--att") att = number(next());
            else if (a == "--amplitude") amplitude = number(next());
            else if (a == "--gate") gate = number(next());
            else if (a == "--seconds") seconds = number(next());
            else if (a == "--no-sync") do_sync = false;
            else if (pos < 2 && a.rfind("--", 0) != 0) serial[pos++] = a;
            else throw std::invalid_argument("unknown argument " + a);
        }
        if (serial[0].empty() || serial[1].empty())
            throw std::invalid_argument("usage: sync_tone MASTER SLAVE [options]; serials from och find");
        if (!(amplitude > 0 && amplitude <= 1)) throw std::invalid_argument("--amplitude must be in (0, 1]");
        if (std::abs(tone) >= rate / 2) throw std::invalid_argument("--tone must be below half the sample rate");
    } catch (const std::exception &e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 2;
    }
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    // One period of the output: a whole number of tone cycles, so the loop has no phase jump.
    // With a gate the period is the gate period (tone rounded to fit); without it, the shortest
    // exact period of the tone (capped at 65536 samples, tone rounded).
    size_t period;
    if (gate > 0) {
        period = size_t(std::llround(gate * rate));
        if (period < 64) {
            std::fprintf(stderr, "--gate is too short for this sample rate\n");
            return 2;
        }
    } else {
        const uint64_t f = uint64_t(std::llround(std::abs(tone))), r = uint64_t(rate);
        period = f ? size_t(r / std::gcd(f, r)) : 1;
        period = std::min<size_t>(std::max<size_t>(period, 1), 65536);
    }
    const double cycles = std::round(tone * double(period) / rate);
    const double actual_tone = cycles * rate / double(period);
    std::vector<int16_t> pattern(2 * period);
    const double scale = amplitude * 2047 * 16; // sc16: 12-bit value, left-aligned
    for (size_t k = 0; k < period; ++k) {
        const bool on = gate <= 0 || k < period / 2;
        const double ph = 2 * 3.14159265358979323846 * cycles * double(k) / double(period);
        pattern[2 * k] = on ? int16_t(std::lround(std::cos(ph) * scale)) : 0;
        pattern[2 * k + 1] = on ? int16_t(std::lround(std::sin(ph) * scale)) : 0;
    }
    // Send buffer: whole periods, at least 64k samples.
    std::vector<int16_t> buf;
    while (buf.size() / 2 < 65536) buf.insert(buf.end(), pattern.begin(), pattern.end());
    const size_t buf_n = buf.size() / 2;

    och_device *dev[2] = {nullptr, nullptr};
    och_stream *tx[2] = {nullptr, nullptr};
    std::thread sender[2];
    std::atomic<bool> failed{false};
    int exit_code = 0;
    try {
        for (int i = 0; i < 2; ++i) ok(och_open(serial[i].c_str(), &dev[i]), "open");
        for (int i = 0; i < 2; ++i) {
            och_config c;
            och_default_config(&c);
            c.sample_rate = uint32_t(rate);
            c.rx_mask = 0;
            c.tx_mask = 1;
            c.rx_frequency = c.tx_frequency = uint64_t(lo);
            c.tx_attenuation[0] = c.tx_attenuation[1] = att;
            ok(och_configure(dev[i], &c), "configure");
        }
        std::printf("TX1 on both boards: LO %.6f MHz + tone %.6f kHz = RF %.6f MHz, %.3f MS/s, "
                    "attenuation %.1f dB, amplitude %.2f\n",
                    lo / 1e6, actual_tone / 1e3, (lo + actual_tone) / 1e6, rate / 1e6, att, amplitude);
        if (gate > 0)
            std::printf("gate: on %.3f ms / off %.3f ms (period %zu samples)\n", period / 2 / rate * 1e3,
                        (period - period / 2) / rate * 1e3, period);
        else
            std::printf("continuous tone\n");

        if (do_sync) {
            och_multi_sync_args a;
            och_default_multi_sync_args(&a);
            och_multi_sync_result r[2]{};
            for (auto &x: r) x.struct_size = sizeof x;
            ok(och_multi_sync(dev, 2, &a, r), "multi_sync");
            for (int i = 0; i < 2; ++i)
                std::printf("sync %-6s %s: locked=%u interval=%u (err %d) mcs=%u time_valid=%u\n",
                            i ? "slave" : "master", serial[i].c_str(), r[i].locked, r[i].interval,
                            r[i].interval_error, r[i].mcs_done, r[i].time_valid);
        } else {
            std::printf("--no-sync: boards run on their own clocks and time bases (for comparison)\n");
        }

        // Both bursts start at the same hardware time T, 2 s ahead: enough for the prefill.
        // With --no-sync each board uses its own clock, so T means a different moment on each.
        const uint64_t T[2] = {now_ticks(dev[0]) + uint64_t(2 * rate),
                               do_sync ? 0 : now_ticks(dev[1]) + uint64_t(2 * rate)};
        const uint64_t start[2] = {T[0], do_sync ? T[0] : T[1]};
        for (int i = 0; i < 2; ++i) {
            och_stream_args ta;
            och_default_stream_args(&ta, OCH_TX);
            ta.format = OCH_SC16;
            ok(och_create_stream(dev[i], &ta, &tx[i]), "tx create");
            // First chunk opens the timed burst; everything after continues it, so sample k
            // leaves the DAC at start + k on both boards.
            och_tx_metadata md{};
            md.struct_size = sizeof md;
            md.flags = OCH_TX_HAS_TIME | OCH_TX_START_OF_BURST;
            md.time_ticks = start[i];
            size_t acc = 0;
            ok(och_send_burst(tx[i], buf.data(), buf_n, &md, &acc, 2000), "send_burst");
            if (acc != buf_n) throw std::runtime_error("first TX chunk only partly accepted");
        }
        size_t cursor[2] = {0, 0};
        auto send_some = [&](int i) {
            size_t acc = 0;
            const int rc = och_send(tx[i], buf.data() + 2 * cursor[i], buf_n - cursor[i], &acc, 200);
            if (rc != OCH_TIMEOUT) ok(rc, "send");
            cursor[i] = (cursor[i] + acc) % buf_n;
            return acc;
        };
        for (int i = 0; i < 2; ++i) // ~0.5 s of queued samples before start
            for (size_t q = 0; q < size_t(rate / 2);) q += send_some(i);
        for (int i = 0; i < 2; ++i) ok(och_start(tx[i]), "tx start");
        for (int i = 0; i < 2; ++i)
            sender[i] = std::thread([&, i] {
                try {
                    while (!g_stop) send_some(i);
                } catch (const std::exception &e) {
                    std::printf("TX %s failed: %s\n", serial[i].c_str(), e.what());
                    failed = true;
                    g_stop = true;
                }
            });
        std::printf("transmitting from sample time %" PRIu64 " (%.1f s from now); Ctrl+C to stop\n", start[0],
                    2.0);
        std::fflush(stdout);

        const auto t0 = std::chrono::steady_clock::now();
        while (!g_stop) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            for (int i = 0; i < 2; ++i) {
                och_event e{};
                e.struct_size = sizeof e;
                while (och_poll_event(dev[i], &e, 0) == OCH_OK)
                    if (e.type == OCH_EVENT_TX_LATE || e.type == OCH_EVENT_TX_UNDERFLOW ||
                        e.type == OCH_EVENT_TX_ERROR || e.type == OCH_EVENT_TRANSPORT)
                        std::printf("  %s event %u: %s\n", serial[i].c_str(), e.type, e.message);
            }
            if (seconds > 0 &&
                std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() >= seconds)
                break;
        }
        if (failed) exit_code = 1;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        exit_code = 1;
    }
    g_stop = true;
    for (auto &t: sender)
        if (t.joinable()) t.join();
    for (auto *s: tx)
        if (s) {
            och_stop(s, 1000);
            och_destroy_stream(s);
        }
    for (auto *d: dev)
        if (d) och_close(d);
    std::printf("stopped\n");
    return exit_code;
}
