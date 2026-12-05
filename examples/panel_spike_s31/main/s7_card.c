// S7 gray calibration card (design/004 §6). See s7_card.h.
#include "s7_card.h"

#include <string.h>

#include "s6_pattern.h"

void s7_card(uint8_t *buf, int path_id)
{
    memset(buf, 0xFF, (size_t)S6_W * (S6_H / 2));
    const int far_x = S6_W - S7_FID_INSET - S7_FID, far_y = S6_H - S7_FID_INSET - S7_FID;
    s6_rect(buf, S7_FID_INSET, S7_FID_INSET, S7_FID, S7_FID, 0);
    s6_rect(buf, far_x, S7_FID_INSET, S7_FID, S7_FID, 0);
    s6_rect(buf, S7_FID_INSET, far_y, S7_FID, S7_FID, 0);
    s6_rect(buf, far_x, far_y, S7_FID, S7_FID, 0);
    s6_rect(buf, S7_DOT_PX, S7_DOT_PY, S7_DOT, S7_DOT, 0);
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            s6_rect(buf, S7_PATCH_PX0 + c * S7_PATCH_DX, S7_PATCH_PY0 + r * S7_PATCH_DY, S7_PATCH_W, S7_PATCH_H,
                    (uint8_t)(r * 4 + c));
    int x0 = S7_MARK_CX - (path_id * S7_MARK_DX - (S7_MARK_DX - S7_DOT)) / 2;
    for (int i = 0; i < path_id; i++) s6_rect(buf, x0 + i * S7_MARK_DX, S7_MARK_PY, S7_DOT, S7_DOT, 0);
}

void s7_ramp_map(uint8_t *buf, const uint8_t map[16])
{
    for (int i = 0; i < 16; i++) s6_rect(buf, 0, i * 76, S6_W, 76, map[i] & 15);
}
