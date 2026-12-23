/* pm_audio.c — pragmatic Paula (4-channel) audio for the Silkworm SDL port.
 *
 * The game drives Paula in DMA mode: it writes AUDxLC (32-bit buffer pointer),
 * AUDxLEN (length in words), AUDxPER (period) and AUDxVOL (volume) and re-writes
 * them frequently from its sound player. We read those registers (stored in
 * pm.audio[] by the custom-chip write path) once per frame, restart a channel
 * when its buffer (LC/LEN) changes, loop the buffer on expiry, and mix the four
 * channels to stereo (ch0/ch3 = left, ch1/ch2 = right, per Amiga convention).
 *
 * This is intentionally decoupled from the CPU/render path: it only READS
 * pm.audio[] and chip RAM, so it cannot perturb emulation timing.
 */
#include "pm_hw.h"
#include "pm_audio.h"
#include <string.h>

#define PAULA_CLOCK 3546895.0   /* PAL Paula clock (Hz) = CPU 7.09379MHz / 2 */
#define CHIP_MASK   0x7FFFFu    /* 512 KB chip RAM */

typedef struct {
    uint32_t base;   /* buffer start (chip RAM byte address) */
    uint32_t bytes;  /* buffer length in bytes (AUDxLEN * 2) */
    uint32_t pos;    /* playback byte position within buffer */
    double   frac;   /* resample phase, in channel samples */
    int      playing;
} PaulaCh;

static PaulaCh pch[4];
static int g_peak = 0;

/* Paula register layout in pm.audio[] (word-indexed from $DFF0A0, 8 words/channel):
 *   +0 AUDxLCH  +1 AUDxLCL  +2 AUDxLEN  +3 AUDxPER  +4 AUDxVOL  +5 AUDxDAT */
static uint32_t ch_lc(int c)  { return (((uint32_t)pm.audio[c*8+0]) << 16) | pm.audio[c*8+1]; }
static uint16_t ch_len(int c) { return pm.audio[c*8+2]; }
static uint16_t ch_per(int c) { return pm.audio[c*8+3]; }
static uint16_t ch_vol(int c) { return pm.audio[c*8+4] & 0x7F; }

void paula_reset(void)      { memset(pch, 0, sizeof pch); g_peak = 0; }
void paula_reset_peak(void) { g_peak = 0; }
int  paula_peak(void)       { return g_peak; }

void paula_gen_frame(int16_t *out, int nframes, int out_rate)
{
    /* Restart detection (once per frame): a channel restarts when the game
     * points it at a new buffer (AUDxLC or AUDxLEN changed). */
    for (int c = 0; c < 4; c++) {
        uint32_t lc    = ch_lc(c) & CHIP_MASK;
        uint32_t bytes = (uint32_t)ch_len(c) * 2;
        if (lc != pch[c].base || bytes != pch[c].bytes) {
            pch[c].base = lc; pch[c].bytes = bytes;
            pch[c].pos = 0; pch[c].frac = 0.0;
            pch[c].playing = (bytes > 0);
        }
    }

    for (int i = 0; i < nframes; i++) {
        int mixl = 0, mixr = 0;
        for (int c = 0; c < 4; c++) {
            PaulaCh *p = &pch[c];
            uint16_t per = ch_per(c);
            uint16_t vol = ch_vol(c);
            int s = 0;
            if (p->playing && p->bytes > 0 && per > 0 && vol > 0) {
                int8_t smp = (int8_t)ram_r8((p->base + p->pos) & CHIP_MASK);
                s = (smp * (int)vol) / 64;              /* signed 8-bit * volume */
                /* advance at the channel's native rate: PAULA_CLOCK/per Hz */
                double step = (PAULA_CLOCK / (double)per) / (double)out_rate;
                p->frac += step;
                while (p->frac >= 1.0) {
                    p->frac -= 1.0;
                    p->pos++;
                    if (p->pos >= p->bytes) p->pos = 0;  /* loop buffer */
                }
            }
            if (c == 0 || c == 3) mixl += s; else mixr += s;
        }
        /* headroom: up to 2 channels per side, so scale by 1/2 to avoid clipping */
        mixl /= 2; mixr /= 2;
        if (mixl >  127) mixl =  127;
        if (mixl < -128) mixl = -128;
        if (mixr >  127) mixr =  127;
        if (mixr < -128) mixr = -128;
        int al = mixl << 8, ar = mixr << 8;
        if (al < 0) al = -al;
        if (ar < 0) ar = -ar;
        if (al > g_peak) g_peak = al;
        if (ar > g_peak) g_peak = ar;
        out[i*2]     = (int16_t)(mixl << 8);
        out[i*2 + 1] = (int16_t)(mixr << 8);
    }
}
