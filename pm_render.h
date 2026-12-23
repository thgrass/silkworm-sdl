/* pm_render.h — copper list interpreter + bitplane/sprite renderer. */
#ifndef PM_RENDER_H
#define PM_RENDER_H

#include <stdint.h>
#include "pm_hw.h"

/* Render one frame from the copper list at disp->cop1lc into an RGB buffer.
 * Returns malloc'd buffer (caller frees), sets out_w and out_h.
 * out_width is the horizontal resolution (320 for lores). */
uint8_t *pm_render_frame(PMDisplay *disp, int out_width, int *out_w, int *out_h);

#endif
