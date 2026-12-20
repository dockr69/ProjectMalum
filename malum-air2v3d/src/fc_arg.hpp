#pragma once
/* --fc N=VALUE for the CLIs: Metal [[function_constant(N)]] as true/false (1 byte), a float (has '.', 4 bytes)
 * or a 32-bit integer. specialize_air_module() casts the bytes to the global's own type. */
#include "air2v3d/air2v3d.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

namespace air2v3d {

class FcArgs {
  public:
    /* false on a malformed argument */
    bool add(const std::string &arg) {
        const size_t eq = arg.find('=');
        if (eq == 0 || eq == std::string::npos || eq + 1 == arg.size()) return false;
        char *end = nullptr;
        const unsigned long idx = std::strtoul(arg.c_str(), &end, 10);
        if (end != arg.c_str() + eq || idx > 0xffffu) return false;
        const std::string v = arg.substr(eq + 1);
        std::vector<uint8_t> bytes;
        if (v == "true" || v == "false") {
            bytes.push_back(v == "true" ? 1u : 0u);
        } else if (v.find('.') != std::string::npos) {
            const float f = std::strtof(v.c_str(), &end);
            if (*end) return false;
            bytes.resize(4);
            std::memcpy(bytes.data(), &f, 4);
        } else {
            const long long n = std::strtoll(v.c_str(), &end, 0);
            if (*end || n < INT32_MIN || n > UINT32_MAX) return false;
            const uint32_t u = static_cast<uint32_t>(n);
            bytes.resize(4);
            std::memcpy(bytes.data(), &u, 4);
        }
        storage_.push_back(std::move(bytes));
        fcs_.push_back({static_cast<uint32_t>(idx), storage_.back().data(), storage_.back().size()});
        return true;
    }
    void apply(Air2V3DCompileOptions &o) const {
        o.function_constants = fcs_.empty() ? nullptr : fcs_.data();
        o.function_constant_count = static_cast<uint32_t>(fcs_.size());
    }

  private:
    std::deque<std::vector<uint8_t>> storage_; /* stable addresses for the data pointers */
    std::vector<Air2V3DFunctionConstant> fcs_;
};

} // namespace air2v3d
