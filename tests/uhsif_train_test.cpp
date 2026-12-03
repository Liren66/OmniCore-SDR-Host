// Offline test of UHSIF IDELAYE2 automatic training & RX PRBS-32 verification (FakeLink).
#include "test_support.hpp"
#include "../src/protocol/frame.hpp"
#include <array>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace och::test;

namespace {
    constexpr uint32_t kSeed = 0x5A3CA5C3u;

    uint32_t xorshift32(uint32_t s) noexcept {
        s ^= (s << 13);
        s ^= (s >> 17);
        s ^= (s << 5);
        return s;
    }

    och_uhsif_train_args default_train_args() {
        och_uhsif_train_args a{};
        a.struct_size = sizeof(a);
        a.blocks_per_tap = 8;
        a.verify_blocks = 8;
        a.rx_verify_blocks = 8;
        a.flags = OCH_UHSIF_TRAIN_APPLY | OCH_UHSIF_TRAIN_KEEP_DEFAULT_IF_ALL_PASS | OCH_UHSIF_TRAIN_CHECK_RX;
        return a;
    }

    std::vector<uint8_t> make_rx_prbs_stream(uint32_t blocks, uint32_t flip_block = UINT32_MAX,
                                             uint32_t flip_mask = 0) {
        std::vector<uint8_t> out(static_cast<size_t>(blocks) * och::dsp::frame_block_bytes, 0);
        for (uint32_t b = 0; b < blocks; ++b) {
            uint8_t *blk = out.data() + static_cast<size_t>(b) * och::dsp::frame_block_bytes;
            och::dsp::FrameHeader h{0, static_cast<uint16_t>(b), 2728, 0};
            och::dsp::write_frame_header(blk, h);
            uint32_t prbs = kSeed;
            for (uint32_t w = 0; w < 4092u; ++w) {
                uint32_t val = prbs;
                if (b == flip_block && w == 7u) val ^= flip_mask;
                uint8_t *p = blk + och::dsp::frame_header_bytes + static_cast<size_t>(w) * 4u;
                p[0] = static_cast<uint8_t>(val & 0xFFu);
                p[1] = static_cast<uint8_t>((val >> 8) & 0xFFu);
                p[2] = static_cast<uint8_t>((val >> 16) & 0xFFu);
                p[3] = static_cast<uint8_t>((val >> 24) & 0xFFu);
                prbs = xorshift32(prbs);
            }
        }
        return out;
    }

    struct UhsifFake {
        std::array<uint8_t, 38> taps{};
        uint32_t rx_ch = 3, tx_ch = 3, tx_src = 1;
        uint32_t tx_en = 0, rx_en = 0;
        std::array<uint32_t, 38> lane_pass_mask{};
        uint32_t current_tx_blocks = 8;
        uint32_t rx_feed_blocks = 8;
        uint32_t rx_flip_block = UINT32_MAX;
        uint32_t rx_flip_mask = 0;

        std::mutex rx_mu;
        std::condition_variable rx_cv;
        bool rx_trigger = false;
        bool stop_feeder = false;
        std::thread feeder;

        explicit UhsifFake(FakeLink &link) {
            taps.fill(24);
            lane_pass_mask.fill(0xFFFFFFFFu);
            link.system_info += " uhsif_train=1";

            feeder = std::thread([this, &link] {
                std::unique_lock<std::mutex> lk(rx_mu);
                while (!stop_feeder) {
                    rx_cv.wait(lk, [&] { return stop_feeder || rx_trigger; });
                    if (stop_feeder) break;
                    rx_trigger = false;
                    const auto bytes = make_rx_prbs_stream(rx_feed_blocks, rx_flip_block, rx_flip_mask);
                    lk.unlock();
                    link.feed_rx(bytes);
                    lk.lock();
                }
            });

            link.on_command = [this](const std::string &cmd) -> std::optional<std::string> {
                if (cmd == "rx_channel?") return "rx_channel=" + std::to_string(rx_ch);
                if (cmd.rfind("rx_channel=", 0) == 0) {
                    rx_ch = static_cast<uint32_t>(std::stoul(cmd.substr(11)));
                    return "rx_channel=" + std::to_string(rx_ch);
                }
                if (cmd == "tx_channel?") return "tx_channel=" + std::to_string(tx_ch);
                if (cmd.rfind("tx_channel=", 0) == 0) {
                    tx_ch = static_cast<uint32_t>(std::stoul(cmd.substr(11)));
                    return "tx_channel=" + std::to_string(tx_ch);
                }
                if (cmd == "tx_source?") return "tx_source=" + std::to_string(tx_src);
                if (cmd.rfind("tx_source=", 0) == 0) {
                    tx_src = static_cast<uint32_t>(std::stoul(cmd.substr(10)));
                    return "tx_source=" + std::to_string(tx_src);
                }
                if (cmd == "uhsif_delay?") {
                    bool per_bit = false;
                    std::ostringstream oss;
                    for (size_t i = 0; i < 38; ++i) {
                        if (i > 0 && taps[i] != taps[0]) per_bit = true;
                        oss << (i ? "," : "") << static_cast<unsigned>(taps[i]);
                    }
                    return "uhsif_delay capable=1 default=24 per_bit=" + std::to_string(per_bit ? 1 : 0) +
                           " global_tap=" + std::to_string(taps[0]) + " taps=" + oss.str();
                }
                if (cmd == "uhsif_delay=default") {
                    taps.fill(24);
                    return "uhsif_delay=ok mode=global tap=24";
                }
                if (cmd.rfind("uhsif_delay=", 0) == 0) {
                    const std::string rest = cmd.substr(12);
                    const auto sp = rest.find(' ');
                    if (sp == std::string::npos) {
                        const uint8_t t = static_cast<uint8_t>(std::stoul(rest));
                        taps.fill(t);
                        return "uhsif_delay=ok mode=global tap=" + std::to_string(t);
                    }
                    const size_t lane = std::stoul(rest.substr(0, sp));
                    const uint8_t t = static_cast<uint8_t>(std::stoul(rest.substr(sp + 1)));
                    taps[lane] = t;
                    return "uhsif_delay=ok mode=lane lane=" + std::to_string(lane) + " tap=" + std::to_string(t);
                }
                if (cmd.rfind("uhsif_train_en=", 0) == 0) {
                    std::istringstream iss(cmd.substr(15));
                    iss >> tx_en >> rx_en;
                    return "uhsif_train_en=" + std::to_string(tx_en) + " " + std::to_string(rx_en);
                }
                if (cmd == "uhsif_train_clear!") return "uhsif_train_clear=ok";
                if (cmd.rfind("usb_data_en=", 0) == 0) {
                    if (cmd == "usb_data_en=1 0" && rx_en) {
                        std::lock_guard<std::mutex> lk(rx_mu);
                        rx_trigger = true;
                        rx_cv.notify_one();
                    }
                    return "usb_data_en=" + cmd.substr(12);
                }
                if (cmd == "uhsif_train_status?") {
                    uint32_t hdr_err = 0, err_mask = 0;
                    for (size_t c = 32; c < 38; ++c) {
                        if (((lane_pass_mask[c] >> taps[c]) & 1u) == 0) hdr_err = 1;
                    }
                    for (uint32_t b = 0; b < 32; ++b) {
                        if (((lane_pass_mask[b] >> taps[b]) & 1u) == 0) err_mask |= (1u << b);
                    }
                    const uint32_t werr = err_mask ? 5u : 0u;
                    std::ostringstream oss;
                    oss << "uhsif_train tx_en=" << tx_en << " rx_en=" << rx_en << " blocks=" << current_tx_blocks
                        << " hdr_err=" << hdr_err << " word_err=" << werr << " err_mask=0x" << std::hex << err_mask;
                    return oss.str();
                }
                return std::nullopt;
            };
        }

        ~UhsifFake() {
            {
                std::lock_guard<std::mutex> lk(rx_mu);
                stop_feeder = true;
                rx_cv.notify_one();
            }
            if (feeder.joinable()) feeder.join();
        }
    };
} // namespace

int main() {
    // 1. Unsupported firmware rejects UHSIF calls cleanly.
    {
        Bench b;
        CHECK(code_of([&] { (void) b.device.get_uhsif_delay(); }) == OCH_UNSUPPORTED);
        auto a = default_train_args();
        CHECK(code_of([&] { (void) b.device.train_uhsif(a); }) == OCH_UNSUPPORTED);
    }

    // 2. Get / set / reset delay + all-pass keeps 24 vs --center chooses 15 + RX PRBS-32 passes.
    {
        auto fake = std::make_unique<FakeLink>();
        UhsifFake sim(*fake);
        och_device dev;
        dev.attach(std::move(fake));

        auto cfg = dev.get_uhsif_delay();
        CHECK(cfg.capable == 1 && cfg.default_tap == 24 && cfg.per_bit == 0 && cfg.global_tap == 24);

        cfg.global_tap = 12;
        dev.set_uhsif_delay(cfg);
        cfg = dev.get_uhsif_delay();
        CHECK(cfg.global_tap == 12);
        dev.reset_uhsif_delay();
        cfg = dev.get_uhsif_delay();
        CHECK(cfg.global_tap == 24);

        auto args = default_train_args();
        auto res = dev.train_uhsif(args);
        CHECK(res.global_pass_mask == 0xFFFFFFFFu);
        CHECK(res.global_selected_tap == 24);
        CHECK(res.kept_default == 1 && res.applied == 1 && res.verified == 1);
        CHECK(res.rx_checked == 1 && res.rx_passed == 1 && res.rx_err_mask == 0);

        // Clear KEEP_DEFAULT_IF_ALL_PASS -> chooses (0 + 31)/2 == 15
        args.flags &= ~OCH_UHSIF_TRAIN_KEEP_DEFAULT_IF_ALL_PASS;
        res = dev.train_uhsif(args);
        CHECK(res.global_selected_tap == 15);
        CHECK(res.kept_default == 0);
        cfg = dev.get_uhsif_delay();
        CHECK(cfg.global_tap == 15);
    }

    // 3. Narrowed global window + skewed per-bit eyes + USB timeout recovery + RX bit error pinpointing.
    {
        auto fake = std::make_unique<FakeLink>();
        FakeLink *raw_link = fake.get();
        UhsifFake sim(*raw_link);
        sim.current_tx_blocks = 4;
        sim.rx_feed_blocks = 4;
        auto mask_range = [](int lo, int hi) {
            uint32_t m = 0;
            for (int t = lo; t <= hi; ++t) m |= (1u << t);
            return m;
        };
        sim.lane_pass_mask[7] = mask_range(12, 28);  // center 20
        sim.lane_pass_mask[15] = mask_range(4, 20);  // center 12
        for (size_t c = 32; c < 38; ++c) sim.lane_pass_mask[c] = mask_range(6, 26); // center 16

        // Inject 1-bit error on DATA[21] in RX block 2
        sim.rx_flip_block = 2;
        sim.rx_flip_mask = (1u << 21);

        och_device dev;
        dev.attach(std::move(fake));
        raw_link->fail_next_submit(); // Force IO recovery on tap 0 during sweep!

        auto args = default_train_args();
        args.per_bit = 1;
        args.blocks_per_tap = 4;
        args.verify_blocks = 4;
        args.rx_verify_blocks = 4;

        auto res = dev.train_uhsif(args);
        CHECK((res.global_pass_mask & 1u) == 0u); // tap 0 recovered from injected IO error
        CHECK(res.global_selected_tap == 16);
        CHECK(res.applied_taps[7] == 20);
        CHECK(res.applied_taps[15] == 12);
        CHECK(res.applied_taps[0] == 24);
        CHECK(res.applied_taps[32] == 16);
        CHECK(res.applied == 1 && res.verified == 1);
        CHECK(res.rx_checked == 1 && res.rx_passed == 0);
        CHECK(res.rx_word_errors == 1 && res.rx_err_mask == (1u << 21));

        auto cfg = dev.get_uhsif_delay();
        CHECK(cfg.per_bit == 1);
        CHECK(cfg.lane_taps[7] == 20 && cfg.lane_taps[15] == 12 && cfg.lane_taps[32] == 16);
    }

    if (och::test::failures) {
        std::printf("uhsif_train_test FAILED (%d failures)\n", och::test::failures);
        return 1;
    }
    std::printf("uhsif_train_test PASS\n");
    return 0;
}
