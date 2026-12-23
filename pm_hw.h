/* pm_hw.h — PowerMonger Amiga hardware emulation layer (C port of pm_emu.py).
 *
 * Provides: flat 2MB RAM (via musashi_wrap), custom chip registers at $DFF000,
 * CIA-A/B 8520 timers, autovectored interrupts, PAL beam timing, hook mechanism.
 */
#ifndef PM_HW_H
#define PM_HW_H

#include <stdint.h>
#include <stdbool.h>

/* ---- Musashi register indices (m68k_register_t) ---- */
enum {
    R_D0=0, R_D1, R_D2, R_D3, R_D4, R_D5, R_D6, R_D7,
    R_A0, R_A1, R_A2, R_A3, R_A4, R_A5, R_A6, R_A7,
    R_PC=16, R_SR=17, R_SP=18
};

#define MAGIC_BASE   0x00F00000u
#define FRAME_CYCLES 141876u          /* PAL 50 Hz @ 7.09379 MHz */
#define PM_LINES     312
#define CYCLES_PER_LINE (FRAME_CYCLES / PM_LINES)
#define RAM_SIZE     0x200000u

/* INTREQ/INTENA bits */
enum {
    INT_TBE=0, INT_DSKBLK, INT_SOFT, INT_PORTS, INT_COPER, INT_VERTB, INT_BLIT,
    INT_AUD0, INT_AUD1, INT_AUD2, INT_AUD3, INT_RBF, INT_DSKSYNC, INT_EXTER,
    INT_MASTER=14
};

/* ---- CIA 8520 ---- */
typedef struct {
    uint8_t  pra, prb, ddra, ddrb;
    uint16_t latch[2], timer[2];
    uint8_t  cr[2];
    uint8_t  icr_flags, icr_mask;
    uint8_t  sdr;
    uint32_t e_cycles;
} CIA;

#define CIA_CR_START  0x01
#define CIA_CR_PBON   0x02
#define CIA_CR_OUT    0x04
#define CIA_CR_RUN    0x08
#define CIA_CR_LOAD   0x10
#define CIA_CR_INMODE 0x20
#define CIA_CR_INMODE1 0x40

void cia_reset(CIA *c);
uint8_t cia_read(CIA *c, int reg);
void    cia_write(CIA *c, int reg, uint8_t val);
void    cia_advance(CIA *c, uint32_t cpu_cycles);

/* ---- Display state (shared with renderer) ---- */
typedef struct {
    uint16_t color[32];
    uint32_t bplpt[6];
    uint16_t bplcon0, bplcon1, bplcon2;
    uint16_t diwstrt, diwstop, ddfstrt, ddfstop;
    uint16_t bpl1mod, bpl2mod;
    uint32_t sprite_pt[8];
    uint16_t sprite_pos[8], sprite_ctl[8];
    uint16_t sprite_data[8], sprite_datab[8];
    uint32_t cop1lc, cop2lc;
} PMDisplay;

/* ---- Full machine state ---- */
typedef struct PM {
    /* custom chips */
    uint16_t inten, intreq, dmacon, adkcon;
    PMDisplay disp;
    uint16_t blt[0x20];         /* blitter regs $DFF040-$DFF07E, word-indexed from 0x40 */
    uint32_t audio[0x40/2];     /* paula regs $DFF0A0-$DFF0DF (stub) */

    /* timing */
    uint32_t beam_cycles;
    uint32_t frame;

    /* CIAs */
    CIA ciaa, ciab;

    /* input state */
    uint8_t  mouse_x, mouse_y;  /* JOY0DAT quadrature counters */
    bool     btn_right;

    /* hook mechanism */
    void   (*hook_handler)(struct PM *pm, uint32_t site, uint32_t sp);
    uint32_t hook_site;

    /* key injection queue */
    uint8_t  key_queue[64];
    int      key_qhead, key_qtail;
    int      key_active_delay;   /* <0 = inactive */

    /* mouse target stepping */
    bool     has_mouse_target;
    int      mouse_tx, mouse_ty;
} PM;

extern PM pm;                   /* global machine state */
extern uint8_t *pm_ram;         /* 2MB flat RAM (from musashi_wrap) */

/* ---- memory helpers (big-endian) ---- */
static inline uint8_t  ram_r8(uint32_t a)  { return pm_ram[a]; }
static inline uint16_t ram_r16(uint32_t a) { return (pm_ram[a]<<8)|pm_ram[a+1]; }
static inline uint32_t ram_r32(uint32_t a) {
    return ((uint32_t)pm_ram[a]<<24)|((uint32_t)pm_ram[a+1]<<16)|
           ((uint32_t)pm_ram[a+2]<<8)|pm_ram[a+3];
}
static inline void ram_w8(uint32_t a, uint8_t v)  { pm_ram[a]=v; }
static inline void ram_w16(uint32_t a, uint16_t v){ pm_ram[a]=v>>8; pm_ram[a+1]=v&0xFF; }
static inline void ram_w32(uint32_t a, uint32_t v){
    pm_ram[a]=v>>24; pm_ram[a+1]=(v>>16)&0xFF; pm_ram[a+2]=(v>>8)&0xFF; pm_ram[a+3]=v&0xFF;
}

/* ---- lifecycle ---- */
void pm_init(void);              /* wrap_init + zero state + set hw callbacks */
void pm_load_image(const char *path, uint32_t base);
void pm_boot(uint32_t entry, uint32_t stack);
void pm_install_hook(uint32_t site, void (*handler)(PM*, uint32_t, uint32_t));

/* ---- register access ---- */
uint32_t pm_get_reg(int r);
void     pm_set_reg(int r, uint32_t v);

/* ---- frame driving ---- */
void pm_run_frames(int nframes);
void pm_step_slice(uint32_t cycles);   /* one slice: execute + advance + irqs + hooks */

/* ---- interrupt update ---- */
void pm_update_irq(void);

/* ---- input ---- */
void pm_mouse_down(int button);   /* 0=left, 1=right */
void pm_mouse_up(int button);
void pm_set_mouse_target(int x, int y);
void pm_sync_mouse_target(void);  /* absolute SDL input, before the next VBI */
void pm_step_mouse(void);         /* called at frame boundary */
void pm_inject_key(uint8_t code, int gap_cycles);

/* digital joystick (Silkworm uses a digital stick, not a mouse).
 * Direction buttons are presented to the game through the Amiga's cross-wired
 * quadrature counters (see pm_hw.c joy_recompute). */
enum { PM_JOY_LEFT = 0, PM_JOY_RIGHT = 1, PM_JOY_UP = 2, PM_JOY_DOWN = 3 };
void pm_joy_dir(int dir, int pressed);
void pm_joy_set(int left, int right, int up, int down);
void pm_joy_hold(int dx, int dy);   /* dx>0=right, dx<0=left, dy>0=down, dy<0=up */
void pm_joy_release(void);
void pm_inject_keypress(uint8_t raw, int gap_cycles);
void pm_type_text(const char *text, int gap_cycles);
int  pm_raw_for_char(char ch);

/* ---- save states ---- */
int pm_save_state(const char *path);
int pm_load_state(const char *path);

/* ---- blitter self-test (returns 0 if all pass) ---- */
int pm_blt_selftest(void);

#endif /* PM_HW_H */
