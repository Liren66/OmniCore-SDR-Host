// SPDX-License-Identifier: GPL-3.0-or-later
// Wideband RX sweep with hardware frequency hopping: the same frequency grid,
// FFT stitching and output format as sweep.cpp, but the RX LO is stepped by the
// FPGA hop engine (AD9361 fastlock profiles, 10,000 hops/s by default, configurable
// 50 us..100 ms with zero-interruption live hot-switching) instead of one
// och_configure call per step. See docs/hopping.md and docs/sweep.md.
//
//   hop_sweep --start 70M --stop 6G --sweeps 100      (61.44 MSPS, about 16 ms per sweep)
//
// Which samples belong to which hop? The hop schedule is armed at a known
// sample time t0 and every hop lasts exactly --dwell-us, so sample time t lies
// in hop (t - t0) / dwell. The first --guard-us of every hop (PLL settling and
// the AD9361 digital filter delay) are skipped; the rest are FFT-averaged.
//
// --stream prints JSON lines on stdout ({"type":"meta"|"row"|"summary"}) in the
// same layout as sweep --stream, with "mode":"hop"; sweep_live.py uses this.
// It stops cleanly on Ctrl+C, SIGTERM, or "quit" / end of file on stdin, and
// always hands the AD9361 SPI back to the processor (och_hop_stop) on exit.
//
// Requires OmniCoreHost 0.9+ and firmware with hop=1 (SDK_CMD_1.3, OC_HOP_ENGINE_AXI).
// RX1 only; no transmitter is created.
#include <omnicore/och.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <iomanip>
#include <iostream>
#include <map>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

namespace {
    using clock_type = std::chrono::steady_clock;
    constexpr double pi = 3.14159265358979323846;
    std::atomic<bool> stop_requested{false};

    void on_signal(int) { stop_requested.store(true); }

    // "30.72M", "6G", "500k" -> number.
    double parse_number(const std::string &name, const std::string &text) {
        size_t used = 0;
        double v = 0;
        try {
            v = std::stod(text, &used);
        } catch (...) {
            throw std::invalid_argument("--" + name + ": not a number: " + text);
        }
        const std::string suffix = text.substr(used);
        if (suffix == "k" || suffix == "K")
            v *= 1e3;
        else if (suffix == "M")
            v *= 1e6;
        else if (suffix == "G")
            v *= 1e9;
        else if (!suffix.empty())
            throw std::invalid_argument("--" + name + ": unknown suffix in " + text);
        return v;
    }

    struct Options {
        std::string serial;
        double start = 70e6, stop = 6e9, rate = 61.44e6, bandwidth = 0, usable = 0.6, gain = 30;
        double dwell_us = 100, guard_us = 20, max_fps = 25;
        unsigned fft = 0, sweeps = 1, dc_bins = 5, spi_div = 4;
        bool stream = false;
    };

    void usage() {
        std::cout << "hop_sweep [options]\n"
                     "  --start HZ         first frequency shown (default 70M)\n"
                     "  --stop HZ          last frequency shown (default 6G)\n"
                     "  --rate HZ          sample rate (default 61.44M)\n"
                     "  --bandwidth HZ     RX analog bandwidth (default 0.9 x rate, max 56M)\n"
                     "  --usable F         fraction of each FFT kept, sets the step (default 0.6)\n"
                     "  --fft N            FFT size, power of two (default auto: fits down to 50 us)\n"
                     "  --gain DB          manual RX gain (default 30)\n"
                     "  --dwell-us US      time per hop, 50..100000 (default 100 = 10,000 hops/s)\n"
                     "  --guard-us US      PLL settling guard at hop start, 1..1000 (default 20)\n"
                     "  --dc-bins N        bins each side of DC to interpolate over (default 5)\n"
                     "  --spi-div N        hop engine SPI divider, 3..64 (default 4 = 25 MHz)\n"
                     "  --sweeps N         number of sweeps, 0 = until stopped (default 1)\n"
                     "  --max-fps F        rows per second written with --stream (default 25)\n"
                     "  --stream           JSON lines on stdout; stdin accepts \"quit\" and \"timing US [GUARD]\"\n"
                     "  --serial S         device serial\n";
    }

    Options parse(int argc, char **argv) {
        Options o;
        std::map<std::string, std::string> values;
        for (int i = 1; i < argc; ++i) {
            std::string a = argv[i];
            if (a == "-h" || a == "--help") {
                usage();
                std::exit(0);
            }
            if (a == "--stream") {
                o.stream = true;
                continue;
            }
            if (a.rfind("--", 0) != 0 || i + 1 >= argc) throw std::invalid_argument("bad argument: " + a);
            values[a.substr(2)] = argv[++i];
        }
        auto take = [&](const char *name, auto &field) {
            auto it = values.find(name);
            if (it == values.end()) return;
            if constexpr (std::is_same_v<std::decay_t<decltype(field)>, std::string>)
                field = it->second;
            else if constexpr (std::is_same_v<std::decay_t<decltype(field)>, unsigned>) {
                double v = parse_number(name, it->second);
                if (v < 0 || v != std::floor(v)) throw std::invalid_argument(std::string("--") + name + ": integer");
                field = unsigned(v);
            } else
                field = parse_number(name, it->second);
            values.erase(it);
        };
        take("serial", o.serial);
        take("start", o.start);
        take("stop", o.stop);
        take("rate", o.rate);
        take("bandwidth", o.bandwidth);
        take("usable", o.usable);
        take("gain", o.gain);
        take("dwell-us", o.dwell_us);
        take("guard-us", o.guard_us);
        take("max-fps", o.max_fps);
        take("fft", o.fft);
        take("sweeps", o.sweeps);
        take("dc-bins", o.dc_bins);
        take("spi-div", o.spi_div);
        if (!values.empty()) throw std::invalid_argument("unknown option --" + values.begin()->first);
        if (o.fft != 0 && (o.fft < 64 || o.fft > 8192 || (o.fft & (o.fft - 1))))
            throw std::invalid_argument("--fft must be 0 (auto) or a power of two in 64..8192");
        if (!(o.usable > 0.05 && o.usable <= 1)) throw std::invalid_argument("--usable must be in (0.05, 1]");
        if (!(o.stop > o.start)) throw std::invalid_argument("--stop must be above --start");
        if (o.stop <= 47e6 || o.start >= 6.2e9) throw std::invalid_argument("--start..--stop must overlap 47 MHz..6.2 GHz");
        if (o.gain != std::floor(o.gain)) throw std::invalid_argument("--gain must be whole dB");
        if (o.dwell_us < OCH_HOP_MIN_DWELL_US || o.dwell_us > OCH_HOP_MAX_DWELL_US)
            throw std::invalid_argument("--dwell-us must be in 50..100000");
        const double eff_guard = o.guard_us == 0 ? OCH_HOP_DEFAULT_GUARD_US : o.guard_us;
        if (!(eff_guard > 0 && eff_guard <= OCH_HOP_MAX_GUARD_US && eff_guard < o.dwell_us))
            throw std::invalid_argument("--guard-us must be > 0, <= 1000, and < --dwell-us");
        if (o.spi_div < 3 || o.spi_div > 64) throw std::invalid_argument("--spi-div must be 3..64");
        if (!(o.max_fps > 0)) o.max_fps = 25;
        if (o.bandwidth == 0) o.bandwidth = std::min(56e6, 0.9 * o.rate);
        return o;
    }

    // In-place radix-2 FFT on separate real/imaginary arrays with a precomputed table.
    class Fft {
    public:
        explicit Fft(unsigned n) : n_(n), rev_(n), cos_(n / 2), sin_(n / 2) {
            unsigned bits = 0;
            while ((1u << bits) < n) ++bits;
            for (unsigned i = 0; i < n; ++i) {
                unsigned r = 0;
                for (unsigned b = 0; b < bits; ++b)
                    if (i & (1u << b)) r |= 1u << (bits - 1 - b);
                rev_[i] = r;
            }
            for (unsigned k = 0; k < n / 2; ++k) {
                cos_[k] = float(std::cos(-2 * pi * k / n));
                sin_[k] = float(std::sin(-2 * pi * k / n));
            }
        }
        void run(float *re, float *im) const {
            for (unsigned i = 0; i < n_; ++i)
                if (i < rev_[i]) {
                    std::swap(re[i], re[rev_[i]]);
                    std::swap(im[i], im[rev_[i]]);
                }
            for (unsigned len = 2; len <= n_; len <<= 1) {
                const unsigned half = len / 2, stride = n_ / len;
                for (unsigned base = 0; base < n_; base += len)
                    for (unsigned j = 0; j < half; ++j) {
                        const float wr = cos_[j * stride], wi = sin_[j * stride];
                        const unsigned a = base + j, b = a + half;
                        const float tr = re[b] * wr - im[b] * wi, ti = re[b] * wi + im[b] * wr;
                        re[b] = re[a] - tr;
                        im[b] = im[a] - ti;
                        re[a] += tr;
                        im[a] += ti;
                    }
            }
        }

    private:
        unsigned n_;
        std::vector<unsigned> rev_;
        std::vector<float> cos_, sin_;
    };

    std::string base64(const void *data, size_t size) {
        static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        const auto *b = static_cast<const unsigned char *>(data);
        std::string out;
        out.reserve((size + 2) / 3 * 4);
        for (size_t i = 0; i < size; i += 3) {
            const uint32_t v = uint32_t(b[i]) << 16 | (i + 1 < size ? uint32_t(b[i + 1]) << 8 : 0) |
                               (i + 2 < size ? uint32_t(b[i + 2]) : 0);
            out += digits[v >> 18 & 63];
            out += digits[v >> 12 & 63];
            out += i + 1 < size ? digits[v >> 6 & 63] : '=';
            out += i + 2 < size ? digits[v & 63] : '=';
        }
        return out;
    }
} // namespace

int main(int argc, char **argv) {
    try {
        Options o = parse(argc, argv);
        std::signal(SIGINT, on_signal);
#ifdef SIGTERM
        std::signal(SIGTERM, on_signal);
#endif
        struct TimingReq {
            double dwell_us, guard_us;
        };
        std::mutex req_mutex;
        std::deque<TimingReq> pending_timings;
        if (o.stream) {
            // Windows cannot deliver SIGINT to a child process without a console:
            // the parent writes "quit" (or closes stdin) to stop us cleanly, or
            // "timing <dwell_us> [guard_us]" to hot-switch hop timing on the fly.
            std::thread([&] {
                std::string line;
                while (std::getline(std::cin, line)) {
                    if (line == "quit" || line == "stop") break;
                    if (line.rfind("timing ", 0) == 0) {
                        std::istringstream ss(line.substr(7));
                        double dw = 0, gw = 0;
                        if ((ss >> dw)) {
                            if (!(ss >> gw)) gw = 0;
                            std::lock_guard<std::mutex> lk(req_mutex);
                            pending_timings.push_back({dw, gw});
                        }
                    }
                }
                stop_requested.store(true);
            }).detach();
        }
        std::ostream &info = o.stream ? std::cerr : std::cout;

        och::device dev(o.serial);
        // och_open already stops hopping left over by a killed process; only the capability is checked here.
        if (!dev.hop_status().capable)
            throw std::runtime_error("firmware has no hop engine (hop=1 required, SDK_CMD_1.3 or later)");
        auto config = och::default_config();
        config.sample_rate = uint32_t(std::lround(o.rate));
        config.rx_mask = 1;
        config.tx_mask = 0;
        config.rx_frequency = 1000000000ULL;
        config.rx_bandwidth = uint32_t(std::lround(o.bandwidth));
        config.rx_agc = 0;
        config.rx_gain[0] = o.gain;
        dev.configure(config);
        config = dev.config();
        const double rate = config.sample_rate; // applied rate (may differ by a few Hz)

        och_hop_plan plan = och::default_hop_plan();
        plan.flags = OCH_HOP_LOOP | OCH_HOP_RX_EN | OCH_HOP_LOCK_MON;
        plan.spi_div = o.spi_div;
        const och_hop_timing init_t = och::set_hop_plan_timing(plan, config.sample_rate, o.dwell_us, o.guard_us);
        uint32_t dwell = init_t.dwell_ticks;
        uint32_t guard = init_t.guard_ticks;
        if (o.fft == 0) {
            const uint32_t d50 = uint32_t(std::llround(50e-6 * rate));
            const uint32_t avail = (o.stream && init_t.actual_guard_us <= 42.0 && d50 > guard)
                                           ? std::min(init_t.active_ticks, d50 - guard)
                                           : init_t.active_ticks;
            unsigned f = 2048;
            while (f > 64 && f > avail) f >>= 1;
            o.fft = f;
        }
        if (init_t.active_ticks < o.fft)
            throw std::invalid_argument("dwell minus guard is shorter than --fft; raise --dwell-us, lower --guard-us, or lower --fft");

        // Same uniform grid as sweep.cpp: each step keeps `kept` FFT bins around its LO.
        unsigned kept = std::max(2u, unsigned(std::lround(o.fft * o.usable / 2)) * 2);
        const double bin_hz = rate / o.fft;
        const double step_hz = kept * bin_hz;
        const unsigned steps = unsigned(std::ceil((o.stop - o.start) / step_hz));
        if (steps > 1024) throw std::invalid_argument("more than 1024 steps; raise --usable or --rate, or narrow the range");
        double origin = o.start;
        const double span = step_hz * (steps - 1);
        if (origin + step_hz * 0.5 + span > 6.2e9) origin = 6.2e9 - span - step_hz * 0.5;
        if (origin + step_hz * 0.5 < 47e6) origin = 47e6 - step_hz * 0.5;
        std::vector<uint64_t> centers(steps);
        for (unsigned k = 0; k < steps; ++k) centers[k] = uint64_t(std::llround(origin + step_hz * (k + 0.5)));
        if (centers.front() < 47000000ULL || centers.back() > 6200000000ULL)
            throw std::invalid_argument("LO would leave 47 MHz..6.2 GHz; move --start/--stop inward");
        const double first_bin_hz = double(centers.front()) - kept / 2.0 * bin_hz;
        const size_t row_bins = size_t(steps) * kept;

        unsigned average = init_t.active_ticks / o.fft; // FFTs averaged per hop
        uint32_t used = average * o.fft;

        // Dictionary entry k = step k; the sequence visits them in order and loops.
        std::vector<och_hop_channel> channels(steps);
        std::vector<och_hop_step> sequence(steps);
        for (unsigned k = 0; k < steps; ++k) {
            channels[k] = {};
            channels[k].struct_size = sizeof(och_hop_channel);
            channels[k].frequency_hz = centers[k];
            channels[k].gain_or_atten_db = o.gain;
            sequence[k] = {};
            sequence[k].rx_id = uint16_t(k);
            sequence[k].tx_id = OCH_HOP_SKIP_ID;
        }
        plan.rx_channels = channels.data();
        plan.rx_channel_count = channels.size();
        plan.steps = sequence.data();
        plan.step_count = sequence.size();
        och::set_hop_plan_timing(plan, config.sample_rate, o.dwell_us, o.guard_us);

        info << "Hop sweep " << centers.front() / 1e6 << ".." << centers.back() / 1e6 << " MHz LO, " << steps
             << " steps of " << step_hz / 1e6 << " MHz, " << rate / 1e6 << " MSPS, FFT " << o.fft << " x " << average
             << ", " << dwell / rate * 1e6 << " us per hop (" << std::lround(rate / dwell) << " hops/s)\n";
        const auto cal_began = clock_type::now();
        dev.hop_prepare(plan);
        const double calibration_ms = std::chrono::duration<double, std::milli>(clock_type::now() - cal_began).count();
        info << "Fastlock calibration and table upload: " << std::fixed << std::setprecision(1) << calibration_ms
             << " ms\n"
             << std::defaultfloat;

        och::check(och_set_time(dev.native_handle(), 0, 0));
        och_time_status ts{};
        ts.struct_size = sizeof ts;
        och::check(och_get_time(dev.native_handle(), &ts));
        const uint64_t t0 = ts.now + uint64_t(rate / 2); // hop 0 starts 0.5 s from now

        auto args = och::stream_args(OCH_RX);
        args.format = OCH_SC16;
        args.transfer_bytes = 196608;
        args.start_flags = OCH_RX_TIMED; // continuous, first sample exactly at t0
        args.start_time_lo = uint32_t(t0 & 0xffffffffULL);
        args.start_time_hi = uint32_t(t0 >> 32);
        och::stream rx(dev, args);
        dev.hop_arm(t0, plan.flags, dwell, guard, o.spi_div);
        // Whatever happens next, the SPI goes back to the processor before the device closes.
        struct HopGuard {
            och_device *d;
            bool armed = true;
            ~HopGuard() {
                if (armed) (void) och_hop_stop(d, nullptr);
            }
        } hop_guard{dev.native_handle()};
        rx.start();

        double sweep_seconds = double(steps) * dwell / rate; // exact, set by the hop schedule
        if (o.stream)
            std::cout << std::setprecision(12) << "{\"type\":\"meta\",\"mode\":\"hop\",\"sample_rate\":" << rate
                      << ",\"bandwidth\":" << config.rx_bandwidth << ",\"gain_db\":" << o.gain << ",\"fft\":" << o.fft
                      << ",\"average\":" << average << ",\"kept_bins\":" << kept << ",\"steps\":" << steps
                      << ",\"step_hz\":" << step_hz << ",\"bin_hz\":" << bin_hz << ",\"first_bin_hz\":" << first_bin_hz
                      << ",\"row_bins\":" << row_bins << ",\"dwell_us\":" << dwell / rate * 1e6
                      << ",\"guard_us\":" << guard / rate * 1e6 << ",\"hops_per_second\":" << rate / dwell
                      << ",\"sweep_seconds\":" << sweep_seconds << ",\"calibration_ms\":" << calibration_ms << "}"
                      << std::endl;

        std::vector<float> window(o.fft);
        double window_sum = 0;
        for (unsigned i = 0; i < o.fft; ++i) {
            window[i] = float(0.5 - 0.5 * std::cos(2 * pi * i / o.fft)); // Hann
            window_sum += window[i];
        }
        // Same scale as sweep.cpp (fc32 samples, full-scale tone -> 0 dBFS); sc16 full scale is 32768.
        double norm = 1.0 / (window_sum * window_sum * average * 32768.0 * 32768.0);

        const Fft fft(o.fft);
        std::vector<int16_t> buffer(65536 * 2), hop_iq(size_t(used) * 2);
        std::vector<float> re(o.fft), im(o.fft);
        std::vector<double> power(o.fft), shifted(o.fft);
        std::vector<float> row(row_bins, -200.0f), shown(row_bins, -200.0f);
        bool shown_valid = false;

        struct TimingTrans {
            uint64_t effective_time_ticks, effective_hop_index;
            uint32_t dwell_ticks, guard_ticks;
        };
        std::deque<TimingTrans> transitions;

        uint64_t expected = 0, in_hop = 0, step = 0, sweeps_done = 0, rx_gaps = 0, host_dropped = 0;
        uint64_t epoch_t0 = t0, epoch_hop0 = 0;
        bool synced = false;
        och_hop_status hs{};
        const auto run_began = clock_type::now();
        auto last_row = run_began - std::chrono::hours(1), last_status = last_row;
        const auto row_interval = std::chrono::duration<double>(1.0 / o.max_fps);

        auto apply_pending_timings = [&] {
            for (;;) {
                TimingReq req{};
                {
                    std::lock_guard<std::mutex> lk(req_mutex);
                    if (pending_timings.empty()) break;
                    req = pending_timings.front();
                    pending_timings.pop_front();
                }
                try {
                    const och_hop_timing tr = dev.set_hop_timing(req.dwell_us, req.guard_us);
                    if (tr.active_ticks < o.fft) {
                        info << "skip timing " << req.dwell_us << " us: active samples (" << tr.active_ticks
                             << ") < fft (" << o.fft << ")\n";
                        continue;
                    }
                    transitions.push_back(
                            {tr.effective_time_ticks, tr.effective_hop_index, tr.dwell_ticks, tr.guard_ticks});
                    const unsigned new_avg = tr.active_ticks / o.fft;
                    const double new_sweep_s = double(steps) * tr.dwell_ticks / rate;
                    if (o.stream)
                        std::cout << std::setprecision(12) << "{\"type\":\"timing\",\"dwell_us\":"
                                  << tr.actual_dwell_us << ",\"guard_us\":" << tr.actual_guard_us
                                  << ",\"hops_per_second\":" << tr.hops_per_second
                                  << ",\"sweep_seconds\":" << new_sweep_s << ",\"average\":" << new_avg
                                  << ",\"effective_time_ticks\":" << tr.effective_time_ticks
                                  << ",\"effective_hop_index\":" << tr.effective_hop_index << "}" << std::endl;
                } catch (const std::exception &e) {
                    info << "timing error: " << e.what() << '\n';
                }
            }
        };

        auto finish_hop = [&](size_t k) {
            std::fill(power.begin(), power.end(), 0.0);
            for (unsigned a = 0; a < average; ++a) {
                const int16_t *p = hop_iq.data() + size_t(a) * o.fft * 2;
                for (unsigned i = 0; i < o.fft; ++i) {
                    re[i] = p[2 * i] * window[i];
                    im[i] = p[2 * i + 1] * window[i];
                }
                fft.run(re.data(), im.data());
                for (unsigned i = 0; i < o.fft; ++i) power[i] += double(re[i]) * re[i] + double(im[i]) * im[i];
            }
            // fftshift, then interpolate over the DC (LO leakage) bins, as sweep.cpp does.
            for (unsigned i = 0; i < o.fft; ++i) shifted[i] = power[(i + o.fft / 2) % o.fft] * norm;
            if (o.dc_bins && o.dc_bins + 1 < o.fft / 2) {
                const unsigned c = o.fft / 2, lo = c - o.dc_bins - 1, hi = c + o.dc_bins + 1;
                for (unsigned i = lo + 1; i < hi; ++i)
                    shifted[i] = shifted[lo] + (shifted[hi] - shifted[lo]) * double(i - lo) / double(hi - lo);
            }
            const unsigned first = o.fft / 2 - kept / 2;
            for (unsigned j = 0; j < kept; ++j)
                row[k * kept + j] = float(10 * std::log10(shifted[first + j] + 1e-20));
        };

        // Sweeps finish faster than anyone can read them: rows written with --stream
        // are the max-hold of all sweeps since the previous row, so no burst is lost.
        auto finish_sweep = [&](bool force) {
            if (!shown_valid)
                shown = row;
            else
                for (size_t i = 0; i < row_bins; ++i) shown[i] = std::max(shown[i], row[i]);
            shown_valid = true;
            const auto now = clock_type::now();
            if (!force && now - last_row < row_interval) return;
            last_row = now;
            if (now - last_status > std::chrono::milliseconds(250)) {
                hs = dev.hop_status();
                last_status = now;
            }
            const double elapsed = std::chrono::duration<double>(now - run_began).count();
            const double per_second = elapsed > 0 ? sweeps_done / elapsed : 0;
            if (o.stream) {
                std::cout << std::fixed << std::setprecision(4) << "{\"type\":\"row\",\"sweep\":" << sweeps_done - 1
                          << ",\"seconds\":" << std::setprecision(6) << sweep_seconds
                          << ",\"sweeps_per_second\":" << std::setprecision(2) << per_second
                          << ",\"completed_hops\":" << hs.completed_hops << ",\"rx_unlocks\":" << hs.rx_unlocks
                          << ",\"spi_underruns\":" << hs.spi_underruns << ",\"radio_underruns\":" << hs.radio_underruns
                          << ",\"max_rx_lock_us\":" << hs.max_rx_lock_10ns * 0.01 << ",\"rx_gaps\":" << rx_gaps
                          << ",\"host_dropped\":" << host_dropped << ",\"db\":\""
                          << base64(shown.data(), shown.size() * sizeof(float)) << "\"}" << std::endl;
            } else {
                const auto peak = std::max_element(shown.begin(), shown.end());
                const double peak_hz = first_bin_hz + double(peak - shown.begin()) * bin_hz;
                info << "sweep " << sweeps_done << ": " << std::fixed << std::setprecision(2) << sweep_seconds * 1e3
                     << " ms, " << std::setprecision(1) << per_second << " sweeps/s, hops " << hs.completed_hops
                     << ", unlocks " << hs.rx_unlocks << ", underruns " << hs.spi_underruns + hs.radio_underruns
                     << ", RX gaps " << rx_gaps << ", peak " << *peak << " dBFS at " << std::setprecision(2)
                     << peak_hz / 1e6 << " MHz\n"
                     << std::defaultfloat;
            }
            shown_valid = false;
        };

        while (!stop_requested.load()) {
            apply_pending_timings();
            size_t got = 0;
            och_metadata meta{};
            const int rc = rx.recv(buffer.data(), 65536, got, meta, 50);
            if (rc == OCH_TIMEOUT) continue;
            och::check(rc);
            if (!got) continue;
            if (!(meta.flags & OCH_META_HAS_TIME)) throw std::runtime_error("RX block without hardware time");
            if (meta.flags & (OCH_META_DEVICE_OVERFLOW | OCH_META_HOST_OVERFLOW)) {
                ++rx_gaps;
                info << "RX gap #" << rx_gaps << " at sweep " << sweeps_done << ":"
                     << ((meta.flags & OCH_META_DEVICE_OVERFLOW)
                                 ? " device_overflow(dropped=" + std::to_string(meta.device_dropped_samples) + ")"
                                 : "")
                     << ((meta.flags & OCH_META_HOST_OVERFLOW)
                                 ? " host_overflow(dropped=" + std::to_string(meta.host_dropped_samples) + ")"
                                 : "")
                     << '\n';
            }
            host_dropped += meta.host_dropped_samples;
            uint64_t t = meta.time_ticks;
            size_t i = 0;
            if (t + got <= t0) continue;
            if (t < t0) {
                i = size_t(t0 - t);
                t = t0;
            }
            if (!synced || t != expected) { // first block or after a gap: locate the hop from the time
                while (!transitions.empty() && t >= transitions.front().effective_time_ticks) {
                    const auto tr = transitions.front();
                    transitions.pop_front();
                    dwell = tr.dwell_ticks;
                    guard = tr.guard_ticks;
                    average = std::max(1u, (dwell - guard) / o.fft);
                    used = average * o.fft;
                    hop_iq.resize(size_t(used) * 2);
                    norm = 1.0 / (window_sum * window_sum * average * 32768.0 * 32768.0);
                    sweep_seconds = double(steps) * dwell / rate;
                    epoch_t0 = tr.effective_time_ticks;
                    epoch_hop0 = tr.effective_hop_index;
                }
                const uint64_t rel = t - epoch_t0;
                step = (epoch_hop0 + rel / dwell) % steps;
                in_hop = rel % dwell;
                synced = true;
            }
            expected = meta.time_ticks + got;
            for (; i < got; ++i, ++t) {
                while (!transitions.empty() && t >= transitions.front().effective_time_ticks) {
                    const auto tr = transitions.front();
                    transitions.pop_front();
                    dwell = tr.dwell_ticks;
                    guard = tr.guard_ticks;
                    average = std::max(1u, (dwell - guard) / o.fft);
                    used = average * o.fft;
                    hop_iq.resize(size_t(used) * 2);
                    norm = 1.0 / (window_sum * window_sum * average * 32768.0 * 32768.0);
                    sweep_seconds = double(steps) * dwell / rate;
                    epoch_t0 = tr.effective_time_ticks;
                    epoch_hop0 = tr.effective_hop_index;
                    step = epoch_hop0 % steps;
                    in_hop = t - epoch_t0;
                }
                if (in_hop >= guard && in_hop < guard + used) {
                    const size_t at = size_t(in_hop - guard) * 2;
                    hop_iq[at] = buffer[2 * i];
                    hop_iq[at + 1] = buffer[2 * i + 1];
                }
                if (++in_hop == guard + used) {
                    finish_hop(size_t(step));
                    if (step + 1 == steps) {
                        ++sweeps_done;
                        const bool last = o.sweeps && sweeps_done >= o.sweeps;
                        finish_sweep(sweeps_done == 1 || last);
                        if (last) stop_requested.store(true);
                    }
                }
                if (in_hop == dwell) {
                    in_hop = 0;
                    step = step + 1 == steps ? 0 : step + 1;
                }
            }
        }

        const auto fin = dev.hop_stop();
        hop_guard.armed = false;
        rx.stop();
        const auto stats = rx.stats();
        rx.close();
        dev.close();
        const bool clean = !fin.spi_underruns && !fin.radio_underruns && !fin.rx_unlocks && !rx_gaps && !host_dropped;
        if (o.stream)
            std::cout << "{\"type\":\"summary\",\"summary\":{\"mode\":\"hop\",\"sweeps\":" << sweeps_done
                      << ",\"completed_hops\":" << fin.completed_hops << ",\"spi_underruns\":" << fin.spi_underruns
                      << ",\"radio_underruns\":" << fin.radio_underruns << ",\"rx_unlocks\":" << fin.rx_unlocks
                      << ",\"rx_gaps\":" << rx_gaps << ",\"host_dropped_samples\":" << host_dropped
                      << ",\"device_overflows\":" << stats.device_overflows << "}}" << std::endl;
        info << "done: " << sweeps_done << " sweeps, " << fin.completed_hops << " hops, SPI underruns "
             << fin.spi_underruns << ", radio underruns " << fin.radio_underruns << ", RX unlocks " << fin.rx_unlocks
             << ", RX gaps " << rx_gaps << ", host dropped " << host_dropped << '\n';
        return clean ? 0 : 1;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
