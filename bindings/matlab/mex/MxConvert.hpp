// mxArray <-> C++ value conversion for the gateway. Inputs are validated here and reported as
// omnicore:InvalidArgument; the +omnicore classes convert MATLAB strings to char vectors and
// logicals/numbers to double before calling the MEX function, so only those types arrive.
#pragma once
#include "Error.hpp"
#include <cmath>
#include <cstdint>
#include <mex.h>
#include <string>
#include <utility>
#include <vector>

namespace omnicore_mex {
    inline std::string to_string(const mxArray *a, const char *what) {
        if (!a || !mxIsChar(a) || (mxGetM(a) > 1 && mxGetNumberOfElements(a) > 0))
            throw invalid_argument(std::string(what) + " must be a character vector");
        char *s = mxArrayToUTF8String(a);
        if (!s) throw invalid_argument(std::string(what) + " must be a character vector");
        std::string out(s);
        mxFree(s);
        return out;
    }

    inline std::vector<double> to_vector(const mxArray *a, const char *what) {
        if (!a || !(mxIsDouble(a) || mxIsLogical(a)) || mxIsComplex(a) || mxIsSparse(a))
            throw invalid_argument(std::string(what) + " must be real numeric");
        const size_t n = mxGetNumberOfElements(a);
        std::vector<double> out(n);
        if (mxIsLogical(a)) {
            const mxLogical *p = mxGetLogicals(a);
            for (size_t i = 0; i < n; ++i) out[i] = p[i] ? 1 : 0;
        } else {
            const double *p = mxGetDoubles(a);
            for (size_t i = 0; i < n; ++i) out[i] = p[i];
        }
        for (double v: out)
            if (!std::isfinite(v)) throw invalid_argument(std::string(what) + " must be finite");
        return out;
    }

    inline double to_scalar(const mxArray *a, const char *what) {
        const auto v = to_vector(a, what);
        if (v.size() != 1) throw invalid_argument(std::string(what) + " must be a scalar");
        return v[0];
    }

    // Timeout arguments: seconds -> milliseconds for och calls.
    inline uint32_t timeout_ms(double seconds) {
        if (!(seconds > 0) || seconds > 3600) throw invalid_argument("Timeout must be more than 0 and at most 3600 s");
        return uint32_t(std::ceil(seconds * 1000));
    }

    inline bool to_bool(const mxArray *a, const char *what) { return to_scalar(a, what) != 0; }

    // Handles are uint64 scalars issued by the registry.
    inline uint64_t to_id(const mxArray *a) {
        if (!a || !mxIsUint64(a) || mxGetNumberOfElements(a) != 1)
            throw Error("omnicore:InvalidHandle", "expected an OmniCore handle (uint64 scalar)");
        return *mxGetUint64s(a);
    }

    inline mxArray *make_string(const std::string &s) { return mxCreateString(s.c_str()); }
    inline mxArray *make_double(double v) { return mxCreateDoubleScalar(v); }
    inline mxArray *make_bool(bool v) { return mxCreateLogicalScalar(v); }
    inline mxArray *make_id(uint64_t v) {
        mxArray *a = mxCreateNumericMatrix(1, 1, mxUINT64_CLASS, mxREAL);
        *mxGetUint64s(a) = v;
        return a;
    }
    inline mxArray *make_uint64(uint64_t v) { return make_id(v); }
    inline mxArray *make_row(const std::vector<double> &v) {
        mxArray *a = mxCreateDoubleMatrix(1, v.size(), mxREAL);
        double *p = mxGetDoubles(a);
        for (size_t i = 0; i < v.size(); ++i) p[i] = v[i];
        return a;
    }
    inline mxArray *make_int16_row(const int16_t *data, size_t n) {
        mxArray *a = mxCreateNumericMatrix(1, n, mxINT16_CLASS, mxREAL);
        int16_t *p = mxGetInt16s(a);
        for (size_t i = 0; i < n; ++i) p[i] = data[i];
        return a;
    }
    inline mxArray *make_uint8_matrix(const std::vector<uint8_t> &row_major, size_t rows, size_t cols) {
        mxArray *a = mxCreateNumericMatrix(rows, cols, mxUINT8_CLASS, mxREAL);
        uint8_t *p = mxGetUint8s(a);
        for (size_t r = 0; r < rows; ++r)
            for (size_t c = 0; c < cols; ++c) p[r + c * rows] = row_major[r * cols + c];
        return a;
    }

    inline std::vector<int16_t> to_int16_vector(const mxArray *a, const char *what) {
        if (!a || mxIsComplex(a) || mxIsSparse(a))
            throw invalid_argument(std::string(what) + " must be real numeric");
        const size_t n = mxGetNumberOfElements(a);
        std::vector<int16_t> out(n);
        if (mxIsInt16(a)) {
            const int16_t *p = mxGetInt16s(a);
            for (size_t i = 0; i < n; ++i) out[i] = p[i];
            return out;
        }
        if (mxIsDouble(a)) {
            const double *p = mxGetDoubles(a);
            for (size_t i = 0; i < n; ++i) {
                if (!std::isfinite(p[i]) || p[i] != std::floor(p[i]) || p[i] < -32768.0 || p[i] > 32767.0)
                    throw invalid_argument(std::string(what) + " coefficients must be integers in -32768..32767");
                out[i] = static_cast<int16_t>(std::llround(p[i]));
            }
            return out;
        }
        throw invalid_argument(std::string(what) + " must be int16 or real double");
    }

    inline std::vector<uint8_t> to_uint8_matrix(const mxArray *a, size_t expected_rows, size_t cols, const char *what) {
        if (!a || !mxIsUint8(a) || mxIsComplex(a) || mxIsSparse(a) || mxGetNumberOfDimensions(a) > 2)
            throw invalid_argument(std::string(what) + " must be an N x " + std::to_string(cols) + " uint8 matrix");
        const size_t rows = mxGetM(a), ncols = mxGetN(a);
        if (rows != expected_rows || ncols != cols)
            throw invalid_argument(std::string(what) + " must have size " + std::to_string(expected_rows) + " x " +
                                   std::to_string(cols));
        const uint8_t *p = mxGetUint8s(a);
        std::vector<uint8_t> out(rows * cols);
        for (size_t r = 0; r < rows; ++r)
            for (size_t c = 0; c < cols; ++c) out[r * cols + c] = p[r + c * rows];
        return out;
    }

    inline uint64_t to_uint64_scalar(const mxArray *a, const char *what) {
        if (!a || mxIsComplex(a) || mxIsSparse(a) || mxGetNumberOfElements(a) != 1)
            throw invalid_argument(std::string(what) + " must be a non-negative integer scalar");
        if (mxIsUint64(a)) return *mxGetUint64s(a);
        if (mxIsDouble(a)) {
            const double v = *mxGetDoubles(a);
            if (!std::isfinite(v) || v < 0 || v != std::floor(v) || v > 9007199254740992.0)
                throw invalid_argument(std::string(what) + " must be a non-negative whole number");
            return static_cast<uint64_t>(v);
        }
        throw invalid_argument(std::string(what) + " must be uint64 or double");
    }

    inline std::vector<uint64_t> to_uint64_vector(const mxArray *a, const char *what) {
        if (!a || mxIsComplex(a) || mxIsSparse(a))
            throw invalid_argument(std::string(what) + " must be a vector of uint64 handles");
        const size_t n = mxGetNumberOfElements(a);
        std::vector<uint64_t> out(n);
        if (mxIsUint64(a)) {
            const uint64_t *p = mxGetUint64s(a);
            for (size_t i = 0; i < n; ++i) out[i] = p[i];
            return out;
        }
        if (mxIsDouble(a)) {
            const double *p = mxGetDoubles(a);
            for (size_t i = 0; i < n; ++i) {
                if (!std::isfinite(p[i]) || p[i] < 0 || p[i] != std::floor(p[i]) || p[i] > 9007199254740992.0)
                    throw invalid_argument(std::string(what) + " elements must be non-negative whole numbers");
                out[i] = static_cast<uint64_t>(p[i]);
            }
            return out;
        }
        throw invalid_argument(std::string(what) + " must be uint64 or double");
    }

    inline uint32_t validate_transfer_bytes(const mxArray *a) {
        const double b = to_scalar(a, "TransferBytes");
        if (!std::isfinite(b) || b < 16384.0 || b > 1048576.0 || b != std::floor(b) ||
            static_cast<uint32_t>(b) % 16384u != 0u)
            throw invalid_argument("TransferBytes must be a multiple of 16384 in 16384..1048576");
        return static_cast<uint32_t>(b);
    }

    inline uint32_t validate_usb_queue_depth(const mxArray *a) {
        const double q = to_scalar(a, "UsbQueueDepth");
        if (!std::isfinite(q) || q < 2.0 || q > 128.0 || q != std::floor(q))
            throw invalid_argument("UsbQueueDepth must be an integer in 2..128");
        return static_cast<uint32_t>(q);
    }

    // Builds a 1x1 struct whose fields keep the order they were added in.
    class StructBuilder {
    public:
        StructBuilder &add(const char *name, mxArray *value) {
            fields_.emplace_back(name, value);
            return *this;
        }
        mxArray *build() {
            std::vector<const char *> names;
            for (auto &f: fields_) names.push_back(f.first);
            mxArray *s = mxCreateStructMatrix(1, 1, int(names.size()), names.data());
            for (size_t i = 0; i < fields_.size(); ++i) mxSetFieldByNumber(s, 0, int(i), fields_[i].second);
            fields_.clear();
            return s;
        }

    private:
        std::vector<std::pair<const char *, mxArray *>> fields_;
    };

    inline mxArray *make_stats_struct(const och_stats &s) {
        return StructBuilder()
                .add("Running", make_bool(s.running != 0))
                .add("UsbBytes", make_double(double(s.usb_bytes)))
                .add("Samples", make_double(double(s.samples)))
                .add("HostDroppedSamples", make_double(double(s.host_dropped_samples)))
                .add("Headers", make_double(double(s.headers)))
                .add("Resyncs", make_double(double(s.resyncs)))
                .add("HostQueueBytes", make_double(double(s.host_queue_bytes)))
                .add("HostQueuePeakBytes", make_double(double(s.host_queue_peak_bytes)))
                .add("UsbQueuePending", make_double(double(s.usb_queue_pending)))
                .add("TransferErrors", make_double(double(s.transfer_errors)))
                .add("DeviceOverflows", make_double(double(s.device_overflows)))
                .add("DeviceUnderflows", make_double(double(s.device_underflows)))
                .add("EventDrops", make_double(double(s.event_drops)))
                .add("TxStarvationEvents", make_double(double(s.tx_starvation_events)))
                .add("ElapsedSeconds", make_double(double(s.elapsed_ns) / 1e9))
                .add("TxPaddingSamples", make_double(double(s.tx_padding_samples)))
                .build();
    }
} // namespace omnicore_mex
