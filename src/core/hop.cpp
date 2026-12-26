// Hardware 10k hops/s ultra-wideband FDD frequency hopping (firmware SDK_CMD_1.3 with OC_HOP_ENGINE_AXI 1.0).
#include "internal.hpp"
#include <charconv>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

using namespace och::core;

namespace {
    std::string find_field(const std::string &s, const char *name) {
        const std::string key = std::string(name) + "=";
        size_t at = 0;
        while ((at = s.find(key, at)) != std::string::npos) {
            if (!at || s[at - 1] == ' ' || s[at - 1] == '\t' || s[at - 1] == '\r' || s[at - 1] == '\n') {
                at += key.size();
                return s.substr(at, s.find_first_of(" \t\r\n", at) - at);
            }
            ++at;
        }
        throw Failure(OCH_PROTOCOL, std::string("SDK reply missing ") + name);
    }

    uint64_t parse_u64(const std::string &s) {
        uint64_t v = 0;
        const auto p = std::from_chars(s.data(), s.data() + s.size(), v);
        require(p.ec == std::errc() && p.ptr == s.data() + s.size(), OCH_PROTOCOL, "invalid integer in SDK reply");
        return v;
    }

    uint32_t u32f(const std::string &r, const char *name) { return static_cast<uint32_t>(parse_u64(find_field(r, name))); }
    uint64_t u64f(const std::string &r, const char *name) { return parse_u64(find_field(r, name)); }

    uint32_t crc32_update(uint32_t crc, const void *data, size_t len) {
        const auto *b = static_cast<const uint8_t *>(data);
        for (size_t i = 0; i < len; ++i) {
            crc ^= b[i];
            for (unsigned k = 0; k < 8; ++k) crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
        }
        return crc;
    }

    uint32_t crc32_u32(uint32_t crc, uint32_t v) {
        const uint8_t b[4] = {
                static_cast<uint8_t>(v & 0xFFu),
                static_cast<uint8_t>((v >> 8) & 0xFFu),
                static_cast<uint8_t>((v >> 16) & 0xFFu),
                static_cast<uint8_t>((v >> 24) & 0xFFu),
        };
        return crc32_update(crc, b, sizeof(b));
    }

    int32_t validate_rx_gain(double gain_db) {
        require(std::isfinite(gain_db) && gain_db >= -3.0 && gain_db <= 76.0 && gain_db == std::floor(gain_db),
                OCH_INVALID, "hop RX manual gain must be integer dB in -3..76");
        return static_cast<int32_t>(std::llround(gain_db));
    }

    int32_t validate_tx_atten_mdb(double atten_db) {
        require(std::isfinite(atten_db) && atten_db >= 0.0 && atten_db <= 89.75 &&
                        atten_db * 4.0 == std::floor(atten_db * 4.0),
                OCH_INVALID, "hop TX attenuation must be 0..89.75 dB in 0.25 dB steps");
        return static_cast<int32_t>(std::llround(atten_db * 1000.0));
    }

    std::string hex_encode32(const uint8_t raw[32]) {
        static constexpr char hex[] = "0123456789abcdef";
        std::string out;
        out.reserve(64);
        for (unsigned i = 0; i < 32; ++i) {
            out.push_back(hex[(raw[i] >> 4) & 0xFu]);
            out.push_back(hex[raw[i] & 0xFu]);
        }
        return out;
    }

    int hex_val(char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }

    void hex_decode32(const std::string &s, uint8_t out[32]) {
        require(s.size() == 64, OCH_PROTOCOL, "expected 64-char hex raw hop dictionary entry");
        for (unsigned i = 0; i < 32; ++i) {
            const int hi = hex_val(s[i * 2]);
            const int lo = hex_val(s[i * 2 + 1]);
            require(hi >= 0 && lo >= 0, OCH_PROTOCOL, "invalid hex character in hop dictionary readback");
            out[i] = static_cast<uint8_t>((hi << 4) | lo);
        }
    }

    och_hop_timing fill_timing_from_ticks(uint32_t sample_rate_hz, uint32_t dwell_ticks, uint32_t guard_ticks,
                                          uint32_t running, uint64_t eff_time, uint64_t eff_hop) {
        och_hop_timing t{};
        t.struct_size = sizeof(t);
        t.sample_rate_hz = sample_rate_hz;
        t.dwell_ticks = dwell_ticks;
        t.guard_ticks = guard_ticks;
        t.active_ticks = (dwell_ticks > guard_ticks) ? (dwell_ticks - guard_ticks) : 0u;
        t.running = running;
        t.effective_time_ticks = eff_time;
        t.effective_hop_index = eff_hop;
        if (sample_rate_hz > 0 && dwell_ticks > 0) {
            const double rate = static_cast<double>(sample_rate_hz);
            t.actual_dwell_us = static_cast<double>(dwell_ticks) * 1e6 / rate;
            t.actual_guard_us = static_cast<double>(guard_ticks) * 1e6 / rate;
            t.active_us = static_cast<double>(t.active_ticks) * 1e6 / rate;
            t.hops_per_second = rate / static_cast<double>(dwell_ticks);
            t.dwell_us = t.actual_dwell_us;
            t.guard_us = t.actual_guard_us;
        }
        return t;
    }

    uint32_t compute_plan_crc(const och_hop_plan &plan) {
        uint32_t crc = 0xFFFFFFFFu;
        crc = crc32_u32(crc, static_cast<uint32_t>(plan.rx_channel_count));
        crc = crc32_u32(crc, static_cast<uint32_t>(plan.tx_channel_count));
        crc = crc32_u32(crc, static_cast<uint32_t>(plan.step_count));

        for (size_t i = 0; i < plan.rx_channel_count; ++i) {
            const auto &ch = plan.rx_channels[i];
            const uint32_t lo = static_cast<uint32_t>(ch.frequency_hz & 0xFFFFFFFFULL);
            const uint32_t hi = static_cast<uint32_t>(ch.frequency_hz >> 32);
            const auto g = static_cast<uint32_t>(validate_rx_gain(ch.gain_or_atten_db));
            crc = crc32_u32(crc, lo);
            crc = crc32_u32(crc, hi);
            crc = crc32_u32(crc, g);
            if (ch.has_raw) crc = crc32_update(crc, ch.raw, 32);
        }

        for (size_t i = 0; i < plan.tx_channel_count; ++i) {
            const auto &ch = plan.tx_channels[i];
            const uint32_t lo = static_cast<uint32_t>(ch.frequency_hz & 0xFFFFFFFFULL);
            const uint32_t hi = static_cast<uint32_t>(ch.frequency_hz >> 32);
            const auto att = static_cast<uint32_t>(validate_tx_atten_mdb(ch.gain_or_atten_db));
            crc = crc32_u32(crc, lo);
            crc = crc32_u32(crc, hi);
            crc = crc32_u32(crc, att);
            if (ch.has_raw) crc = crc32_update(crc, ch.raw, 32);
        }

        for (size_t i = 0; i < plan.step_count; ++i) {
            const auto &st = plan.steps[i];
            const uint32_t w0 = static_cast<uint32_t>(st.rx_id) | (static_cast<uint32_t>(st.tx_id) << 16);
            crc = crc32_u32(crc, w0);
            crc = crc32_u32(crc, st.dwell_ticks);
            crc = crc32_u32(crc, st.flags);
        }
        return crc ^ 0xFFFFFFFFu;
    }
} // namespace

void Device::hop_prepare(const och_hop_plan &plan, och_hop_channel *rx_dict_out, och_hop_channel *tx_dict_out) {
    require_capability("hop");
    require(!hop_active, OCH_BUSY, "stop hardware frequency hopping before preparing a new table");
    require(plan.struct_size == sizeof(plan), OCH_INVALID, "och_hop_plan struct_size mismatch");
    require(plan.rx_channel_count <= 1024 && plan.tx_channel_count <= 1024, OCH_INVALID,
            "hop dictionary size exceeds 1024 entries");
    require(plan.rx_channel_count > 0 || plan.tx_channel_count > 0, OCH_INVALID,
            "hop plan requires at least one RX or TX channel");
    require(!plan.rx_channel_count || plan.rx_channels != nullptr, OCH_INVALID, "null rx_channels in hop plan");
    require(!plan.tx_channel_count || plan.tx_channels != nullptr, OCH_INVALID, "null tx_channels in hop plan");
    require(plan.step_count > 0 && plan.step_count <= 8192 && plan.steps != nullptr, OCH_INVALID,
            "hop step_count must be 1..8192");
    require(plan.default_dwell_ticks == 0 ||
                    (plan.default_dwell_ticks >= 16 && plan.default_dwell_ticks <= 0xFFFFFFu),
            OCH_INVALID, "hop default_dwell_ticks must be 0 or 16..16777215");
    require(plan.spi_div == 0 || (plan.spi_div >= 3 && plan.spi_div <= 64), OCH_INVALID,
            "hop spi_div must be 0 (default 4) or 3..64");

    for (size_t i = 0; i < plan.rx_channel_count; ++i) {
        const auto &ch = plan.rx_channels[i];
        require(ch.struct_size == sizeof(ch), OCH_INVALID, "och_hop_channel struct_size mismatch");
        require(ch.frequency_hz >= 47000000ULL && ch.frequency_hz <= 6200000000ULL, OCH_INVALID,
                "hop RX frequency must be 47 MHz..6.2 GHz");
        (void) validate_rx_gain(ch.gain_or_atten_db);
    }
    for (size_t i = 0; i < plan.tx_channel_count; ++i) {
        const auto &ch = plan.tx_channels[i];
        require(ch.struct_size == sizeof(ch), OCH_INVALID, "och_hop_channel struct_size mismatch");
        require(ch.frequency_hz >= 47000000ULL && ch.frequency_hz <= 6200000000ULL, OCH_INVALID,
                "hop TX frequency must be 47 MHz..6.2 GHz");
        (void) validate_tx_atten_mdb(ch.gain_or_atten_db);
    }
    for (size_t i = 0; i < plan.step_count; ++i) {
        const auto &st = plan.steps[i];
        require(st.rx_id == OCH_HOP_SKIP_ID || st.rx_id < plan.rx_channel_count, OCH_INVALID,
                "hop step rx_id out of range");
        require(st.tx_id == OCH_HOP_SKIP_ID || st.tx_id < plan.tx_channel_count, OCH_INVALID,
                "hop step tx_id out of range");
        require(st.dwell_ticks <= 0xFFFFFFu, OCH_INVALID, "hop step dwell_ticks out of 24-bit range");
    }

    const uint32_t token = hop_token++;
    if (hop_token == 0 || hop_token >= 1000000u) hop_token = 1;
    const std::string tok_s = std::to_string(token);

    command("hop_begin=" + tok_s + "," + std::to_string(plan.rx_channel_count) + "," +
            std::to_string(plan.tx_channel_count) + "," + std::to_string(plan.step_count));

    for (size_t i = 0; i < plan.rx_channel_count; ++i) {
        const auto &ch = plan.rx_channels[i];
        const int32_t g = validate_rx_gain(ch.gain_or_atten_db);
        command("hop_ch=" + tok_s + ",0," + std::to_string(i) + "," + std::to_string(ch.frequency_hz) + "," +
                std::to_string(g));
        if (ch.has_raw) command("hop_raw=" + tok_s + ",0," + std::to_string(i) + "," + hex_encode32(ch.raw));
    }

    for (size_t i = 0; i < plan.tx_channel_count; ++i) {
        const auto &ch = plan.tx_channels[i];
        const int32_t att = validate_tx_atten_mdb(ch.gain_or_atten_db);
        command("hop_ch=" + tok_s + ",1," + std::to_string(i) + "," + std::to_string(ch.frequency_hz) + "," +
                std::to_string(att));
        if (ch.has_raw) command("hop_raw=" + tok_s + ",1," + std::to_string(i) + "," + hex_encode32(ch.raw));
    }

    // Batch sequence entries into UART lines <= 110 characters (SDK command line limit).
    constexpr size_t max_line_len = 110;
    size_t idx = 0;
    while (idx < plan.step_count) {
        std::string line = "hop_seq=" + tok_s + "," + std::to_string(idx) + ",";
        bool any = false;
        while (idx < plan.step_count) {
            const auto &st = plan.steps[idx];
            const std::string item = std::to_string(st.rx_id) + ":" + std::to_string(st.tx_id) + ":" +
                                     std::to_string(st.dwell_ticks) + ":" + std::to_string(st.flags);
            const size_t add_len = (any ? 1u : 0u) + item.size();
            if (any && line.size() + add_len > max_line_len) break;
            if (any) line.push_back(',');
            line += item;
            any = true;
            ++idx;
        }
        command(line);
    }

    const uint32_t crc = compute_plan_crc(plan);
    command("hop_commit=" + tok_s + "," + std::to_string(crc));

    const uint32_t cal_timeout =
            std::max<uint32_t>(30000u, 15000u + static_cast<uint32_t>(plan.rx_channel_count + plan.tx_channel_count) * 250u);
    command("hop_cal!", cal_timeout);

    if (rx_dict_out) {
        for (size_t i = 0; i < plan.rx_channel_count; ++i) {
            const auto r = command("hop_dict_read? 0 " + std::to_string(i));
            rx_dict_out[i] = {};
            rx_dict_out[i].struct_size = sizeof(och_hop_channel);
            rx_dict_out[i].frequency_hz = plan.rx_channels[i].frequency_hz;
            rx_dict_out[i].gain_or_atten_db = plan.rx_channels[i].gain_or_atten_db;
            hex_decode32(find_field(r, "raw"), rx_dict_out[i].raw);
            rx_dict_out[i].has_raw = 1;
        }
    }
    if (tx_dict_out) {
        for (size_t i = 0; i < plan.tx_channel_count; ++i) {
            const auto r = command("hop_dict_read? 1 " + std::to_string(i));
            tx_dict_out[i] = {};
            tx_dict_out[i].struct_size = sizeof(och_hop_channel);
            tx_dict_out[i].frequency_hz = plan.tx_channels[i].frequency_hz;
            tx_dict_out[i].gain_or_atten_db = plan.tx_channels[i].gain_or_atten_db;
            hex_decode32(find_field(r, "raw"), tx_dict_out[i].raw);
            tx_dict_out[i].has_raw = 1;
        }
    }

    hop_default_dwell = plan.default_dwell_ticks;
    hop_guard_ticks = plan.guard_ticks;
    hop_default_flags = plan.flags;
    hop_default_spi_div = plan.spi_div ? plan.spi_div : 4u;
}

och_hop_timing och::core::compute_hop_timing(uint32_t sample_rate_hz, bool fdd, double dwell_us, double guard_us) {
    require(sample_rate_hz > 0, OCH_INVALID, "hop timing requires sample_rate_hz > 0");
    require(std::isfinite(dwell_us) && std::isfinite(guard_us), OCH_INVALID, "hop timing values must be finite");
    const double min_us = fdd ? OCH_HOP_MIN_FDD_DWELL_US : OCH_HOP_MIN_DWELL_US;
    require(dwell_us >= min_us && dwell_us <= OCH_HOP_MAX_DWELL_US, OCH_INVALID,
            fdd ? "dual-direction FDD hop dwell_us must be 100..100000 us (10 Hz..10 kHz)"
                : "single-direction hop dwell_us must be 50..100000 us (10 Hz..20 kHz)");
    const double eff_guard_us = (guard_us == 0.0) ? OCH_HOP_DEFAULT_GUARD_US : guard_us;
    require(eff_guard_us > 0.0 && eff_guard_us <= OCH_HOP_MAX_GUARD_US && eff_guard_us < dwell_us, OCH_INVALID,
            "hop guard_us must be > 0, <= 1000 us, and < dwell_us");

    const double rate = static_cast<double>(sample_rate_hz);
    const double dwell_f = std::llround(dwell_us * 1e-6 * rate);
    const double guard_f = std::ceil(eff_guard_us * 1e-6 * rate);
    require(dwell_f >= 16.0 && dwell_f <= static_cast<double>(0xFFFFFFu), OCH_INVALID,
            "hop dwell_ticks exceeds 24-bit hardware limit for this sample rate");
    require(guard_f >= 1.0 && guard_f <= 65535.0 && guard_f < dwell_f, OCH_INVALID,
            "hop guard_ticks out of 16-bit hardware range or >= dwell_ticks");

    const uint32_t dwell_ticks = static_cast<uint32_t>(dwell_f);
    const uint32_t guard_ticks = static_cast<uint32_t>(guard_f);
    auto t = fill_timing_from_ticks(sample_rate_hz, dwell_ticks, guard_ticks, 0, 0, 0);
    t.dwell_us = dwell_us;
    t.guard_us = eff_guard_us;
    return t;
}

void och::core::hop_plan_set_timing(och_hop_plan &plan, uint32_t sample_rate_hz, double dwell_us, double guard_us,
                                      och_hop_timing *out_applied) {
    require(plan.struct_size == sizeof(plan), OCH_INVALID, "och_hop_plan struct_size mismatch");
    const bool has_dir_flags = (plan.flags & (OCH_HOP_RX_EN | OCH_HOP_TX_EN)) != 0;
    const bool fdd = has_dir_flags ? ((plan.flags & OCH_HOP_RX_EN) && (plan.flags & OCH_HOP_TX_EN))
                                   : (plan.rx_channel_count > 0 && plan.tx_channel_count > 0);
    const och_hop_timing applied = compute_hop_timing(sample_rate_hz, fdd, dwell_us, guard_us);
    plan.default_dwell_ticks = applied.dwell_ticks;
    plan.guard_ticks = applied.guard_ticks;
    if (out_applied) *out_applied = applied;
}

void Device::hop_arm(uint64_t start_ticks, uint32_t flags, uint32_t dwell_ticks, uint32_t guard_ticks,
                     uint32_t spi_div) {
    require_capability("hop");
    require(!hop_active, OCH_BUSY, "hardware frequency hopping is already armed or running");
    const uint32_t eff_flags = flags ? flags : hop_default_flags;
    const uint32_t eff_dwell = dwell_ticks ? dwell_ticks : hop_default_dwell;
    const uint32_t eff_guard = guard_ticks ? guard_ticks : hop_guard_ticks;
    const uint32_t eff_div = spi_div ? spi_div : hop_default_spi_div;

    require(eff_dwell >= 16 && eff_dwell <= 0xFFFFFFu, OCH_INVALID, "hop dwell_ticks must be 16..16777215");
    require(eff_guard <= 65535u && eff_guard < eff_dwell, OCH_INVALID, "hop guard_ticks must be <= 65535 and < dwell_ticks");
    require(eff_div >= 3 && eff_div <= 64, OCH_INVALID, "hop spi_div must be 3..64");
    if (configured && config.sample_rate > 0) {
        const bool fdd = (eff_flags & OCH_HOP_RX_EN) && (eff_flags & OCH_HOP_TX_EN);
        const uint64_t rate = config.sample_rate;
        const uint64_t min_us = fdd ? 100ULL : 50ULL;
        const uint64_t min_ticks = std::max<uint64_t>(16ULL, (rate * min_us) / 1000000ULL);
        const uint64_t max_ticks = std::min<uint64_t>(0xFFFFFFULL, (rate * 100000ULL + 500000ULL) / 1000000ULL);
        const uint64_t max_guard = std::min<uint64_t>(65535ULL, (rate * 1000ULL + 999999ULL) / 1000000ULL);
        require(eff_dwell >= min_ticks && eff_dwell <= max_ticks, OCH_INVALID,
                fdd ? "FDD hop dwell_ticks below 100 us or above 100 ms"
                    : "single-direction hop dwell_ticks below 50 us or above 100 ms");
        require(eff_guard <= max_guard, OCH_INVALID, "hop guard_ticks exceeds 1 ms limit");
    }

    const std::string start_arg = (eff_flags & OCH_HOP_ARM_NOW) ? "now" : std::to_string(start_ticks);
    command("hop_arm=" + start_arg + " " + std::to_string(eff_dwell) + " " + std::to_string(eff_guard) + " " +
                    std::to_string(eff_flags) + " " + std::to_string(eff_div),
            10000);
    hop_active = true;
    hop_active_flags = eff_flags;
    hop_default_dwell = eff_dwell;
    hop_guard_ticks = eff_guard;
}

och_hop_timing Device::hop_set_timing(double dwell_us, double guard_us) {
    require_capability("hop");
    require(configured && config.sample_rate > 0, OCH_INVALID, "configure device sample rate before setting hop timing");
    const uint32_t eff_flags =
            hop_active ? hop_active_flags : (hop_default_flags ? hop_default_flags : uint32_t{OCH_HOP_RX_EN});
    const bool fdd = (eff_flags & OCH_HOP_RX_EN) && (eff_flags & OCH_HOP_TX_EN);
    och_hop_timing applied = compute_hop_timing(config.sample_rate, fdd, dwell_us, guard_us);
    const auto r = command("hop_timing=" + std::to_string(applied.dwell_ticks) + " " +
                           std::to_string(applied.guard_ticks), 5000);
    const uint32_t dt = u32f(r, "dwell_ticks");
    const uint32_t gt = u32f(r, "guard_ticks");
    const uint32_t running = u32f(r, "running");
    const uint64_t eff_t = u64f(r, "effective_ticks");
    const uint64_t eff_h = u64f(r, "effective_hop");
    hop_default_dwell = dt;
    hop_guard_ticks = gt;
    auto out = fill_timing_from_ticks(config.sample_rate, dt, gt, running, eff_t, eff_h);
    out.dwell_us = applied.dwell_us;
    out.guard_us = applied.guard_us;
    return out;
}

och_hop_timing Device::hop_get_timing() {
    require_capability("hop");
    const auto r = command("hop_timing?");
    const uint32_t dt = u32f(r, "dwell_ticks");
    const uint32_t gt = u32f(r, "guard_ticks");
    const uint32_t running = u32f(r, "running");
    const uint64_t eff_t = u64f(r, "effective_ticks");
    const uint64_t eff_h = u64f(r, "effective_hop");
    return fill_timing_from_ticks(configured ? config.sample_rate : 0u, dt, gt, running, eff_t, eff_h);
}

void Device::hop_stop(och_hop_status *final_stats) {
    require_capability("hop");
    const auto r = command("hop_stop!", 15000);
    hop_active = false;
    hop_active_flags = 0;
    if (final_stats) {
        *final_stats = {};
        final_stats->struct_size = sizeof(*final_stats);
        final_stats->capable = 1;
        final_stats->completed_hops = u64f(r, "completed_hops");
        final_stats->spi_underruns = u32f(r, "spi_underruns");
        final_stats->radio_underruns = u32f(r, "radio_underruns");
        final_stats->rx_unlocks = u32f(r, "rx_unlocks");
        final_stats->tx_unlocks = u32f(r, "tx_unlocks");
        final_stats->max_rx_lock_10ns = u32f(r, "max_rx_lock_10ns");
        final_stats->max_tx_lock_10ns = u32f(r, "max_tx_lock_10ns");
    }
}

och_hop_status Device::hop_status() {
    och_hop_status s{};
    s.struct_size = sizeof(s);
    if (!supports_capability("hop")) return s;
    const auto r = command("hop_status?");
    s.capable = u32f(r, "capable");
    if (!s.capable) return s;
    s.armed = u32f(r, "armed");
    s.running = u32f(r, "running");
    s.preload_ready = u32f(r, "preload_ready");
    s.spi_busy = u32f(r, "spi_busy");
    s.spi_owned_pl = u32f(r, "spi_pl");
    s.time_valid = u32f(r, "time_valid");
    s.rx_lock = u32f(r, "rx_lock");
    s.tx_lock = u32f(r, "tx_lock");
    s.active_slot = u32f(r, "active_slot");
    s.preload_state = u32f(r, "pst");
    s.seq_ptr = u32f(r, "seq_ptr");
    s.spi_div = u32f(r, "spi_div");
    s.completed_hops = u64f(r, "completed_hops");
    s.spi_underruns = u32f(r, "spi_underruns");
    s.radio_underruns = u32f(r, "radio_underruns");
    s.rx_unlocks = u32f(r, "rx_unlocks");
    s.tx_unlocks = u32f(r, "tx_unlocks");
    s.max_rx_lock_10ns = u32f(r, "max_rx_lock_10ns");
    s.max_tx_lock_10ns = u32f(r, "max_tx_lock_10ns");
    s.last_rx_lock_10ns = u32f(r, "last_rx_lock_10ns");
    s.last_tx_lock_10ns = u32f(r, "last_tx_lock_10ns");
    hop_active = (s.armed != 0 || s.running != 0 || s.spi_owned_pl != 0);
    return s;
}
