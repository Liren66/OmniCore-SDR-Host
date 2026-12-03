// Extended DeviceSession features: AD9361 hardware FIR & clocks, Fastlock frequency hopping,
// multi-board sync / MCS, USB-C power status, raw SDK commands, and CH32 bridge firmware info.
// Built solely against the public C ABI (<omnicore/och.h>).
#include "DeviceSession.hpp"
#include "MxConvert.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

using namespace omnicore_mex;

namespace {
    const mxArray *field_or_null(const mxArray *s, const char *name) {
        if (!s || mxIsEmpty(s)) return nullptr;
        return mxGetField(s, 0, name);
    }

    void check_struct(const mxArray *s, const char *what) {
        if (!s || mxIsEmpty(s)) return;
        if (!mxIsStruct(s) || mxGetNumberOfElements(s) != 1)
            throw invalid_argument(std::string(what) + " must be a scalar struct");
    }

    void check_allowed_fields(const mxArray *s, const std::vector<const char *> &allowed, const char *what) {
        if (!s || mxIsEmpty(s)) return;
        check_struct(s, what);
        const int nf = mxGetNumberOfFields(s);
        for (int i = 0; i < nf; ++i) {
            const char *fn = mxGetFieldNameByNumber(s, i);
            bool ok = false;
            for (const char *a: allowed) {
                if (std::strcmp(fn, a) == 0) {
                    ok = true;
                    break;
                }
            }
            if (!ok) throw invalid_argument(std::string("unknown ") + what + " field '" + fn + "'");
        }
    }

    std::vector<uint64_t> to_u64_hz_vector(const mxArray *a, const char *what) {
        const auto v = to_vector(a, what);
        std::vector<uint64_t> out(v.size());
        for (size_t i = 0; i < v.size(); ++i) {
            if (!std::isfinite(v[i]) || v[i] < 0 || v[i] > 9007199254740992.0)
                throw invalid_argument(std::string(what) + " frequencies must be non-negative finite Hz");
            out[i] = static_cast<uint64_t>(std::llround(v[i]));
        }
        return out;
    }

    mxArray *fir_to_struct(const och_fir_config &f) {
        return StructBuilder()
                .add("Direction", make_string(f.direction == OCH_TX ? "tx" : "rx"))
                .add("ChannelMask", make_double(double(f.channel_mask)))
                .add("Factor", make_double(double(f.factor)))
                .add("TapCount", make_double(double(f.tap_count)))
                .add("GainDb", make_double(double(f.gain_db)))
                .add("Enabled", make_bool(f.enabled != 0))
                .add("Verified", make_bool(f.verified != 0))
                .add("Crc32", make_double(double(f.crc32)))
                .add("Coefficients", make_int16_row(f.coefficients, f.tap_count))
                .build();
    }

    mxArray *clock_to_struct(const och_clock_config &c) {
        auto make_names = [](const char *const names[6]) {
            mxArray *cell = mxCreateCellMatrix(1, 6);
            for (mwIndex i = 0; i < 6; ++i) mxSetCell(cell, i, make_string(names[i]));
            return cell;
        };
        static const char *const rx_names[6] = {"BBPLL", "ADC", "R2", "R1", "RF", "SampleRate"};
        static const char *const tx_names[6] = {"BBPLL", "DAC", "T2", "T1", "TF", "SampleRate"};
        std::vector<double> rx(6), tx(6);
        for (int i = 0; i < 6; ++i) {
            rx[i] = double(c.rx_hz[i]);
            tx[i] = double(c.tx_hz[i]);
        }
        return StructBuilder()
                .add("ReferenceHz", make_double(double(c.reference_hz)))
                .add("Rx", make_row(rx))
                .add("Tx", make_row(tx))
                .add("RxStageNames", make_names(rx_names))
                .add("TxStageNames", make_names(tx_names))
                .build();
    }

    mxArray *hop_status_to_struct(const och_hop_status &s) {
        return StructBuilder()
                .add("Capable", make_bool(s.capable != 0))
                .add("Armed", make_bool(s.armed != 0))
                .add("Running", make_bool(s.running != 0))
                .add("PreloadReady", make_bool(s.preload_ready != 0))
                .add("SpiBusy", make_bool(s.spi_busy != 0))
                .add("SpiOwnedPl", make_bool(s.spi_owned_pl != 0))
                .add("TimeValid", make_bool(s.time_valid != 0))
                .add("RxLock", make_bool(s.rx_lock != 0))
                .add("TxLock", make_bool(s.tx_lock != 0))
                .add("ActiveSlot", make_double(double(s.active_slot)))
                .add("PreloadState", make_double(double(s.preload_state)))
                .add("SeqPtr", make_double(double(s.seq_ptr)))
                .add("SpiDiv", make_double(double(s.spi_div)))
                .add("CompletedHops", make_uint64(s.completed_hops))
                .add("SpiUnderruns", make_double(double(s.spi_underruns)))
                .add("RadioUnderruns", make_double(double(s.radio_underruns)))
                .add("RxUnlocks", make_double(double(s.rx_unlocks)))
                .add("TxUnlocks", make_double(double(s.tx_unlocks)))
                .add("MaxRxLockNs", make_double(double(s.max_rx_lock_10ns) * 10.0))
                .add("MaxTxLockNs", make_double(double(s.max_tx_lock_10ns) * 10.0))
                .add("LastRxLockNs", make_double(double(s.last_rx_lock_10ns) * 10.0))
                .add("LastTxLockNs", make_double(double(s.last_tx_lock_10ns) * 10.0))
                .build();
    }

    mxArray *hop_timing_to_struct(const och_hop_timing &t) {
        return StructBuilder()
                .add("SampleRate", make_double(double(t.sample_rate_hz)))
                .add("DwellUs", make_double(t.dwell_us))
                .add("GuardUs", make_double(t.guard_us))
                .add("DwellTicks", make_double(double(t.dwell_ticks)))
                .add("GuardTicks", make_double(double(t.guard_ticks)))
                .add("ActiveTicks", make_double(double(t.active_ticks)))
                .add("Running", make_bool(t.running != 0))
                .add("ActualDwellUs", make_double(t.actual_dwell_us))
                .add("ActualGuardUs", make_double(t.actual_guard_us))
                .add("ActiveUs", make_double(t.active_us))
                .add("HopsPerSecond", make_double(t.hops_per_second))
                .add("EffectiveTimeTicks", make_uint64(t.effective_time_ticks))
                .add("EffectiveHopIndex", make_uint64(t.effective_hop_index))
                .build();
    }

    mxArray *sync_status_to_struct(const och_sync_status &s) {
        return StructBuilder()
                .add("Capable", make_bool(s.capable != 0))
                .add("Ref40Present", make_bool(s.ref40_present != 0))
                .add("Ref40Hz", make_double(double(s.ref40_hz)))
                .add("RefOut", make_bool(s.ref_out != 0))
                .add("TrigOut", make_bool(s.trig_out != 0))
                .add("TrigFalling", make_bool(s.trig_falling != 0))
                .add("TrigWidth", make_double(double(s.trig_width)))
                .add("TrigPeriod", make_double(double(s.trig_period)))
                .add("Armed", make_bool(s.armed != 0))
                .add("Loopback", make_bool(s.loopback != 0))
                .add("TimePpsSync", make_bool(s.time_pps_sync != 0))
                .add("SyncCount", make_double(double(s.sync_count)))
                .add("SyncInterval", make_double(double(s.sync_interval)))
                .add("PpsCount", make_double(double(s.pps_count)))
                .add("PpsInterval", make_double(double(s.pps_interval)))
                .add("TrigCount", make_double(double(s.trig_count)))
                .add("McsStep", make_double(double(s.mcs_step)))
                .add("McsDone", make_bool(s.mcs_done != 0))
                .add("Version", make_double(double(s.version)))
                .build();
    }

    std::vector<och_hop_channel> build_hop_channels(const mxArray *freq_mx, const mxArray *gain_mx,
                                                    const mxArray *raw_mx, double default_gain, bool is_tx,
                                                    bool atten_given) {
        if (!freq_mx || mxIsEmpty(freq_mx)) return {};
        const auto freqs = to_u64_hz_vector(freq_mx, is_tx ? "TxFrequencies" : "RxFrequencies");
        const size_t n = freqs.size();
        std::vector<double> vals(n, default_gain);
        if (gain_mx && !mxIsEmpty(gain_mx)) {
            const auto v = to_vector(gain_mx, is_tx ? (atten_given ? "TxAttenuations" : "TxGains") : "RxGains");
            if (v.size() == 1)
                std::fill(vals.begin(), vals.end(), v[0]);
            else if (v.size() == n)
                vals = v;
            else
                throw invalid_argument("hop gain/attenuation vector length must match frequency vector or be scalar");
            if (is_tx && !atten_given) {
                for (double &x: vals) x = 89.75 - x;
            }
        }
        std::vector<uint8_t> raw_bytes;
        const bool has_raw = raw_mx && !mxIsEmpty(raw_mx);
        if (has_raw) raw_bytes = to_uint8_matrix(raw_mx, n, 32, is_tx ? "TxRaw" : "RxRaw");
        std::vector<och_hop_channel> chs(n, och_struct<och_hop_channel>());
        for (size_t i = 0; i < n; ++i) {
            chs[i].frequency_hz = freqs[i];
            chs[i].gain_or_atten_db = vals[i];
            chs[i].has_raw = has_raw ? 1u : 0u;
            if (has_raw) std::memcpy(chs[i].raw, raw_bytes.data() + i * 32, 32);
        }
        return chs;
    }

    uint32_t apply_hop_flag(uint32_t flags, const mxArray *s, const char *name, uint32_t bit) {
        if (const mxArray *v = field_or_null(s, name)) {
            if (to_bool(v, name))
                flags |= bit;
            else
                flags &= ~bit;
        }
        return flags;
    }

    void extract_chain(const mxArray *a, uint32_t out[6], const char *what) {
        const auto v = to_vector(a, what);
        if (v.size() != 6) throw invalid_argument(std::string(what) + " must be a 6-element vector of Hz");
        for (size_t i = 0; i < 6; ++i) {
            if (!std::isfinite(v[i]) || v[i] <= 0 || v[i] != std::floor(v[i]) || v[i] > 4294967295.0)
                throw invalid_argument(std::string(what) + " entries must be positive 32-bit integers");
            out[i] = static_cast<uint32_t>(std::llround(v[i]));
        }
    }
} // namespace

namespace omnicore_mex {
    mxArray *firmware_info_to_struct(const och_firmware_info &f);
}

mxArray *DeviceSession::fir_get(och_direction dir) const {
    auto f = och_struct<och_fir_config>();
    std::lock_guard<std::mutex> lock(mutex_);
    check(och_get_fir(dev_, dir, &f), "get_fir");
    return fir_to_struct(f);
}

mxArray *DeviceSession::fir_set(och_direction dir, const mxArray *opts) {
    check_allowed_fields(opts, {"Coefficients", "Factor", "GainDb", "ChannelMask", "Enable"}, "FIR options");
    const mxArray *coef_mx = field_or_null(opts, "Coefficients");
    if (!coef_mx || mxIsEmpty(coef_mx)) throw invalid_argument("setFir requires non-empty Coefficients");
    const auto taps = to_int16_vector(coef_mx, "Coefficients");
    if (taps.size() < 16 || taps.size() > 128 || taps.size() % 16 != 0)
        throw invalid_argument("FIR Coefficients length must be 16..128 in multiples of 16");

    auto cfg = och_struct<och_fir_config>();
    cfg.direction = dir;
    cfg.channel_mask = 3;
    cfg.factor = 1;
    cfg.tap_count = static_cast<uint32_t>(taps.size());
    cfg.gain_db = 0;
    std::memcpy(cfg.coefficients, taps.data(), taps.size() * sizeof(int16_t));

    if (const mxArray *v = field_or_null(opts, "ChannelMask")) {
        const double m = to_scalar(v, "ChannelMask");
        if (m < 0 || m > 3 || m != std::floor(m)) throw invalid_argument("ChannelMask must be 3");
        cfg.channel_mask = static_cast<uint32_t>(m);
    }
    if (const mxArray *v = field_or_null(opts, "Factor")) {
        const double f = to_scalar(v, "Factor");
        if (f != 1.0 && f != 2.0 && f != 4.0) throw invalid_argument("Factor must be 1, 2 or 4");
        cfg.factor = static_cast<uint32_t>(f);
    }
    if (const mxArray *v = field_or_null(opts, "GainDb")) {
        const double g = to_scalar(v, "GainDb");
        if (g != std::floor(g) || g < -12.0 || g > 6.0)
            throw invalid_argument("GainDb must be an integer in {-12, -6, 0, 6}");
        cfg.gain_db = static_cast<int32_t>(std::llround(g));
    }
    const mxArray *enable_mx = field_or_null(opts, "Enable");
    const bool has_enable = enable_mx && !mxIsEmpty(enable_mx);
    const bool enable_val = has_enable ? to_bool(enable_mx, "Enable") : false;

    std::lock_guard<std::mutex> lock(mutex_);
    check(och_set_fir(dev_, &cfg), "set_fir");
    if (has_enable) {
        auto other = och_struct<och_fir_config>();
        check(och_get_fir(dev_, dir == OCH_RX ? OCH_TX : OCH_RX, &other), "get_fir");
        const uint32_t rx_en = dir == OCH_RX ? uint32_t(enable_val ? 1 : 0) : other.enabled;
        const uint32_t tx_en = dir == OCH_TX ? uint32_t(enable_val ? 1 : 0) : other.enabled;
        check(och_set_fir_enabled(dev_, rx_en, tx_en), "set_fir_enabled");
    }
    auto out = och_struct<och_fir_config>();
    check(och_get_fir(dev_, dir, &out), "get_fir");
    return fir_to_struct(out);
}

void DeviceSession::fir_enable(bool rx_enabled, bool tx_enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    check(och_set_fir_enabled(dev_, rx_enabled ? 1u : 0u, tx_enabled ? 1u : 0u), "set_fir_enabled");
}

mxArray *DeviceSession::clock_get() const {
    auto c = och_struct<och_clock_config>();
    std::lock_guard<std::mutex> lock(mutex_);
    check(och_get_clock(dev_, &c), "get_clock");
    return clock_to_struct(c);
}

mxArray *DeviceSession::clock_set(const mxArray *rx_chain, const mxArray *tx_chain, Warnings &warnings) {
    auto c = och_struct<och_clock_config>();
    extract_chain(rx_chain, c.rx_hz, "RxChain");
    extract_chain(tx_chain, c.tx_hz, "TxChain");

    const uint32_t old_rate = config().sample_rate;
    const bool time_was_valid = time().valid;
    std::lock_guard<std::mutex> lock(mutex_);
    check(och_set_clock(dev_, &c), "set_clock");
    refresh_config_locked(old_rate, time_was_valid, warnings);
    auto out = och_struct<och_clock_config>();
    check(och_get_clock(dev_, &out), "get_clock");
    return clock_to_struct(out);
}

mxArray *DeviceSession::set_sample_rate(uint32_t rate_hz, Warnings &warnings) {
    const uint32_t old_rate = config().sample_rate;
    const bool time_was_valid = time().valid;
    std::lock_guard<std::mutex> lock(mutex_);
    check(och_set_sample_rate(dev_, rate_hz), "set_sample_rate");
    refresh_config_locked(old_rate, time_was_valid, warnings);
    auto out = och_struct<och_clock_config>();
    check(och_get_clock(dev_, &out), "get_clock");
    return clock_to_struct(out);
}

mxArray *DeviceSession::test_reference() const {
    auto r = och_struct<och_reference_test_result>();
    std::lock_guard<std::mutex> lock(mutex_);
    check(och_test_reference(dev_, &r), "test_reference");
    return StructBuilder()
            .add("GpioVerified", make_bool(r.gpio_verified != 0))
            .add("ChipVerified", make_bool(r.chip_verified != 0))
            .add("VisualConfirmationRequired", make_bool(r.visual_confirmation_required != 0))
            .build();
}

mxArray *DeviceSession::hop_prepare(const mxArray *plan_mx) {
    check_allowed_fields(plan_mx,
                         {"RxFrequencies", "RxGains", "RxRaw", "TxFrequencies", "TxAttenuations", "TxGains", "TxRaw",
                          "Steps", "DwellUs", "GuardUs", "DwellTicks", "GuardTicks", "Loop", "TrimGhz", "BlankTx",
                          "LockMon", "RxEnable", "TxEnable", "SpiDiv"},
                         "hop plan");

    const och_config cfg = config();
    const double def_rx_gain = std::floor(std::clamp(cfg.rx_gain[0], -3.0, 62.0));
    const double def_tx_atten = std::clamp(cfg.tx_attenuation[0], 0.0, 89.75);
    const mxArray *tx_atten_mx = field_or_null(plan_mx, "TxAttenuations");
    const mxArray *tx_gain_mx = field_or_null(plan_mx, "TxGains");
    if (tx_atten_mx && !mxIsEmpty(tx_atten_mx) && tx_gain_mx && !mxIsEmpty(tx_gain_mx))
        throw invalid_argument("specify either TxAttenuations or TxGains, not both");
    const bool atten_given = tx_atten_mx && !mxIsEmpty(tx_atten_mx);

    auto rx_chs = build_hop_channels(field_or_null(plan_mx, "RxFrequencies"), field_or_null(plan_mx, "RxGains"),
                                     field_or_null(plan_mx, "RxRaw"), def_rx_gain, false, false);
    auto tx_chs = build_hop_channels(field_or_null(plan_mx, "TxFrequencies"), atten_given ? tx_atten_mx : tx_gain_mx,
                                     field_or_null(plan_mx, "TxRaw"), def_tx_atten, true, atten_given);

    std::vector<och_hop_step> steps;
    if (const mxArray *steps_mx = field_or_null(plan_mx, "Steps")) {
        if (!mxIsEmpty(steps_mx)) {
            if (!mxIsStruct(steps_mx)) throw invalid_argument("Steps must be a struct array");
            const size_t ns = mxGetNumberOfElements(steps_mx);
            steps.resize(ns);
            for (size_t i = 0; i < ns; ++i) {
                auto parse_idx = [](const mxArray *a, size_t count, const char *name) -> uint16_t {
                    if (!a || mxIsEmpty(a)) return OCH_HOP_SKIP_ID;
                    const double v = to_scalar(a, name);
                    if (v == 0.0) return OCH_HOP_SKIP_ID;
                    if (v < 1.0 || v > double(count) || v != std::floor(v))
                        throw invalid_argument(std::string(name) + " must be 1.." + std::to_string(count) + " or 0");
                    return static_cast<uint16_t>(v - 1.0);
                };
                steps[i].rx_id = parse_idx(mxGetField(steps_mx, i, "RxIndex"), rx_chs.size(), "Steps.RxIndex");
                steps[i].tx_id = parse_idx(mxGetField(steps_mx, i, "TxIndex"), tx_chs.size(), "Steps.TxIndex");
                steps[i].dwell_ticks = 0;
                if (const mxArray *dt = mxGetField(steps_mx, i, "DwellTicks"); dt && !mxIsEmpty(dt))
                    steps[i].dwell_ticks = static_cast<uint32_t>(to_uint64_scalar(dt, "Steps.DwellTicks"));
                steps[i].flags = 0;
                if (const mxArray *fl = mxGetField(steps_mx, i, "Flags"); fl && !mxIsEmpty(fl))
                    steps[i].flags = static_cast<uint8_t>(to_uint64_scalar(fl, "Steps.Flags"));
            }
        }
    }
    if (steps.empty()) {
        const size_t n = std::max(rx_chs.size(), tx_chs.size());
        if (!n) throw invalid_argument("hop plan requires RxFrequencies or TxFrequencies");
        if (!rx_chs.empty() && !tx_chs.empty() && rx_chs.size() != tx_chs.size() && rx_chs.size() != 1 &&
            tx_chs.size() != 1)
            throw invalid_argument("RxFrequencies and TxFrequencies must have matching length unless Steps is given");
        steps.resize(n);
        for (size_t i = 0; i < n; ++i) {
            steps[i].rx_id = rx_chs.empty() ? OCH_HOP_SKIP_ID : uint16_t(rx_chs.size() == 1 ? 0 : i);
            steps[i].tx_id = tx_chs.empty() ? OCH_HOP_SKIP_ID : uint16_t(tx_chs.size() == 1 ? 0 : i);
        }
    }

    och_hop_plan plan{};
    och_default_hop_plan(&plan);
    plan.rx_channels = rx_chs.empty() ? nullptr : rx_chs.data();
    plan.rx_channel_count = rx_chs.size();
    plan.tx_channels = tx_chs.empty() ? nullptr : tx_chs.data();
    plan.tx_channel_count = tx_chs.size();
    plan.steps = steps.data();
    plan.step_count = steps.size();

    if (rx_chs.empty()) plan.flags &= ~OCH_HOP_RX_EN;
    if (tx_chs.empty()) plan.flags &= ~OCH_HOP_TX_EN;
    plan.flags = apply_hop_flag(plan.flags, plan_mx, "Loop", OCH_HOP_LOOP);
    plan.flags = apply_hop_flag(plan.flags, plan_mx, "TrimGhz", OCH_HOP_TRIM_GHZ);
    plan.flags = apply_hop_flag(plan.flags, plan_mx, "BlankTx", OCH_HOP_BLANK_TX);
    plan.flags = apply_hop_flag(plan.flags, plan_mx, "LockMon", OCH_HOP_LOCK_MON);
    plan.flags = apply_hop_flag(plan.flags, plan_mx, "RxEnable", OCH_HOP_RX_EN);
    plan.flags = apply_hop_flag(plan.flags, plan_mx, "TxEnable", OCH_HOP_TX_EN);

    if (const mxArray *sd = field_or_null(plan_mx, "SpiDiv"); sd && !mxIsEmpty(sd))
        plan.spi_div = static_cast<uint32_t>(to_uint64_scalar(sd, "SpiDiv"));

    const mxArray *dus = field_or_null(plan_mx, "DwellUs");
    const mxArray *gus = field_or_null(plan_mx, "GuardUs");
    const mxArray *dtk = field_or_null(plan_mx, "DwellTicks");
    const mxArray *gtk = field_or_null(plan_mx, "GuardTicks");
    auto timing = och_struct<och_hop_timing>();
    bool has_timing = false;
    if ((dus && !mxIsEmpty(dus)) || (gus && !mxIsEmpty(gus))) {
        const bool fdd = (plan.flags & OCH_HOP_RX_EN) && (plan.flags & OCH_HOP_TX_EN);
        const double dwell = (dus && !mxIsEmpty(dus)) ? to_scalar(dus, "DwellUs") : (fdd ? 100.0 : 50.0);
        const double guard = (gus && !mxIsEmpty(gus)) ? to_scalar(gus, "GuardUs") : 0.0;
        check(och_hop_plan_set_timing(&plan, cfg.sample_rate, dwell, guard, &timing), "hop_plan_set_timing");
        has_timing = true;
    } else if ((dtk && !mxIsEmpty(dtk)) || (gtk && !mxIsEmpty(gtk))) {
        if (dtk && !mxIsEmpty(dtk)) plan.default_dwell_ticks = static_cast<uint32_t>(to_uint64_scalar(dtk, "DwellTicks"));
        if (gtk && !mxIsEmpty(gtk)) plan.guard_ticks = static_cast<uint32_t>(to_uint64_scalar(gtk, "GuardTicks"));
    } else {
        const bool fdd = (plan.flags & OCH_HOP_RX_EN) && (plan.flags & OCH_HOP_TX_EN);
        check(och_hop_plan_set_timing(&plan, cfg.sample_rate, fdd ? OCH_HOP_MIN_FDD_DWELL_US : OCH_HOP_DEFAULT_DWELL_US,
                                      0.0, &timing),
              "hop_plan_set_timing");
        has_timing = true;
    }

    std::vector<och_hop_channel> rx_out(rx_chs.size(), och_struct<och_hop_channel>());
    std::vector<och_hop_channel> tx_out(tx_chs.size(), och_struct<och_hop_channel>());
    {
        std::lock_guard<std::mutex> lock(mutex_);
        check(och_hop_prepare(dev_, &plan, rx_out.empty() ? nullptr : rx_out.data(),
                              tx_out.empty() ? nullptr : tx_out.data()),
              "hop_prepare");
        hop_flags_ = plan.flags;
    }

    std::vector<double> rx_f(rx_out.size()), rx_g(rx_out.size()), tx_f(tx_out.size()), tx_a(tx_out.size());
    std::vector<uint8_t> rx_raw(rx_out.size() * 32), tx_raw(tx_out.size() * 32);
    for (size_t i = 0; i < rx_out.size(); ++i) {
        rx_f[i] = double(rx_out[i].frequency_hz);
        rx_g[i] = rx_out[i].gain_or_atten_db;
        std::memcpy(rx_raw.data() + i * 32, rx_out[i].raw, 32);
    }
    for (size_t i = 0; i < tx_out.size(); ++i) {
        tx_f[i] = double(tx_out[i].frequency_hz);
        tx_a[i] = tx_out[i].gain_or_atten_db;
        std::memcpy(tx_raw.data() + i * 32, tx_out[i].raw, 32);
    }

    StructBuilder sb;
    sb.add("RxFrequencies", make_row(rx_f))
            .add("RxGains", make_row(rx_g))
            .add("RxRaw", make_uint8_matrix(rx_raw, rx_out.size(), 32))
            .add("TxFrequencies", make_row(tx_f))
            .add("TxAttenuations", make_row(tx_a))
            .add("TxRaw", make_uint8_matrix(tx_raw, tx_out.size(), 32))
            .add("StepCount", make_double(double(steps.size())))
            .add("DwellTicks", make_double(double(plan.default_dwell_ticks)))
            .add("GuardTicks", make_double(double(plan.guard_ticks)))
            .add("SpiDiv", make_double(double(plan.spi_div ? plan.spi_div : 4u)));
    if (has_timing) sb.add("Timing", hop_timing_to_struct(timing));
    return sb.build();
}

void DeviceSession::hop_arm(const mxArray *opts) {
    check_allowed_fields(opts,
                         {"StartTime", "StartTicks", "Now", "DwellUs", "GuardUs", "DwellTicks", "GuardTicks", "SpiDiv",
                          "Loop", "TrimGhz", "BlankTx", "LockMon", "RxEnable", "TxEnable"},
                         "hop arm options");

    const mxArray *st_time = field_or_null(opts, "StartTime");
    const mxArray *st_ticks = field_or_null(opts, "StartTicks");
    const mxArray *now_mx = field_or_null(opts, "Now");
    if (st_time && !mxIsEmpty(st_time) && st_ticks && !mxIsEmpty(st_ticks))
        throw invalid_argument("specify either StartTime or StartTicks, not both");

    uint64_t start_ticks = 0;
    bool arm_now = true;
    if (st_ticks && !mxIsEmpty(st_ticks)) {
        start_ticks = to_uint64_scalar(st_ticks, "StartTicks");
        arm_now = false;
    } else if (st_time && !mxIsEmpty(st_time)) {
        start_ticks = to_ticks(to_scalar(st_time, "StartTime"));
        arm_now = false;
    }
    if (now_mx && !mxIsEmpty(now_mx)) arm_now = to_bool(now_mx, "Now");

    uint32_t base_flags = 0;
    uint32_t sample_rate = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        base_flags = hop_flags_;
        sample_rate = config_.sample_rate;
    }
    if (!base_flags) {
        och_hop_plan tmp{};
        och_default_hop_plan(&tmp);
        base_flags = tmp.flags;
    }
    uint32_t flags = base_flags;
    flags = apply_hop_flag(flags, opts, "Loop", OCH_HOP_LOOP);
    flags = apply_hop_flag(flags, opts, "TrimGhz", OCH_HOP_TRIM_GHZ);
    flags = apply_hop_flag(flags, opts, "BlankTx", OCH_HOP_BLANK_TX);
    flags = apply_hop_flag(flags, opts, "LockMon", OCH_HOP_LOCK_MON);
    flags = apply_hop_flag(flags, opts, "RxEnable", OCH_HOP_RX_EN);
    flags = apply_hop_flag(flags, opts, "TxEnable", OCH_HOP_TX_EN);
    if (arm_now)
        flags |= OCH_HOP_ARM_NOW;
    else
        flags &= ~OCH_HOP_ARM_NOW;

    uint32_t dwell_ticks = 0, guard_ticks = 0, spi_div = 0;
    const mxArray *dus = field_or_null(opts, "DwellUs");
    const mxArray *gus = field_or_null(opts, "GuardUs");
    const mxArray *dtk = field_or_null(opts, "DwellTicks");
    const mxArray *gtk = field_or_null(opts, "GuardTicks");
    if ((dus && !mxIsEmpty(dus)) || (gus && !mxIsEmpty(gus))) {
        och_hop_plan tmp{};
        och_default_hop_plan(&tmp);
        tmp.flags = flags;
        const bool fdd = (flags & OCH_HOP_RX_EN) && (flags & OCH_HOP_TX_EN);
        const double dwell = (dus && !mxIsEmpty(dus)) ? to_scalar(dus, "DwellUs") : (fdd ? 100.0 : 50.0);
        const double guard = (gus && !mxIsEmpty(gus)) ? to_scalar(gus, "GuardUs") : 0.0;
        check(och_hop_plan_set_timing(&tmp, sample_rate, dwell, guard, nullptr), "hop_plan_set_timing");
        dwell_ticks = tmp.default_dwell_ticks;
        guard_ticks = tmp.guard_ticks;
    } else {
        if (dtk && !mxIsEmpty(dtk)) dwell_ticks = static_cast<uint32_t>(to_uint64_scalar(dtk, "DwellTicks"));
        if (gtk && !mxIsEmpty(gtk)) guard_ticks = static_cast<uint32_t>(to_uint64_scalar(gtk, "GuardTicks"));
    }
    if (const mxArray *sd = field_or_null(opts, "SpiDiv"); sd && !mxIsEmpty(sd))
        spi_div = static_cast<uint32_t>(to_uint64_scalar(sd, "SpiDiv"));

    std::lock_guard<std::mutex> lock(mutex_);
    check(och_hop_arm(dev_, start_ticks, flags, dwell_ticks, guard_ticks, spi_div), "hop_arm");
}

mxArray *DeviceSession::hop_stop() {
    auto st = och_struct<och_hop_status>();
    std::lock_guard<std::mutex> lock(mutex_);
    check(och_hop_stop(dev_, &st), "hop_stop");
    return hop_status_to_struct(st);
}

mxArray *DeviceSession::hop_status() const {
    auto st = och_struct<och_hop_status>();
    std::lock_guard<std::mutex> lock(mutex_);
    check(och_hop_get_status(dev_, &st), "hop_get_status");
    return hop_status_to_struct(st);
}

mxArray *DeviceSession::hop_set_timing(double dwell_us, double guard_us) {
    auto t = och_struct<och_hop_timing>();
    std::lock_guard<std::mutex> lock(mutex_);
    check(och_hop_set_timing(dev_, dwell_us, guard_us, &t), "hop_set_timing");
    return hop_timing_to_struct(t);
}

mxArray *DeviceSession::hop_get_timing() const {
    auto t = och_struct<och_hop_timing>();
    std::lock_guard<std::mutex> lock(mutex_);
    check(och_hop_get_timing(dev_, &t), "hop_get_timing");
    return hop_timing_to_struct(t);
}

mxArray *DeviceSession::sync_status() const {
    auto s = och_struct<och_sync_status>();
    std::lock_guard<std::mutex> lock(mutex_);
    check(och_get_sync_status(dev_, &s), "get_sync_status");
    return sync_status_to_struct(s);
}

mxArray *DeviceSession::sync_set(const mxArray *opts) {
    check_allowed_fields(opts, {"RefOut", "TrigOut", "TrigFalling", "TrigWidth", "TrigPeriod", "Loopback"},
                         "sync options");
    std::lock_guard<std::mutex> lock(mutex_);
    auto cur = och_struct<och_sync_status>();
    check(och_get_sync_status(dev_, &cur), "get_sync_status");
    och_sync_config cfg{};
    och_default_sync_config(&cfg);
    cfg.ref_out = cur.ref_out;
    cfg.trig_out = cur.trig_out;
    cfg.trig_falling = cur.trig_falling;
    cfg.trig_width = cur.trig_width ? cur.trig_width : cfg.trig_width;
    cfg.trig_period = cur.trig_period;
    cfg.loopback = cur.loopback;

    if (const mxArray *v = field_or_null(opts, "RefOut"); v && !mxIsEmpty(v))
        cfg.ref_out = to_bool(v, "RefOut") ? 1u : 0u;
    if (const mxArray *v = field_or_null(opts, "TrigOut"); v && !mxIsEmpty(v))
        cfg.trig_out = to_bool(v, "TrigOut") ? 1u : 0u;
    if (const mxArray *v = field_or_null(opts, "TrigFalling"); v && !mxIsEmpty(v))
        cfg.trig_falling = to_bool(v, "TrigFalling") ? 1u : 0u;
    if (const mxArray *v = field_or_null(opts, "TrigWidth"); v && !mxIsEmpty(v))
        cfg.trig_width = static_cast<uint32_t>(to_uint64_scalar(v, "TrigWidth"));
    if (const mxArray *v = field_or_null(opts, "TrigPeriod"); v && !mxIsEmpty(v))
        cfg.trig_period = static_cast<uint32_t>(to_uint64_scalar(v, "TrigPeriod"));
    if (const mxArray *v = field_or_null(opts, "Loopback"); v && !mxIsEmpty(v))
        cfg.loopback = to_bool(v, "Loopback") ? 1u : 0u;

    check(och_set_sync(dev_, &cfg), "set_sync");
    check(och_get_sync_status(dev_, &cur), "get_sync_status");
    return sync_status_to_struct(cur);
}

void DeviceSession::sync_trigger(const std::string &mode) {
    uint32_t m = 0;
    if (mode == "now")
        m = OCH_SYNC_TRIGGER_NOW;
    else if (mode == "at_pps")
        m = OCH_SYNC_TRIGGER_AT_PPS;
    else if (mode == "disarm")
        m = OCH_SYNC_TRIGGER_DISARM;
    else
        throw invalid_argument("syncTrigger mode must be 'now', 'at_pps' or 'disarm'");
    std::lock_guard<std::mutex> lock(mutex_);
    check(och_sync_trigger(dev_, m), "sync_trigger");
}

void DeviceSession::sync_clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    check(och_sync_clear(dev_), "sync_clear");
}

void DeviceSession::mcs_step(uint32_t step) {
    if (step > 5) throw invalid_argument("mcsStep step must be 0..5");
    std::lock_guard<std::mutex> lock(mutex_);
    check(och_mcs_step(dev_, step), "mcs_step");
}

mxArray *DeviceSession::multi_sync(const std::vector<DeviceSession *> &devices, const mxArray *opts) {
    if (devices.empty()) throw invalid_argument("multiSync requires at least one omnicore.Device");
    check_allowed_fields(
            opts, {"Mode", "MasterExternalRef", "Mcs", "Loopback", "LockTimeout", "MonitorPeriod", "StartTime", "StartTicks"},
            "multiSync options");

    och_multi_sync_args args{};
    och_default_multi_sync_args(&args);
    if (const mxArray *v = field_or_null(opts, "Mode"); v && !mxIsEmpty(v)) {
        const std::string m = to_string(v, "Mode");
        if (m == "chain")
            args.mode = OCH_SYNC_CHAIN;
        else if (m == "common")
            args.mode = OCH_SYNC_COMMON;
        else
            throw invalid_argument("Mode must be 'chain' or 'common'");
    }
    if (const mxArray *v = field_or_null(opts, "MasterExternalRef"); v && !mxIsEmpty(v))
        args.master_external_ref = to_bool(v, "MasterExternalRef") ? 1u : 0u;
    if (const mxArray *v = field_or_null(opts, "Mcs"); v && !mxIsEmpty(v)) args.mcs = to_bool(v, "Mcs") ? 1u : 0u;
    if (const mxArray *v = field_or_null(opts, "Loopback"); v && !mxIsEmpty(v))
        args.loopback = to_bool(v, "Loopback") ? 1u : 0u;
    if (const mxArray *v = field_or_null(opts, "LockTimeout"); v && !mxIsEmpty(v))
        args.lock_timeout_ms = timeout_ms(to_scalar(v, "LockTimeout"));
    if (const mxArray *v = field_or_null(opts, "MonitorPeriod"); v && !mxIsEmpty(v))
        args.monitor_period = static_cast<uint32_t>(to_uint64_scalar(v, "MonitorPeriod"));

    const mxArray *st_time = field_or_null(opts, "StartTime");
    const mxArray *st_ticks = field_or_null(opts, "StartTicks");
    if (st_time && !mxIsEmpty(st_time) && st_ticks && !mxIsEmpty(st_ticks))
        throw invalid_argument("specify either StartTime or StartTicks, not both");
    if (st_ticks && !mxIsEmpty(st_ticks))
        args.start_time = to_uint64_scalar(st_ticks, "StartTicks");
    else if (st_time && !mxIsEmpty(st_time))
        args.start_time = devices[0]->to_ticks(to_scalar(st_time, "StartTime"));

    std::vector<och_device *> handles(devices.size());
    for (size_t i = 0; i < devices.size(); ++i) handles[i] = devices[i]->handle();
    std::vector<och_multi_sync_result> results(devices.size(), och_struct<och_multi_sync_result>());
    check(och_multi_sync(handles.data(), handles.size(), &args, results.data()), "multi_sync");

    const char *fields[] = {"Locked",   "Edges",     "Interval",   "IntervalError", "McsDone",
                            "TimeValid", "TickRate", "TimeAtSync", "TimeAtSyncSeconds"};
    mxArray *out = mxCreateStructMatrix(results.size(), 1, 9, fields);
    for (size_t i = 0; i < results.size(); ++i) {
        const auto &r = results[i];
        const double secs =
                r.tick_rate ? double(r.time_at_sync) / double(r.tick_rate) : std::numeric_limits<double>::quiet_NaN();
        mxSetField(out, i, "Locked", make_bool(r.locked != 0));
        mxSetField(out, i, "Edges", make_double(double(r.edges)));
        mxSetField(out, i, "Interval", make_double(double(r.interval)));
        mxSetField(out, i, "IntervalError", make_double(double(r.interval_error)));
        mxSetField(out, i, "McsDone", make_bool(r.mcs_done != 0));
        mxSetField(out, i, "TimeValid", make_bool(r.time_valid != 0));
        mxSetField(out, i, "TickRate", make_double(double(r.tick_rate)));
        mxSetField(out, i, "TimeAtSync", make_uint64(r.time_at_sync));
        mxSetField(out, i, "TimeAtSyncSeconds", make_double(secs));
    }
    return out;
}

mxArray *DeviceSession::power_status(double timeout_sec) const {
    if (!std::isfinite(timeout_sec) || timeout_sec < 0.0 || timeout_sec > 2.0)
        throw invalid_argument("powerStatus Timeout must be in 0..2 seconds");
    const uint32_t ms = timeout_sec == 0.0 ? 0u : static_cast<uint32_t>(std::ceil(timeout_sec * 1000.0));
    auto p = och_struct<och_power_status>();
    std::lock_guard<std::mutex> lock(mutex_);
    check(och_get_power_status(dev_, &p, ms), "get_power_status");
    return StructBuilder()
            .add("LogEndpointPresent", make_bool(p.log_endpoint_present != 0))
            .add("SnapshotValid", make_bool(p.snapshot_valid != 0))
            .add("ConflictingSnapshots", make_bool(p.conflicting_snapshots != 0))
            .add("AttachedState", make_double(double(p.attached_state)))
            .add("CurrentDetected", make_double(double(p.current_detected)))
            .add("SourceCurrentMa", make_double(double(p.source_current_ma)))
            .add("Supports3A", make_double(double(p.supports_3a)))
            .add("Raw08", make_double(double(p.raw_08)))
            .add("Raw09", make_double(double(p.raw_09)))
            .add("Raw0A", make_double(double(p.raw_0a)))
            .add("Live", make_bool(p.live != 0))
            .build();
}

mxArray *DeviceSession::raw_command(const std::string &cmd, double timeout_sec) {
    if (cmd.empty()) throw invalid_argument("command must not be empty");
    const uint32_t ms = timeout_ms(timeout_sec);
    std::vector<char> reply(65536, '\0');
    std::lock_guard<std::mutex> lock(mutex_);
    check(och_command(dev_, cmd.c_str(), reply.data(), reply.size(), ms), "command");
    return make_string(reply.data());
}

mxArray *DeviceSession::firmware_info() const {
    auto f = och_struct<och_firmware_info>();
    std::lock_guard<std::mutex> lock(mutex_);
    check(och_get_firmware_info(dev_, &f), "get_firmware_info");
    return firmware_info_to_struct(f);
}
