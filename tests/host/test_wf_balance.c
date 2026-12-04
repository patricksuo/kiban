// Host test: drive balance of the E-Ink 4 Plus tables (design/004 §3.4).
// net(a -> b) = (number of 01 "toward black" codes) - (number of 10 "toward white" codes) over all phases
// of the transition from level a to level b. Asserts the facts listed in §3.4 and prints the analysis
// of longer and mixed-mode sequences.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "plus_waveforms.h"

static int failures;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);               \
            failures++;                                                          \
        }                                                                        \
    } while (0)

enum { GC, GL, DU, N_MODE };
static const plus_wf_t *const WF[N_MODE] = {&plus_wf_gc16, &plus_wf_gl16, &plus_wf_du};
static const char *const NAME[N_MODE] = {"GC16", "GL16", "DU"};

static int net[N_MODE][16][16], pushes[N_MODE][16][16];

// A transition a -> b in mode m is allowed unless DU is asked for a gray target (it would not drive).
static int allowed(int m, int a, int b) { (void)a; return m != DU || b == 0 || b == 15; }

#define NEG (-1000000)
#define POS (1000000)

// Best (max if sign = +1, min if sign = -1) net of one step a -> b over the modes in `mask`.
static int step(unsigned mask, int a, int b, int sign)
{
    int best = sign > 0 ? NEG : POS;
    for (int m = 0; m < N_MODE; m++)
        if ((mask >> m & 1) && allowed(m, a, b)) {
            int v = net[m][a][b];
            if (sign > 0 ? v > best : v < best) best = v;
        }
    return best;
}

// Extreme net of closed walks of exactly L transitions (max-plus / min-plus matrix power).
// Returns the extreme over all start levels, and the one for walks starting and ending at `fixed` (>= 0).
static void closed_walks(unsigned mask, int L, int sign, int fixed, int *all, int *at_fixed)
{
    int cur[16][16], nxt[16][16];
    for (int a = 0; a < 16; a++)
        for (int b = 0; b < 16; b++) cur[a][b] = step(mask, a, b, sign);
    for (int l = 1; l < L; l++) {
        for (int a = 0; a < 16; a++)
            for (int b = 0; b < 16; b++) {
                int best = sign > 0 ? NEG : POS;
                for (int c = 0; c < 16; c++) {
                    int s = step(mask, c, b, sign);
                    if (cur[a][c] == NEG || cur[a][c] == POS || s == NEG || s == POS) continue;
                    int v = cur[a][c] + s;
                    if (sign > 0 ? v > best : v < best) best = v;
                }
                nxt[a][b] = best;
            }
        memcpy(cur, nxt, sizeof cur);
    }
    int e = sign > 0 ? NEG : POS;
    for (int a = 0; a < 16; a++)
        if (sign > 0 ? cur[a][a] > e : cur[a][a] < e) e = cur[a][a];
    *all = e;
    if (fixed >= 0) *at_fixed = cur[fixed][fixed];
}

// Brute force over all closed walks of L <= 4 transitions, all start levels; per edge the best mode.
static void brute(unsigned mask, int L, int *mx, int *mn, int wmax[5], int wmin[5])
{
    *mx = NEG;
    *mn = POS;
    int seq[5];
    long total = 1;
    for (int i = 0; i < L; i++) total *= 16;   // seq[0..L-1], seq[L] = seq[0]
    for (long n = 0; n < total; n++) {
        long r = n;
        for (int i = 0; i < L; i++) { seq[i] = (int)(r % 16); r /= 16; }
        seq[L] = seq[0];
        int hi = 0, lo = 0, ok = 1;
        for (int i = 0; i < L && ok; i++) {
            int u = step(mask, seq[i], seq[i + 1], +1), d = step(mask, seq[i], seq[i + 1], -1);
            if (u == NEG) ok = 0;
            hi += u;
            lo += d;
        }
        if (!ok) continue;
        if (hi > *mx) { *mx = hi; memcpy(wmax, seq, sizeof seq); }
        if (lo < *mn) { *mn = lo; memcpy(wmin, seq, sizeof seq); }
    }
}

// Max cycle mean (Karp) of weight sign * net over the modes in `mask`.
static double max_cycle_mean(unsigned mask, int sign)
{
    double D[17][16];
    for (int v = 0; v < 16; v++) D[0][v] = 0;
    for (int k = 1; k <= 16; k++)
        for (int v = 0; v < 16; v++) {
            double best = -1e18;
            for (int u = 0; u < 16; u++) {
                int s = sign > 0 ? step(mask, u, v, +1) : step(mask, u, v, -1);
                if (s == NEG || s == POS) continue;
                double w = sign > 0 ? s : -s;
                if (D[k - 1][u] + w > best) best = D[k - 1][u] + w;
            }
            D[k][v] = best;
        }
    double lambda = -1e18;
    for (int v = 0; v < 16; v++) {
        if (D[16][v] < -1e17) continue;
        double worst = 1e18;
        for (int k = 0; k < 16; k++) {
            double m = (D[16][v] - D[k][v]) / (16 - k);
            if (m < worst) worst = m;
        }
        if (worst > lambda) lambda = worst;
    }
    return lambda;
}

// Is there an integer potential P with |net(a, b) - (P(b) - P(a))| <= k for every allowed edge?
// Difference constraints; feasible iff Bellman-Ford finds no negative cycle.
static int potential_within(unsigned mask, int k)
{
    long dist[16] = {0};
    for (int iter = 0; iter <= 16; iter++) {
        int changed = 0;
        for (int m = 0; m < N_MODE; m++) {
            if (!(mask >> m & 1)) continue;
            for (int a = 0; a < 16; a++)
                for (int b = 0; b < 16; b++) {
                    if (!allowed(m, a, b)) continue;
                    int w = net[m][a][b];
                    // P(b) <= P(a) + w + k ; P(a) <= P(b) - w + k
                    if (dist[a] + w + k < dist[b]) { dist[b] = dist[a] + w + k; changed = 1; }
                    if (dist[b] - w + k < dist[a]) { dist[a] = dist[b] - w + k; changed = 1; }
                }
        }
        if (!changed) return 1;
    }
    return 0;
}

static int min_potential_k(unsigned mask)
{
    for (int k = 0; k < 64; k++)
        if (potential_within(mask, k)) return k;
    return -1;
}

static void print_walk(const char *label, unsigned mask, const int *seq, int L, int sign)
{
    printf("    %s:", label);
    for (int i = 0; i < L; i++) {
        int a = seq[i], b = seq[i + 1], best = step(mask, a, b, sign), mode = -1;
        for (int m = 0; m < N_MODE; m++)
            if ((mask >> m & 1) && allowed(m, a, b) && net[m][a][b] == best) { mode = m; break; }
        printf(" %d-%s(%+d)->", a, NAME[mode], best);
    }
    printf("%d\n", seq[L]);
}

int main(void)
{
    int last[N_MODE];
    for (int m = 0; m < N_MODE; m++) {
        last[m] = -1;
        for (unsigned p = 0; p < WF[m]->phases; p++)
            for (int a = 0; a < 16; a++)
                for (int b = 0; b < 16; b++) {
                    unsigned c = plus_wf_code(WF[m], p, (unsigned)a, (unsigned)b);
                    net[m][a][b] += c == PLUS_DRIVE_BLACK ? 1 : c == PLUS_DRIVE_WHITE ? -1 : 0;
                    pushes[m][a][b] += c != PLUS_DRIVE_NONE;
                    if (c) last[m] = (int)p + 1;   // 1-based
                }
    }

    // --- §3.4 facts ---
    // Last drive phase (1-based) and idle tail.
    CHECK(last[GC] == 45 && last[GL] == 46 && last[DU] == 18);
    // GC16's 48th phase is empty.
    for (unsigned i = 0; i < 64; i++) CHECK(plus_wf_gc16.codes[47 * 64 + i] == 0);
    // Same level: GL16 net 0; GC16 -1 for 0..14 and +1 for 15.
    for (int a = 0; a < 16; a++) {
        CHECK(net[GL][a][a] == 0);
        CHECK(net[GC][a][a] == (a < 15 ? -1 : 1));
    }
    // Same-level pushes (§3.2 table): GC16 33..37 on every level; GL16 34..38 on 0..14 and none on 15; DU none.
    for (int a = 0; a < 16; a++) {
        CHECK(pushes[GC][a][a] >= 33 && pushes[GC][a][a] <= 37);
        CHECK(a == 15 ? pushes[GL][a][a] == 0 : (pushes[GL][a][a] >= 34 && pushes[GL][a][a] <= 38));
        CHECK(pushes[DU][a][a] == 0);
    }
    // DU: gray targets never driven; black <-> white 18 pushes; from gray to 0 / 15 pushes only one way,
    // 2..11 toward black, 17..7 toward white, fewer the closer the level.
    for (unsigned p = 0; p < plus_wf_du.phases; p++)
        for (unsigned b = 1; b < 15; b++)
            for (unsigned a = 0; a < 16; a++) CHECK(plus_wf_code(&plus_wf_du, p, a, b) == PLUS_DRIVE_NONE);
    CHECK(pushes[DU][0][15] == 18 && net[DU][0][15] == -18 && pushes[DU][15][0] == 18 && net[DU][15][0] == 18);
    CHECK(pushes[DU][1][0] == 2 && pushes[DU][14][0] == 11 && pushes[DU][1][15] == 17 && pushes[DU][14][15] == 7);
    for (int a = 1; a < 15; a++) {
        CHECK(net[DU][a][0] == pushes[DU][a][0] && net[DU][a][15] == -pushes[DU][a][15]);
        CHECK(pushes[DU][a][0] >= 2 && pushes[DU][a][0] <= 11 && pushes[DU][a][15] >= 7 && pushes[DU][a][15] <= 17);
        CHECK(pushes[DU][a + 1][0] >= pushes[DU][a][0] && pushes[DU][a + 1][15] <= pushes[DU][a][15]);
    }

    // Potential: smallest integer k with |net(a, b) - (P(b) - P(a))| <= k for all pairs; real bound = max cycle mean.
    static const unsigned MASKS[] = {1u << GC, 1u << GL, 1u << DU, (1u << GL) | (1u << DU), (1u << GC) | (1u << DU),
                                     (1u << GC) | (1u << GL), 7u};
    static const char *const MASK_NAME[] = {"GC16", "GL16", "DU", "GL16+DU", "GC16+DU", "GC16+GL16", "all three"};
    // Worst drift per transition of repeated closed sequences (max |cycle mean|): GC16 1, GL16 0.5, DU 0;
    // mixing modes is never worse than the worst mode in the mix.
    static const double DRIFT[] = {1.0, 0.5, 0.0, 0.5, 1.0, 1.0, 1.0};
    int kmin[7];
    printf("potential fit (smallest integer k) and worst drift per transition (max cycle mean):\n");
    for (int i = 0; i < 7; i++) {
        kmin[i] = min_potential_k(MASKS[i]);
        double up = max_cycle_mean(MASKS[i], +1), dn = max_cycle_mean(MASKS[i], -1);
        printf("  %-10s k = %d   cycle mean up to %+.3f (black) / %+.3f (white)\n", MASK_NAME[i], kmin[i], up, -dn);
        CHECK(up > DRIFT[i] - 1e-9 && up < DRIFT[i] + 1e-9 && dn > DRIFT[i] - 1e-9 && dn < DRIFT[i] + 1e-9);
    }
    CHECK(kmin[1] == 1);   // GL16 within 1 of a potential
    CHECK(kmin[0] == 1);   // GC16 within 1 too (the same-level -1/+1 alone forces k >= 1)
    CHECK(kmin[2] == 1 && kmin[3] == 1);                   // DU, GL16 + DU
    CHECK(kmin[4] == 2 && kmin[5] == 2 && kmin[6] == 2);   // any mix with GC16

    // Closed walks: exhaustive for L <= 4 (all 16 start levels), max-plus for longer.
    printf("closed walks, net range per number of transitions L (all starts | start = end = white 15):\n");
    int wmax[5], wmin[5];
    for (int i = 0; i < 7; i++) {
        printf("  %s\n", MASK_NAME[i]);
        for (int L = 1; L <= 12; L++) {
            int mx, mn, mx15 = 0, mn15 = 0;
            closed_walks(MASKS[i], L, +1, 15, &mx, &mx15);
            closed_walks(MASKS[i], L, -1, 15, &mn, &mn15);
            if (L <= 4) {
                int bmx, bmn;
                brute(MASKS[i], L, &bmx, &bmn, wmax, wmin);
                CHECK(bmx == mx && bmn == mn);   // the two methods agree
            }
            // Worst closed sequence of L transitions: L with GC16 in the mix, floor(L / 2) for GL16 (+DU), 0 for DU.
            int want = (MASKS[i] & (1u << GC)) ? L : (MASKS[i] & (1u << GL)) ? L / 2 : 0;
            CHECK(mx == want && mn == -want);
            if (L <= 4 || L == 8 || L == 12)
                printf("    L=%2d  [%+4d, %+4d]  white loop [%+4d, %+4d]\n", L, mn, mx, mn15, mx15);
            if (L == 4 && i >= 3) {
                print_walk("max", MASKS[i], wmax, 4, +1);
                print_walk("min", MASKS[i], wmin, 4, -1);
            }
        }
    }

    // Typical mixed pairs: from a mono page to gray level g in one mode, back to the page in another.
    static const struct { int base, m1, m2; } PAIRS[] = {
        {15, GL, DU}, {0, GL, DU}, {15, GC, DU}, {15, GL, GL}, {15, GC, GC},
    };
    printf("two-step loops base -m1-> g -m2-> base, net for g = 0..15:\n");
    int loop[5][16];
    for (int i = 0; i < 5; i++) {
        printf("  %2d -%s-> g -%s-> %2d:", PAIRS[i].base, NAME[PAIRS[i].m1], NAME[PAIRS[i].m2], PAIRS[i].base);
        for (int g = 0; g < 16; g++) {
            loop[i][g] = net[PAIRS[i].m1][PAIRS[i].base][g] + net[PAIRS[i].m2][g][PAIRS[i].base];
            printf(" %+d", loop[i][g]);
        }
        printf("\n");
    }
    for (int g = 0; g < 16; g++) {
        CHECK(loop[0][g] == (g == 4 ? -1 : g == 14 ? 1 : 0));   // white -GRAY-> g -FAST-> white
        CHECK(loop[1][g] == (g == 0 || g == 15 ? 0 : 1));        // black -GRAY-> g -FAST-> black
        if (g >= 1 && g <= 14)                                    // white -CLEAN-> g -FAST-> white
            CHECK(loop[2][g] == (g == 4 ? -2 : g == 14 ? 0 : -1));
        CHECK(loop[3][g] == loop[0][g]);                          // white -GRAY-> g -GRAY-> white
    }
    CHECK(net[GL][15][4] + net[GL][4][15] == -1);   // white -> 4 -> white in GL16: -1 per round trip
    // Orientation and code set (also in test_phase_gen.c): no code 11; black -> white pushes only white.
    for (int m = 0; m < N_MODE; m++)
        for (unsigned p = 0; p < WF[m]->phases; p++) {
            CHECK(plus_wf_code(WF[m], p, 0, 15) != PLUS_DRIVE_BLACK && plus_wf_code(WF[m], p, 15, 0) != PLUS_DRIVE_WHITE);
            for (unsigned a = 0; a < 16; a++)
                for (unsigned b = 0; b < 16; b++) CHECK(plus_wf_code(WF[m], p, a, b) != 3);
        }

    printf("%s (%d failures)\n", failures ? "FAILED" : "OK", failures);
    return failures != 0;
}
