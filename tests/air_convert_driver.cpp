// Host checks for malum-air2v3d/src/air_convert.hpp.
#include "air_convert.hpp"
#include <cstdio>

using air2v3d::ConvertKinds;
using air2v3d::parse_air_convert;

#define CHECK(e)                                                                                             \
    do {                                                                                                     \
        if (!(e)) {                                                                                          \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #e);                                             \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (0)

int main() {
    ConvertKinds k{};
    CHECK(parse_air_convert("air.convert.f.f32.u.i8", k) && k.dst == 'f' && k.src == 'u'); /* enable_pcc case */
    CHECK(parse_air_convert("air.convert.f.f32.s.i32", k) && k.dst == 'f' && k.src == 's');
    CHECK(parse_air_convert("air.convert.f.v4f32.f.v4f16", k) && k.dst == 'f' && k.src == 'f');
    CHECK(parse_air_convert("air.convert.f.f16.f.f32", k) && k.src == 'f');
    CHECK(parse_air_convert("air.convert.u.i32.f.f32", k) && k.dst == 'u' && k.src == 'f');
    CHECK(parse_air_convert("air.convert.s.v2i16.u.v2i8", k) && k.dst == 's' && k.src == 'u');
    CHECK(!parse_air_convert("air.convert.f.f32", k));
    CHECK(!parse_air_convert("air.convert.x.f32.f.f16", k));
    CHECK(!parse_air_convert("air.convert.f.f32.f.f16.extra", k));
    CHECK(!parse_air_convert("air.clamp.f.f32.f.f16", k));
    CHECK(air2v3d::nir_float_bits(16) && air2v3d::nir_float_bits(32) && air2v3d::nir_float_bits(64));
    CHECK(!air2v3d::nir_float_bits(8) && !air2v3d::nir_float_bits(1));
    std::puts("air_convert PASS");
    return 0;
}
