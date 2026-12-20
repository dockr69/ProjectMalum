#pragma once
/* Parsing of AIR conversion intrinsic names, free of LLVM and Mesa so it is host-tested on its own
 * (tests/test_air_convert.py). Format: air.convert.<dst_kind>.<dst_ty>.<src_kind>.<src_ty>, kinds f/s/u.
 * The kinds are tokens 2 and 4: a substring search would read the destination's "f.f32" as a float source. */

#include <string_view>

namespace air2v3d {

struct ConvertKinds {
    char dst, src; /* 'f', 's' or 'u' */
};

inline bool parse_air_convert(std::string_view op, ConvertKinds &out) noexcept {
    constexpr std::string_view kPrefix = "air.convert.";
    if (op.substr(0, kPrefix.size()) != kPrefix) return false;
    std::string_view rest = op.substr(kPrefix.size());
    std::string_view tok[4];
    for (int i = 0; i < 4; ++i) {
        const size_t dot = rest.find('.');
        if (i < 3 && dot == std::string_view::npos) return false;
        tok[i] = rest.substr(0, dot);
        rest = dot == std::string_view::npos ? std::string_view{} : rest.substr(dot + 1);
    }
    auto kind = [](std::string_view t) { return t.size() == 1 && (t[0] == 'f' || t[0] == 's' || t[0] == 'u'); };
    if (!kind(tok[0]) || !kind(tok[2]) || tok[1].empty() || tok[3].empty() || !rest.empty()) return false;
    out = ConvertKinds{tok[0][0], tok[2][0]};
    return true;
}

/* NIR booleans are 1 bit, and u2f/i2f/u2u/i2i reject 1-bit sources: a bool becomes 0/1 through b2f/b2i, and a
 * signed bool (LLVM sitofp/sext of i1) is 0/-1. */
enum class IntToFloat { U2F, I2F, B2F, NegB2F };
enum class IntWiden { U2U, I2I, B2I, NegB2I };

inline IntToFloat int_to_float(unsigned src_bits, bool is_signed) noexcept {
    if (src_bits == 1) return is_signed ? IntToFloat::NegB2F : IntToFloat::B2F;
    return is_signed ? IntToFloat::I2F : IntToFloat::U2F;
}

inline IntWiden int_widen(unsigned src_bits, bool is_signed) noexcept {
    if (src_bits == 1) return is_signed ? IntWiden::NegB2I : IntWiden::B2I;
    return is_signed ? IntWiden::I2I : IntWiden::U2U;
}

/* NIR's float conversions take only 16-, 32- and 64-bit floats. */
inline bool nir_float_bits(unsigned bits) noexcept {
    return bits == 16 || bits == 32 || bits == 64;
}

} // namespace air2v3d
