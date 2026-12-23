/* pm_render.c — copper list interpreter + bitplane renderer for Silkworm.
 *
 * Validated against work/render_validated.py which reproduces the original
 * game's frame pixel-correctly (see analysis/render-proof.png).
 *
 * Key facts (reverse-engineered from the original):
 *  - Copper starts at COP1LC (palette COLOR00-31) then `MOVE COPJMP2` jumps to
 *    COP2LC (the display list).  We follow the jump and group MOVEs by WAIT line.
 *  - IMPORTANT: a copper WAIT's word1 bit1 is part of the HPOS field, NOT a skip
 *    flag.  Never skip extra words on WAIT.
 *  - bytes_per_row = ((DDFSTOP - DDFSTRT)/8 + 1) * 2   (0x38->40, 0x30->42)
 *  - each displayed line: fetch bytes_per_row from every plane pointer, then
 *    advance each pointer by bytes_per_row + modulo (signed).
 *  - horizontal byte offset dx0 = max(0, (0x38 - DDFSTRT)/8).
 *  - BPLCON0 is not in any copper list (CPU sets it at init); default 0x4000
 *    (4 bitplanes, lores).  Single-playfield decode: plane p -> colour bit p.
 *  - bitplane pointers only advance on lines inside the DIW window.
 */
#include "pm_render.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_INSTR  8192
#define CHIP_MASK  0xFFFFFu          /* chip RAM is 1 MiB */

typedef struct {
    int      wait_line;
    uint16_t reg;
    uint16_t val;
} CopperMove;

typedef struct {
    uint16_t color[32];
    uint32_t bplpt[8];
    uint16_t bplcon0, bplcon1;
    uint16_t ddfstrt, ddfstop;
    uint16_t bpl1mod, bpl2mod;
    uint16_t diwstrt, diwstop;
    uint32_t sprite_pt[8];
} DispState;

/* sprite horizontal origin: screen_x = HSTART - SPR_X_OFFS (tuned to match) */
#define SPR_X_OFFS 0x80

static int16_t s16(uint16_t v) { return (int16_t)v; }

static inline void color_rgb(uint16_t c, uint8_t *r, uint8_t *g, uint8_t *b)
{
    *r = ((c >> 8) & 0xF) * 17;
    *g = ((c >> 4) & 0xF) * 17;
    *b = (c & 0xF) * 17;
}

/* Follow the copper list(s) starting at cop1lc, honouring COPJMP1/COPJMP2,
 * and bucket every MOVE by the WAIT line at which it executes. */
static int interpret_copper(uint32_t cop1lc, uint32_t cop2lc,
                            CopperMove *moves, int max)
{
    int n = 0, wait_line = 0, jumps = 0;
    uint32_t pc = cop1lc;
    while (n < max && jumps < 8) {
        uint16_t w1 = ram_r16(pc);
        uint16_t w2 = ram_r16(pc + 2);
        if (w1 & 1) {                       /* WAIT / end-of-list */
            int vp = (w1 >> 8) & 0xFF;
            if (vp == 0xFF) break;
            wait_line = vp;
            pc += 4;                        /* no extra skip: bit1 is hpos */
        } else {                            /* MOVE */
            uint16_t reg = w1 & 0x1FE;
            if (reg == 0x08A) { pc = cop2lc; jumps++; continue; }  /* COPJMP2 */
            if (reg == 0x088) { pc = cop1lc; jumps++; continue; }  /* COPJMP1 */
            moves[n].wait_line = wait_line;
            moves[n].reg = reg;
            moves[n].val = w2;
            n++;
            pc += 4;
        }
    }
    return n;
}

static void apply_move(DispState *st, uint16_t reg, uint16_t val)
{
    if (reg >= 0x180 && reg <= 0x1BE) {
        st->color[(reg - 0x180) / 2] = val & 0xFFF;
    } else if (reg >= 0x0E0 && reg <= 0x0FE) {
        int idx = (reg - 0x0E0) / 4;
        if (idx < 8) {
            if ((reg - 0x0E0) % 4 == 0)   /* BPLxPTH */
                st->bplpt[idx] = (st->bplpt[idx] & 0xFFFF) | ((uint32_t)val << 16);
            else                          /* BPLxPTL */
                st->bplpt[idx] = (st->bplpt[idx] & 0xFFFF0000) | val;
        }
    } else if (reg >= 0x120 && reg <= 0x13E) {   /* SPRxPT */
        int idx = (reg - 0x120) / 4;
        if (idx < 8) {
            if ((reg - 0x120) % 4 == 0)   /* SPRxPTH */
                st->sprite_pt[idx] = (st->sprite_pt[idx] & 0xFFFF) | ((uint32_t)val << 16);
            else                          /* SPRxPTL */
                st->sprite_pt[idx] = (st->sprite_pt[idx] & 0xFFFF0000) | val;
        }
    } else if (reg == 0x100) st->bplcon0 = val;
    else if (reg == 0x102) st->bplcon1 = val;
    else if (reg == 0x092) st->ddfstrt = val;
    else if (reg == 0x094) st->ddfstop = val;
    else if (reg == 0x108) st->bpl1mod = val;
    else if (reg == 0x10A) st->bpl2mod = val;
    else if (reg == 0x08E) st->diwstrt = val;
    else if (reg == 0x090) st->diwstop = val;
}

uint8_t *pm_render_frame(PMDisplay *disp, int out_width, int *out_w, int *out_h)
{
    static CopperMove moves[MAX_INSTR];
    DispState st;

    memset(&st, 0, sizeof st);
    memcpy(st.color, disp->color, sizeof st.color);
    memcpy(st.bplpt, disp->bplpt, sizeof disp->bplpt);
    memcpy(st.sprite_pt, disp->sprite_pt, sizeof disp->sprite_pt);
    st.bplcon0 = disp->bplcon0;
    st.bplcon1 = disp->bplcon1;
    st.ddfstrt = disp->ddfstrt;
    st.ddfstop = disp->ddfstop;
    st.bpl1mod = disp->bpl1mod;
    st.bpl2mod = disp->bpl2mod;
    st.diwstrt = disp->diwstrt;
    st.diwstop = disp->diwstop;

    if (st.bplcon0 == 0)   st.bplcon0 = 0x4000;   /* 4 planes, lores */
    if (st.ddfstrt == 0)   st.ddfstrt = 0x38;
    if (st.ddfstop == 0)   st.ddfstop = 0xd0;
    if (st.diwstrt == 0)   st.diwstrt = 0x3c81;
    if (st.diwstop == 0)   st.diwstop = 0x04c1;

    static int spr_off = -1;
    if (spr_off < 0) spr_off = getenv("SPR_OFF") ? 1 : 0;

    int nmoves = interpret_copper(disp->cop1lc, disp->cop2lc, moves, MAX_INSTR);

    /* Steady-state carry-over.  On real hardware the custom registers persist
     * across frames, so a register the copper only writes LATE in the list is
     * already in effect when the NEXT frame's first band renders.  Silkworm's
     * list writes DDFSTRT=0x30 at line 75 but DDFSTRT=0x38 at line 243, and the
     * first band (line 0) never writes DDFSTRT at all -- it relies on the 0x38
     * carried over from the previous frame's line 243.  disp-> only reflects
     * CPU writes, so initialise each mode register to the LAST value the copper
     * list writes to it (if any); registers the copper never touches keep the
     * CPU value.  Registers written at line 0 are overwritten before the first
     * displayed line, so this is harmless for them. */
    {
        int seen[8] = {0};
        for (int i = nmoves - 1; i >= 0; i--) {
            uint16_t r = moves[i].reg, v = moves[i].val;
            int slot = -1;
            if      (r == 0x092) slot = 0;  /* DDFSTRT */
            else if (r == 0x094) slot = 1;  /* DDFSTOP */
            else if (r == 0x100) slot = 2;  /* BPLCON0 */
            else if (r == 0x102) slot = 3;  /* BPLCON1 */
            else if (r == 0x108) slot = 4;  /* BPL1MOD */
            else if (r == 0x10A) slot = 5;  /* BPL2MOD */
            else if (r == 0x08E) slot = 6;  /* DIWSTRT */
            else if (r == 0x090) slot = 7;  /* DIWSTOP */
            if (slot < 0 || seen[slot]) continue;
            seen[slot] = 1;
            switch (slot) {
                case 0: st.ddfstrt = v; break;
                case 1: st.ddfstop = v; break;
                case 2: st.bplcon0 = v; break;
                case 3: st.bplcon1 = v; break;
                case 4: st.bpl1mod = v; break;
                case 5: st.bpl2mod = v; break;
                case 6: st.diwstrt = v; break;
                case 7: st.diwstop = v; break;
            }
        }
    }

    int vstart = (st.diwstrt >> 8) & 0xFF;
    int vstop  = (st.diwstop >> 8) & 0xFF;
    if (vstop <= vstart) vstop += 256;
    int height = vstop - vstart;
    if (height <= 0 || height > 312) height = 256;

    uint8_t *pixels = calloc((size_t)out_width * height * 3, 1);
    if (!pixels) return NULL;

    /* sprite render state (parsed once at the first displayed line) */
    int spr_vs[8], spr_ve[8], spr_hs[8];
    uint32_t spr_data[8];
    int spr_inited = 0;
    for (int s = 0; s < 8; s++) { spr_vs[s] = 1; spr_ve[s] = 0; spr_hs[s] = 0; spr_data[s] = 0; }

    for (int line = 0; line < vstop; line++) {
        for (int i = 0; i < nmoves; i++)
            if (moves[i].wait_line == line)
                apply_move(&st, moves[i].reg, moves[i].val);

        if (line < vstart) continue;       /* outside DIW: no fetch, no advance */

        int out_row = line - vstart;
        uint8_t *row = pixels + (size_t)out_row * out_width * 3;

        /* parse sprite descriptors once, at the first displayed line */
        if (!spr_inited) {
            for (int s = 0; s < 8; s++) {
                uint32_t a = st.sprite_pt[s] & CHIP_MASK;
                if (a && a < CHIP_MASK - 8) {
                    uint16_t pos = ram_r16(a), ctl = ram_r16(a + 2);
                    spr_vs[s] = (pos >> 8) & 0xFF;
                    spr_ve[s] = (ctl >> 8) & 0xFF;
                    /* wrap past bottom only when ve < vs; ve==vs means parked (zero height) */
                    if (spr_ve[s] < spr_vs[s]) spr_ve[s] += 256;
                    if (spr_ve[s] <= spr_vs[s]) { spr_vs[s] = 1; spr_ve[s] = 0; } /* inactive */
                    spr_hs[s] = ((pos & 0xFF) << 1) | (ctl & 1);   /* HSTART low bit is CTL bit0 (bit7 is ATTACH) */
                    spr_data[s] = a + 4;
                    /* sanity: reject bogus height / out-of-range data */
                    int h = spr_ve[s] - spr_vs[s];
                    if (h <= 0 || h > 256 || (spr_data[s] + (uint32_t)h * 4) >= CHIP_MASK) {
                        spr_vs[s] = 1; spr_ve[s] = 0;
                    }
                }
            }
            spr_inited = 1;
        }

        int bpu = (st.bplcon0 >> 12) & 7;
        if (bpu > 0 && bpu <= 6) {
            int bpr = ((st.ddfstop - st.ddfstrt) / 8 + 1) * 2;
            int dx0 = (0x38 - (int)st.ddfstrt) / 8;
            if (dx0 < 0) dx0 = 0;
            /* BPLCON1 fine scroll (per-plane horizontal pixel shift).
             * Even planes use PF1H (bits 0-3), odd planes PF2H (bits 4-7) -- the
             * same parity split as the modulo (UAE: toscr_delay[oddeven]).
             * Silkworm's sub_06a9bc writes BPLCON1=(15-(scroll&0xF))*0x11 to the
             * copper list EVERY frame to smooth-scroll; the coarse pointer only
             * jumps 16px every 16 frames.  So this must be ON to avoid chunky
             * scrolling.  SW_FINE=0 disables, SW_FINE=-1 reverses direction.
             * xs<0 reads the previous (overscan) byte via arithmetic shift --
             * matches the hardware's continuous bitplane fetch at the left edge. */
            static int fine_mode = 99;   /* 99 = not yet initialized */
            if (fine_mode == 99) { const char *e = getenv("SW_FINE"); fine_mode = e ? atoi(e) : 1; }
            int fdel[8];
            for (int p = 0; p < bpu; p++) {
                int d = (p & 1) ? ((st.bplcon1 >> 4) & 0x0f) : (st.bplcon1 & 0x0f);
                fdel[p] = fine_mode * d;
            }
            for (int x = 0; x < out_width; x++) {
                int c = 0;
                for (int p = 0; p < bpu; p++) {
                    int xs = x - fdel[p];
                    int bi = dx0 + (xs >> 3);   /* arithmetic shift handles xs<0 (previous byte) */
                    if (bi >= bpr) continue;
                    int bit = 7 - (xs & 7);
                    uint32_t a = (st.bplpt[p] + bi) & CHIP_MASK;
                    if ((pm_ram[a] >> bit) & 1) c |= 1 << p;
                }
                uint8_t r, g, b;
                color_rgb(st.color[c & 31], &r, &g, &b);
                row[x * 3] = r; row[x * 3 + 1] = g; row[x * 3 + 2] = b;
            }
            for (int p = 0; p < bpu; p++) {
                int16_t m = (p & 1) ? s16(st.bpl2mod) : s16(st.bpl1mod);
                st.bplpt[p] = (st.bplpt[p] + bpr + m) & CHIP_MASK;
            }
        }

        /* sprites overlay the bitplanes */
        if (!spr_off) for (int s = 0; s < 8; s++) {
            if (line < spr_vs[s] || line >= spr_ve[s]) continue;
            int srow = line - spr_vs[s];
            uint32_t ra = (spr_data[s] + (uint32_t)srow * 4) & CHIP_MASK;
            uint16_t w0 = ram_r16(ra), w1 = ram_r16(ra + 2);
            int bx = spr_hs[s] - SPR_X_OFFS;
            for (int i = 0; i < 16; i++) {
                int bit = 15 - i;
                int v = ((w0 >> bit) & 1) | (((w1 >> bit) & 1) << 1);
                if (!v) continue;
                int x = bx + i;
                if (x < 0 || x >= out_width) continue;
                int ci = 16 + (s / 2) * 4 + v;
                uint8_t r, g, b;
                color_rgb(st.color[ci & 31], &r, &g, &b);
                row[x * 3] = r; row[x * 3 + 1] = g; row[x * 3 + 2] = b;
            }
        }
    }

    *out_w = out_width;
    *out_h = height;
    return pixels;
}
