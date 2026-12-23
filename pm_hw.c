/* pm_hw.c — PowerMonger Amiga hardware emulation (C port of pm_emu.py). */
#include "pm_hw.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- musashi_wrap interface (compiled in from ../emu/musashi_wrap.c) ---- */
extern void     wrap_init(void);
extern int      wrap_execute(int cycles);
extern void     wrap_set_irq(unsigned int level);
extern uint32_t wrap_get_reg(int reg);
extern void     wrap_set_reg(int reg, uint32_t v);
extern uint8_t *wrap_ram(void);
extern uint8_t *wrap_bogo(void);
extern void     wrap_load(uint32_t addr, const uint8_t *data, uint32_t len);
extern void     wrap_set_hw(unsigned int (*rd)(uint32_t,int),
                            void (*wr)(uint32_t,uint32_t,int), uint32_t base);

PM pm;
uint8_t *pm_ram;

/* which joystick port(s) the host drives: SW_PORT=0 (port0), 1 (port1), 2 (both). Default 0. */
static int g_port = -1;
static int port_sel(void){ if(g_port<0){ const char*e=getenv("SW_PORT"); g_port=e?atoi(e):1; } return g_port; }
static uint32_t joy_word(void){ return ((pm.mouse_y & 0xFF) << 8) | (pm.mouse_x & 0xFF); }

/* BIT_LEVEL: INTREQ bit -> interrupt level */
static const int BIT_LEVEL[14] = {1,1,1,2,3,3,3,4,4,4,4,5,6,6};

/* ================= CIA 8520 ================= */

void cia_reset(CIA *c) { memset(c, 0, sizeof(*c)); c->pra = 0xFF; c->prb = 0xFF; }

static void cia_timer_tick(CIA *c, int n, uint32_t e_cycles)
{
    uint8_t cr = c->cr[n];
    if (!(cr & CIA_CR_START)) return;
    if (cr & (CIA_CR_INMODE | CIA_CR_INMODE1)) return;  /* external modes: not emulated */
    int32_t t = (int32_t)c->timer[n] - (int32_t)e_cycles;
    while (t <= 0) {
        c->icr_flags |= (1 << n);
        if (cr & CIA_CR_RUN) {              /* one-shot: stop */
            c->cr[n] &= ~CIA_CR_START;
            c->timer[n] = c->latch[n];
            t = 1 << 30;
            break;
        } else {                            /* continuous: reload */
            t += c->latch[n] + 1;
        }
    }
    if (t < (1 << 30)) c->timer[n] = (uint16_t)t;
}

void cia_advance(CIA *c, uint32_t cpu_cycles)
{
    c->e_cycles += cpu_cycles;
    uint32_t e = c->e_cycles / 10;
    c->e_cycles -= e * 10;
    if (e) { cia_timer_tick(c, 0, e); cia_timer_tick(c, 1, e); }
}

uint8_t cia_read(CIA *c, int reg)
{
    switch (reg) {
    case 0x0: return c->pra;
    case 0x1: return c->prb;
    case 0x2: return c->ddra;
    case 0x3: return c->ddrb;
    case 0x4: return c->timer[0] & 0xFF;
    case 0x6: return c->timer[1] & 0xFF;
    case 0x5: return (c->timer[0] >> 8) & 0xFF;
    case 0x7: return (c->timer[1] >> 8) & 0xFF;
    case 0xC: return c->sdr;
    case 0xD: {                          /* ICR read: returns flags, then clears */
        uint8_t v = c->icr_flags & 0x1F;
        if (v) v |= 0x80;
        c->icr_flags = 0;
        return v;
    }
    case 0xE: return c->cr[0];
    case 0xF: return c->cr[1];
    }
    return 0;
}

void cia_write(CIA *c, int reg, uint8_t val)
{
    switch (reg) {
    case 0x0: c->pra = val; break;
    case 0x1: c->prb = val; break;
    case 0x2: c->ddra = val; break;
    case 0x3: c->ddrb = val; break;
    case 0x4: c->latch[0] = (c->latch[0] & 0xFF00) | val; break;
    case 0x6: c->latch[1] = (c->latch[1] & 0xFF00) | val; break;
    case 0x5: case 0x7: {                 /* latch HI — 8520 quirk: loads (and starts) timer */
        int n = (reg == 0x5) ? 0 : 1;
        c->latch[n] = (c->latch[n] & 0x00FF) | ((uint16_t)val << 8);
        uint8_t cr = c->cr[n];
        if (cr & CIA_CR_RUN) {           /* one-shot: load and start */
            c->timer[n] = c->latch[n];
            c->cr[n] |= CIA_CR_START;
        } else if (!(cr & CIA_CR_START)) { /* continuous, not running: load */
            c->timer[n] = c->latch[n];
        }
        break;
    }
    case 0xC: c->sdr = val; break;
    case 0xD:                              /* ICR write: set/clear mask only */
        if (val & 0x80) c->icr_mask |= val & 0x1F;
        else            c->icr_mask &= ~(val & 0x1F);
        break;
    case 0xE: case 0xF: {                  /* CRA/CRB */
        int n = reg - 0xE;
        uint8_t old = c->cr[n];
        if (val & CIA_CR_LOAD) { val &= ~CIA_CR_LOAD; c->timer[n] = c->latch[n]; }
        c->cr[n] = val;
        if ((val & CIA_CR_START) && !(old & CIA_CR_START)) {
            if (c->timer[n] == 0) c->timer[n] = c->latch[n];
        }
        break;
    }
    }
}

/* ================= custom chips ================= */

static void beam(uint32_t *line, uint32_t *hpos)
{
    uint32_t l = pm.beam_cycles / CYCLES_PER_LINE;
    if (l >= PM_LINES) l = PM_LINES - 1;
    *line = l;
    *hpos = ((pm.beam_cycles % CYCLES_PER_LINE) * 228) / CYCLES_PER_LINE;
}

static uint32_t custom_read(uint32_t a, int size)
{
    PMDisplay *d = &pm.disp;
    switch (a) {
    case 0xDFF002: return pm.dmacon & 0x1FF;                    /* DMACONR */
    case 0xDFF004: {                                            /* VPOSR */
        uint32_t vpos, hpos; beam(&vpos, &hpos);
        uint32_t vposr = ((vpos >> 8) & 1) | ((pm.frame & 1) ? 0x8000 : 0);
        if (size == 4) {
            uint32_t vhposr = ((vpos & 0xFF) << 8) | (hpos & 0xFF);
            return (vposr << 16) | vhposr;
        }
        return vposr;
    }
    case 0xDFF006: {                                            /* VHPOSR */
        uint32_t vpos, hpos; beam(&vpos, &hpos);
        return ((vpos & 0xFF) << 8) | (hpos & 0xFF);
    }
    case 0xDFF00A: { int p=port_sel(); return (p==0||p==2)?joy_word():0; }  /* JOY0DAT */
    case 0xDFF00C: { int p=port_sel(); return (p==1||p==2)?joy_word():0; }  /* JOY1DAT */
    case 0xDFF016: {                                            /* POTGOR */
        uint32_t v = 0xFF00;
        if (pm.btn_right) v &= ~0x0400;
        return v;
    }
    case 0xDFF01E: return pm.intreq & pm.inten & 0x7FFF;        /* INTREQR */
    case 0xDFF01C: return pm.inten;                             /* INTENA read */
    default:
        if (a >= 0xDFF180 && a <= 0xDFF1BE)
            return d->color[(a - 0xDFF180) / 2];
        return 0;
    }
}

/* ================= blitter ================= */
#define BLT_CHIP_MASK 0xFFFFFu   /* blitter accesses chip RAM (1 MiB) */

/* Execute one blit. Called when BLTSIZE ($DFF058) is written.
 * Implements channel enables, minterm logic, A/B funnel shifts, AFWM/ALWM
 * masks, per-channel modulos and ascending/descending modes. */
static void blit_execute(void)
{
    uint16_t *R = pm.blt;
#define BR(off) R[((off) - 0x40) >> 1]
    uint16_t con0 = BR(0x40), con1 = BR(0x42);
    uint16_t afwm = BR(0x44), alwm = BR(0x46);
    uint32_t cpt = ((uint32_t)BR(0x48) << 16) | BR(0x4A);
    uint32_t bpt = ((uint32_t)BR(0x4C) << 16) | BR(0x4E);
    uint32_t apt = ((uint32_t)BR(0x50) << 16) | BR(0x52);
    uint32_t dpt = ((uint32_t)BR(0x54) << 16) | BR(0x56);
    uint16_t bsz = BR(0x58);
    int height = (bsz >> 6) & 0x3FF;
    int width  = bsz & 0x3F;               /* in words */
    if (!height || !width) return;
    int16_t cmod = (int16_t)BR(0x60), bmod = (int16_t)BR(0x62);
    int16_t amod = (int16_t)BR(0x64), dmod = (int16_t)BR(0x66);
    int ash = (con0 >> 12) & 0xF, bsh = (con1 >> 12) & 0xF;
    int usea = (con0 >> 11) & 1, useb = (con0 >> 10) & 1;
    int usec = (con0 >> 9) & 1,  used = (con0 >> 8) & 1;
    int minterm = con0 & 0xFF;
    int dec  = (con1 >> 1) & 1;            /* descending */
    int line = con1 & 1;                   /* line-draw mode */
    if (line) return;                      /* line draw not implemented */
    int step = dec ? -2 : 2;
    static int rowreset = -1;
    if (rowreset < 0) rowreset = getenv("BLT_ROWRESET") ? 1 : 0;
    uint16_t a_prev = 0, b_prev = 0;
    for (int y = 0; y < height; y++) {
        if (rowreset) { a_prev = 0; b_prev = 0; }
        for (int x = 0; x < width; x++) {
            uint16_t a = 0, b = 0, c = 0;
            if (usea) { uint16_t w = ram_r16(apt & BLT_CHIP_MASK);
                /* AFWM/ALWM mask the RAW A word BEFORE the funnel shift (real hw/UAE);
                 * the MASKED word is what the shifter carries into the next word/row. */
                if (x == 0) w &= afwm;
                if (x == width - 1) w &= alwm;
                a = ash ? (uint16_t)(((uint32_t)w >> ash) | (((uint32_t)a_prev << (16 - ash)) & 0xFFFF)) : w;
                a_prev = w; }
            if (useb) { uint16_t w = ram_r16(bpt & BLT_CHIP_MASK);
                b = bsh ? (uint16_t)(((uint32_t)w >> bsh) | (((uint32_t)b_prev << (16 - bsh)) & 0xFFFF)) : w;
                b_prev = w; }
            if (usec) c = ram_r16(cpt & BLT_CHIP_MASK);
            if (used) {
                uint16_t d = 0;
                for (int bit = 0; bit < 16; bit++) {
                    int idx = (((a >> bit) & 1) << 2) | (((b >> bit) & 1) << 1) | ((c >> bit) & 1);
                    if ((minterm >> idx) & 1) d |= (uint16_t)(1u << bit);
                }
                ram_w16(dpt & BLT_CHIP_MASK, d);
            }
            apt += step; bpt += step; cpt += step; dpt += step;
        }
        apt += dec ? -amod : amod; bpt += dec ? -bmod : bmod;
        cpt += dec ? -cmod : cmod; dpt += dec ? -dmod : dmod;
    }
    BR(0x48) = (uint16_t)(cpt >> 16); BR(0x4A) = (uint16_t)cpt;
    BR(0x4C) = (uint16_t)(bpt >> 16); BR(0x4E) = (uint16_t)bpt;
    BR(0x50) = (uint16_t)(apt >> 16); BR(0x52) = (uint16_t)apt;
    BR(0x54) = (uint16_t)(dpt >> 16); BR(0x56) = (uint16_t)dpt;
#undef BR
}

/* Blitter self-test: known inputs -> known outputs. Returns 0 if all pass. */
int pm_blt_selftest(void)
{
    int fails = 0;
    #define SR(off) pm.blt[((off) - 0x40) >> 1]
    /* ---- Test 1: D = A copy, 2 rows x 2 words, no modulo ---- */
    memset(pm.blt, 0, sizeof pm.blt);
    ram_w16(0x1000,0x1111); ram_w16(0x1002,0x2222); ram_w16(0x1004,0x3333); ram_w16(0x1006,0x4444);
    ram_w16(0x2000,0); ram_w16(0x2002,0); ram_w16(0x2004,0); ram_w16(0x2006,0);
    SR(0x40)=0x09F0;                 /* USEA|USED, minterm 0xF0 (D=A) */
    SR(0x44)=0xFFFF; SR(0x46)=0xFFFF;
    SR(0x50)=0; SR(0x52)=0x1000;     /* BLTAPT */
    SR(0x54)=0; SR(0x56)=0x2000;     /* BLTDPT */
    SR(0x58)=(2<<6)|2;               /* height=2, width=2 words */
    blit_execute();
    int t1 = ram_r16(0x2000)==0x1111 && ram_r16(0x2002)==0x2222 &&
             ram_r16(0x2004)==0x3333 && ram_r16(0x2006)==0x4444;
    printf("test1 D=A copy 2x2:        %s\n", t1?"PASS":"FAIL"); if(!t1)fails++;

    /* ---- Test 2: D = A AND B, 1 row x 1 word ---- */
    memset(pm.blt, 0, sizeof pm.blt);
    ram_w16(0x1000,0xF0F0); ram_w16(0x1100,0xFF00); ram_w16(0x2000,0);
    SR(0x40)=0x0FC0;                 /* USEA|USEB|USED, minterm 0xC0 (D=A&B) */
    SR(0x44)=0xFFFF; SR(0x46)=0xFFFF;
    SR(0x50)=0; SR(0x52)=0x1000;     /* A */
    SR(0x4C)=0; SR(0x4E)=0x1100;     /* B */
    SR(0x54)=0; SR(0x56)=0x2000;     /* D */
    SR(0x58)=(1<<6)|1;
    blit_execute();
    int t2 = ram_r16(0x2000)==(0xF0F0 & 0xFF00);
    printf("test2 D=A&B (expect %04x): %s (got %04x)\n", 0xF0F0&0xFF00, t2?"PASS":"FAIL", ram_r16(0x2000));
    if(!t2)fails++;

    /* ---- Test 3: D=A copy with D modulo (rows land 0x10 apart) ---- */
    memset(pm.blt, 0, sizeof pm.blt);
    ram_w16(0x1000,0xAAAA); ram_w16(0x1002,0xBBBB);   /* src row0 (2 words) */
    ram_w16(0x1004,0xCCCC); ram_w16(0x1006,0xDDDD);   /* src row1 */
    for (int i=0;i<8;i++) ram_w16(0x2000+i*2,0);
    SR(0x40)=0x09F0; SR(0x44)=0xFFFF; SR(0x46)=0xFFFF;
    SR(0x50)=0; SR(0x52)=0x1000;
    SR(0x54)=0; SR(0x56)=0x2000;
    SR(0x64)=0;                       /* AMOD=0 (src rows contiguous) */
    SR(0x66)=0x000C;                  /* DMOD=12: after 2 words(4B) row advances 4+12=16 */
    SR(0x58)=(2<<6)|2;
    blit_execute();
    int t3 = ram_r16(0x2000)==0xAAAA && ram_r16(0x2002)==0xBBBB &&
             ram_r16(0x2010)==0xCCCC && ram_r16(0x2012)==0xDDDD;
    printf("test3 D=A with DMOD=12:    %s (row1 @%04x=%04x)\n", t3?"PASS":"FAIL", 0x2010, ram_r16(0x2010));
    if(!t3)fails++;

    /* ---- Test 4: D = NOT A (minterm 0x0F), 1 word ---- */
    memset(pm.blt, 0, sizeof pm.blt);
    ram_w16(0x1000,0x0FF0); ram_w16(0x2000,0);
    SR(0x40)=0x090F;                 /* USEA|USED, minterm 0x0F (D=~A) */
    SR(0x44)=0xFFFF; SR(0x46)=0xFFFF;
    SR(0x50)=0; SR(0x52)=0x1000; SR(0x54)=0; SR(0x56)=0x2000;
    SR(0x58)=(1<<6)|1;
    blit_execute();
    int t4 = ram_r16(0x2000)==(uint16_t)~0x0FF0;
    printf("test4 D=~A (expect %04x):  %s (got %04x)\n", (uint16_t)~0x0FF0, t4?"PASS":"FAIL", ram_r16(0x2000));
    if(!t4)fails++;

    /* ---- Test 5: A funnel-shift right by 4 (ASH=4), D=A, 1 row x 2 words ---- */
    memset(pm.blt, 0, sizeof pm.blt);
    ram_w16(0x1000,0x1234); ram_w16(0x1002,0x5678);
    ram_w16(0x2000,0); ram_w16(0x2002,0);
    SR(0x40)=0x49F0;                 /* ASH=4 (bits15-12=4), USEA|USED, minterm 0xF0 */
    SR(0x44)=0xFFFF; SR(0x46)=0xFFFF;
    SR(0x50)=0; SR(0x52)=0x1000; SR(0x54)=0; SR(0x56)=0x2000;
    SR(0x58)=(1<<6)|2;
    blit_execute();
    /* expected: w0 = 0x1234>>4 = 0x0123 ; w1 = (0x5678>>4)|(0x1234<<12) = 0x0567|0x4000 = 0x4567 */
    int t5 = ram_r16(0x2000)==0x0123 && ram_r16(0x2002)==0x4567;
    printf("test5 ASH=4 shift:         %s (got %04x %04x, want 0123 4567)\n",
           t5?"PASS":"FAIL", ram_r16(0x2000), ram_r16(0x2002));
    if(!t5)fails++;

    /* ---- Test 6: cookie-cut minterm 0xCA: D=(A&B)|(~A&C) ---- */
    memset(pm.blt, 0, sizeof pm.blt);
    ram_w16(0x1000,0xF0F0);          /* A */
    ram_w16(0x1100,0xFF00);          /* B (mask) */
    ram_w16(0x1200,0x0F0F);          /* C (background) */
    ram_w16(0x2000,0);
    SR(0x40)=0x0FCA;                 /* USEA|USEB|USEC|USED, minterm 0xCA */
    SR(0x44)=0xFFFF; SR(0x46)=0xFFFF;
    SR(0x50)=0; SR(0x52)=0x1000;     /* A */
    SR(0x4C)=0; SR(0x4E)=0x1100;     /* B */
    SR(0x48)=0; SR(0x4A)=0x1200;     /* C */
    SR(0x54)=0; SR(0x56)=0x2000;     /* D */
    SR(0x58)=(1<<6)|1;
    blit_execute();
    /* expected D = (0xF0F0&0xFF00)|(~0xF0F0 & 0x0F0F) = 0xF000 | 0x0F0F = 0xFF0F */
    int t6 = ram_r16(0x2000)==0xFF0F;
    printf("test6 cookie-cut 0xCA:     %s (got %04x, want ff0f)\n", t6?"PASS":"FAIL", ram_r16(0x2000));
    if(!t6)fails++;

    printf("blitter self-test: %s (%d failures)\n", fails?"FAIL":"ALL PASS", fails);
    #undef SR
    return fails;
}

static void custom_write(uint32_t a, uint32_t val, int size)
{
    PMDisplay *d = &pm.disp;
    switch (a) {
    case 0xDFF09A:                                              /* INTENA */
        if (val & 0x8000) pm.inten |= val & 0x7FFF;
        else              pm.inten &= ~(val & 0x7FFF);
        pm.inten &= 0x7FFF;
        break;
    case 0xDFF09C:                                              /* INTREQ */
        if (val & 0x8000) pm.intreq |= val & 0x7FFF;
        else              pm.intreq &= ~(val & 0x7FFF);
        pm.intreq &= 0x7FFF;
        break;
    case 0xDFF096:                                              /* DMACON */
        if (val & 0x8000) pm.dmacon |= val & 0x1FF;
        else              pm.dmacon &= ~(val & 0x1FF);
        break;
    case 0xDFF09E: pm.adkcon = val; break;
    case 0xDFF080:                                              /* COP1LC */
        if (size == 4) d->cop1lc = val;
        else d->cop1lc = (d->cop1lc & 0xFFFF0000) | (val & 0xFFFF);
        break;
    case 0xDFF082:
        d->cop1lc = (d->cop1lc & 0xFFFF0000) | (val & 0xFFFF);
        break;
    case 0xDFF084: d->cop2lc = val; break;
    case 0xDFF086: d->cop2lc = (d->cop2lc & 0xFFFF0000) | (val & 0xFFFF); break;
    case 0xDFF08E: d->diwstrt = val; break;
    case 0xDFF090: d->diwstop = val; break;
    case 0xDFF092: d->ddfstrt = val; break;
    case 0xDFF094: d->ddfstop = val; break;
    case 0xDFF100: d->bplcon0 = val; break;
    case 0xDFF102: d->bplcon1 = val; break;
    case 0xDFF104: d->bplcon2 = val; break;
    case 0xDFF108: d->bpl1mod = val; break;
    case 0xDFF10A: d->bpl2mod = val; break;
    default:
        if (a >= 0xDFF0E0 && a <= 0xDFF0F6) {                   /* BPLxPT */
            int idx = (a - 0xDFF0E0) / 4;
            if ((a - 0xDFF0E0) % 4 == 0)
                d->bplpt[idx] = (d->bplpt[idx] & 0xFFFF) | (val << 16);
            else
                d->bplpt[idx] = (d->bplpt[idx] & 0xFFFF0000) | (val & 0xFFFF);
        } else if (a >= 0xDFF120 && a <= 0xDFF13E) {            /* SPRxPT */
            int idx = (a - 0xDFF120) / 4;
            if ((a - 0xDFF120) % 4 == 0)
                d->sprite_pt[idx] = (d->sprite_pt[idx] & 0xFFFF) | (val << 16);
            else
                d->sprite_pt[idx] = (d->sprite_pt[idx] & 0xFFFF0000) | (val & 0xFFFF);
        } else if (a >= 0xDFF140 && a <= 0xDFF17E) {            /* SPRxPOS/CTL/DATA */
            int idx = (a - 0xDFF140) / 8;
            int off = (a - 0xDFF140) % 8;
            if (off == 0)      d->sprite_pos[idx] = val;
            else if (off == 2) d->sprite_ctl[idx] = val;
            else if (off == 4) d->sprite_data[idx] = val;
            else if (off == 6) d->sprite_datab[idx] = val;
        } else if (a >= 0xDFF180 && a <= 0xDFF1BE) {            /* COLOR */
            d->color[(a - 0xDFF180) / 2] = val & 0xFFF;
        } else if (a >= 0xDFF040 && a <= 0xDFF07E) {            /* blitter */
            int w = (a - 0xDFF040) >> 1;
            if (size == 4) {                  /* 32-bit: high word at a, low at a+2 */
                pm.blt[w] = (uint16_t)(val >> 16);
                if (w + 1 < 0x20) pm.blt[w + 1] = (uint16_t)val;
            } else {
                pm.blt[w] = (uint16_t)val;
            }
            { static int trace = -1;
              if (trace < 0) trace = getenv("BLT_TRACE") ? 1 : 0;
              if (trace) printf("BLT %03x = %04x (sz%d)\n", a - 0xDFF000, val & 0xFFFF, size); }
            if ((a & ~1u) == 0xDFF058) {          /* BLTSIZE write triggers */
                static int blt_off = -1;
                if (blt_off < 0) blt_off = getenv("BLT_OFF") ? 1 : 0;
                if (!blt_off) blit_execute();
            }
        } else if (a >= 0xDFF0A0 && a <= 0xDFF0DF) {            /* paula */
            int w = (a - 0xDFF0A0) >> 1;
            if (size == 4) { pm.audio[w] = (uint16_t)(val >> 16); if (w + 1 < 32) pm.audio[w + 1] = (uint16_t)val; }
            else pm.audio[w] = (uint16_t)val;
            { static int tr = -1; if (tr < 0) tr = getenv("AUDIO_TRACE") ? 1 : 0;
              if (tr) printf("AUD %03x = %04x (sz%d)\n", a - 0xDFF000, val & 0xFFFF, size); }
        }
        break;
    }
}

/* ================= hardware read/write callbacks ================= */

static uint32_t hw_read(uint32_t a, int size)
{
    if (a >= 0xDFF000 && a < 0xDFF200) {
        /* big-endian byte lanes: even addr = high byte of the word, odd = low */
        if (size == 1) {
            uint32_t w = custom_read(a & ~1u, 2);
            return (a & 1u) ? (w & 0xFFu) : ((w >> 8) & 0xFFu);
        }
        return custom_read(a, size);
    }
    if (a >= 0xBFD000 && a < 0xBFF000) {
        CIA *c = (a < 0xBFE000) ? &pm.ciab : &pm.ciaa;
        int reg = (a & 0xF00) >> 8;
        return cia_read(c, reg);
    }
    if (a >= MAGIC_BASE && a < MAGIC_BASE + 0x1000) {
        /* magic page: reads return a self-JMP so the CPU spins until serviced */
        static const uint16_t jmp_words[3] = {
            0x4EF9, (MAGIC_BASE >> 16) & 0xFFFF, MAGIC_BASE & 0xFFFF
        };
        if (size == 2) return jmp_words[((a - MAGIC_BASE) % 6) / 2];
        uint32_t v = 0;
        for (int k = 0; k < size / 2; k++)
            v = (v << 16) | jmp_words[(((a - MAGIC_BASE) + 2*k) % 6) / 2];
        return v;
    }
    return 0;
}

static void hw_write(uint32_t a, uint32_t val, int size)
{
    if (a >= 0xDFF000 && a < 0xDFF200) {
        if (size == 1) {                   /* read-modify-write the word lane */
            uint32_t w = custom_read(a & ~1u, 2);
            if (a & 1u) w = (w & 0xFF00u) | (val & 0xFFu);
            else        w = (w & 0x00FFu) | ((val & 0xFFu) << 8);
            custom_write(a & ~1u, w, 2);
            return;
        }
        custom_write(a, val, size); return;
    }
    if (a >= 0xBFD000 && a < 0xBFF000) {
        CIA *c = (a < 0xBFE000) ? &pm.ciab : &pm.ciaa;
        int reg = (a & 0xF00) >> 8;
        cia_write(c, reg, val & 0xFF);
        if (size >= 2) cia_write(c, reg, (val >> 8) & 0xFF);
        return;
    }
}

/* ================= lifecycle ================= */

void pm_init(void)
{
    memset(&pm, 0, sizeof(pm));
    wrap_init();
    pm_ram = wrap_ram();
    wrap_set_hw(hw_read, hw_write, 0xBF0000);
    cia_reset(&pm.ciaa);
    cia_reset(&pm.ciab);
    pm.key_active_delay = -1;
    pm.key_qhead = pm.key_qtail = 0;
}

void pm_load_image(const char *path, uint32_t base)
{
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", path); exit(1); }
    static uint8_t buf[1 << 20];
    size_t n = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    wrap_load(base, buf, n);
}

void pm_boot(uint32_t entry, uint32_t stack)
{
    ram_w32(0x10, MAGIC_BASE);          /* illegal instruction vector */
    pm_set_reg(R_A7, stack);
    pm_set_reg(R_SR, 0x2000);           /* supervisor, interrupt mask 0 */
    pm_set_reg(R_PC, entry);
}

void pm_install_hook(uint32_t site, void (*handler)(PM*, uint32_t, uint32_t))
{
    ram_w16(site, 0x4AFC);              /* ILLEGAL */
    ram_w32(0x10, MAGIC_BASE);
    pm.hook_site = site;
    pm.hook_handler = handler;
}

uint32_t pm_get_reg(int r) { return wrap_get_reg(r); }
void     pm_set_reg(int r, uint32_t v) { wrap_set_reg(r, v); }

/* ================= interrupts ================= */

void pm_update_irq(void)
{
    uint32_t pending = pm.intreq & pm.inten & 0x7FFF;
    if (!(pm.inten & (1 << INT_MASTER))) pending = 0;
    int level = 0;
    for (int bit = 0; bit < 14; bit++)
        if (pending & (1u << bit))
            if (BIT_LEVEL[bit] > level) level = BIT_LEVEL[bit];
    uint32_t sr = pm_get_reg(R_SR);
    int mask = (sr >> 8) & 7;
    wrap_set_irq(level > mask ? (unsigned)level : 0);
}

/* ================= hooks ================= */

static void service_hooks(void)
{
    if (pm_get_reg(R_PC) != MAGIC_BASE) return;
    uint32_t sp = pm_get_reg(R_A7);
    uint32_t stacked_pc = ram_r32(sp + 2);
    uint32_t site = (stacked_pc == pm.hook_site) ? stacked_pc : (stacked_pc - 2);
    if (site != pm.hook_site || !pm.hook_handler) {
        fprintf(stderr, "hook at magic page, unknown site %#x\n", stacked_pc);
        exit(1);
    }
    pm.hook_handler(&pm, site, sp);
}

/* ================= input ================= */

void pm_mouse_down(int button)
{
    if (button == 0) { int p=port_sel(); uint8_t m=(p==0?0x40:0)|(p==1?0x80:0)|(p==2?0xC0:0); pm.ciaa.pra &= ~m; }
    else             pm.btn_right = true;
}

void pm_mouse_up(int button)
{
    if (button == 0) { int p=port_sel(); uint8_t m=(p==0?0x40:0)|(p==1?0x80:0)|(p==2?0xC0:0); pm.ciaa.pra |= m; }
    else             pm.btn_right = false;
}

/* ---- digital joystick: button state -> cross-wired quadrature JOYDAT ---- */
/* Silkworm is played with a digital joystick.  The Amiga reads direction through
 * two quadrature counters whose low 2 bits encode the buttons in a cross-wired
 * way (UAE inputdevice.cpp joymousecounter):
 *   mouse_x (JOYDAT low byte)  low2 = f(RIGHT, DOWN)
 *   mouse_y (JOYDAT high byte) low2 = f(LEFT, UP)
 * Silkworm's decoder (sub_06afbc) masks JOYDAT with 0x303 (bits 0,1,8,9 only),
 * folds them to a 4-bit index and maps via a table to direction bits
 * (bit0=up, bit1=down, bit2=left, bit3=right, bit7=fire).  So only these four
 * bits matter; we drive them with the exact hardware patterns. */
static int jb_left = 0, jb_right = 0, jb_up = 0, jb_down = 0;   /* 1 = pressed */

static void joy_recompute(void)
{
    /* active-low button levels, as on the hardware pins */
    int left  = jb_left  ? 0 : 1;
    int right = jb_right ? 0 : 1;
    int top   = jb_up    ? 0 : 1;
    int bot   = jb_down  ? 0 : 1;
    int b0 = (bot ^ right) ? 1 : 0;
    int b1 = (right ^ 1)   ? 2 : 0;
    int b8 = (top ^ left)  ? 1 : 0;
    int b9 = (left ^ 1)    ? 2 : 0;
    /* cntx: neutral=0, DOWN=1, RIGHT=3, RIGHT+DOWN=2
     * cnty: neutral=0, UP=1, LEFT=3, LEFT+UP=2 */
    pm.mouse_x = (uint8_t)(b0 | b1);
    pm.mouse_y = (uint8_t)(b8 | b9);
}

void pm_joy_dir(int dir, int pressed)
{
    switch (dir) {
        case PM_JOY_LEFT:  jb_left  = pressed; break;
        case PM_JOY_RIGHT: jb_right = pressed; break;
        case PM_JOY_UP:    jb_up    = pressed; break;
        case PM_JOY_DOWN:  jb_down  = pressed; break;
    }
    joy_recompute();
}

void pm_joy_set(int left, int right, int up, int down)
{
    jb_left = left; jb_right = right; jb_up = up; jb_down = down;
    joy_recompute();
}

void pm_joy_hold(int dx, int dy)
{
    jb_right = dx > 0; jb_left = dx < 0;
    jb_down  = dy > 0; jb_up   = dy < 0;
    joy_recompute();
}

void pm_joy_release(void)
{
    jb_left = jb_right = jb_up = jb_down = 0;
    joy_recompute();
}

void pm_set_mouse_target(int x, int y)
{
    /* x,y are SCREEN coordinates (matching Python set_mouse_target).
     * The accumulator target is 2*x, 2*y (screen = acc/2). */
    pm.has_mouse_target = true;
    pm.mouse_tx = x; pm.mouse_ty = y;
}

void pm_sync_mouse_target(void)
{
    if (!pm.has_mouse_target) return;

    /* SDL supplies an absolute position, while the original VBI integrates
     * quadrature deltas.  Synchronize both sides of that sampling boundary:
     * the accumulators select the requested position and the previous JOY0DAT
     * samples make the next VBI see a zero delta there.  Emitting one large
     * counter delta instead would wrap the 8-bit counters and can move the
     * mouse in the wrong direction.
     *
     * Keep the target until pm_step_mouse() retires it.  Scripted users of
     * pm_set_mouse_target() do not call this function and retain the original
     * capped stepping timing. */
    int x = pm.mouse_tx, y = pm.mouse_ty;
    int max_y = ram_r16(0x1FFE);
    if (x < 0) x = 0; else if (x > 319) x = 319;
    if (y < 0) y = 0; else if (y > max_y / 2) y = max_y / 2;
    pm.mouse_tx = x; pm.mouse_ty = y;
    ram_w16(0x1FFA, (uint16_t)(2 * x));
    ram_w16(0x1FFC, (uint16_t)(2 * y));
    ram_w16(0x1FF6, pm.mouse_x);
    ram_w16(0x1FF8, pm.mouse_y);
}

void pm_step_mouse(void)
{
    if (!pm.has_mouse_target) return;
    int cx = ram_r16(0x1FFA) / 2;   /* current screen pos = acc/2 */
    int cy = ram_r16(0x1FFC) / 2;
    int dx = pm.mouse_tx - cx, dy = pm.mouse_ty - cy;
    if (dx > 32) dx = 32; else if (dx < -32) dx = -32;
    if (dy > 32) dy = 32; else if (dy < -32) dy = -32;
    if (dx == 0 && dy == 0) { pm.has_mouse_target = false; return; }
    /* counter delta = 2 * screen delta */
    pm.mouse_x = (pm.mouse_x + 2 * dx) & 0xFF;
    pm.mouse_y = (pm.mouse_y + 2 * dy) & 0xFF;
}

/* ---- keyboard: two-phase PORTS interrupt handshake ---- */

static void kb_inject_phase0(uint8_t code)
{
    pm.ciaa.sdr = code;
    pm.ciaa.icr_flags |= 0x08;          /* SP flag */
    pm.intreq |= 1 << INT_PORTS;
}

static void kb_inject_phase1(void)
{
    pm.ciaa.icr_flags |= 0x08;
    pm.intreq |= 1 << INT_PORTS;
}

void pm_inject_key(uint8_t code, int gap_cycles)
{
    if ((pm.key_qtail + 1) % 64 == pm.key_qhead) return;  /* full */
    pm.key_queue[pm.key_qtail] = code;
    pm.key_qtail = (pm.key_qtail + 1) % 64;
    /* gap_cycles stored implicitly via key_active_delay on dequeue */
    (void)gap_cycles;
}

/* gap between key phases (default > 1 frame so the game loop sees every code) */
#define KEY_GAP_CYCLES 170000

static void process_key_queue(uint32_t slice_cycles)
{
    if (pm.key_active_delay < 0) {
        if (pm.key_qhead == pm.key_qtail) return;
        uint8_t code = pm.key_queue[pm.key_qhead];
        pm.key_qhead = (pm.key_qhead + 1) % 64;
        kb_inject_phase0(code);
        pm.key_active_delay = KEY_GAP_CYCLES;
        return;
    }
    pm.key_active_delay -= (int)slice_cycles;
    if (pm.key_active_delay <= 0) {
        kb_inject_phase1();
        pm.key_active_delay = -1;
    }
}

#define ASCII_TABLE_ADDR 0x71B4

int pm_raw_for_char(char ch)
{
    for (int i = 0; i < 0x60; i++)
        if (ram_r8(ASCII_TABLE_ADDR + i) == (uint8_t)ch) return i;
    return -1;
}

void pm_inject_keypress(uint8_t raw, int gap_cycles)
{
    uint8_t press   = (~(raw << 1)) & 0xFF;
    uint8_t release = (~(raw << 1)) & 0xFE;
    pm_inject_key(press, gap_cycles);
    pm_inject_key(release, gap_cycles);
}

void pm_type_text(const char *text, int gap_cycles)
{
    for (const char *p = text; *p; p++) {
        int raw = pm_raw_for_char(*p);
        if (raw < 0) { fprintf(stderr, "no raw code for '%c'\n", *p); continue; }
        pm_inject_keypress((uint8_t)raw, gap_cycles);
    }
}

/* ================= frame driving ================= */

void pm_step_slice(uint32_t cycles)
{
    wrap_execute((int)cycles);
    pm.beam_cycles += cycles;
    cia_advance(&pm.ciaa, cycles);
    cia_advance(&pm.ciab, cycles);
    while (pm.beam_cycles >= FRAME_CYCLES) {
        pm.beam_cycles -= FRAME_CYCLES;
        pm.frame++;
        pm.intreq |= 1 << INT_VERTB;
        pm_step_mouse();
    }
    pm_update_irq();
    service_hooks();
    process_key_queue(cycles);
}

void pm_run_frames(int nframes)
{
    uint32_t target = (uint32_t)nframes * FRAME_CYCLES;
    uint32_t total = 0;
    const uint32_t SLICE = 2000;
    while (total < target) {
        pm_step_slice(SLICE);
        total += SLICE;
        uint32_t pc = pm_get_reg(R_PC);
        if (pc >= 0xF00000) {
            fprintf(stderr, "PC escaped: %#x\n", pc);
            exit(1);
        }
    }
}

/* ================= save states =================
 * Full machine snapshot: PM struct (custom chips, CIAs, timing, display,
 * input) + chip RAM (1MB) + slow RAM (512KB) + CPU registers. The ROM is
 * read-only and never changes, so it is not stored. */
#define STATE_MAGIC   0x53575331u   /* 'SWS1' */
#define STATE_VERSION 1u
#define CHIP_SAVE_SIZE 0x100000u
#define BOGO_SAVE_SIZE 0x080000u

/* Musashi m68k_register_t indices to persist (see musashi/m68k.h). */
static const int STATE_REGS[] = {
    0,1,2,3,4,5,6,7,          /* D0-D7 */
    8,9,10,11,12,13,14,15,    /* A0-A7 */
    16,17,18,19,20,           /* PC, SR, SP, USP, ISP */
    27,28,29,30               /* PREF_ADDR, PREF_DATA, PPC, IR */
};
#define N_STATE_REGS ((uint32_t)(sizeof(STATE_REGS)/sizeof(STATE_REGS[0])))

int pm_save_state(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    uint32_t magic = STATE_MAGIC, ver = STATE_VERSION;
    uint32_t pm_size = (uint32_t)sizeof(PM);
    uint32_t chip_size = CHIP_SAVE_SIZE, bogo_size = BOGO_SAVE_SIZE;
    uint32_t nregs = N_STATE_REGS;
    /* function pointers are not portable across runs: store NULL */
    void (*saved_hook)(PM*, uint32_t, uint32_t) = pm.hook_handler;
    pm.hook_handler = NULL;
    fwrite(&magic, 4, 1, f);  fwrite(&ver, 4, 1, f);
    fwrite(&pm_size, 4, 1, f); fwrite(&chip_size, 4, 1, f);
    fwrite(&bogo_size, 4, 1, f); fwrite(&nregs, 4, 1, f);
    fwrite(&pm, pm_size, 1, f);
    pm.hook_handler = saved_hook;
    fwrite(pm_ram, 1, chip_size, f);        /* chip RAM */
    fwrite(wrap_bogo(), 1, bogo_size, f);   /* slow RAM */
    for (uint32_t i = 0; i < nregs; i++) {
        uint32_t idx = (uint32_t)STATE_REGS[i];
        uint32_t val = pm_get_reg(STATE_REGS[i]);
        fwrite(&idx, 4, 1, f); fwrite(&val, 4, 1, f);
    }
    fclose(f);
    return 0;
}

int pm_load_state(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    uint32_t magic, ver, pm_size, chip_size, bogo_size, nregs;
    if (fread(&magic, 4, 1, f) != 1 || magic != STATE_MAGIC) { fclose(f); return -2; }
    if (fread(&ver, 4, 1, f) != 1) { fclose(f); return -2; }
    if (fread(&pm_size, 4, 1, f) != 1 || fread(&chip_size, 4, 1, f) != 1 ||
        fread(&bogo_size, 4, 1, f) != 1 || fread(&nregs, 4, 1, f) != 1) { fclose(f); return -2; }
    if (pm_size != (uint32_t)sizeof(PM) || chip_size != CHIP_SAVE_SIZE ||
        bogo_size != BOGO_SAVE_SIZE || nregs > 64) { fclose(f); return -3; }
    if (fread(&pm, pm_size, 1, f) != 1) { fclose(f); return -2; }
    pm.hook_handler = NULL;                 /* never restore a raw pointer */
    if (fread(pm_ram, 1, chip_size, f) != chip_size) { fclose(f); return -2; }
    if (fread(wrap_bogo(), 1, bogo_size, f) != bogo_size) { fclose(f); return -2; }
    for (uint32_t i = 0; i < nregs; i++) {
        uint32_t idx, val;
        if (fread(&idx, 4, 1, f) != 1 || fread(&val, 4, 1, f) != 1) break;
        if (idx < 32) pm_set_reg((int)idx, val);
    }
    fclose(f);
    pm_update_irq();
    return 0;
}
