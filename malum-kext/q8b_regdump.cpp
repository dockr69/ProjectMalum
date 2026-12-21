/* Read-only register window dumps; see q8b_regdump.hpp. */
#include "q8b_regdump.hpp"

namespace ravyn::q8b_regdump {

uint32_t dump(const Bus &b, const Window *wins, uint32_t n) noexcept {
    uint32_t rows = 0;
    for (uint32_t i = 0; i < n; ++i)
        for (uint32_t off = 0; off + 16u <= wins[i].size; off += 16u) {
            uint32_t w[4];
            bool any = false;
            for (uint32_t k = 0; k < 4; ++k) {
                w[k] = b.rd(b.ctx, i, off + 4u * k);
                any = any || w[k] != 0u;
            }
            if (!any) continue;
            b.row(wins[i].name, off, w);
            ++rows;
        }
    return rows;
}

} // namespace ravyn::q8b_regdump
