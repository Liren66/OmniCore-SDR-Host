// Offline test of Device / Stream on a FakeLink (no device needed): handshake, command
// replies and failures, device events, framed RX with a gap and a corrupt header, cancelling
// in-flight transfers, framed TX, reconfiguration of a running RX stream, device removal.
#include "test_support.hpp"
#include <future>
using namespace och::test;

namespace {
    // Three 16 KiB device blocks per transfer and ring block: a whole number of 6-byte sample
    // groups (two channels, 12-bit).
    constexpr uint32_t transfer_bytes = 3 * 16384;
    constexpr size_t group = 6;
    constexpr uint16_t block_samples = 2728; // 16368 payload bytes / 6

    och_stream_args stream_args(uint32_t direction, uint32_t bytes = transfer_bytes) {
        och_stream_args a{};
        a.struct_size = sizeof a;
        a.direction = direction;
        a.format = OCH_PACKED12; // the wire bytes, unchanged
        a.transfer_bytes = bytes;
        a.usb_queue_depth = 4;
        a.host_buffer_bytes = 8 * bytes;
        return a;
    }

    struct Received {
        int rc = OCH_OK;
        size_t samples = 0;
        och_metadata meta{};
        std::vector<uint8_t> bytes;
    };

    Received receive(Stream &s, size_t capacity = 20000) {
        Received r;
        r.bytes.resize(capacity * group);
        r.meta.struct_size = sizeof r.meta;
        r.rc = s.recv(r.bytes.data(), capacity, &r.samples, &r.meta, 2000);
        return r;
    }

    void test_handshake() {
        std::puts("[1] handshake");
        Bench b;
        CHECK(b.device.info.usb_speed_mbps == 5000);
        CHECK(std::string(b.device.info.firmware) == "FAKE_SDK_1.0");
        CHECK(b.device.info.hardware_timestamps == 1);
        CHECK(b.device.firmware.mode != OCH_FW_MODE_BOOTLOADER); // the bridge rejects the firmware requests
        const auto sent = b.link->commands();
        CHECK(sent.size() == 3 && sent[0] == "host_protocol?" && sent[1] == "system_info?" && sent[2] == "usb_stop!");
        CHECK(b.link->transport_resets() == 1);
        CHECK(!b.device.transport_dirty);

        // An SDK without the framed transport is refused.
        auto old = std::make_unique<FakeLink>();
        old->system_info = "firmware=OLD";
        och_device d;
        CHECK(code_of([&] { d.attach(std::move(old)); }) == OCH_UNSUPPORTED);
    }

    void test_commands() {
        std::puts("[2] command replies, rejection, timeout");
        Bench b;
        b.link->on_command = [](const std::string &c) -> std::optional<std::string> {
            if (c == "two_lines?") return "a=1\nb=2";
            if (c == "bad=1") return "ERR out of range";
            return std::nullopt;
        };
        CHECK(b.device.command("two_lines?") == "a=1\nb=2\n");
        CHECK(code_of([&] { b.device.command("bad=1"); }) == OCH_PROTOCOL);
        CHECK(b.device.command("still_alive?").empty()); // a rejected command leaves the channel usable
        CHECK(code_of([&] { b.device.command("two\nlines"); }) == OCH_INVALID);

        // No reply: the command times out and the channel stays failed until reopen.
        b.link->mute("silent?");
        CHECK(code_of([&] { b.device.command("silent?", 100); }) == OCH_TIMEOUT);
        CHECK(code_of([&] { b.device.command("host_protocol?"); }) == OCH_IO);
    }

    void test_device_events() {
        std::puts("[3] EVT lines and loss of the control pipe");
        Bench b;
        b.link->emit_line("EVT type=rx_overflow action=waiting_rx_resync");
        och_event e{};
        CHECK(b.wait_event(OCH_EVENT_DEVICE, &e));
        CHECK(std::string(e.message).find("type=rx_overflow") != std::string::npos);
        CHECK(b.device.stats.overflows == 1);

        b.link->unplug();
        CHECK(b.wait_event(OCH_EVENT_TRANSPORT, &e));
        CHECK(std::string(e.message).find("control disconnected") != std::string::npos);
        CHECK(code_of([&] { b.device.command("host_protocol?"); }) == OCH_IO);
    }

    void test_rx() {
        std::puts("[4] framed RX: metadata, device gap, corrupt header, stop with transfers in flight");
        using namespace och::dsp;
        Bench b;
        b.device.configure(default_config());
        CHECK(b.device.configured && b.device.config.sample_rate == 30720000);
        auto *s = b.device.create_stream<och_stream>(stream_args(OCH_RX));
        s->start();
        CHECK(has(b.link->commands(), "usb_data_en=1 0"));

        // Three continuous blocks, then the device reports a gap of 1000 samples.
        const uint64_t t0 = 0x100005000ULL;
        std::vector<uint8_t> stream;
        const auto add = [&](const std::vector<uint8_t> &block) {
            stream.insert(stream.end(), block.begin(), block.end());
        };
        add(FakeLink::rx_block(frame_rx_time_valid | frame_rx_sob, 0, block_samples, t0, group, 1));
        add(FakeLink::rx_block(frame_rx_time_valid, 1, block_samples, t0 + block_samples, group, 2));
        add(FakeLink::rx_block(frame_rx_time_valid, 2, block_samples, t0 + 2 * block_samples, group, 3));
        const uint64_t t1 = t0 + 3 * block_samples + 1000;
        add(FakeLink::rx_block(frame_rx_time_valid | frame_rx_gap, 3, block_samples, t1, group, 4));
        add(FakeLink::rx_block(frame_rx_time_valid | frame_rx_eob, 4, block_samples, t1 + block_samples, group, 5));
        b.link->feed_rx(stream);

        auto r = receive(*s);
        CHECK(r.rc == OCH_OK && r.samples == 3u * block_samples);
        CHECK(r.meta.flags == (OCH_META_START | OCH_META_HAS_TIME));
        CHECK(r.meta.epoch == 1 && r.meta.sample_index == 0 && r.meta.time_ticks == t0);
        CHECK(r.meta.tick_rate == 30720000);
        CHECK(r.bytes[0] == 1 && r.bytes[1] == 2);                               // block 0 payload
        CHECK(r.bytes[size_t(block_samples) * group] == 2);                      // block 1 follows without a seam
        CHECK(r.bytes[2 * size_t(block_samples) * group + 5] == uint8_t(3 + 5)); // block 2

        r = receive(*s);
        CHECK(r.rc == OCH_OK && r.samples == 2u * block_samples);
        CHECK(r.meta.flags == (OCH_META_START | OCH_META_DISCONTINUITY | OCH_META_DEVICE_OVERFLOW | OCH_META_HAS_TIME |
                               OCH_META_END_OF_BURST));
        CHECK(r.meta.epoch == 2 && r.meta.sample_index == 0 && r.meta.time_ticks == t1);
        CHECK(r.meta.device_dropped_samples == 1000);
        CHECK(b.device.stats.overflows == 1);

        // A corrupt header: the parser drops that block and realigns on the next one.
        auto bad = FakeLink::rx_block(frame_rx_time_valid, 5, block_samples, t1 + 2 * block_samples, group);
        bad[0] ^= 0x55;
        b.link->feed_rx(bad);
        const uint64_t t2 = t1 + 3 * block_samples;
        b.link->feed_rx(FakeLink::rx_block(frame_rx_time_valid | frame_rx_eob, 6, 100, t2, group, 9));
        r = receive(*s);
        CHECK(r.rc == OCH_OK && r.samples == 100 && r.meta.time_ticks == t2 && r.bytes[0] == 9);
        CHECK((r.meta.flags & OCH_META_DISCONTINUITY) && !(r.meta.flags & OCH_META_DEVICE_OVERFLOW));
        och_stats st{};
        st.struct_size = sizeof st;
        s->fill_stats(&st);
        CHECK(st.resyncs == 1 && st.headers == 6 && st.host_dropped_samples == 0 && st.transfer_errors == 0);
        CHECK(st.usb_bytes == 7 * frame_block_bytes && st.usb_queue_pending == 4);

        // Nothing more arrives: stop cancels the four transfers in flight.
        s->stop(0);
        CHECK(b.link->cancelled_transfers() == 4 && s->pending == 0 && !s->running);
        CHECK(has(b.link->commands(), "usb_data_en=0 0") && b.device.transport_dirty);
        CHECK(receive(*s).rc == OCH_STOPPED);
        b.device.destroy_stream(s);
        CHECK(b.device.rx == nullptr);
    }

    void test_rx_burst_end() {
        std::puts("[RX] burst end at an exact block boundary and after a partial read");
        using namespace och::dsp;
        Bench b;
        b.device.configure(default_config());
        auto args = stream_args(OCH_RX, frame_block_bytes);
        args.start_flags = OCH_RX_TIMED;
        auto *s = b.device.create_stream<och_stream>(args);
        s->start();

        constexpr uint64_t t0 = 1000;
        constexpr uint16_t first = 2000;
        constexpr uint16_t remainder = uint16_t(block_samples - first);
        b.link->feed_rx(FakeLink::rx_block(frame_rx_time_valid | frame_rx_sob, 0, first, t0, group));
        b.link->feed_rx(FakeLink::rx_block(frame_rx_time_valid | frame_rx_eob, 1, remainder, t0 + first, group));
        auto r = receive(*s);
        CHECK(r.rc == OCH_OK && r.samples == block_samples && (r.meta.flags & OCH_META_END_OF_BURST));

        constexpr uint64_t t1 = 5000;
        b.link->feed_rx(FakeLink::rx_block(frame_rx_time_valid | frame_rx_sob | frame_rx_eob, 2, 4, t1, group));
        r = receive(*s, 2);
        CHECK(r.rc == OCH_OK && r.samples == 2 && r.meta.time_ticks == t1 && !(r.meta.flags & OCH_META_END_OF_BURST));
        r = receive(*s, 2);
        CHECK(r.rc == OCH_OK && r.samples == 2 && r.meta.time_ticks == t1 + 2 && (r.meta.flags & OCH_META_END_OF_BURST));
        b.device.destroy_stream(s);
    }

    void test_tx() {
        std::puts("[5] framed TX: block headers, burst end, payload");
        using namespace och::dsp;
        Bench b;
        auto c = default_config();
        c.rx_mask = 0;
        c.tx_mask = 3;
        b.device.configure(c);
        auto *s = b.device.create_stream<och_stream>(stream_args(OCH_TX));
        CHECK(code_of([&] { s->start(); }) == OCH_BUSY); // nothing queued yet

        const size_t count = 5000; // one full block and a partial one
        std::vector<uint8_t> samples(count * group);
        for (size_t i = 0; i < samples.size(); ++i) samples[i] = uint8_t(i * 7 + 1);
        size_t accepted = 0;
        CHECK(s->send(samples.data(), count, 0, 0, &accepted, 1000) == OCH_OK && accepted == count);
        s->start();
        CHECK(has(b.link->commands(), "tx_enable=1"));
        s->flush(2000);
        s->stop(0);

        const auto sent = b.link->tx_bytes();
        CHECK(sent.size() == 2 * frame_block_bytes);
        FrameHeader h0, h1;
        CHECK(sent.size() >= 2 * frame_block_bytes && parse_frame_header(sent.data(), h0) &&
              parse_frame_header(sent.data() + frame_block_bytes, h1));
        CHECK(h0.seq == 0 && h0.valid == block_samples && (h0.flags & frame_tx_sob) && !(h0.flags & frame_tx_eob));
        CHECK(h1.seq == 1 && h1.valid == count - block_samples && (h1.flags & frame_tx_eob));
        if (sent.size() == 2 * frame_block_bytes) {
            CHECK(!memcmp(sent.data() + frame_header_bytes, samples.data(), frame_payload_bytes));
            CHECK(!memcmp(sent.data() + frame_block_bytes + frame_header_bytes, samples.data() + frame_payload_bytes,
                          samples.size() - frame_payload_bytes));
        }
        och_stats st{};
        st.struct_size = sizeof st;
        s->fill_stats(&st);
        CHECK(st.usb_bytes == 2 * frame_block_bytes && st.tx_padding_samples == 2 * block_samples - count);
        b.device.destroy_stream(s);
    }

    void test_tx_flush_during_submit() {
        std::puts("[TX] flush waits for a block being submitted");
        Bench b;
        auto c = default_config();
        c.rx_mask = 0;
        c.tx_mask = 3;
        b.device.configure(c);
        auto *s = b.device.create_stream<och_stream>(stream_args(OCH_TX));

        std::atomic<bool> pause_next_submit{false};
        std::promise<void> entered, resume;
        auto submitting = entered.get_future();
        auto resumed = resume.get_future();
        b.link->before_sample_submit = [&] {
            if (pause_next_submit.exchange(false)) {
                entered.set_value();
                resumed.wait_for(std::chrono::seconds(2));
            }
        };

        const std::vector<uint8_t> samples(block_samples * group, 0x5a);
        size_t accepted = 0;
        CHECK(s->send(samples.data(), block_samples, OCH_TX_END_OF_BURST, 0, &accepted, 1000) == OCH_OK);
        s->start();
        s->flush(2000);
        pause_next_submit = true;
        accepted = 0;
        CHECK(s->send(samples.data(), 1, OCH_TX_END_OF_BURST, 0, &accepted, 1000) == OCH_OK && accepted == 1);
        CHECK(submitting.wait_for(std::chrono::seconds(1)) == std::future_status::ready);
        CHECK(code_of([&] { s->flush(0); }) == OCH_TIMEOUT);
        resume.set_value();
        s->flush(2000);
        CHECK(b.link->tx_bytes().size() == 2 * och::dsp::frame_block_bytes);
        b.device.destroy_stream(s);
    }

    void test_reconfigure() {
        std::puts("[6] reconfiguration of a running RX stream");
        using namespace och::dsp;
        Bench b;
        b.device.configure(default_config());
        auto *s = b.device.create_stream<och_stream>(stream_args(OCH_RX));
        s->start();
        b.link->feed_rx(FakeLink::rx_block(frame_rx_time_valid | frame_rx_sob | frame_rx_eob, 0, 500, 1000, group));
        auto r = receive(*s);
        CHECK(r.rc == OCH_OK && r.samples == 500 && r.meta.epoch == 1);
        b.events();

        // A gain mode change stops the stream, applies and resumes it; the next block is marked.
        auto c = b.device.config;
        c.rx_gain[0] = 20;
        c.rx_agc = 0;
        const auto resets = b.link->transport_resets();
        b.device.configure(c);
        CHECK(b.link->transport_resets() == resets + 1);
        och_event e{};
        CHECK(b.wait_event(OCH_EVENT_RECONFIGURED, &e));
        CHECK(std::string(e.message).find("reconfigure complete rx_resumed=1") != std::string::npos);
        CHECK(s->running && s->started);
        b.link->feed_rx(FakeLink::rx_block(frame_rx_time_valid | frame_rx_sob | frame_rx_eob, 0, 300, 9000, group));
        r = receive(*s);
        CHECK(r.rc == OCH_OK && r.samples == 300 && r.meta.epoch == 2 && r.meta.time_ticks == 9000);
        CHECK((r.meta.flags & OCH_META_RECONFIGURED) && (r.meta.flags & OCH_META_DISCONTINUITY));

        c.rx_gain[0] = 25; // manual gain only: retune without stopping
        b.link->feed_rx(FakeLink::rx_block(frame_rx_time_valid | frame_rx_eob, 1, 100, 9300, group));
        const void *data = nullptr;
        size_t bytes = 0;
        och_metadata lease_meta{};
        lease_meta.struct_size = sizeof lease_meta;
        const int acquired = s->rx_acquire(&data, &bytes, &lease_meta, 1000);
        CHECK(acquired == OCH_OK);
        if (acquired == OCH_OK) {
            const auto commands = b.link->commands().size();
            CHECK(code_of([&] { b.device.configure(c); }) == OCH_BUSY);
            CHECK(b.link->commands().size() == commands);
            s->rx_release();
        }
        b.device.configure(c);
        CHECK(b.link->transport_resets() == resets + 1);
        CHECK(b.wait_event(OCH_EVENT_RECONFIGURED, &e));
        CHECK(std::string(e.message).find("retune complete streams_continued=1") != std::string::npos);

        // A new sample rate that the SDK does not apply fails the transaction and stops the stream.
        b.link->on_command = [](const std::string &cmd) -> std::optional<std::string> {
            if (cmd.rfind("rx_samp_freq=", 0) == 0) return ""; // accepted, but the clock chain keeps the old rate
            return std::nullopt;
        };
        c.sample_rate = 15360000;
        CHECK(code_of([&] { b.device.configure(c); }) == OCH_PROTOCOL);
        CHECK(!b.device.configured && !s->running);
        CHECK(b.wait_event(OCH_EVENT_TRANSPORT, &e));
        CHECK(std::string(e.message).find("reconfigure failed") != std::string::npos);
        std::string why;
        CHECK(code_of([&] { receive(*s); }, &why) == OCH_IO && why.find("reconfiguration failed") != std::string::npos);
        b.device.destroy_stream(s);
    }

    void test_unplug() {
        std::puts("[7] device removal while streaming, failed submission");
        Bench b;
        b.device.configure(default_config());
        auto *s = b.device.create_stream<och_stream>(stream_args(OCH_RX));
        s->start();
        b.link->unplug();
        och_event e{};
        bool stream_failed = false;
        for (unsigned i = 0; i < 4 && !stream_failed; ++i)
            if (b.wait_event(OCH_EVENT_TRANSPORT, &e))
                stream_failed = std::string(e.message).find("USB transfer failed") != std::string::npos;
        CHECK(stream_failed);
        std::string why;
        CHECK(code_of([&] { receive(*s); }, &why) == OCH_IO && why.find("device unplugged") != std::string::npos);
        // The stop command cannot reach the device; the stream is still torn down and freed.
        CHECK(code_of([&] { b.device.destroy_stream(s); }) == OCH_IO);
        CHECK(b.device.rx == nullptr);

        Bench second;
        second.device.configure(default_config());
        auto *t = second.device.create_stream<och_stream>(stream_args(OCH_RX));
        second.link->fail_next_submit();
        CHECK(code_of([&] { t->start(); }, &why) == OCH_IO &&
              why.find("submission failed: injected") != std::string::npos);
        CHECK(!t->running && second.device.transport_dirty);
        second.device.destroy_stream(t);
    }

    // Each 16 KiB framed block holds 16368 payload bytes (block_samples = 2728 6-byte sample groups):
    // ring blocks carry exact transfer payloads so neither RX nor TX restart prefill spills across blocks.
    void test_uneven_transfer_size() {
        std::puts("[8] single-block transfer size and TX prefill alignment");
        using namespace och::dsp;
        {
            Bench b;
            b.device.configure(default_config());
            auto *s = b.device.create_stream<och_stream>(stream_args(OCH_RX, 16384));
            s->start();
            const uint64_t t0 = 5000;
            for (uint16_t i = 0; i < 4; ++i)
                b.link->feed_rx(
                        FakeLink::rx_block(frame_rx_time_valid | (i ? 0 : frame_rx_sob) | (i == 3 ? frame_rx_eob : 0),
                                           i, block_samples, t0 + i * uint64_t(block_samples), group));
            size_t total = 0;
            bool end = false;
            while (!end && total < 4u * block_samples) {
                const auto r = receive(*s);
                CHECK(r.rc == OCH_OK && r.samples == block_samples);
                if (r.rc != OCH_OK) break;
                CHECK(r.meta.epoch == 1 && r.meta.sample_index == total && r.meta.time_ticks == t0 + total);
                total += r.samples;
                end = (r.meta.flags & OCH_META_END_OF_BURST) != 0;
            }
            CHECK(total == 4u * block_samples && end);
            s->stop(0); // used to hang: the worker never left rx_frame()
            b.device.destroy_stream(s);
        }
        {
            // TX restart prefill: four ring blocks of zeros fit 4 exact TX frame blocks with zero spill.
            Bench b;
            auto c = default_config();
            c.rx_mask = 0;
            c.tx_mask = 3;
            b.device.configure(c);
            auto *s = b.device.create_stream<och_stream>(stream_args(OCH_TX, 16384));
            const std::vector<uint8_t> samples(100 * group, 0x5a);
            size_t accepted = 0;
            CHECK(s->send(samples.data(), 100, 0, 0, &accepted, 1000) == OCH_OK);
            s->start();
            s->flush(2000);
            c.tx_bandwidth = 10000000;
            b.device.configure(c);
            och_event e{};
            CHECK(b.wait_event(OCH_EVENT_RECONFIGURED, &e));
            const uint64_t zeros = 4u * block_samples;
            CHECK(std::string(e.message).find("tx_resumed=1") != std::string::npos);
            CHECK(std::string(e.message).find("tx_padding_samples=" + std::to_string(zeros) + " ") !=
                  std::string::npos);
            s->flush(2000);
            s->stop(0);
            const auto sent = b.link->tx_bytes();
            uint64_t valid = 0;
            FrameHeader h;
            for (size_t at = frame_block_bytes; at + frame_block_bytes <= sent.size(); at += frame_block_bytes) {
                CHECK(parse_frame_header(sent.data() + at, h));
                valid += h.valid;
            }
            CHECK(sent.size() % frame_block_bytes == 0 && valid == zeros);
            b.device.destroy_stream(s);
        }
    }

    // Continuous RX publishes 1:1 with each multi-block USB transfer without accumulating a 16-byte header deficit.
    void test_rx_transfer_alignment() {
        std::puts("[9] continuous RX 1:1 transfer-to-ring publishing");
        using namespace och::dsp;
        Bench b;
        b.device.configure(default_config());
        auto *s = b.device.create_stream<och_stream>(stream_args(OCH_RX));
        s->start();

        const uint64_t t0 = 0x200000000ULL;
        const size_t xfer_samples = 3u * block_samples;
        std::vector<uint8_t> xfer1;
        for (uint16_t i = 0; i < 3; ++i) {
            const auto blk = FakeLink::rx_block(frame_rx_time_valid | (i == 0 ? frame_rx_sob : 0),
                                                i, block_samples, t0 + i * uint64_t(block_samples), group,
                                                static_cast<uint8_t>(i + 1));
            xfer1.insert(xfer1.end(), blk.begin(), blk.end());
        }
        b.link->feed_rx(xfer1);

        auto r1 = receive(*s);
        CHECK(r1.rc == OCH_OK && r1.samples == xfer_samples);
        CHECK(r1.meta.time_ticks == t0 && r1.meta.sample_index == 0);
        CHECK((r1.meta.flags & (OCH_META_START | OCH_META_HAS_TIME)) == (OCH_META_START | OCH_META_HAS_TIME));

        std::vector<uint8_t> xfer2;
        for (uint16_t i = 0; i < 3; ++i) {
            const auto blk = FakeLink::rx_block(frame_rx_time_valid, static_cast<uint16_t>(3 + i),
                                                block_samples, t0 + (3u + i) * uint64_t(block_samples), group,
                                                static_cast<uint8_t>(4 + i));
            xfer2.insert(xfer2.end(), blk.begin(), blk.end());
        }
        b.link->feed_rx(xfer2);

        auto r2 = receive(*s);
        CHECK(r2.rc == OCH_OK && r2.samples == xfer_samples);
        CHECK(r2.meta.sample_index == xfer_samples && r2.meta.time_ticks == t0 + xfer_samples);
        CHECK(!(r2.meta.flags & OCH_META_DISCONTINUITY));

        s->stop(0);
        b.device.destroy_stream(s);
    }
    void test_iq8_all_modes_and_overclock() {
        std::puts("[OC/IQ8] all-mode 8-bit IQ (8184 single) and 122.88 MSPS ordering");
        using namespace och::dsp;

        // Legacy firmware without iq8_all_modes/overclock_122m rejects non-2T2R IQ8 and >61.44M.
        {
            auto link = std::make_unique<FakeLink>();
            link->system_info = "transport=framed16k firmware=OLD hw_time=1 iq_format=1 iq8_2t2r=1";
            och_device d;
            d.attach(std::move(link));
            auto c = default_config();
            c.usb_iq_bits = 8;
            c.rx_mask = 1;
            c.tx_mask = 0;
            CHECK(code_of([&] { d.configure(c); }) == OCH_UNSUPPORTED);
            c = default_config();
            c.rx_mask = 1;
            c.tx_mask = 0;
            c.sample_rate = 122880000;
            CHECK(code_of([&] { d.configure(c); }) == OCH_UNSUPPORTED);
        }

        // New firmware: all IQ8 modes accepted, 8184-sample single-channel IQ8 RX works,
        // >61.44M rejects dual channels, and 122.88M(1R)->61.44M(2T2R) lowers rate first.
        {
            auto raw = std::make_unique<FakeLink>();
            auto *fl = raw.get();
            unsigned iq_bits = 12;
            uint32_t rate = 30720000;
            std::vector<std::string> seq;
            fl->system_info =
                    "transport=framed16k firmware=NEW hw_time=1 iq_format=1 iq8_2t2r=1 iq8_all_modes=1 clock_config=1 overclock_122m=1";
            fl->on_command = [&](const std::string &cmd) -> std::optional<std::string> {
                seq.push_back(cmd);
                if (cmd.rfind("iq_format=", 0) == 0) {
                    iq_bits = static_cast<unsigned>(std::stoul(cmd.substr(10)));
                    return "ok";
                }
                if (cmd == "iq_format?") {
                    const std::string b = std::to_string(iq_bits);
                    return "iq_format=" + b + " requested=" + b + " applied=" + b +
                           " supported=12,8 cfg_busy=0 cfg_error=0 verified=1 scope=all";
                }
                if (cmd.rfind("clock_sample_rate=", 0) == 0) {
                    rate = static_cast<uint32_t>(std::stoul(cmd.substr(18)));
                    return "clock_sample_rate=" + std::to_string(rate) + " verified=1";
                }
                if (cmd == "clock_chain?") {
                    const auto r = std::to_string(rate);
                    const std::string ch = "983040000,491520000,245760000,122880000," + r + "," + r;
                    return "ref=40000000 rx=" + ch + " tx=" + ch;
                }
                if (cmd == "fir_enable=0,0") return "ok";
                return std::nullopt;
            };
            och_device d;
            d.attach(std::move(raw));
            CHECK(d.info.max_sample_rate == 122880000);

            // Reject dual channel > 61.44M
            auto bad = default_config();
            bad.rx_mask = 3;
            bad.tx_mask = 0;
            bad.sample_rate = 122880000;
            CHECK(code_of([&] { d.configure(bad); }) == OCH_INVALID);

            // Extended internal LO range: 47 MHz .. 6.2 GHz
            auto lo_low_bad = default_config();
            lo_low_bad.rx_frequency = 46900000ULL;
            CHECK(code_of([&] { d.configure(lo_low_bad); }) == OCH_INVALID);
            auto lo_high_bad = default_config();
            lo_high_bad.tx_frequency = 6200100000ULL;
            CHECK(code_of([&] { d.configure(lo_high_bad); }) == OCH_INVALID);
            auto lo_ok = default_config();
            lo_ok.rx_frequency = 47000000ULL;
            lo_ok.tx_frequency = 6200000000ULL;
            d.configure(lo_ok);
            CHECK(d.configured && d.config.rx_frequency == 47000000ULL && d.config.tx_frequency == 6200000000ULL);

            // All 8 channel combinations in 8-bit mode at 61.44M
            const std::pair<uint32_t, uint32_t> modes[] = {{1, 0}, {0, 1}, {3, 0}, {0, 3},
                                                           {1, 1}, {3, 1}, {1, 3}, {3, 3}};
            for (const auto &m: modes) {
                auto c = default_config();
                c.usb_iq_bits = 8;
                c.sample_rate = 61440000;
                c.rx_mask = m.first;
                c.tx_mask = m.second;
                d.configure(c);
                CHECK(d.configured && d.config.usb_iq_bits == 8 && d.config.rx_mask == m.first &&
                      d.config.tx_mask == m.second);
            }

            // 1R 8-bit @ 122.88M streaming 8184 samples/block; bandwidth MUST be sent before overclock rate
            // so sdr_fir_program's wideband BBF override is not wiped out by a trailing bandwidth command.
            auto idx_of = [&](const std::string &cmd) -> size_t {
                for (size_t i = 0; i < seq.size(); ++i)
                    if (seq[i] == cmd) return i;
                return seq.size();
            };
            seq.clear();
            auto oc = default_config();
            oc.usb_iq_bits = 8;
            oc.sample_rate = 122880000;
            oc.rx_bandwidth = 56000000;
            oc.tx_bandwidth = 56000000;
            oc.rx_mask = 1;
            oc.tx_mask = 0;
            d.configure(oc);
            CHECK(d.configured && d.config.sample_rate == 122880000);
            const size_t i_oc_rxbw = idx_of("rx_rf_bandwidth=56000000");
            const size_t i_oc_txbw = idx_of("tx_rf_bandwidth=56000000");
            const size_t i_oc_rate = idx_of("clock_sample_rate=122880000");
            CHECK(i_oc_rxbw < seq.size() && i_oc_txbw < seq.size() && i_oc_rate < seq.size());
            CHECK(i_oc_rxbw < i_oc_rate && i_oc_txbw < i_oc_rate);
            auto a = stream_args(OCH_RX, 16384);
            a.format = OCH_SC8;
            auto *s = d.create_stream<och_stream>(a);
            s->start();
            fl->feed_rx(FakeLink::rx_block(frame_rx_time_valid | frame_rx_sob | frame_rx_eob, 0, 8184, 5000, 2, 7));
            std::vector<uint8_t> buf(8184 * 2);
            och_metadata meta{};
            meta.struct_size = sizeof meta;
            size_t got = 0;
            CHECK(s->recv(buf.data(), 8184, &got, &meta, 2000) == OCH_OK);
            CHECK(got == 8184 && meta.time_ticks == 5000 && meta.tick_rate == 122880000 && buf[0] == 7);
            s->stop(0);
            d.destroy_stream(s);

            // Transition 122.88M (1R 8-bit) -> 61.44M (2T2R 8-bit): rate MUST drop before rx_channel=3
            seq.clear();
            auto dual = default_config();
            dual.usb_iq_bits = 8;
            dual.sample_rate = 61440000;
            dual.rx_mask = 3;
            dual.tx_mask = 3;
            d.configure(dual);
            const size_t i_rate = idx_of("clock_sample_rate=61440000");
            const size_t i_rx3 = idx_of("rx_channel=3");
            const size_t i_tx3 = idx_of("tx_channel=3");
            CHECK(i_rate < seq.size() && i_rx3 < seq.size() && i_tx3 < seq.size());
            CHECK(i_rate < i_rx3 && i_rate < i_tx3);
        }
    }
    void test_auto_fir_policy() {
        struct FirSlot {
            unsigned taps = 64, factor = 1, enabled = 0, verified = 1;
            int gain = 0;
            uint32_t crc = 12345;
            std::vector<int16_t> coef = std::vector<int16_t>(64, 0);
        };
        auto raw = std::make_unique<FakeLink>();
        auto *fl = raw.get();
        FirSlot fir[2];
        fir[1].gain = -6;
        uint32_t rate = 30720000, iq_bits = 12;
        unsigned upload_tx = 0, upload_rx = 0, cur_dir = 0;
        std::vector<int16_t> staging;
        unsigned st_taps = 0, st_factor = 0;
        int st_gain = 0;
        std::vector<std::string> seq;
        auto crc32 = [](const std::vector<int16_t> &v) {
            uint32_t c = 0xffffffffU;
            for (int16_t s: v)
                for (unsigned b = 0; b < 2; ++b) {
                    c ^= (static_cast<uint16_t>(s) >> (8 * b)) & 255U;
                    for (unsigned k = 0; k < 8; ++k) c = (c >> 1) ^ ((0U - (c & 1U)) & 0xedb88320U);
                }
            return ~c;
        };
        auto split_nums = [](const std::string &s) {
            std::vector<long long> out;
            size_t pos = 0;
            while (pos < s.size()) {
                size_t comma = s.find(',', pos);
                out.push_back(std::stoll(s.substr(pos, comma == std::string::npos ? comma : comma - pos)));
                if (comma == std::string::npos) break;
                pos = comma + 1;
            }
            return out;
        };
        fl->system_info =
                "transport=framed16k firmware=NEW hw_time=1 iq_format=1 iq8_2t2r=1 iq8_all_modes=1 clock_config=1 fir_upload=1 overclock_122m=1";
        fl->on_command = [&](const std::string &cmd) -> std::optional<std::string> {
            seq.push_back(cmd);
            if (cmd.rfind("iq_format=", 0) == 0) {
                iq_bits = static_cast<unsigned>(std::stoul(cmd.substr(10)));
                return "ok";
            }
            if (cmd == "iq_format?") {
                const std::string b = std::to_string(iq_bits);
                return "iq_format=" + b + " requested=" + b + " applied=" + b +
                       " supported=12,8 cfg_busy=0 cfg_error=0 verified=1 scope=all";
            }
            if (cmd.rfind("clock_sample_rate=", 0) == 0) {
                rate = static_cast<uint32_t>(std::stoul(cmd.substr(18)));
                return "clock_sample_rate=" + std::to_string(rate) + " verified=1";
            }
            if (cmd == "clock_chain?") {
                const uint32_t rf = rate * (fir[0].enabled ? fir[0].factor : 1U);
                const uint32_t tf = rate * (fir[1].enabled ? fir[1].factor : 1U);
                const std::string rx_ch = "983040000,491520000,245760000,122880000," + std::to_string(rf) + "," + std::to_string(rate);
                const std::string tx_ch = "983040000,245760000,122880000,122880000," + std::to_string(tf) + "," + std::to_string(rate);
                return "ref=40000000 rx=" + rx_ch + " tx=" + tx_ch;
            }
            if (cmd == "rx_fir_config?" || cmd == "tx_fir_config?") {
                const unsigned d = (cmd[0] == 't') ? 1U : 0U;
                const auto &s = fir[d];
                return std::string(d ? "tx" : "rx") + "_fir_config=1 taps=" + std::to_string(s.taps) +
                       " factor=" + std::to_string(s.factor) + " gain_dB=" + std::to_string(s.gain) +
                       " enabled=" + std::to_string(s.enabled) + " crc32=" + std::to_string(s.crc) +
                       " verified=" + std::to_string(s.verified);
            }
            if (cmd.rfind("rx_fir_begin=", 0) == 0 || cmd.rfind("tx_fir_begin=", 0) == 0) {
                cur_dir = (cmd[0] == 't') ? 1U : 0U;
                auto v = split_nums(cmd.substr(13));
                st_taps = static_cast<unsigned>(v[1]);
                st_factor = static_cast<unsigned>(v[2]);
                st_gain = static_cast<int>(v[3]);
                staging.clear();
                return "fir_begin=ok";
            }
            if (cmd.rfind("fir_data=", 0) == 0) {
                auto v = split_nums(cmd.substr(9));
                for (size_t i = 2; i < v.size(); ++i) staging.push_back(static_cast<int16_t>(v[i]));
                return "fir_data=ok";
            }
            if (cmd.rfind("fir_commit=", 0) == 0) {
                auto v = split_nums(cmd.substr(11));
                fir[cur_dir].taps = st_taps;
                fir[cur_dir].factor = st_factor;
                fir[cur_dir].gain = st_gain;
                fir[cur_dir].enabled = static_cast<unsigned>(v[1]);
                fir[cur_dir].coef = staging;
                fir[cur_dir].crc = crc32(staging);
                if (cur_dir == 0) ++upload_rx;
                else ++upload_tx;
                return "fir_commit=ok";
            }
            if (cmd.rfind("rx_fir_read=", 0) == 0 || cmd.rfind("tx_fir_read=", 0) == 0) {
                const unsigned d = (cmd[0] == 't') ? 1U : 0U;
                auto v = split_nums(cmd.substr(12));
                std::string r = std::string(d ? "tx" : "rx") + "_fir_read=" + std::to_string(v[0]);
                for (long long i = 0; i < v[1]; ++i) r += " " + std::to_string(fir[d].coef[static_cast<size_t>(v[0] + i)]);
                return r;
            }
            if (cmd.rfind("fir_enable=", 0) == 0) {
                auto v = split_nums(cmd.substr(11));
                fir[0].enabled = static_cast<unsigned>(v[0]);
                fir[1].enabled = static_cast<unsigned>(v[1]);
                return "ok";
            }
            return std::nullopt;
        };

        och_device d;
        d.attach(std::move(raw));

        // Tier 0: 20M -> 128 taps, 4x, rx_gain=-6, tx_gain=0, enabled=1
        auto c = default_config();
        c.rx_mask = 1; c.tx_mask = 0; c.sample_rate = 20000000;
        d.configure(c);
        CHECK(fir[0].taps == 128 && fir[0].factor == 4 && fir[0].gain == -6 && fir[0].enabled == 1);
        CHECK(fir[1].taps == 128 && fir[1].factor == 4 && fir[1].gain == 0 && fir[1].enabled == 1);
        CHECK(upload_rx == 1 && upload_tx == 1);

        // Same tier (20M -> 10M): MUST NOT re-upload coefficients
        c.sample_rate = 10000000;
        d.configure(c);
        CHECK(fir[0].enabled == 1 && upload_rx == 1 && upload_tx == 1 && d.config.sample_rate == 10000000);

        // Tier 1: 30.72M -> 128 taps, 2x
        c.sample_rate = 30720000;
        d.configure(c);
        CHECK(fir[0].taps == 128 && fir[0].factor == 2 && fir[0].enabled == 1 && fir[1].factor == 2 && fir[1].gain == 0);
        CHECK(upload_rx == 2 && upload_tx == 2);

        // Tier 2: 50M -> 96 taps, 2x
        c.sample_rate = 50000000;
        d.configure(c);
        CHECK(fir[0].taps == 96 && fir[0].factor == 2 && fir[0].enabled == 1 && fir[1].taps == 96);

        // Tier 3: 61.44M -> 64 taps, 2x
        c.sample_rate = 61440000;
        d.configure(c);
        CHECK(fir[0].taps == 64 && fir[0].factor == 2 && fir[0].enabled == 1 && fir[1].taps == 64);

        // Overclock 122.88M (1R 8b) -> FIR disabled, bw before rate preserved
        seq.clear();
        c.usb_iq_bits = 8; c.sample_rate = 122880000; c.rx_bandwidth = 56000000; c.tx_bandwidth = 56000000;
        d.configure(c);
        CHECK(fir[0].enabled == 0 && fir[1].enabled == 0);
        auto idx_of = [&](const std::string &cmd) -> size_t {
            for (size_t i = 0; i < seq.size(); ++i) if (seq[i] == cmd) return i;
            return seq.size();
        };
        CHECK(idx_of("fir_enable=0,0") < idx_of("clock_sample_rate=122880000"));
        CHECK(idx_of("rx_rf_bandwidth=56000000") < idx_of("clock_sample_rate=122880000"));

        // Exit overclock -> 61.44M (2T2R 8b): rate drops before rx_channel=3 and Tier 3 FIR re-enabled
        seq.clear();
        const unsigned prev_rx = upload_rx, prev_tx = upload_tx;
        c.sample_rate = 61440000; c.rx_mask = 3; c.tx_mask = 3;
        d.configure(c);
        CHECK(idx_of("clock_sample_rate=61440000") < idx_of("rx_channel=3"));
        CHECK(fir[0].taps == 64 && fir[0].enabled == 1 && fir[1].enabled == 1);
        CHECK(upload_rx == prev_rx && upload_tx == prev_tx); // board already held Tier 3 CRC

        // Manual override: och_set_fir_enabled(0, 0) prevents auto-FIR from re-enabling
        d.enable_fir(0, 0);
        CHECK(fir[0].enabled == 0 && fir[1].enabled == 0);
        c.sample_rate = 20000000; c.rx_mask = 1; c.tx_mask = 0;
        d.configure(c);
        CHECK(fir[0].enabled == 0 && fir[1].enabled == 0);
    }
} // namespace

int main() {
    test_handshake();
    test_commands();
    test_device_events();
    test_rx();
    test_rx_burst_end();
    test_tx();
    test_tx_flush_during_submit();
    test_reconfigure();
    test_unplug();
    test_uneven_transfer_size();
    test_rx_transfer_alignment();
    test_iq8_all_modes_and_overclock();
    test_auto_fir_policy();
    std::printf("FAKE LINK TEST: %s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
