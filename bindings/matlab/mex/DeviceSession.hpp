// One open OmniCoreSDR (och_device) and its cached configuration, plus the device event thread.
// och_poll_event is one device-wide queue and reading consumes an event, so this single thread
// polls it, passes TX events to tx_events() for the TX session and keeps the latest device events
// for Device.events. The thread calls
// only och_* functions, never the MATLAB API.
#pragma once
#include "ConfigRequest.hpp"
#include "Error.hpp"
#include "common/TxEvents.hpp"
#include <atomic>
#include <deque>
#include <mex.h>
#include <mutex>
#include <thread>
#include <omnicore/och.h>
#include <string>

namespace omnicore_mex {
    using omnicore_bindings::TxEvent;
    using omnicore_bindings::TxEvents;
    using omnicore_bindings::TxStatus;

    struct DeviceTime {
        uint64_t now = 0;       // sample ticks
        uint64_t last_pps = 0;  // time latched at the last PPS edge
        uint32_t tick_rate = 0; // ticks per second (= sample rate)
        bool valid = false;     // set since the last sample-rate change
    };

    class DeviceSession {
    public:
        // Opens the device (serial empty: the only connected one) and applies the default
        // configuration with `request` on top in one och_configure.
        DeviceSession(const std::string &serial, const ConfigRequest &request, Warnings &warnings);
        ~DeviceSession();
        DeviceSession(const DeviceSession &) = delete;
        DeviceSession &operator=(const DeviceSession &) = delete;

        const std::string &serial() const { return serial_; }
        och_device *handle() const { return dev_; } // streams (RxSession)
        const och_device_info &info() const { return info_; }
        och_config config() const;

        // Warns omnicore:TimeInvalidated when a sample-rate change resets a hardware time that was
        // set (valid).
        void configure(const ConfigRequest &request, Warnings &warnings);

        // Hardware sample time (och_get_time); tick_rate falls back to the sample rate.
        DeviceTime time() const;
        // Seconds of hardware time -> ticks (StartTime arguments).
        uint64_t to_ticks(double seconds) const;
        mxArray *time_struct() const;
        // och_set_time: now, or at the next PPS edge of the time source.
        void set_time(double seconds, bool at_next_pps);

        // Device events since the last call (up to the latest max_events), as a struct array.
        mxArray *events_struct();
        static constexpr size_t max_events = 256;
        // Transport errors since the last call, merged into one omnicore:Transport warning (5.4).
        void take_notices(Warnings &warnings);

        TxEvents &tx_events() { return tx_events_; }

        // MATLAB structs for info / config / status.
        mxArray *info_struct() const;
        mxArray *config_struct() const;
        mxArray *status_struct() const;

        // Board switches and sources that are not part of och_config (Device.m dependent
        // properties): RxLOSource, TxLOSource, PpsEnable, RssiEnable, RgbEnable, FanEnable,
        // RxDCCorrection, RxIQCorrection, RxFirEnable, TxFirEnable.
        mxArray *get(const std::string &name) const;
        void set(const std::string &name, const mxArray *value);

        // AD9361 hardware FIR, clock chain and reference self-test (DeviceAdvanced.cpp).
        mxArray *fir_get(och_direction dir) const;
        mxArray *fir_set(och_direction dir, const mxArray *opts);
        void fir_enable(bool rx_enabled, bool tx_enabled);
        mxArray *clock_get() const;
        mxArray *clock_set(const mxArray *rx_chain, const mxArray *tx_chain, Warnings &warnings);
        mxArray *set_sample_rate(uint32_t rate_hz, Warnings &warnings);
        mxArray *test_reference() const;

        // Hardware Fastlock frequency hopping (DeviceAdvanced.cpp).
        mxArray *hop_prepare(const mxArray *plan);
        void hop_arm(const mxArray *opts);
        mxArray *hop_stop();
        mxArray *hop_status() const;
        mxArray *hop_set_timing(double dwell_us, double guard_us);
        mxArray *hop_get_timing() const;

        // Multi-board synchronization and AD9361 MCS (DeviceAdvanced.cpp).
        mxArray *sync_status() const;
        mxArray *sync_set(const mxArray *opts);
        void sync_trigger(const std::string &mode);
        void sync_clear();
        void mcs_step(uint32_t step);
        static mxArray *multi_sync(const std::vector<DeviceSession *> &devices, const mxArray *opts);

        // USB-C power status, raw SDK command, and CH32 bridge firmware info (DeviceAdvanced.cpp).
        mxArray *power_status(double timeout_sec) const;
        mxArray *raw_command(const std::string &cmd, double timeout_sec);
        mxArray *firmware_info() const;

    private:
        void event_loop();
        void refresh_config_locked(uint32_t old_rate, bool time_was_valid, Warnings &warnings);

        och_device *dev_ = nullptr;
        och_device_info info_{};
        och_config config_{};
        std::string serial_;
        uint32_t hop_flags_ = 0; // last flags sent to och_hop_prepare, for hop_arm overrides
        mutable std::mutex mutex_; // dev_ calls that change state, and config_
        TxEvents tx_events_;
        std::mutex events_mutex_;
        std::deque<och_event> events_; // latest max_events device events, for events_struct
        uint64_t transport_errors_ = 0;  // since take_notices, under events_mutex_
        std::string last_transport_error_;
        std::atomic<bool> stop_events_{false};
        std::thread event_thread_;
    };
} // namespace omnicore_mex
