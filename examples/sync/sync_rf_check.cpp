// SPDX-License-Identifier: GPL-3.0-or-later
// Two-board RF check of och_multi_sync. Wiring: master TX1 -> 2-way splitter -> RX1 of both
// boards (equal cable lengths), plus the daisy-chain sync cables (master J13 -> slave J3,
// master J9 -> 1:2 buffer -> J1 of both boards).
//
// The program configures both boards, runs och_multi_sync, transmits a periodic pseudo-random
// QPSK sequence on master TX1 and captures RX1 on both boards starting at the same hardware
// sample time. For each capture it cross-correlates the two recordings and reports:
//   lag      integer sample offset of the correlation peak (expect 0, and the same every time)
//   frac     sub-sample delay from the peak shape (cable mismatch, not a sync error)
//   dphase   phase of slave relative to master: random per tune, constant while locked
//   dfreq    frequency offset between the two recordings (expect ~0 Hz when locked)
//
// Long run: --duration 30m keeps capturing (one every --interval seconds) until the time is up
// or Ctrl+C, prints a status line every --report seconds and judges the whole run at the end.
// --csv PATH writes every capture. Slow phase drift over a long run is usually temperature in
// cables and analog paths, so it is reported, not judged; a phase jump between consecutive
// captures, a lag change or a frequency offset is a sync failure.
//
//   sync_rf_check MASTER SLAVE [--lo 1G] [--rate 30.72M] [--tx-att 40] [--rx-gain 20]
//                 [--samples 262144] [--captures 8] [--interval 1] [--no-sync]
//                 [--duration 30m] [--report 60] [--csv PATH]
#include <omnicore/och.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <csignal>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
    using cf = std::complex<double>;
    constexpr double PI = 3.14159265358979323846;
    std::atomic<bool> g_interrupted{false};
    void on_signal(int) { g_interrupted = true; }

    void ok(int rc, const char *what) {
        if (rc != OCH_OK) throw std::runtime_error(std::string(what) + ": " + och_last_error());
    }
    double parse_number(const std::string &s) {
        char *end = nullptr;
        double v = std::strtod(s.c_str(), &end);
        if (end == s.c_str()) throw std::invalid_argument("bad number: " + s);
        if (*end == 'k' || *end == 'K') v *= 1e3;
        else if (*end == 'M') v *= 1e6;
        else if (*end == 'G' || *end == 'g') v *= 1e9;
        return v;
    }
    // Seconds, with optional s / m / h suffix.
    double parse_duration(const std::string &s) {
        char *end = nullptr;
        double v = std::strtod(s.c_str(), &end);
        if (end == s.c_str() || v < 0) throw std::invalid_argument("bad duration: " + s);
        if (*end == 'm') v *= 60;
        else if (*end == 'h') v *= 3600;
        return v;
    }
    double wrap180(double d) {
        while (d > 180) d -= 360;
        while (d < -180) d += 360;
        return d;
    }
    // Last SYNC edge interval minus the 1 s monitor period, in 40 MHz cycles.
    int64_t sync_error(och_device *d) {
        och_sync_status st{};
        st.struct_size = sizeof st;
        if (och_get_sync_status(d, &st) != OCH_OK || !st.capable) return INT64_MIN;
        return int64_t(st.sync_interval) - 40000000;
    }
    // Print queued device events (not the 1 s SYNC_IN edges); returns how many were printed.
    int drain_events(och_device *d, const char *who, double t) {
        int n = 0;
        for (;;) {
            och_event e{};
            e.struct_size = sizeof e;
            if (och_poll_event(d, &e, 0) != OCH_OK) break;
            if (e.type == OCH_EVENT_SYNC_IN || e.type == OCH_EVENT_TX_BURST_ACK) continue;
            std::printf("  [%.0f s] %s event %u: %s\n", t, who, e.type, e.message);
            ++n;
        }
        return n;
    }
    uint64_t now_ticks(och_device *d) {
        och_time_status t{};
        t.struct_size = sizeof t;
        ok(och_get_time(d, &t), "get_time");
        if (!t.valid) throw std::runtime_error("time base not valid; run the sync first");
        return t.now;
    }

    struct capture {
        std::vector<cf> iq;
        uint64_t first_time = 0;
        uint32_t flags = 0;
        bool eob = false;
    };
    // Read one finite timed command from a started RX stream.
    capture read_burst(och_stream *rx, size_t n, double timeout_s) {
        capture c;
        c.iq.reserve(n);
        std::vector<int16_t> buf(2 * 65536);
        const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(timeout_s);
        bool first = true;
        while (!c.eob && std::chrono::steady_clock::now() < end) {
            size_t got = 0;
            och_metadata m{};
            m.struct_size = sizeof m;
            const int rc = och_recv(rx, buf.data(), 65536, &got, &m, 200);
            if (rc == OCH_TIMEOUT) continue;
            ok(rc, "recv");
            if (first && got) {
                c.first_time = m.time_ticks;
                first = false;
            }
            c.flags |= m.flags;
            for (size_t k = 0; k < got; ++k) c.iq.emplace_back(buf[2 * k] / 32768.0, buf[2 * k + 1] / 32768.0);
            if (m.flags & OCH_META_END_OF_BURST) c.eob = true;
        }
        return c;
    }

    struct level {
        double rms, peak;
    };
    level measure(const std::vector<cf> &x) {
        double p = 0, pk = 0;
        for (const auto &v: x) {
            p += std::norm(v);
            pk = std::max({pk, std::abs(v.real()), std::abs(v.imag())});
        }
        return {std::sqrt(p / double(x.size())), pk};
    }

    struct result {
        int lag;
        double frac, dphase_deg, dfreq_hz, peak_norm;
    };
    // Cross-correlate a (master) with b (slave) over lags -w..w; b[n + lag] ~ a[n].
    result compare(const std::vector<cf> &a, const std::vector<cf> &b, double rate, int w) {
        const size_t n = std::min(a.size(), b.size());
        const size_t lo = size_t(w), hi = n - size_t(w);
        std::vector<double> mag(2 * w + 1);
        std::vector<cf> val(2 * w + 1);
        for (int lag = -w; lag <= w; ++lag) {
            cf acc = 0;
            for (size_t k = lo; k < hi; ++k) acc += a[k] * std::conj(b[size_t(int64_t(k) + lag)]);
            val[lag + w] = acc;
            mag[lag + w] = std::abs(acc);
        }
        const int best = int(std::max_element(mag.begin(), mag.end()) - mag.begin());
        double frac = 0;
        if (best > 0 && best < 2 * w) {
            const double y0 = mag[best - 1], y1 = mag[best], y2 = mag[best + 1];
            const double den = y0 - 2 * y1 + y2;
            if (den != 0) frac = 0.5 * (y0 - y2) / den;
        }
        double ea = 0, eb = 0;
        for (size_t k = lo; k < hi; ++k) {
            ea += std::norm(a[k]);
            eb += std::norm(b[k]);
        }
        const int lag = best - w;
        // Frequency offset: phase of a*conj(b) in 256 segments (unambiguous to about +-rate/2048,
        // 15 kHz at 30.72 MS/s), least-squares slope.
        const int segs = 256;
        const size_t len = (hi - lo) / segs;
        std::vector<double> ph(segs), t(segs);
        for (int s = 0; s < segs; ++s) {
            cf acc = 0;
            for (size_t k = lo + s * len; k < lo + (s + 1) * len; ++k)
                acc += a[k] * std::conj(b[size_t(int64_t(k) + lag)]);
            ph[s] = std::arg(acc);
            t[s] = (double(s) + 0.5) * double(len) / rate;
            if (s) {
                while (ph[s] - ph[s - 1] > PI) ph[s] -= 2 * PI;
                while (ph[s] - ph[s - 1] < -PI) ph[s] += 2 * PI;
            }
        }
        double mt = 0, mp = 0;
        for (int s = 0; s < segs; ++s) {
            mt += t[s] / segs;
            mp += ph[s] / segs;
        }
        double num = 0, den = 0;
        for (int s = 0; s < segs; ++s) {
            num += (t[s] - mt) * (ph[s] - mp);
            den += (t[s] - mt) * (t[s] - mt);
        }
        return {lag, frac, std::arg(val[best]) * 180 / PI, num / den / (2 * PI),
                mag[best] / std::sqrt(ea * eb)};
    }
} // namespace

int main(int argc, char **argv) {
    std::string serial[2];
    double lo = 1e9, rate = 30.72e6, tx_att = 40, rx_gain = 20, interval = 1, duration = 0, report = 60;
    std::string csv_path;
    size_t samples = 262144;
    int captures = 8;
    bool do_sync = true;
    try {
        int pos = 0;
        for (int i = 1; i < argc; ++i) {
            const std::string a = argv[i];
            auto next = [&]() -> std::string {
                if (i + 1 >= argc) throw std::invalid_argument(a + " needs a value");
                return argv[++i];
            };
            if (a == "--lo") lo = parse_number(next());
            else if (a == "--rate") rate = parse_number(next());
            else if (a == "--tx-att") tx_att = parse_number(next());
            else if (a == "--rx-gain") rx_gain = parse_number(next());
            else if (a == "--samples") samples = size_t(parse_number(next()));
            else if (a == "--captures") captures = int(parse_number(next()));
            else if (a == "--interval") interval = parse_number(next());
            else if (a == "--no-sync") do_sync = false;
            else if (a == "--duration") duration = parse_duration(next());
            else if (a == "--report") report = parse_duration(next());
            else if (a == "--csv") csv_path = next();
            else if (pos < 2 && a.rfind("--", 0) != 0) serial[pos++] = a;
            else throw std::invalid_argument("unknown argument " + a);
        }
        if (serial[0].empty() || serial[1].empty())
            throw std::invalid_argument("usage: sync_rf_check MASTER SLAVE [options]; serials from och find");
        if (lo < 380e6 || lo > 2500e6)
            std::printf("note: --lo %.0f Hz is outside a 380-2500 MHz splitter\n", lo);
    } catch (const std::exception &e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 2;
    }

    const bool long_run = duration > 0;
    std::FILE *csv = nullptr;
    if (!csv_path.empty()) {
        csv = std::fopen(csv_path.c_str(), "w");
        if (!csv) {
            std::fprintf(stderr, "cannot write %s\n", csv_path.c_str());
            return 2;
        }
        std::fprintf(csv, "elapsed_s,start_tick,first_m,first_s,lag,frac,dphase_deg,dfreq_hz,corr,rms_m,peak_m,"
                          "rms_s,peak_s,sync_err_m,sync_err_s,timing_ok\n");
    }
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    och_device *dev[2] = {nullptr, nullptr};
    och_stream *rx[2] = {nullptr, nullptr}, *tx = nullptr;
    std::atomic<bool> stop{false}, tx_failed{false};
    std::thread sender;
    int exit_code = 0;
    try {
        for (int i = 0; i < 2; ++i) ok(och_open(serial[i].c_str(), &dev[i]), "open");
        for (int i = 0; i < 2; ++i) {
            och_config c;
            och_default_config(&c);
            c.sample_rate = uint32_t(rate);
            c.rx_mask = 1;
            c.tx_mask = i == 0 ? 1 : 0;
            c.rx_frequency = c.tx_frequency = uint64_t(lo);
            c.rx_agc = 0;
            c.rx_gain[0] = c.rx_gain[1] = rx_gain;
            c.tx_attenuation[0] = c.tx_attenuation[1] = tx_att;
            ok(och_configure(dev[i], &c), "configure");
        }
        std::printf("LO %.3f MHz, %.3f MS/s, TX1 attenuation %.0f dB, RX1 gain %.0f dB (manual)\n", lo / 1e6,
                    rate / 1e6, tx_att, rx_gain);

        if (do_sync) {
            och_multi_sync_args a;
            och_default_multi_sync_args(&a);
            a.monitor_period = 40000000;
            och_multi_sync_result r[2]{};
            for (auto &x: r) x.struct_size = sizeof x;
            ok(och_multi_sync(dev, 2, &a, r), "multi_sync");
            for (int i = 0; i < 2; ++i)
                std::printf("sync %-6s %s: locked=%u interval=%u (err %d) mcs=%u time_valid=%u\n",
                            i ? "slave" : "master", serial[i].c_str(), r[i].locked, r[i].interval,
                            r[i].interval_error, r[i].mcs_done, r[i].time_valid);
        }
        const int64_t skew = int64_t(now_ticks(dev[1])) - int64_t(now_ticks(dev[0]));
        std::printf("time now: slave - master = %" PRId64 " ticks (read one after the other over USB)\n", skew);

        // Periodic QPSK, period 8191 samples: autocorrelation has one sharp peak per period,
        // far wider than the +-64 sample lag search.
        const size_t period = 8191;
        std::vector<int16_t> seq(period * 2);
        uint32_t lfsr = 0x1ACE1u;
        auto bit = [&] {
            const uint32_t b = ((lfsr >> 0) ^ (lfsr >> 2) ^ (lfsr >> 3) ^ (lfsr >> 5)) & 1u;
            lfsr = (lfsr >> 1) | (b << 15);
            return b;
        };
        const int16_t amp = int16_t(0.5 * 2047) * 16;
        for (size_t k = 0; k < period; ++k) {
            seq[2 * k] = bit() ? amp : int16_t(-amp);
            seq[2 * k + 1] = bit() ? amp : int16_t(-amp);
        }
        std::vector<int16_t> loop_buf;
        for (int r = 0; r < 16; ++r) loop_buf.insert(loop_buf.end(), seq.begin(), seq.end());
        const size_t loop_n = loop_buf.size() / 2;

        och_stream_args ta;
        och_default_stream_args(&ta, OCH_TX);
        ta.format = OCH_SC16;
        ok(och_create_stream(dev[0], &ta, &tx), "tx create");
        size_t cursor = 0;
        auto send_some = [&](size_t want) {
            size_t acc = 0;
            const int rc = och_send(tx, loop_buf.data() + 2 * cursor, std::min(want, loop_n - cursor), &acc, 500);
            if (rc != OCH_TIMEOUT) ok(rc, "send");
            cursor = (cursor + acc) % loop_n;
            return acc;
        };
        for (size_t q = 0; q < size_t(rate / 4);) q += send_some(65536); // ~0.25 s prefill
        ok(och_start(tx), "tx start");
        sender = std::thread([&] {
            try {
                while (!stop) send_some(65536);
            } catch (const std::exception &e) {
                std::printf("TX failed: %s\n", e.what());
                std::fflush(stdout);
                tx_failed = true;
                stop = true;
            }
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(300));

        uint64_t start = now_ticks(dev[0]) + uint64_t(rate);
        for (int i = 0; i < 2; ++i) {
            och_stream_args ra;
            och_default_stream_args(&ra, OCH_RX);
            ra.format = OCH_SC16;
            ra.start_flags = OCH_RX_TIMED;
            ra.num_samples = uint32_t(samples);
            ra.start_time_lo = uint32_t(start);
            ra.start_time_hi = uint32_t(start >> 32);
            ok(och_create_stream(dev[i], &ra, &rx[i]), "rx create");
        }
        for (int i = 0; i < 2; ++i) ok(och_start(rx[i]), "rx start");

        if (long_run)
            std::printf("long run: %.0f s, one capture every ~%.1f s, status every %.0f s; Ctrl+C ends early\n",
                        duration, std::max(0.3, interval), report);
        std::printf("\n%-5s %-9s %-14s %-9s %-9s %-6s %-9s %-11s %-11s %-6s %-11s %s\n", "#", "elapsed", "start tick",
                    "first M", "first S", "lag", "frac", "dphase deg", "dfreq Hz", "corr", "SYNC err M/S",
                    "RX rms/peak M | S (full scale)");
        std::vector<result> res;
        std::vector<double> when;
        std::map<int, int> lag_count;
        int bad_timing = 0, sync_bad = 0;
        int64_t max_sync_err = 0;
        double max_step = 0, max_corr_drop = 1;
        const auto t0 = std::chrono::steady_clock::now();
        auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
        double next_report = 0;
        for (int k = 0; !stop && !g_interrupted && (long_run ? elapsed() < duration : k < captures); ++k) {
            if (k) {
                start = now_ticks(dev[0]) + uint64_t(rate * std::max(0.3, interval));
                for (int i = 0; i < 2; ++i) ok(och_rx_command(rx[i], 0, start, uint32_t(samples)), "rx command");
            }
            capture c[2];
            for (int i = 0; i < 2; ++i) c[i] = read_burst(rx[i], samples, 3 + interval);
            const double t = elapsed();
            drain_events(dev[0], "master", t);
            drain_events(dev[1], "slave", t);
            // The TX signal may have stopped part-way through this capture: do not judge it.
            if (tx_failed) break;
            bool timing_ok = true;
            for (int i = 0; i < 2; ++i) {
                if (!c[i].eob || c[i].iq.size() != samples || c[i].first_time != start ||
                    (c[i].flags & OCH_META_LATE)) {
                    timing_ok = false;
                    std::printf("  [%.0f s] %s: %zu samples, eob=%d, first=%" PRIu64 ", flags=0x%x\n", t,
                                i ? "slave" : "master", c[i].iq.size(), c[i].eob, c[i].first_time, c[i].flags);
                }
            }
            if (!timing_ok) ++bad_timing;
            const int64_t se[2] = {sync_error(dev[0]), sync_error(dev[1])};
            // Right after the sync the last interval can still span the 100 ms lock check.
            if (do_sync && t > 3)
                for (auto e: se) {
                    if (e == INT64_MIN) continue;
                    max_sync_err = std::max(max_sync_err, e < 0 ? -e : e);
                    if (e < -1 || e > 1) ++sync_bad;
                }
            if (c[0].iq.size() < 4096 || c[1].iq.size() < 4096) continue;
            const auto r = compare(c[0].iq, c[1].iq, rate, 64);
            const auto lm = measure(c[0].iq), ls = measure(c[1].iq);
            bool odd = !timing_ok || (!res.empty() && r.lag != res.back().lag) || std::abs(r.dfreq_hz) >= 1.0;
            if (!res.empty()) {
                const double step = std::abs(wrap180(r.dphase_deg - res.back().dphase_deg));
                max_step = std::max(max_step, step);
                odd |= step >= 10;
            }
            res.push_back(r);
            when.push_back(t);
            ++lag_count[r.lag];
            max_corr_drop = std::min(max_corr_drop, r.peak_norm);
            if (csv) {
                std::fprintf(csv, "%.3f,%" PRIu64 ",%" PRId64 ",%" PRId64 ",%d,%.4f,%.3f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,",
                             t, start, int64_t(c[0].first_time - start), int64_t(c[1].first_time - start), r.lag,
                             r.frac, r.dphase_deg, r.dfreq_hz, r.peak_norm, lm.rms, lm.peak, ls.rms, ls.peak);
                for (auto e: se) e == INT64_MIN ? std::fprintf(csv, ",") : std::fprintf(csv, "%" PRId64 ",", e);
                std::fprintf(csv, "%d\n", timing_ok ? 1 : 0);
                std::fflush(csv);
            }
            if (!long_run || odd || t >= next_report) {
                char sync_txt[32];
                std::snprintf(sync_txt, sizeof sync_txt, "%s/%s",
                              se[0] == INT64_MIN ? "-" : std::to_string(se[0]).c_str(),
                              se[1] == INT64_MIN ? "-" : std::to_string(se[1]).c_str());
                std::printf("%-5d %-9.0f %-14" PRIu64 " %-+9" PRId64 " %-+9" PRId64 " %-+6d %-+9.3f %-+11.2f "
                            "%-+11.3f %-6.3f %-11s %.3f/%.3f | %.3f/%.3f%s\n",
                            k, t, start, int64_t(c[0].first_time - start), int64_t(c[1].first_time - start), r.lag,
                            r.frac, r.dphase_deg, r.dfreq_hz, r.peak_norm, sync_txt, lm.rms, lm.peak, ls.rms,
                            ls.peak, long_run && odd ? "  <- changed" : "");
                std::fflush(stdout);
                if (t >= next_report) next_report = t + report;
            }
            if (lm.peak > 0.95 || ls.peak > 0.95) std::printf("    clipping: raise --tx-att or lower --rx-gain\n");
            if (lm.rms < 0.01 || ls.rms < 0.01) std::printf("    weak signal: lower --tx-att or raise --rx-gain\n");
        }

        std::printf("\n== Summary ==\n");
        if (g_interrupted) std::printf("  stopped by Ctrl+C\n");
        if (tx_failed) {
            och_stats st{};
            st.struct_size = sizeof st;
            if (och_get_stats(tx, &st) == OCH_OK)
                std::printf("  TX stream failed (see \"TX failed\" above): running=%u transfer_errors=%" PRIu64
                            " underflows=%" PRIu64 " starvation=%" PRIu64 " usb_bytes=%" PRIu64 "\n",
                            st.running, st.transfer_errors, st.device_underflows, st.tx_starvation_events,
                            st.usb_bytes);
            std::printf("  the captures before the failure are judged below\n");
        }
        if (res.empty()) throw std::runtime_error("no usable capture");
        std::printf("  %zu captures over %.0f s (%.1f min)\n", res.size(), when.back(), when.back() / 60);
        double max_df = 0;
        for (const auto &r: res) max_df = std::max(max_df, std::abs(r.dfreq_hz));
        // Phase relative to the first capture, unwrapped along the run; linear trend.
        std::vector<double> rel(res.size());
        for (size_t n = 0; n < res.size(); ++n)
            rel[n] = n ? rel[n - 1] + wrap180(res[n].dphase_deg - res[n - 1].dphase_deg) : 0.0;
        double max_dev = 0;
        for (double v: rel) max_dev = std::max(max_dev, std::abs(v));
        double slope = 0;
        if (res.size() > 2) {
            double mt = 0, mp = 0;
            for (size_t n = 0; n < res.size(); ++n) {
                mt += when[n] / double(res.size());
                mp += rel[n] / double(res.size());
            }
            double num = 0, den = 0;
            for (size_t n = 0; n < res.size(); ++n) {
                num += (when[n] - mt) * (rel[n] - mp);
                den += (when[n] - mt) * (when[n] - mt);
            }
            if (den > 0) slope = num / den * 60;
        }
        auto line = [&](const char *tag, const char *what, const std::string &detail) {
            std::printf("  [%s] %-44s %s\n", tag, what, detail.c_str());
            if (std::strcmp(tag, "FAIL") == 0) exit_code = 1;
        };
        auto verdict = [](bool pass) { return pass ? "PASS" : "FAIL"; };
        char b[200];
        std::snprintf(b, sizeof b, "%d of %zu captures late, short or off the start tick", bad_timing, res.size());
        line(verdict(bad_timing == 0 && !tx_failed), "both boards start at the commanded tick", b);
        std::string lags;
        for (const auto &kv: lag_count)
            lags += (lags.empty() ? "" : ", ") + std::to_string(kv.first) + ": " + std::to_string(kv.second) + "x";
        line(verdict(lag_count.size() == 1 && std::abs(lag_count.begin()->first) <= 1), "sample alignment (MCS)",
             "lag " + lags);
        std::snprintf(b, sizeof b, "max |dfreq| %.3f Hz (free-running boards: ~100 Hz-10 kHz)", max_df);
        line(verdict(max_df < 1.0), "frequency locked (no drift between RX)", b);
        std::snprintf(b, sizeof b, "largest step between captures %.2f deg", max_step);
        line(verdict(max_step < 10.0), "no phase jumps", b);
        std::snprintf(b, sizeof b, "max %.2f deg from the first capture, trend %+.3f deg/min", max_dev, slope);
        if (long_run)
            line("INFO", "phase drift (temperature, not judged)", b);
        else
            line(verdict(max_dev < 5.0), "phase difference constant", b);
        if (do_sync) {
            std::snprintf(b, sizeof b, "max |interval - 40000000| = %" PRId64 " cycles, %d reading(s) off by >1",
                          max_sync_err, sync_bad);
            line(verdict(sync_bad == 0), "1 s TRIG interval on both boards", b);
        }
        std::snprintf(b, sizeof b, "min %.3f (low: noise, clipping or wrong wiring)", max_corr_drop);
        line(verdict(max_corr_drop > 0.5), "signal seen on both RX1", b);
        if (csv) std::printf("  every capture: %s\n", csv_path.c_str());
    } catch (const std::exception &e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        exit_code = 1;
    }
    stop = true;
    if (sender.joinable()) sender.join();
    for (auto *s: rx)
        if (s) och_destroy_stream(s);
    if (tx) {
        och_stop(tx, 1000);
        och_destroy_stream(tx);
    }
    for (auto *d: dev)
        if (d) och_close(d);
    if (csv) std::fclose(csv);
    return exit_code;
}
