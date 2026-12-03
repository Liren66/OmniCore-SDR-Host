// UHSIF IDELAYE2 automatic calibration (CH32H417 -> FPGA TX, global + per-bit)
// and hardware PRBS-32 RX link verification (FPGA -> CH32H417 RX).
#include "internal.hpp"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace och::core;
using namespace och::transport;

namespace {
    constexpr uint32_t kTrainPrbsSeed = 0x5A3CA5C3u;
    constexpr uint32_t kTrainPayloadWords = 4092u;
    constexpr uint32_t kTxChunkBytes = 131072u; // 8 x 16 KiB blocks per bulk transfer

    uint32_t xorshift32(uint32_t s) noexcept {
        s ^= (s << 13);
        s ^= (s >> 17);
        s ^= (s << 5);
        return s;
    }

    uint32_t read_u32_le(const uint8_t *p) noexcept {
        return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
               (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
    }

    void write_u32_le(uint8_t *p, uint32_t v) noexcept {
        p[0] = static_cast<uint8_t>(v & 0xFFu);
        p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
        p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
        p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    }

    bool find_optional_field(const std::string &s, const char *name, std::string &out) {
        const std::string key = std::string(name) + "=";
        size_t at = 0;
        while ((at = s.find(key, at)) != std::string::npos) {
            if (!at || s[at - 1] == ' ' || s[at - 1] == '\t' || s[at - 1] == '\r' || s[at - 1] == '\n') {
                at += key.size();
                out = s.substr(at, s.find_first_of(" \t\r\n", at) - at);
                return true;
            }
            ++at;
        }
        return false;
    }

    std::string find_field(const std::string &s, const char *name) {
        std::string out;
        require(find_optional_field(s, name, out), OCH_PROTOCOL, std::string("SDK reply missing ") + name);
        return out;
    }

    uint32_t parse_u32(const std::string &s) {
        uint32_t v = 0;
        const auto p = std::from_chars(s.data(), s.data() + s.size(), v);
        require(p.ec == std::errc() && p.ptr == s.data() + s.size(), OCH_PROTOCOL, "invalid integer in SDK reply");
        return v;
    }

    uint32_t parse_hex32(const std::string &s) {
        std::string trimmed = s;
        if (trimmed.rfind("0x", 0) == 0 || trimmed.rfind("0X", 0) == 0) trimmed.erase(0, 2);
        uint32_t v = 0;
        const auto p = std::from_chars(trimmed.data(), trimmed.data() + trimmed.size(), v, 16);
        require(!trimmed.empty() && p.ec == std::errc() && p.ptr == trimmed.data() + trimmed.size(), OCH_PROTOCOL,
                "invalid hex integer in SDK reply");
        return v;
    }

    struct TrainStatus {
        uint32_t tx_en = 0;
        uint32_t rx_en = 0;
        uint32_t blocks = 0;
        uint32_t hdr_err = 0;
        uint32_t word_err = 0;
        uint32_t err_mask = 0;
    };

    TrainStatus parse_train_status(const std::string &r) {
        TrainStatus st{};
        st.tx_en = parse_u32(find_field(r, "tx_en"));
        st.rx_en = parse_u32(find_field(r, "rx_en"));
        st.blocks = parse_u32(find_field(r, "blocks"));
        st.hdr_err = parse_u32(find_field(r, "hdr_err"));
        st.word_err = parse_u32(find_field(r, "word_err"));
        st.err_mask = parse_hex32(find_field(r, "err_mask"));
        return st;
    }

    std::vector<uint8_t> build_tx_prbs_burst(uint32_t blocks) {
        std::vector<uint8_t> buf(static_cast<size_t>(blocks) * och::dsp::frame_block_bytes, 0);
        std::vector<uint8_t> proto_payload(och::dsp::frame_payload_bytes, 0);
        uint32_t prbs = kTrainPrbsSeed;
        for (uint32_t w = 0; w < kTrainPayloadWords; ++w) {
            write_u32_le(proto_payload.data() + static_cast<size_t>(w) * 4u, prbs);
            prbs = xorshift32(prbs);
        }
        for (uint32_t b = 0; b < blocks; ++b) {
            uint8_t *blk = buf.data() + static_cast<size_t>(b) * och::dsp::frame_block_bytes;
            och::dsp::FrameHeader h{};
            h.flags = 0;
            h.seq = static_cast<uint16_t>(b & 0xFFFFu);
            h.valid = 2728;
            h.time = 0;
            och::dsp::write_frame_header(blk, h);
            std::memcpy(blk + och::dsp::frame_header_bytes, proto_payload.data(), och::dsp::frame_payload_bytes);
        }
        return buf;
    }

    int32_t find_best_window(uint32_t mask, bool keep_default, uint32_t default_tap, int32_t &out_min,
                             int32_t &out_max) {
        int32_t best_min = -1, best_max = -1, best_len = 0;
        int32_t cur_start = -1;
        for (int32_t t = 0; t <= 32; ++t) {
            const bool ok = (t < 32) && (((mask >> t) & 1u) != 0);
            if (ok) {
                if (cur_start < 0) cur_start = t;
            } else if (cur_start >= 0) {
                const int32_t cur_end = t - 1;
                const int32_t cur_len = cur_end - cur_start + 1;
                const int32_t cur_mid = (cur_start + cur_end) / 2;
                const int32_t best_mid = (best_min + best_max) / 2;
                const int32_t def = static_cast<int32_t>(default_tap);
                const bool closer = std::abs(cur_mid - def) < std::abs(best_mid - def);
                if (cur_len > best_len || (cur_len == best_len && closer)) {
                    best_len = cur_len;
                    best_min = cur_start;
                    best_max = cur_end;
                }
                cur_start = -1;
            }
        }
        out_min = best_min;
        out_max = best_max;
        if (best_len <= 0) return -1;
        if (mask == 0xFFFFFFFFu && keep_default) return static_cast<int32_t>(std::min<uint32_t>(default_tap, 31u));
        return (best_min + best_max) / 2;
    }

    uint32_t query_optional_u32(Device &dev, const char *cmd, const char *field, uint32_t fallback) {
        std::string val;
        const auto reply = dev.command(cmd);
        if (find_optional_field(reply, field, val)) return parse_u32(val);
        return fallback;
    }

    void apply_delay_config_commands(Device &dev, const och_uhsif_delay_config &cfg) {
        if (!cfg.per_bit) {
            require(cfg.global_tap < OCH_UHSIF_TAP_COUNT, OCH_INVALID, "UHSIF delay tap must be 0..31");
            dev.command("uhsif_delay=" + std::to_string(cfg.global_tap));
            return;
        }
        bool uniform = true;
        for (size_t i = 0; i < OCH_UHSIF_TOTAL_LANES; ++i) {
            require(cfg.lane_taps[i] < OCH_UHSIF_TAP_COUNT, OCH_INVALID, "UHSIF lane delay tap must be 0..31");
            if (cfg.lane_taps[i] != cfg.lane_taps[0]) uniform = false;
        }
        if (uniform) {
            dev.command("uhsif_delay=" + std::to_string(cfg.lane_taps[0]));
            return;
        }
        for (size_t i = 0; i < OCH_UHSIF_TOTAL_LANES; ++i)
            dev.command("uhsif_delay=" + std::to_string(i) + " " + std::to_string(cfg.lane_taps[i]));
    }
} // namespace

och_uhsif_delay_config Device::get_uhsif_delay() {
    require_capability("uhsif_train");
    const auto r = command("uhsif_delay?");
    och_uhsif_delay_config cfg{};
    cfg.struct_size = sizeof(cfg);
    cfg.capable = parse_u32(find_field(r, "capable"));
    cfg.default_tap = parse_u32(find_field(r, "default"));
    cfg.per_bit = parse_u32(find_field(r, "per_bit"));
    cfg.global_tap = parse_u32(find_field(r, "global_tap"));
    const std::string taps_csv = find_field(r, "taps");
    std::istringstream ss(taps_csv);
    std::string tok;
    size_t idx = 0;
    while (std::getline(ss, tok, ',')) {
        require(idx < OCH_UHSIF_TOTAL_LANES, OCH_PROTOCOL, "too many taps in uhsif_delay? reply");
        const uint32_t t = parse_u32(tok);
        require(t < OCH_UHSIF_TAP_COUNT, OCH_PROTOCOL, "tap out of range in uhsif_delay? reply");
        cfg.lane_taps[idx++] = static_cast<uint8_t>(t);
    }
    require(idx == OCH_UHSIF_TOTAL_LANES, OCH_PROTOCOL, "expected 38 taps in uhsif_delay? reply");
    return cfg;
}

void Device::set_uhsif_delay(const och_uhsif_delay_config &cfg) {
    require_capability("uhsif_train");
    require(!rx && !tx && !rx_on && !tx_on && !hop_active, OCH_BUSY,
            "stop active streams and hopping before changing UHSIF delays");
    apply_delay_config_commands(*this, cfg);
}

void Device::reset_uhsif_delay() {
    require_capability("uhsif_train");
    require(!rx && !tx && !rx_on && !tx_on && !hop_active, OCH_BUSY,
            "stop active streams and hopping before resetting UHSIF delays");
    command("uhsif_delay=default");
}

och_uhsif_train_result Device::train_uhsif(const och_uhsif_train_args &args) {
    require_capability("uhsif_train");
    require(!rx && !tx && !rx_on && !tx_on && !hop_active, OCH_BUSY,
            "stop active streams and hopping before UHSIF training");
    require(args.per_bit <= 1u, OCH_INVALID, "per_bit must be 0 or 1");

    const uint32_t blocks_per_tap = args.blocks_per_tap ? args.blocks_per_tap : 32u;
    const uint32_t verify_blocks = args.verify_blocks ? args.verify_blocks : 64u;
    const uint32_t rx_verify_blocks = args.rx_verify_blocks ? args.rx_verify_blocks : 64u;
    require(blocks_per_tap >= 1u && blocks_per_tap <= 4096u, OCH_INVALID, "blocks_per_tap must be 1..4096");
    require(verify_blocks >= 1u && verify_blocks <= 4096u, OCH_INVALID, "verify_blocks must be 1..4096");
    require(rx_verify_blocks >= 1u && rx_verify_blocks <= 4096u, OCH_INVALID, "rx_verify_blocks must be 1..4096");

    const bool do_apply = (args.flags & OCH_UHSIF_TRAIN_APPLY) != 0;
    const bool keep_default = (args.flags & OCH_UHSIF_TRAIN_KEEP_DEFAULT_IF_ALL_PASS) != 0;
    const bool check_rx = (args.flags & OCH_UHSIF_TRAIN_CHECK_RX) != 0;
    const uint64_t t0_ns = now_ns();

    const auto orig_delay = get_uhsif_delay();
    const uint32_t orig_rx_ch = query_optional_u32(*this, "rx_channel?", "rx_channel", 3u);
    const uint32_t orig_tx_ch = query_optional_u32(*this, "tx_channel?", "tx_channel", 3u);
    const uint32_t orig_tx_src = query_optional_u32(*this, "tx_source?", "tx_source", 1u);

    bool committed_new_delay = false;
    struct RestoreGuard {
        Device &dev;
        och_uhsif_delay_config orig_delay;
        uint32_t orig_rx_ch, orig_tx_ch, orig_tx_src;
        bool &committed;
        ~RestoreGuard() noexcept {
            try {
                dev.command("usb_data_en=0 0", 3000);
            } catch (...) {}
            try {
                dev.command("uhsif_train_en=0 0", 3000);
            } catch (...) {}
            try {
                dev.reset_transport();
            } catch (...) {}
            if (!committed) {
                try {
                    apply_delay_config_commands(dev, orig_delay);
                } catch (...) {}
            }
            try {
                if (orig_rx_ch != 3u) dev.command("rx_channel=" + std::to_string(orig_rx_ch), 3000);
                if (orig_tx_ch != 3u) dev.command("tx_channel=" + std::to_string(orig_tx_ch), 3000);
                if (orig_tx_src != 1u) dev.command("tx_source=" + std::to_string(orig_tx_src), 3000);
            } catch (...) {}
        }
    } guard{*this, orig_delay, orig_rx_ch, orig_tx_ch, orig_tx_src, committed_new_delay};

    // Prepare dual USB channel mask and USB TX source (no RF gate / TX_RUN is ever enabled).
    command("usb_stop!");
    if (orig_rx_ch != 3u) command("rx_channel=3");
    if (orig_tx_ch != 3u) command("tx_channel=3");
    if (orig_tx_src != 1u) command("tx_source=1");
    reset_transport();

    auto send_tx_burst = [&](std::vector<uint8_t> &burst) -> bool {
        size_t sent = 0;
        while (sent < burst.size()) {
            const size_t chunk = std::min<size_t>(kTxChunkBytes, burst.size() - sent);
            try {
                const size_t n = link->transfer(Pipe::sample_out, burst.data() + sent, chunk, 500);
                if (n != chunk) return false;
                sent += n;
            } catch (const Error &) {
                return false;
            }
        }
        return true;
    };

    auto recover_tx_train_pipe = [&]() {
        try {
            command("usb_data_en=0 0", 3000);
        } catch (...) {}
        reset_transport();
        command("usb_data_en=0 1");
    };

    std::vector<uint8_t> tx_sweep_burst = build_tx_prbs_burst(blocks_per_tap);
    std::vector<uint8_t> tx_verify_burst =
            (verify_blocks == blocks_per_tap) ? tx_sweep_burst : build_tx_prbs_burst(verify_blocks);

    och_uhsif_train_result res{};
    res.struct_size = sizeof(res);
    res.per_bit = args.per_bit;

    // Enter hardware TX training sink mode before enabling USB TX.
    command("uhsif_train_en=1 0");
    command("usb_data_en=0 1");

    // Stage 1: Global sweep across all 38 lanes (tap 0..31).
    for (uint32_t tap = 0; tap < OCH_UHSIF_TAP_COUNT; ++tap) {
        command("uhsif_delay=" + std::to_string(tap));
        command("uhsif_train_clear!");
        const bool io_ok = send_tx_burst(tx_sweep_burst);
        if (!io_ok) {
            recover_tx_train_pipe();
            continue;
        }
        const auto st = parse_train_status(command("uhsif_train_status?"));
        const bool frame_ok = (st.blocks == blocks_per_tap) && (st.hdr_err == 0);
        if (frame_ok && st.word_err == 0 && st.err_mask == 0) res.global_pass_mask |= (1u << tap);
        if (!args.per_bit && frame_ok) {
            for (uint32_t b = 0; b < OCH_UHSIF_DATA_LANES; ++b) {
                if (((st.err_mask >> b) & 1u) == 0) res.bit_pass_mask[b] |= (1u << tap);
            }
        }
    }

    res.global_selected_tap = find_best_window(res.global_pass_mask, keep_default, orig_delay.default_tap,
                                               res.global_min_tap, res.global_max_tap);
    require(res.global_selected_tap >= 0, OCH_IO,
            "UHSIF training failed: no passing global delay tap found across 0..31");

    const uint32_t ctrl_tap = static_cast<uint32_t>(res.global_selected_tap);
    std::array<uint8_t, OCH_UHSIF_TOTAL_LANES> target_taps{};
    if (!args.per_bit) {
        target_taps.fill(static_cast<uint8_t>(ctrl_tap));
        for (uint32_t b = 0; b < OCH_UHSIF_DATA_LANES; ++b)
            (void) find_best_window(res.bit_pass_mask[b], keep_default, orig_delay.default_tap, res.bit_min_tap[b],
                                    res.bit_max_tap[b]);
    } else {
        // Stage 2: Lock control lines (lanes 32..37) at ctrl_tap and sweep DATA[0..31] 0..31.
        for (uint32_t tap = 0; tap < OCH_UHSIF_TAP_COUNT; ++tap) {
            command("uhsif_delay=" + std::to_string(tap));
            if (tap != ctrl_tap) {
                for (uint32_t c = OCH_UHSIF_DATA_LANES; c < OCH_UHSIF_TOTAL_LANES; ++c)
                    command("uhsif_delay=" + std::to_string(c) + " " + std::to_string(ctrl_tap));
            }
            command("uhsif_train_clear!");
            const bool io_ok = send_tx_burst(tx_sweep_burst);
            if (!io_ok) {
                recover_tx_train_pipe();
                continue;
            }
            const auto st = parse_train_status(command("uhsif_train_status?"));
            if (st.blocks == blocks_per_tap && st.hdr_err == 0) {
                for (uint32_t b = 0; b < OCH_UHSIF_DATA_LANES; ++b) {
                    if (((st.err_mask >> b) & 1u) == 0) res.bit_pass_mask[b] |= (1u << tap);
                }
            }
        }
        for (uint32_t b = 0; b < OCH_UHSIF_DATA_LANES; ++b) {
            const int32_t sel = find_best_window(res.bit_pass_mask[b], keep_default, orig_delay.default_tap,
                                                 res.bit_min_tap[b], res.bit_max_tap[b]);
            require(sel >= 0, OCH_IO,
                    "UHSIF per-bit training failed: no passing tap found for DATA[" + std::to_string(b) + "]");
            target_taps[b] = static_cast<uint8_t>(sel);
        }
        for (uint32_t c = OCH_UHSIF_DATA_LANES; c < OCH_UHSIF_TOTAL_LANES; ++c)
            target_taps[c] = static_cast<uint8_t>(ctrl_tap);
    }

    // Stage 3: Apply (or report dry-run) + TX verification burst at target taps.
    if (do_apply) {
        och_uhsif_delay_config target_cfg{};
        target_cfg.struct_size = sizeof(target_cfg);
        target_cfg.per_bit = args.per_bit;
        target_cfg.global_tap = ctrl_tap;
        std::copy(target_taps.begin(), target_taps.end(), target_cfg.lane_taps);
        apply_delay_config_commands(*this, target_cfg);
        std::copy(target_taps.begin(), target_taps.end(), res.applied_taps);
        res.applied = 1;
        res.kept_default = std::all_of(target_taps.begin(), target_taps.end(),
                                       [&](uint8_t v) { return v == orig_delay.default_tap; })
                                   ? 1u
                                   : 0u;

        command("uhsif_train_clear!");
        const bool verify_io_ok = send_tx_burst(tx_verify_burst);
        require(verify_io_ok, OCH_IO, "UHSIF TX post-training verification transfer failed");
        const auto vst = parse_train_status(command("uhsif_train_status?"));
        res.verify_blocks = vst.blocks;
        res.verify_hdr_errors = vst.hdr_err;
        res.verify_word_errors = vst.word_err;
        res.verify_err_mask = vst.err_mask;
        res.verified = (vst.blocks == verify_blocks && vst.hdr_err == 0 && vst.word_err == 0 && vst.err_mask == 0)
                               ? 1u
                               : 0u;
        require(res.verified == 1u, OCH_IO,
                "UHSIF TX verification failed after applying trained taps (blocks=" + std::to_string(vst.blocks) +
                        " hdr_err=" + std::to_string(vst.hdr_err) + " word_err=" + std::to_string(vst.word_err) + ")");
        committed_new_delay = true;
    } else {
        std::copy(orig_delay.lane_taps, orig_delay.lane_taps + OCH_UHSIF_TOTAL_LANES, res.applied_taps);
        res.applied = 0;
        res.verified = 0;
        res.kept_default = std::all_of(target_taps.begin(), target_taps.end(),
                                       [&](uint8_t v) { return v == orig_delay.default_tap; })
                                   ? 1u
                                   : 0u;
    }

    // Stop TX training before leaving or starting RX PRBS-32 check.
    command("usb_data_en=0 0");
    command("uhsif_train_en=0 0");
    reset_transport();

    // Stage 4: Optional full-rate RX PRBS-32 hardware generator verification (FPGA -> CH32H417).
    if (check_rx) {
        res.rx_checked = 1;
        command("uhsif_train_en=0 1");
        command("usb_data_en=1 0");

        const size_t want_bytes = static_cast<size_t>(rx_verify_blocks) * och::dsp::frame_block_bytes;
        std::vector<uint8_t> rx_buf(want_bytes);
        size_t got = 0;
        const uint64_t rx_deadline = now_ns() + 2000000000ull;
        while (got < want_bytes) {
            const size_t n = bounded_transfer(*link, Pipe::sample_in, rx_buf.data() + got, want_bytes - got, 500,
                                              "UHSIF RX check");
            if (n == 0) {
                require(now_ns() < rx_deadline, OCH_TIMEOUT, "timed out waiting for RX PRBS-32 test blocks");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            got += n;
        }

        command("usb_data_en=0 0");
        command("uhsif_train_en=0 0");
        reset_transport();

        uint16_t expected_seq = 0;
        for (uint32_t b = 0; b < rx_verify_blocks; ++b) {
            const uint8_t *blk = rx_buf.data() + static_cast<size_t>(b) * och::dsp::frame_block_bytes;
            och::dsp::FrameHeader h{};
            if (!och::dsp::parse_frame_header(blk, h) || h.valid != 2728u) {
                ++res.rx_hdr_errors;
            } else {
                if (b == 0) {
                    if (h.seq != 0) ++res.rx_seq_errors;
                } else if (h.seq != expected_seq) {
                    ++res.rx_seq_errors;
                }
                expected_seq = static_cast<uint16_t>(h.seq + 1u);
            }
            uint32_t prbs = kTrainPrbsSeed;
            for (uint32_t w = 0; w < kTrainPayloadWords; ++w) {
                const uint32_t actual =
                        read_u32_le(blk + och::dsp::frame_header_bytes + static_cast<size_t>(w) * 4u);
                const uint32_t diff = actual ^ prbs;
                if (diff != 0) {
                    ++res.rx_word_errors;
                    res.rx_err_mask |= diff;
                }
                prbs = xorshift32(prbs);
            }
            ++res.rx_blocks;
        }
        res.rx_passed = (res.rx_blocks == rx_verify_blocks && res.rx_hdr_errors == 0 && res.rx_seq_errors == 0 &&
                         res.rx_word_errors == 0 && res.rx_err_mask == 0)
                                ? 1u
                                : 0u;
    }

    const uint64_t dt_ms = (now_ns() - t0_ns) / 1000000ull;
    res.elapsed_ms = static_cast<uint32_t>(std::min<uint64_t>(dt_ms, UINT32_MAX));
    return res;
}
