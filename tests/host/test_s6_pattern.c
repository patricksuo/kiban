// S6 pictures and region (examples/panel_spike_s31/main/s6_pattern.c) through the real phase generator, the way
// plus_engine generates a region: lines inside get columns [col0, col1), all other lines an empty range.
// Checks: the portrait box maps to exactly the region's native rectangle; for every phase of GC16, GL16 and DU the
// drive code of every pixel outside the region is 0 and inside equals the table's code; the ramp, pages and
// checkerboard put the intended levels at sample pixels. Built with PHASE_BUS_PX0_MSB = 1 (the device default).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "phase_gen.h"
#include "plus_waveforms.h"
#include "s6_pattern.h"
#include "s7_card.h"

#define LB2 (S6_H / 2)   // 4 bpp bytes per native line
#define LB4 (S6_H / 4)   // bus bytes per native line

static uint8_t lut[PHASE_LUT_SIZE];
static uint8_t glass[S6_W * LB2], target[S6_W * LB2], page[S6_W * LB2], out[LB4];
static int fails;

#define CHECK(c, ...) do { if (!(c)) { fails++; if (fails < 20) { printf("FAIL: " __VA_ARGS__); printf("\n"); } } } while (0)

static unsigned code_at(const uint8_t *line, int x)   // drive code of native pixel x (first pixel in bits 7..6)
{
    return (line[x / 4] >> (6 - 2 * (x % 4))) & 3u;
}
static unsigned lvl(const uint8_t *buf, int y, int x)
{
    uint8_t b = buf[y * LB2 + x / 2];
    return (x & 1) ? (b & 15u) : (b >> 4);
}

static void check_region(const plus_wf_t *wf, const s6_region_t *r)
{
    for (unsigned p = 0; p < wf->phases; p++) {
        phase_lut_build(lut, wf, p);
        for (int y = 0; y < S6_W; y++) {
            int in = y >= r->y0 && y < r->y1;
            phase_line(out, LB4, glass + y * LB2, target + y * LB2, lut, in ? r->col0 : 0, in ? r->col1 : 0);
            for (int x = 0; x < S6_H; x++) {
                int inside = in && x >= r->col0 * 4 && x < r->col1 * 4;
                unsigned want = inside ? plus_wf_code(wf, p, lvl(glass, y, x), lvl(target, y, x)) : 0;
                CHECK(code_at(out, x) == want, "%s phase %u line %d px %d: code %u, want %u", wf->name, p, y, x,
                      code_at(out, x), want);
            }
        }
    }
}

int main(void)
{
    s6_region_t r = s6_region(S6_BOX_PX, S6_BOX_PY, S6_BOX_W, S6_BOX_H);
    CHECK(r.y0 == S6_W - (S6_BOX_PX + S6_BOX_W) && r.y1 == S6_W - S6_BOX_PX, "region lines %u..%u", r.y0, r.y1);
    CHECK(r.col0 * 4 == S6_BOX_PY && r.col1 * 4 == S6_BOX_PY + S6_BOX_H, "region columns %u..%u", r.col0, r.col1);

    // Page B with the checkerboard box (step 4a): every changed pixel lies inside the region, and the box edges
    // are changed (so the region is not larger than the box either).
    s6_page(page, 1);
    memcpy(glass, page, sizeof glass);
    memcpy(target, page, sizeof target);
    s6_checker(target, S6_BOX_PX, S6_BOX_PY, S6_BOX_W, S6_BOX_H, 40);
    int changed_out = 0;
    for (int y = 0; y < S6_W; y++)
        for (int x = 0; x < S6_H; x++) {
            int inside = y >= r.y0 && y < r.y1 && x >= r.col0 * 4 && x < r.col1 * 4;
            if (!inside && lvl(glass, y, x) != lvl(target, y, x)) changed_out++;
        }
    CHECK(changed_out == 0, "checkerboard changed %d pixels outside the region", changed_out);
    CHECK(s6_get(target, S6_BOX_PX, S6_BOX_PY) == 0 && s6_get(target, S6_BOX_PX + 40, S6_BOX_PY) == 15,
          "checker corner levels");

    // Step 4a with GC16 drives every pixel; outside the region every code must still be 0.
    check_region(&plus_wf_gc16, &r);
    // 4b: gray 7 from the checkerboard (GL16), 4c: back to the page (DU).
    memcpy(glass, target, sizeof glass);
    s6_rect(target, S6_BOX_PX, S6_BOX_PY, S6_BOX_W, S6_BOX_H, 7);
    check_region(&plus_wf_gl16, &r);
    memcpy(glass, target, sizeof glass);
    s6_copy_rect(target, page, S6_BOX_PX, S6_BOX_PY, S6_BOX_W, S6_BOX_H);
    check_region(&plus_wf_du, &r);
    CHECK(memcmp(target, page, sizeof page) == 0, "page not whole after 4c");

    // Ramp: band i (76 px from the top) has level i; pages: markers and bars where intended.
    s6_ramp(target);
    for (int i = 0; i < 16; i++) CHECK(s6_get(target, 300, i * 76 + 38) == i, "ramp band %d", i);
    s6_page(target, 0);
    CHECK(s6_get(target, 60, 60) == 0 && s6_get(target, S6_W - 60, 60) == 15, "page A marker top left");
    s6_page(target, 1);
    CHECK(s6_get(target, 60, 60) == 15 && s6_get(target, S6_W - 60, 60) == 0, "page B marker top right");
    CHECK(s6_get(target, 500, 170) == 0 && s6_get(target, 500, 226) == 15, "page B long / short bars");
    // DU targets must be 0 or 15 on both pages.
    for (int w = 0; w < 2; w++) {
        s6_page(target, w);
        int gray = 0;
        for (size_t i = 0; i < sizeof target; i++)
            if ((target[i] >> 4) % 15 || (target[i] & 15) % 15) gray++;
        CHECK(gray == 0, "page %d has %d gray bytes", w, gray);
    }

    // S7 card (geometry repeated in tools/plus_gray_calib.py): patch centres, fiducials, dot, path marks.
    for (int path = 1; path <= 3; path++) {
        s7_card(target, path);
        for (int lv = 0; lv < 16; lv++)
            CHECK(s6_get(target, S7_PATCH_PX0 + (lv % 4) * S7_PATCH_DX + S7_PATCH_W / 2,
                         S7_PATCH_PY0 + (lv / 4) * S7_PATCH_DY + S7_PATCH_H / 2) == lv, "card patch %d", lv);
        CHECK(s6_get(target, S7_FID_INSET + 32, S7_FID_INSET + 32) == 0, "fiducial TL");
        CHECK(s6_get(target, S6_W - S7_FID_INSET - 32, S6_H - S7_FID_INSET - 32) == 0, "fiducial BR");
        CHECK(s6_get(target, S7_DOT_PX + 12, S7_DOT_PY + 12) == 0, "orientation dot");
        int dark = 0;
        for (int px = 270; px < 420; px += 4) dark += s6_get(target, px, S7_MARK_PY + 12) == 0;
        CHECK(dark == path * 6, "path %d marks: %d dark samples", path, dark);
        CHECK(s6_get(target, 342, S7_MARK_PY + 12) == (path == 2 ? 15 : 0), "path %d mark centre", path);
    }
    static const uint8_t m[16] = {0, 2, 3, 4, 5, 6, 7, 8, 8, 9, 10, 11, 12, 13, 14, 15};
    s7_ramp_map(target, m);
    CHECK(s6_get(target, 100, 8 * 76 + 10) == 8 && s6_get(target, 100, 1 * 76 + 10) == 2, "mapped ramp");

    printf("test_s6_pattern: %s (%d failures)\n", fails ? "FAIL" : "ok", fails);
    return fails != 0;
}
