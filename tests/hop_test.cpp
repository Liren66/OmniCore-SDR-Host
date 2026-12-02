// Offline test of hardware frequency hopping protocol & Core/CAPI state transitions (FakeLink).
#include "test_support.hpp"
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <vector>

using namespace och::test;

namespace {
    uint32_t crc32_update(uint32_t crc, const void *data, size_t len) {
        const auto *b = static_cast<const uint8_t *>(data);
        for (size_t i = 0; i < len; ++i) {
            crc ^= b[i];
            for (unsigned k = 0; k < 8; ++k) crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
        }
        return crc;
    }

    struct HopFakeState {
        bool armed = false, running = false, spi_pl = false;
        uint32_t token = 0, rx_n = 0, tx_n = 0, seq_n = 0, cal_calls = 0, stop_calls = 0;
        std::vector<uint64_t> rx_freq, tx_freq;
        std::vector<int32_t> rx_gain, tx_atten;
        std::vector<bool> rx_has_raw, tx_has_raw;
        std::vector<std::array<uint8_t, 32>> rx_raw, tx_raw;
        std::vector<uint32_t> seq_rx, seq_tx, seq_dwell, seq_flags;
        std::string last_arm;
        uint32_t dwell_ticks = 3072, guard_ticks = 768;
        uint64_t eff_time = 0, eff_hop = 0;
    };

    uint32_t fake_crc(const HopFakeState &s) {
        uint32_t crc = 0xFFFFFFFFu;
        const uint32_t hdr[3] = {s.rx_n, s.tx_n, s.seq_n};
        crc = crc32_update(crc, hdr, sizeof(hdr));
        for (uint32_t i = 0; i < s.rx_n; ++i) {
            const uint32_t rec[3] = {
                    static_cast<uint32_t>(s.rx_freq[i] & 0xFFFFFFFFULL),
                    static_cast<uint32_t>(s.rx_freq[i] >> 32),
                    static_cast<uint32_t>(s.rx_gain[i]),
            };
            crc = crc32_update(crc, rec, sizeof(rec));
            if (s.rx_has_raw[i]) crc = crc32_update(crc, s.rx_raw[i].data(), 32);
        }
        for (uint32_t i = 0; i < s.tx_n; ++i) {
            const uint32_t rec[3] = {
                    static_cast<uint32_t>(s.tx_freq[i] & 0xFFFFFFFFULL),
                    static_cast<uint32_t>(s.tx_freq[i] >> 32),
                    static_cast<uint32_t>(s.tx_atten[i]),
            };
            crc = crc32_update(crc, rec, sizeof(rec));
            if (s.tx_has_raw[i]) crc = crc32_update(crc, s.tx_raw[i].data(), 32);
        }
        for (uint32_t i = 0; i < s.seq_n; ++i) {
            const uint32_t rec[3] = {
                    (s.seq_rx[i] & 0xFFFFu) | ((s.seq_tx[i] & 0xFFFFu) << 16),
                    s.seq_dwell[i],
                    s.seq_flags[i],
            };
            crc = crc32_update(crc, rec, sizeof(rec));
        }
        return crc ^ 0xFFFFFFFFu;
    }

    std::string hex32(const std::array<uint8_t, 32> &raw) {
        static constexpr char h[] = "0123456789abcdef";
        std::string s;
        for (uint8_t b: raw) {
            s.push_back(h[(b >> 4) & 0xFu]);
            s.push_back(h[b & 0xFu]);
        }
        return s;
    }

    void attach_hop_handler(FakeLink &link, HopFakeState &st) {
        link.system_info += " hop=1";
        link.on_command = [&st](const std::string &cmd) -> std::optional<std::string> {
            if (cmd.rfind("hop_begin=", 0) == 0) {
                uint32_t tok = 0, rn = 0, tn = 0, sn = 0;
                if (std::sscanf(cmd.c_str() + 10, "%u,%u,%u,%u", &tok, &rn, &tn, &sn) != 4) return "ERR begin";
                st.token = tok;
                st.rx_n = rn;
                st.tx_n = tn;
                st.seq_n = sn;
                st.rx_freq.assign(rn, 0);
                st.rx_gain.assign(rn, 0);
                st.rx_has_raw.assign(rn, false);
                st.rx_raw.assign(rn, {});
                st.tx_freq.assign(tn, 0);
                st.tx_atten.assign(tn, 0);
                st.tx_has_raw.assign(tn, false);
                st.tx_raw.assign(tn, {});
                st.seq_rx.assign(sn, 0);
                st.seq_tx.assign(sn, 0);
                st.seq_dwell.assign(sn, 0);
                st.seq_flags.assign(sn, 0);
                return "hop_begin=ok";
            }
            if (cmd.rfind("hop_ch=", 0) == 0) {
                uint32_t tok = 0, dir = 0, idx = 0;
                unsigned long long f = 0;
                long long g = 0;
                if (std::sscanf(cmd.c_str() + 7, "%u,%u,%u,%llu,%lld", &tok, &dir, &idx, &f, &g) != 5 || tok != st.token)
                    return "ERR ch";
                if (dir == 0) {
                    st.rx_freq[idx] = f;
                    st.rx_gain[idx] = static_cast<int32_t>(g);
                } else {
                    st.tx_freq[idx] = f;
                    st.tx_atten[idx] = static_cast<int32_t>(g);
                }
                return "hop_ch=ok";
            }
            if (cmd.rfind("hop_raw=", 0) == 0) {
                uint32_t tok = 0, dir = 0, idx = 0;
                char hexbuf[128]{};
                if (std::sscanf(cmd.c_str() + 8, "%u,%u,%u,%64s", &tok, &dir, &idx, hexbuf) != 4 || tok != st.token)
                    return "ERR raw";
                std::array<uint8_t, 32> decoded{};
                for (unsigned i = 0; i < 32; ++i) {
                    unsigned byte_v = 0;
                    std::sscanf(hexbuf + i * 2, "%2x", &byte_v);
                    decoded[i] = static_cast<uint8_t>(byte_v);
                }
                if (dir == 0) {
                    st.rx_has_raw[idx] = true;
                    st.rx_raw[idx] = decoded;
                } else {
                    st.tx_has_raw[idx] = true;
                    st.tx_raw[idx] = decoded;
                }
                return "hop_raw=ok";
            }
            if (cmd.rfind("hop_seq=", 0) == 0) {
                if (cmd.size() > 115) return "ERR line_too_long";
                std::istringstream ss(cmd.substr(8));
                std::string tok_s, off_s, item;
                std::getline(ss, tok_s, ',');
                std::getline(ss, off_s, ',');
                uint32_t off = static_cast<uint32_t>(std::stoul(off_s));
                while (std::getline(ss, item, ',')) {
                    uint32_t r = 0, t = 0, dw = 0, fl = 0;
                    if (std::sscanf(item.c_str(), "%u:%u:%u:%u", &r, &t, &dw, &fl) != 4) return "ERR seq_item";
                    st.seq_rx[off] = r;
                    st.seq_tx[off] = t;
                    st.seq_dwell[off] = dw;
                    st.seq_flags[off] = fl;
                    ++off;
                }
                return "hop_seq=ok";
            }
            if (cmd.rfind("hop_commit=", 0) == 0) {
                uint32_t tok = 0, crc = 0;
                if (std::sscanf(cmd.c_str() + 11, "%u,%u", &tok, &crc) != 2 || tok != st.token) return "ERR commit";
                if (crc != fake_crc(st)) return "ERR crc_mismatch";
                return "hop_commit=ok";
            }
            if (cmd == "hop_cal!") {
                ++st.cal_calls;
                for (uint32_t i = 0; i < st.rx_n; ++i)
                    if (!st.rx_has_raw[i]) {
                        st.rx_raw[i].fill(static_cast<uint8_t>(0xA0u + i));
                        st.rx_has_raw[i] = true;
                    }
                for (uint32_t i = 0; i < st.tx_n; ++i)
                    if (!st.tx_has_raw[i]) {
                        st.tx_raw[i].fill(static_cast<uint8_t>(0xB0u + i));
                        st.tx_has_raw[i] = true;
                    }
                return "hop_cal=ok";
            }
            if (cmd.rfind("hop_dict_read? ", 0) == 0) {
                uint32_t dir = 0, idx = 0;
                std::sscanf(cmd.c_str() + 15, "%u %u", &dir, &idx);
                return "hop_dict dir=" + std::to_string(dir) + " idx=" + std::to_string(idx) +
                       " raw=" + hex32(dir == 0 ? st.rx_raw[idx] : st.tx_raw[idx]);
            }
            if (cmd.rfind("hop_arm=", 0) == 0) {
                st.last_arm = cmd;
                unsigned long long dt = 0, gt = 0;
                const char *sp = std::strchr(cmd.c_str() + 8, ' ');
                if (sp && std::sscanf(sp + 1, "%llu %llu", &dt, &gt) == 2) {
                    st.dwell_ticks = static_cast<uint32_t>(dt);
                    st.guard_ticks = static_cast<uint32_t>(gt);
                }
                st.eff_time = 0;
                st.eff_hop = 0;
                st.armed = st.running = st.spi_pl = true;
                return "hop_arm=ok armed=1 running=1 preload_ready=1 spi_div=4 seq_len=" + std::to_string(st.seq_n);
            }
            if (cmd.rfind("hop_timing=", 0) == 0) {
                unsigned long long dt = 0, gt = 0;
                if (std::sscanf(cmd.c_str() + 11, "%llu %llu", &dt, &gt) != 2) return "ERR timing";
                st.dwell_ticks = static_cast<uint32_t>(dt);
                st.guard_ticks = static_cast<uint32_t>(gt);
                if (st.running) {
                    st.eff_hop += 100;
                    st.eff_time += st.eff_hop * dt;
                } else {
                    st.eff_hop = 0;
                    st.eff_time = 0;
                }
                return "hop_timing=ok dwell_ticks=" + std::to_string(st.dwell_ticks) + " guard_ticks=" +
                       std::to_string(st.guard_ticks) + " running=" + (st.running ? "1" : "0") +
                       " pending=0 effective_ticks=" + std::to_string(st.eff_time) + " effective_hop=" +
                       std::to_string(st.eff_hop);
            }
            if (cmd == "hop_timing?") {
                return "hop_timing dwell_ticks=" + std::to_string(st.dwell_ticks) + " guard_ticks=" +
                       std::to_string(st.guard_ticks) + " running=" + (st.running ? "1" : "0") +
                       " pending=0 effective_ticks=" + std::to_string(st.eff_time) + " effective_hop=" +
                       std::to_string(st.eff_hop);
            }
            if (cmd == "hop_stop!") {
                ++st.stop_calls;
                st.armed = st.running = st.spi_pl = false;
                return "hop_stop=ok completed_hops=5120 spi_underruns=0 radio_underruns=0 rx_unlocks=0 tx_unlocks=0 "
                       "max_rx_lock_10ns=1850 max_tx_lock_10ns=1920";
            }
            if (cmd == "hop_status?") {
                return std::string("hop_status capable=1 armed=") + (st.armed ? "1" : "0") +
                       " running=" + (st.running ? "1" : "0") + " preload_ready=1 spi_busy=0 spi_pl=" +
                       (st.spi_pl ? "1" : "0") +
                       " time_valid=1 rx_lock=1 tx_lock=1 active_slot=3 pst=0 seq_ptr=12 completed_hops=2500 "
                       "spi_underruns=0 radio_underruns=0 rx_unlocks=0 tx_unlocks=0 "
                       "max_rx_lock_10ns=1850 max_tx_lock_10ns=1920 last_rx_lock_10ns=1600 last_tx_lock_10ns=1700 "
                       "spi_div=4";
            }
            return std::nullopt;
        };
    }

    void test_hop_lifecycle() {
        std::puts("[1] hop prepare (CRC32 + UART line batching + raw readback), arm, configure guard, stop");
        HopFakeState st;
        auto fake = std::make_unique<FakeLink>();
        FakeLink *link = fake.get();
        attach_hop_handler(*link, st);

        och_device dev;
        dev.attach(std::move(fake));
        CHECK(st.stop_calls == 1); // attach() emits clean hop_stop! when capability "hop" is present

        dev.configure(default_config());

        std::vector<och_hop_channel> rx_ch(12), tx_ch(12);
        for (size_t i = 0; i < 12; ++i) {
            rx_ch[i] = {};
            rx_ch[i].struct_size = sizeof(och_hop_channel);
            rx_ch[i].frequency_hz = 400000000ULL + i * 450000000ULL;
            rx_ch[i].gain_or_atten_db = 30.0;
            tx_ch[i] = {};
            tx_ch[i].struct_size = sizeof(och_hop_channel);
            tx_ch[i].frequency_hz = 5800000000ULL - i * 450000000ULL;
            tx_ch[i].gain_or_atten_db = 12.25;
        }
        std::vector<och_hop_step> steps(32);
        for (size_t i = 0; i < 32; ++i) {
            steps[i] = {};
            steps[i].rx_id = static_cast<uint16_t>(i % 12);
            steps[i].tx_id = static_cast<uint16_t>((i * 5 + 3) % 12);
        }

        och_hop_plan plan{};
        plan.struct_size = sizeof(plan);
        plan.rx_channels = rx_ch.data();
        plan.rx_channel_count = rx_ch.size();
        plan.tx_channels = tx_ch.data();
        plan.tx_channel_count = tx_ch.size();
        plan.steps = steps.data();
        plan.step_count = steps.size();
        plan.default_dwell_ticks = 3072;
        plan.guard_ticks = 768;
        plan.flags = OCH_HOP_LOOP | OCH_HOP_TRIM_GHZ | OCH_HOP_BLANK_TX | OCH_HOP_LOCK_MON | OCH_HOP_RX_EN |
                     OCH_HOP_TX_EN;
        plan.spi_div = 4;

        std::vector<och_hop_channel> rx_out(12), tx_out(12);
        dev.hop_prepare(plan, rx_out.data(), tx_out.data());
        CHECK(st.cal_calls == 1);
        for (size_t i = 0; i < 12; ++i) {
            CHECK(rx_out[i].has_raw == 1 && rx_out[i].raw[0] == static_cast<uint8_t>(0xA0u + i));
            CHECK(tx_out[i].has_raw == 1 && tx_out[i].raw[0] == static_cast<uint8_t>(0xB0u + i));
        }

        // Verify UART hop_seq= batching respects <= 110 char limit
        for (const auto &c: link->commands()) {
            if (c.rfind("hop_seq=", 0) == 0) CHECK(c.size() <= 110);
        }

        // Timed arm inheriting dwell/guard/flags/spi_div
        dev.hop_arm(123456789ULL, 0, 0, 0, 0);
        CHECK(dev.hop_active);
        CHECK(st.last_arm.rfind("hop_arm=123456789 3072 768 ", 0) == 0);

        const auto mid = dev.hop_status();
        CHECK(mid.capable == 1 && mid.armed == 1 && mid.running == 1 && mid.completed_hops == 2500);

        // configure() and retune() must reject while hopping is active
        auto cfg2 = default_config();
        cfg2.rx_frequency = 2400000000ULL;
        CHECK(code_of([&] { dev.configure(cfg2); }) == OCH_BUSY);

        och_hop_status fin{};
        fin.struct_size = sizeof(fin);
        dev.hop_stop(&fin);
        CHECK(!dev.hop_active);
        CHECK(fin.completed_hops == 5120 && fin.spi_underruns == 0 && fin.radio_underruns == 0);
        CHECK(fin.max_rx_lock_10ns == 1850 && fin.max_tx_lock_10ns == 1920);

        // Normal configure works again after hop_stop!
        dev.configure(cfg2);
    }

    void test_cached_reload_and_destructor() {
        std::puts("[2] cached raw reload + OCH_HOP_ARM_NOW + auto hop_stop on Device close");
        HopFakeState st;
        auto fake = std::make_unique<FakeLink>();
        FakeLink *link = fake.get();
        attach_hop_handler(*link, st);

        {
            och_device dev;
            dev.attach(std::move(fake));

            std::array<och_hop_channel, 2> rx_ch{}, tx_ch{};
            for (size_t i = 0; i < 2; ++i) {
                rx_ch[i].struct_size = sizeof(och_hop_channel);
                rx_ch[i].frequency_hz = 1000000000ULL + i * 2000000000ULL;
                rx_ch[i].gain_or_atten_db = 30.0;
                rx_ch[i].has_raw = 1;
                std::fill(std::begin(rx_ch[i].raw), std::end(rx_ch[i].raw), static_cast<uint8_t>(0x55 + i));
                tx_ch[i].struct_size = sizeof(och_hop_channel);
                tx_ch[i].frequency_hz = 2000000000ULL + i * 2000000000ULL;
                tx_ch[i].gain_or_atten_db = 10.0;
                tx_ch[i].has_raw = 1;
                std::fill(std::begin(tx_ch[i].raw), std::end(tx_ch[i].raw), static_cast<uint8_t>(0x66 + i));
            }
            std::array<och_hop_step, 2> steps{};
            steps[0] = {0, 1, 3072, 0, {0, 0, 0}};
            steps[1] = {1, 0, 3072, 0, {0, 0, 0}};

            och_hop_plan plan{};
            plan.struct_size = sizeof(plan);
            plan.rx_channels = rx_ch.data();
            plan.rx_channel_count = rx_ch.size();
            plan.tx_channels = tx_ch.data();
            plan.tx_channel_count = tx_ch.size();
            plan.steps = steps.data();
            plan.step_count = steps.size();
            plan.default_dwell_ticks = 3072;
            plan.guard_ticks = 768;
            plan.flags = OCH_HOP_LOOP | OCH_HOP_ARM_NOW | OCH_HOP_RX_EN | OCH_HOP_TX_EN;
            plan.spi_div = 3;

            dev.hop_prepare(plan, nullptr, nullptr);
            const auto cmds = link->commands();
            CHECK(has(cmds, "hop_ch=1,0,0,1000000000,30"));
            CHECK(has(cmds, "hop_ch=1,1,0,2000000000,10000"));
            dev.hop_arm(0, 0, 0, 0, 0);
            CHECK(st.last_arm.rfind("hop_arm=now 3072 768 ", 0) == 0);
            CHECK(st.spi_pl);
        }
        // Destructor called hop_stop! automatically
        CHECK(st.stop_calls == 2);
        CHECK(!st.spi_pl);
    }

    void test_unsupported() {
        std::puts("[3] device without hop capability");
        Bench b;
        const auto s = b.device.hop_status();
        CHECK(s.capable == 0);
        och_hop_plan p{};
        p.struct_size = sizeof(p);
        CHECK(code_of([&] { b.device.hop_prepare(p, nullptr, nullptr); }) == OCH_UNSUPPORTED);
    }

    void test_timing_bounds_and_hot_switch() {
        std::puts("[4] configurable dwell/guard bounds (50/100 us..100 ms) & live hot-switch");
        HopFakeState st;
        auto fake = std::make_unique<FakeLink>();
        FakeLink *link = fake.get();
        attach_hop_handler(*link, st);

        och_device dev;
        dev.attach(std::move(fake));
        auto cfg = default_config();
        cfg.sample_rate = 61440000;
        cfg.rx_mask = 1;
        cfg.tx_mask = 0;
        dev.configure(cfg);

        std::array<och_hop_channel, 2> rx_ch{}, tx_ch{};
        for (size_t i = 0; i < 2; ++i) {
            rx_ch[i].struct_size = sizeof(och_hop_channel);
            rx_ch[i].frequency_hz = 1000000000ULL + i * 1000000000ULL;
            rx_ch[i].gain_or_atten_db = 30.0;
            tx_ch[i].struct_size = sizeof(och_hop_channel);
            tx_ch[i].frequency_hz = 2000000000ULL + i * 1000000000ULL;
            tx_ch[i].gain_or_atten_db = 10.0;
        }
        std::array<och_hop_step, 2> rx_steps{}, fdd_steps{};
        rx_steps[0] = {0, OCH_HOP_SKIP_ID, 0, 0, {0, 0, 0}};
        rx_steps[1] = {1, OCH_HOP_SKIP_ID, 0, 0, {0, 0, 0}};
        fdd_steps[0] = {0, 0, 0, 0, {0, 0, 0}};
        fdd_steps[1] = {1, 1, 0, 0, {0, 0, 0}};

        // Single-direction RX plan bounds: 50..100000 us
        och_hop_plan rx_plan{};
        rx_plan.struct_size = sizeof(rx_plan);
        rx_plan.rx_channels = rx_ch.data();
        rx_plan.rx_channel_count = rx_ch.size();
        rx_plan.steps = rx_steps.data();
        rx_plan.step_count = rx_steps.size();
        rx_plan.flags = OCH_HOP_LOOP | OCH_HOP_RX_EN;
        rx_plan.spi_div = 4;

        och_hop_timing applied{};
        applied.struct_size = sizeof(applied);
        och::core::hop_plan_set_timing(rx_plan, 61440000, 50.0, 0.0, &applied);
        CHECK(applied.dwell_ticks == 3072 && applied.guard_ticks == 1229 && applied.active_ticks == 1843);
        CHECK(rx_plan.default_dwell_ticks == 3072 && rx_plan.guard_ticks == 1229);

        och::core::hop_plan_set_timing(rx_plan, 61440000, 100000.0, 20.0, &applied);
        CHECK(applied.dwell_ticks == 6144000 && applied.guard_ticks == 1229);

        CHECK(code_of([&] {
            och::core::hop_plan_set_timing(rx_plan, 61440000, 49.9, 10.0, nullptr);
        }) == OCH_INVALID);
        CHECK(code_of([&] {
            och::core::hop_plan_set_timing(rx_plan, 61440000, 100000.1, 20.0, nullptr);
        }) == OCH_INVALID);
        CHECK(code_of([&] {
            och::core::hop_plan_set_timing(rx_plan, 61440000, 50.0, 50.0, nullptr);
        }) == OCH_INVALID);

        // Prepare & arm at 100 us, then hot-switch to 50 us and 1000 us while running
        och::core::hop_plan_set_timing(rx_plan, 61440000, 100.0, 20.0, nullptr);
        dev.hop_prepare(rx_plan, nullptr, nullptr);
        dev.hop_arm(1000000ULL, 0, 0, 0, 0);
        auto t50 = dev.hop_set_timing(50.0, 20.0);
        CHECK(t50.running == 1 && t50.dwell_ticks == 3072 && t50.guard_ticks == 1229);
        CHECK(t50.effective_hop_index == 100 && t50.effective_time_ticks == 307200);
        auto t_get = dev.hop_get_timing();
        CHECK(t_get.dwell_ticks == 3072 && t_get.effective_hop_index == 100);
        dev.hop_stop(nullptr);

        // Dual-direction FDD plan bounds: 100..100000 us
        och_hop_plan fdd_plan = rx_plan;
        fdd_plan.tx_channels = tx_ch.data();
        fdd_plan.tx_channel_count = tx_ch.size();
        fdd_plan.steps = fdd_steps.data();
        fdd_plan.step_count = fdd_steps.size();
        fdd_plan.flags = OCH_HOP_LOOP | OCH_HOP_RX_EN | OCH_HOP_TX_EN;
        CHECK(code_of([&] {
            och::core::hop_plan_set_timing(fdd_plan, 61440000, 99.9, 20.0, nullptr);
        }) == OCH_INVALID);
        och::core::hop_plan_set_timing(fdd_plan, 61440000, 100.0, 0.0, &applied);
        CHECK(applied.dwell_ticks == 6144 && applied.guard_ticks == 1229);
        dev.hop_prepare(fdd_plan, nullptr, nullptr);
        dev.hop_arm(2000000ULL, 0, 0, 0, 0);
        CHECK(code_of([&] { dev.hop_set_timing(50.0, 20.0); }) == OCH_INVALID);
        auto t500 = dev.hop_set_timing(500.0, 25.0);
        CHECK(t500.running == 1 && t500.dwell_ticks == 30720 && t500.guard_ticks == 1536);
        dev.hop_stop(nullptr);
    }
} // namespace

int main() {
    test_hop_lifecycle();
    test_cached_reload_and_destructor();
    test_unsupported();
    test_timing_bounds_and_hot_switch();
    std::printf(failures ? "hop_test: %d FAILURES\n" : "hop_test: PASS\n", failures);
    return failures ? 1 : 0;
}
