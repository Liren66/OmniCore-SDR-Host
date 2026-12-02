// C entry points: hardware 10k hops/s FDD frequency hopping.
#include "common.hpp"
using namespace och::core;
using namespace och::capi;

extern "C" {
void och_default_hop_plan(och_hop_plan *p) {
    if (!p) return;
    *p = {};
    p->struct_size = sizeof *p;
    p->flags = OCH_HOP_LOOP | OCH_HOP_TRIM_GHZ | OCH_HOP_BLANK_TX | OCH_HOP_LOCK_MON | OCH_HOP_RX_EN | OCH_HOP_TX_EN;
    p->spi_div = 4;
}

int och_hop_prepare(och_device *d, const och_hop_plan *plan, och_hop_channel *rx_dict_out,
                    och_hop_channel *tx_dict_out) {
    return protect([&] {
        device(d);
        require(plan != nullptr, OCH_INVALID, "null hop plan");
        std::lock_guard<std::mutex> lock(d->state_mutex);
        d->hop_prepare(*plan, rx_dict_out, tx_dict_out);
        return OCH_OK;
    });
}

int och_hop_arm(och_device *d, uint64_t start_ticks, uint32_t flags, uint32_t dwell_ticks, uint32_t guard_ticks,
                uint32_t spi_div) {
    return protect([&] {
        device(d);
        std::lock_guard<std::mutex> lock(d->state_mutex);
        d->hop_arm(start_ticks, flags, dwell_ticks, guard_ticks, spi_div);
        return OCH_OK;
    });
}

int och_hop_stop(och_device *d, och_hop_status *final_stats) {
    return protect([&] {
        device(d);
        if (final_stats) out_struct(final_stats);
        std::lock_guard<std::mutex> lock(d->state_mutex);
        d->hop_stop(final_stats);
        return OCH_OK;
    });
}

int och_hop_get_status(och_device *d, och_hop_status *status) {
    return protect([&] {
        device(d);
        out_struct(status);
        std::lock_guard<std::mutex> lock(d->state_mutex);
        *status = d->hop_status();
        return OCH_OK;
    });
}

int och_hop_plan_set_timing(och_hop_plan *plan, uint32_t sample_rate_hz, double dwell_us, double guard_us,
                            och_hop_timing *out_applied) {
    return protect([&] {
        require(plan != nullptr, OCH_INVALID, "null hop plan");
        if (out_applied) out_struct(out_applied);
        hop_plan_set_timing(*plan, sample_rate_hz, dwell_us, guard_us, out_applied);
        return OCH_OK;
    });
}

int och_hop_set_timing(och_device *d, double dwell_us, double guard_us, och_hop_timing *out_applied) {
    return protect([&] {
        device(d);
        if (out_applied) out_struct(out_applied);
        std::lock_guard<std::mutex> lock(d->state_mutex);
        const auto applied = d->hop_set_timing(dwell_us, guard_us);
        if (out_applied) *out_applied = applied;
        return OCH_OK;
    });
}

int och_hop_get_timing(och_device *d, och_hop_timing *out_timing) {
    return protect([&] {
        device(d);
        out_struct(out_timing);
        std::lock_guard<std::mutex> lock(d->state_mutex);
        *out_timing = d->hop_get_timing();
        return OCH_OK;
    });
}
}
