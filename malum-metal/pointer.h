#pragma once
/* The helper's pointer (pointer_file.h) as what present.h draws over the desktop picture. */
#include "pointer_file.h"
#include "present.h"

/* The image in display pixels, where the last present put the desktop picture. p: valid. scaled: room for
 * MALUM_POINTER_SHOWN squared pixels, used by the result. */
static inline MalumOverlay malum_pointer_overlay(const MalumPointer *p, const uint32_t *image,
                                                 const MalumPresentKey *key, uint32_t *scaled) {
    const MalumOverlay none = {0, 0, 0, 0, NULL};
    if (!p->visible || !key->src.width || !key->src.height || !key->layer.width || !key->layer.height)
        return none;
    /* image pixel -> display pixel: times num / den */
    const int64_t num_x = (int64_t)key->layer.width, den_x = (int64_t)key->src.width * p->scale;
    const int64_t num_y = (int64_t)key->layer.height, den_y = (int64_t)key->src.height * p->scale;
    size_t width = (size_t)(p->width * num_x / den_x), height = (size_t)(p->height * num_y / den_y);
    if (width > MALUM_POINTER_SHOWN) width = MALUM_POINTER_SHOWN;
    if (height > MALUM_POINTER_SHOWN) height = MALUM_POINTER_SHOWN;
    if (!width || !height) return none;
    for (size_t y = 0; y < height; ++y)
        for (size_t x = 0; x < width; ++x)
            scaled[y * width + x] =
                image[(size_t)((int64_t)y * den_y / num_y) * p->width + (size_t)((int64_t)x * den_x / num_x)];
    return (MalumOverlay){
        (ptrdiff_t)(key->layer.x + (int64_t)p->x * key->layer.width / (int64_t)key->src.width -
                    p->hot_x * num_x / den_x),
        (ptrdiff_t)(key->layer.y + (int64_t)p->y * key->layer.height / (int64_t)key->src.height -
                    p->hot_y * num_y / den_y),
        width, height, scaled};
}
