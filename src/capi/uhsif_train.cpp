// C entry points: UHSIF IDELAYE2 calibration and PRBS-32 TX/RX verification.
#include "common.hpp"
using namespace och::core;
using namespace och::capi;

extern "C" {
void och_default_uhsif_train_args(och_uhsif_train_args *a) {
    if (!a) return;
    *a = {};
    a->struct_size = sizeof *a;
    a->per_bit = 0;
    a->blocks_per_tap = 32;
    a->verify_blocks = 64;
    a->rx_verify_blocks = 64;
    a->flags = OCH_UHSIF_TRAIN_APPLY | OCH_UHSIF_TRAIN_KEEP_DEFAULT_IF_ALL_PASS | OCH_UHSIF_TRAIN_CHECK_RX;
}

int och_uhsif_get_delay(och_device *d, och_uhsif_delay_config *cfg) {
    return protect([&] {
        device(d);
        out_struct(cfg);
        std::lock_guard<std::mutex> lock(d->state_mutex);
        *cfg = d->get_uhsif_delay();
        return OCH_OK;
    });
}

int och_uhsif_set_delay(och_device *d, const och_uhsif_delay_config *cfg) {
    return protect([&] {
        device(d);
        require(cfg && cfg->struct_size == sizeof(*cfg), OCH_INVALID, "uhsif delay struct_size mismatch");
        std::lock_guard<std::mutex> lock(d->state_mutex);
        d->set_uhsif_delay(*cfg);
        return OCH_OK;
    });
}

int och_uhsif_reset_delay(och_device *d) {
    return protect([&] {
        device(d);
        std::lock_guard<std::mutex> lock(d->state_mutex);
        d->reset_uhsif_delay();
        return OCH_OK;
    });
}

int och_uhsif_train(och_device *d, const och_uhsif_train_args *args, och_uhsif_train_result *result) {
    return protect([&] {
        device(d);
        out_struct(result);
        och_uhsif_train_args resolved{};
        if (args) {
            require(args->struct_size == sizeof(*args), OCH_INVALID, "uhsif train args struct_size mismatch");
            resolved = *args;
        } else {
            och_default_uhsif_train_args(&resolved);
        }
        std::lock_guard<std::mutex> lock(d->state_mutex);
        *result = d->train_uhsif(resolved);
        return OCH_OK;
    });
}
}
