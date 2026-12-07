// Offline test of 8-bit/12-bit DSP IQ packing/unpacking & DC-bias symmetry.
#include "dsp/codec.hpp"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

using namespace och::dsp;

namespace {

int s8(uint8_t u) { return static_cast<int8_t>(u); }

uint16_t pack12_word(int v) { return static_cast<uint16_t>(v) & 0x0FFFu; }

void encode_packed12(int i12, int q12, uint8_t *w) {
    const uint16_t i = pack12_word(i12);
    const uint16_t q = pack12_word(q12);
    w[0] = static_cast<uint8_t>(i >> 4);
    w[1] = static_cast<uint8_t>((i << 4) | ((q >> 8) & 15u));
    w[2] = static_cast<uint8_t>(q & 0xFFu);
}

} // namespace

int main() {
    int errors = 0;
    auto check_eq = [&](const char *label, int got, int want) {
        if (got != want) {
            std::printf("FAIL %s: got %d want %d\n", label, got, want);
            ++errors;
        }
    };

    // 1) pack8_fc32 exact ties, rounding, saturation, NaN
    {
        const float qnan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();
        const float in[] = {
            0.0f, -0.0f,
            0.5f / 128.0f, -0.5f / 128.0f,     // ties to 0 (even)
            1.5f / 128.0f, -1.5f / 128.0f,     // ties to +-2 (even)
            0.51f / 128.0f, -0.51f / 128.0f,   // +-1
            -7.0f / 2048.0f, 7.0f / 2048.0f,   // small thermal noise -> 0
            -9.0f / 2048.0f, 9.0f / 2048.0f,   // -> +-1
            127.0f / 128.0f, 2.0f,             // saturate +127
            -1.0f, -2.0f,                      // saturate -128
            qnan, inf, -inf, 0.0f,
        };
        const int want[] = {0, 0, 0, 0, 2, -2, 1, -1, 0, 0, -1, 1, 127, 127, -128, -128, 0, 127, -128, 0};
        uint8_t out[sizeof(want) / sizeof(want[0])] = {};
        pack8_fc32(in, out, sizeof(want) / sizeof(want[0]) / 2);
        for (size_t k = 0; k < sizeof(want) / sizeof(want[0]); ++k) check_eq("pack8_fc32", s8(out[k]), want[k]);
    }

    // 2) pack8_sc16 ties, rounding, saturation
    {
        const int16_t in[] = {
            0, 1, -1, 127, -127,
            128, -128,       // ties to 0
            384, -384,       // ties to +-2
            129, -129,       // +-1
            32767, -32768,   // saturate +127 / -128
        };
        const int want[] = {0, 0, 0, 0, 0, 0, 0, 2, -2, 1, -1, 127, -128};
        uint8_t out[14] = {};
        // 13 items isn't even, include trailing 0
        int16_t in_even[14] = {};
        for (size_t i = 0; i < 13; ++i) in_even[i] = in[i];
        pack8_sc16(in_even, out, 7);
        for (size_t k = 0; k < 13; ++k) check_eq("pack8_sc16", s8(out[k]), want[k]);
    }

    // 3) pack8_packed12 ties, rounding, saturation
    {
        const int pairs[][2] = {
            {0, 0}, {7, -7}, {8, -8}, {9, -9}, {24, -24}, {2047, -2048},
        };
        const int want[][2] = {
            {0, 0}, {0, 0}, {0, 0}, {1, -1}, {2, -2}, {127, -128},
        };
        for (size_t k = 0; k < sizeof(pairs) / sizeof(pairs[0]); ++k) {
            uint8_t w12[3] = {}, w8[2] = {};
            encode_packed12(pairs[k][0], pairs[k][1], w12);
            pack8_packed12(w12, w8, 1);
            check_eq("pack8_packed12_i", s8(w8[0]), want[k][0]);
            check_eq("pack8_packed12_q", s8(w8[1]), want[k][1]);
        }
    }

    // 4) Zero-DC check on symmetric full-period complex cosine tones at low/mid/high amp
    for (float amp : {0.95f, 0.25f, 0.05f, 0.005f}) {
        const size_t N = 1024;
        std::vector<float> fc(2 * N);
        std::vector<int16_t> sc(2 * N);
        std::vector<uint8_t> p12(3 * N), w8_fc(2 * N), w8_sc(2 * N), w8_p12(2 * N);
        const double pi2 = 6.28318530717958647692;
        for (size_t k = 0; k < N; ++k) {
            double ang = pi2 * 13.0 * static_cast<double>(k) / static_cast<double>(N);
            fc[2 * k] = static_cast<float>(amp * std::cos(ang));
            fc[2 * k + 1] = static_cast<float>(amp * std::sin(ang));
            sc[2 * k] = static_cast<int16_t>(std::llround(fc[2 * k] * 32767.0));
            sc[2 * k + 1] = static_cast<int16_t>(std::llround(fc[2 * k + 1] * 32767.0));
            encode_packed12(static_cast<int>(std::llround(fc[2 * k] * 2047.0)),
                            static_cast<int>(std::llround(fc[2 * k + 1] * 2047.0)), p12.data() + 3 * k);
        }
        pack8_fc32(fc.data(), w8_fc.data(), N);
        pack8_sc16(sc.data(), w8_sc.data(), N);
        pack8_packed12(p12.data(), w8_p12.data(), N);

        auto check_zero_dc = [&](const char *name, const std::vector<uint8_t> &w8) {
            std::vector<float> rt(2 * N);
            unpack8_fc32(w8.data(), rt.data(), N);
            double sum_i = 0.0, sum_q = 0.0;
            for (size_t k = 0; k < N; ++k) {
                sum_i += rt[2 * k];
                sum_q += rt[2 * k + 1];
            }
            double dc = std::hypot(sum_i / N, sum_q / N);
            if (dc > 1e-4) {
                std::printf("FAIL %s amp=%.3f DC=%.6f LSB=%.4f\n", name, amp, dc, dc * 128.0);
                ++errors;
            }
        };
        check_zero_dc("fc32_cos", w8_fc);
        check_zero_dc("sc16_cos", w8_sc);
        check_zero_dc("packed12_cos", w8_p12);
    }

    std::printf("CODEC TEST: %s\n", errors ? "FAIL" : "PASS");
    return errors ? 1 : 0;
}
