/* pm_audio.h — Paula (Amiga 4-channel audio) for the Silkworm SDL port. */
#ifndef PM_AUDIO_H
#define PM_AUDIO_H

#include <stdint.h>

void paula_reset(void);                           /* clear all channel state */
void paula_gen_frame(int16_t *out, int nframes, int out_rate); /* out = interleaved stereo S16 */
int  paula_peak(void);                            /* peak |sample| since reset (debug) */
void paula_reset_peak(void);

#endif /* PM_AUDIO_H */
