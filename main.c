/* main.c — Silkworm emulator front-end (PowerMonger-style).
 * Loads the original game's memory image (chip + slow RAM + Kickstart) and
 * CPU state captured from the running original, then emulates forward on
 * Musashi with the Amiga hardware layer (pm_hw.c) and copper/bitplane renderer.
 *
 * Usage: ./silkworm [frames] [--headless]
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <SDL.h>
#include "pm_hw.h"
#include "pm_render.h"
#include "pm_audio.h"

extern void wrap_load(uint32_t addr, const uint8_t *data, uint32_t len);
extern uint8_t *wrap_bogo(void);
static int g_debug = 0;   /* set from SW_DEBUG env in main(); gates diagnostic prints */

static void load_file(const char *path, uint32_t addr)
{
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", path); return; }
    static uint8_t buf[0x100000];
    size_t n = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    wrap_load(addr, buf, (uint32_t)n);
    if (g_debug) printf("loaded %-55s -> %#08x (%zu bytes)\n", path, addr, n);
}

/* Portable data dir: snapshots live under $SW_DATA (default "data"). */
static const char *g_data_dir = "data";
static void load_data(const char *rel, uint32_t addr)
{
    char path[512];
    if (rel[0] == '/') { load_file(rel, addr); return; }   /* absolute: as-is */
    snprintf(path, sizeof path, "%s/%s", g_data_dir, rel);
    load_file(path, addr);
}
/* Optional file (e.g. Kickstart ROM): silently skip when absent. */
static void load_optional(const char *rel, uint32_t addr)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", g_data_dir, rel);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fclose(f);
    load_file(path, addr);
}

/* ---- save-state profiles ----------------------------------------------
 * Each profile resumes the original game from a captured FS-UAE save state:
 * memory images (CRAM/BRAM) + CPU registers (work/uss_cpu.py) + custom-chip
 * registers (CHIP block, work/uss_chip.py). Once the CPU resumes, the game's
 * own vertical-blank handler re-programs copper/bitplane/palette every frame,
 * so only memory + CPU PC/registers + VBL-interrupt enable are critical. */
struct profile {
    const char *name;
    const char *cram_path, *bram_path;
    uint16_t sr;  uint32_t usp, isp, pc;
    uint32_t D[8], A[7];               /* A0..A6 */
    uint16_t dmacon, intena;
    uint32_t cop1lc, cop2lc;
    uint16_t diwstrt, diwstop, ddfstrt, ddfstop;
};

/* analysis/state3 : "PUSH FIRE" screen -> auto-fire enters active gameplay. */
static const struct profile profile_state3 = {
    .name = "state3",
    .cram_path = "state3/CRAM.bin",
    .bram_path = "state3/BRAM.bin",
    .sr = 0x2004, .usp = 0x00c014ae, .isp = 0x00080000, .pc = 0x00068684,
    .D = {0x0000000f,0x00340035,0x00000016,0x0000ffff,
          0x0000ffff,0x07770fca,0x00000000,0x0777ffff},
    .A = {0x000627b2,0x00024f04,0x00000332,0x00000000,
          0x000002e6,0x00c014b6,0x00008080},
    .dmacon = 0x07cf, .intena = 0x4020,
    .cop1lc = 0x0006c42a, .cop2lc = 0x00000e1c,
    .diwstrt = 0x3c81, .diwstop = 0x04c1, .ddfstrt = 0x0038, .ddfstop = 0x00d0,
};

/* analysis/title : SILKWORM title logo (the game's beginning, like PowerMonger).
 * Display hardware identical to state3 (cop1lc/DIW/DDF/BPLCON0 all match). */
static const struct profile profile_title = {
    .name = "title",
    .cram_path = "title/CRAM.bin",
    .bram_path = "title/BRAM.bin",
    .sr = 0x2004, .usp = 0x00c014ae, .isp = 0x0007fff4, .pc = 0x0006b0ba,
    .D = {0x00000205,0x09df0eee,0x00000027,0x07d009df,
          0x0f900ff0,0x08800444,0x06660999,0x0ccc0fff},
    .A = {0x00067732,0x00008ee4,0x00067ccd,0x0004aad8,
          0x00dff000,0x00c014b6,0x00008080},
    .dmacon = 0x038b, .intena = 0x4020,
    .cop1lc = 0x0006c42a, .cop2lc = 0x0006c256,
    .diwstrt = 0x3c81, .diwstop = 0x04c1, .ddfstrt = 0x0038, .ddfstop = 0x00d0,
};

static const struct profile *g_prof = &profile_title;    /* default: start at the title (the game's beginning) */

static void set_cpu_state(const struct profile *p)
{
    pm_set_reg(R_SR, p->sr);
    pm_set_reg(19 /*USP*/, p->usp);
    pm_set_reg(20 /*ISP*/, p->isp);
    for (int i = 0; i < 8; i++) pm_set_reg(R_D0 + i, p->D[i]);
    for (int i = 0; i < 7; i++) pm_set_reg(R_A0 + i, p->A[i]);
    pm_set_reg(R_PC, p->pc);
}

static void restore_hw_state(const struct profile *p)
{
    pm.dmacon       = p->dmacon;
    pm.inten        = p->intena;
    pm.intreq       = 0x0000;   /* clear pending; game re-asserts */
    pm.disp.cop1lc  = p->cop1lc;
    pm.disp.cop2lc  = p->cop2lc;
    pm.disp.diwstrt = p->diwstrt;
    pm.disp.diwstop = p->diwstop;
    pm.disp.ddfstrt = p->ddfstrt;
    pm.disp.ddfstop = p->ddfstop;
}

static void render_ppm(const char *fn)
{
    int w = 0, h = 0;
    uint8_t *rgb = pm_render_frame(&pm.disp, 320, &w, &h);
    if (rgb && w > 0 && h > 0) {
        FILE *f = fopen(fn, "wb");
        fprintf(f, "P6\n%d %d\n255\n", w, h);
        fwrite(rgb, 1, (size_t)w * h * 3, f);
        fclose(f);
        printf("rendered %dx%d -> %s\n", w, h, fn);
        free(rgb);
    } else {
        printf("render produced nothing (w=%d h=%d)\n", w, h);
    }
}

/* Interactive SDL mode: live 50 Hz PAL rendering + keyboard joystick input. */
static int run_sdl(int argc, char **argv)
{
    /* ---- video options (command line) ---- */
    int scale = 3, fullscreen = 0, filter_linear = 0, scanlines = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--scale") && i + 1 < argc) scale = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--fullscreen")) fullscreen = 1;
        else if (!strcmp(argv[i], "--filter") && i + 1 < argc) filter_linear = !strcmp(argv[++i], "linear");
        else if (!strcmp(argv[i], "--scanlines")) scanlines = 1;
    }
    if (scale < 1) scale = 1;
    if (scale > 8) scale = 8;

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) < 0) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    /* filter: nearest (pixel-perfect) or linear (smoothed) */
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, filter_linear ? "1" : "0");
    Uint32 winflags = SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE;
    if (fullscreen) winflags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
    SDL_Window *win = SDL_CreateWindow("Silkworm (Amiga) - Musashi 68000 + SDL",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 320 * scale, 200 * scale,
        winflags);
    if (!win) { fprintf(stderr, "CreateWindow: %s\n", SDL_GetError()); return 1; }
    /* Software renderer first (most reliable); accelerated as fallback. */
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    if (!ren) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
    if (!ren) { fprintf(stderr, "CreateRenderer failed: %s\n", SDL_GetError()); return 1; }
    /* keep the 320x200 aspect; SDL scales to any window size / fullscreen */
    SDL_RenderSetLogicalSize(ren, 320, 200);
    SDL_RendererInfo ri; SDL_GetRendererInfo(ren, &ri);
    if (g_debug) { printf("renderer: %s\n", ri.name); fflush(stdout); }

    /* ARGB8888 is the most widely supported streaming-texture format. */
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888,
        SDL_TEXTUREACCESS_STREAMING, 320, 200);
    if (!tex) { fprintf(stderr, "CreateTexture(ARGB8888) failed: %s\n", SDL_GetError()); return 1; }
    uint32_t *pix = (uint32_t *)malloc(320 * 200 * 4);
    if (!pix) { fprintf(stderr, "out of memory\n"); return 1; }
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
    printf("SDL window open %dx%d%s. Arrows=move, Space/Ctrl=fire, Esc=quit\n"
           "  F9=save state  F10=load state  F11=fullscreen  F12=scanlines\n",
           320 * scale, 200 * scale, fullscreen ? " (fullscreen)" : "");
    fflush(stdout);
    SDL_SetWindowInputFocus(win);   /* ensure key events reach us */
    SDL_RaiseWindow(win);

    /* ---- Paula audio (optional; the game runs fine without it) ---- */
    SDL_AudioDeviceID adev = 0;
    SDL_AudioSpec have; SDL_zero(have);
    int audio_ok = 0;
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) == 0) {
        SDL_AudioSpec want; SDL_zero(want);
        want.freq = 44100; want.format = AUDIO_S16SYS; want.channels = 2; want.samples = 1024;
        paula_reset();
        adev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
        if (adev && have.format == AUDIO_S16SYS && have.channels == 2) {
            SDL_PauseAudioDevice(adev, 0);
            audio_ok = 1;
            if (g_debug) printf("audio: %d Hz stereo S16\n", have.freq);
        } else {
            if (adev) SDL_CloseAudioDevice(adev);
            adev = 0;
            if (g_debug) printf("audio: unavailable (%s)\n", SDL_GetError());
        }
    }

    int running = 1;
    int k_left = 0, k_right = 0, k_up = 0, k_down = 0;
    int presented = 0;
    uint32_t next_tick = SDL_GetTicks();
    long frame_count = 0;

    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            int down = (e.type == SDL_KEYDOWN);
            if (e.type == SDL_QUIT) running = 0;
            else if (e.type == SDL_KEYDOWN || e.type == SDL_KEYUP) {
                switch (e.key.keysym.sym) {
                case SDLK_ESCAPE: if (down) running = 0; break;
                case SDLK_LEFT:  k_left  = down; break;
                case SDLK_RIGHT: k_right = down; break;
                case SDLK_UP:    k_up    = down; break;
                case SDLK_DOWN:  k_down  = down; break;
                case SDLK_SPACE:
                case SDLK_LCTRL:
                case SDLK_RCTRL:
                case SDLK_LALT:
                    if (down) pm_mouse_down(0); else pm_mouse_up(0);
                    break;
                case SDLK_F9:
                    if (down) { int rc = pm_save_state("silkworm-state.bin");
                        printf(rc == 0 ? "[save state -> silkworm-state.bin]\n" : "[save state FAILED]\n"); fflush(stdout); }
                    break;
                case SDLK_F10:
                    if (down) { int rc = pm_load_state("silkworm-state.bin");
                        printf(rc == 0 ? "[load state <- silkworm-state.bin]\n" : "[load state FAILED]\n"); fflush(stdout); }
                    break;
                case SDLK_F11:
                    if (down) { fullscreen = !fullscreen;
                        SDL_SetWindowFullscreen(win, fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0); }
                    break;
                case SDLK_F12:
                    if (down) { scanlines = !scanlines;
                        printf("[scanlines %s]\n", scanlines ? "on" : "off"); fflush(stdout); }
                    break;
                default: break;
                }
            }
        }

        /* digital joystick -> cross-wired quadrature JOYDAT (as real hardware) */
        pm_joy_set(k_left, k_right, k_up, k_down);

        /* run the CPU for exactly one PAL frame */
        uint32_t total = 0;
        while (total < FRAME_CYCLES) { pm_step_slice(2000); total += 2000; }
        frame_count++;

        /* Auto-start: mash fire like a player for the first ~150 frames so the
         * game advances from the title/intro through controls-select into active
         * gameplay (works for both the title and state3 profiles; fire alone is
         * enough - no direction needed). After frame 150 the player has full
         * control. Disable with SW_NOAUTOSTART=1. */
        if (!getenv("SW_NOAUTOSTART") && frame_count < 180) {
            int phase = frame_count % 30;
            if (phase == 0) pm_mouse_down(0);
            else if (phase == 10) pm_mouse_up(0);
        }

        /* render and present */
        int w = 0, h = 0;
        uint8_t *rgb = pm_render_frame(&pm.disp, 320, &w, &h);
        if (rgb && w == 320 && h == 200) {
            for (int y = 0; y < 200; y++) {
                int dark = scanlines && (y & 1);   /* software scanlines (~0.55x on odd rows) */
                for (int x = 0; x < 320; x++) {
                    int i = y * 320 + x;           /* RGB24 -> ARGB8888 */
                    uint8_t r = rgb[i*3], g = rgb[i*3+1], b = rgb[i*3+2];
                    if (dark) { r = (uint8_t)((r * 140) >> 8); g = (uint8_t)((g * 140) >> 8); b = (uint8_t)((b * 140) >> 8); }
                    pix[i] = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
                }
            }
            if (SDL_UpdateTexture(tex, NULL, pix, 320 * 4) < 0)
                fprintf(stderr, "UpdateTexture failed: %s\n", SDL_GetError());
            SDL_RenderClear(ren);
            if (SDL_RenderCopy(ren, tex, NULL, NULL) < 0)
                fprintf(stderr, "RenderCopy failed: %s\n", SDL_GetError());
            SDL_RenderPresent(ren);
            if (!presented) { presented = 1; if (g_debug) { printf("first frame presented (frame %ld)\n", frame_count); fflush(stdout); } }
        } else if (rgb) { free(rgb); rgb = NULL; }
        if (rgb) free(rgb);

        if (g_debug && (frame_count % 50) == 0) {
            printf("frame %ld tick=%u PC=%06x mouse=(%d,%d) keys[L%d R%d U%d D%d] joy0proc=%02x JOY0DAT=%04x\n",
                   frame_count, SDL_GetTicks(), pm_get_reg(R_PC), pm.mouse_x, pm.mouse_y,
                   k_left, k_right, k_up, k_down,
                   ram_r8(0x8080 - 0x7e9e),
                   ((pm.mouse_y & 0xFF) << 8) | (pm.mouse_x & 0xFF));
            fflush(stdout);
        }

        /* ---- Paula audio: generate this frame's samples and queue ---- */
        if (audio_ok) {
            int n = have.freq / 50;                 /* samples per PAL frame */
            static int16_t abuf[4096];
            if (n > 2048) n = 2048;
            paula_gen_frame(abuf, n, have.freq);
            if (SDL_GetQueuedAudioSize(adev) < (Uint32)(have.freq * 2 * (int)sizeof(int16_t)))
                SDL_QueueAudio(adev, abuf, (Uint32)n * 2 * sizeof(int16_t));
        }

        /* pace to 50 Hz PAL */
        next_tick += 20;
        uint32_t now = SDL_GetTicks();
        if (now < next_tick) SDL_Delay(next_tick - now);
        else next_tick = now;
    }

    free(pix);
    if (adev) SDL_CloseAudioDevice(adev);
    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}

/* Headless input-path test: inject joystick/fire, read back the game's own
 * processed joystick byte at -0x7e9e(a6) (A6=0x8080 -> 0x1E2) and -0x7e9c(a6). */
static int run_inputtest(void)
{
    const uint32_t J0 = 0x8080 - 0x7e9e;   /* port 0 result byte */
    const uint32_t J1 = 0x8080 - 0x7e9c;   /* port 1 result byte */
    printf("joy result addrs: port0=%#x port1=%#x\n", J0, J1);
    struct { const char *name; int dx, dy, fire; } steps[] = {
        {"no input",   0, 0, 0},
        {"right",      1, 0, 0},
        {"left",      -1, 0, 0},
        {"down",       0, 1, 0},
        {"up",         0,-1, 0},
        {"fire",       0, 0, 1},
        {"right+fire", 1, 0, 1},
    };
    for (unsigned s = 0; s < sizeof(steps)/sizeof(steps[0]); s++) {
        if (steps[s].fire) pm_mouse_down(0); else pm_mouse_up(0);
        pm_joy_hold(steps[s].dx, steps[s].dy);
        printf("%-11s per-frame [port0=%02x port1=%02x]:", steps[s].name, ram_r8(J0), ram_r8(J1));
        for (int f = 0; f < 10; f++) {
            uint32_t t = 0;
            while (t < FRAME_CYCLES) { pm_step_slice(2000); t += 2000; }
            printf(" %02x/%02x", ram_r8(J0), ram_r8(J1));
        }
        printf("\n");
        pm_joy_release();
    }
    pm_mouse_up(0);
    return 0;
}

/* Per-frame cost benchmark: emulation + render, to confirm 50 Hz is sustainable. */
static int run_perf(int nframes)
{
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    long render_ns = 0;
    for (int f = 0; f < nframes; f++) {
        uint32_t total = 0;
        while (total < FRAME_CYCLES) { pm_step_slice(2000); total += 2000; }
        struct timespec r0, r1;
        clock_gettime(CLOCK_MONOTONIC, &r0);
        int w = 0, h = 0;
        uint8_t *rgb = pm_render_frame(&pm.disp, 320, &w, &h);
        if (w != 320 || h != 200)
            printf("frame %d: size %dx%d diw=%04x/%04x\n", f, w, h, pm.disp.diwstrt, pm.disp.diwstop);
        clock_gettime(CLOCK_MONOTONIC, &r1);
        render_ns += (r1.tv_sec - r0.tv_sec) * 1000000000L + (r1.tv_nsec - r0.tv_nsec);
        free(rgb);
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double total_ms = (t1.tv_sec - t0.tv_sec) * 1000.0 + (t1.tv_nsec - t0.tv_nsec) / 1e6;
    printf("perf: %d frames in %.1f ms -> %.2f ms/frame (render %.2f ms/frame)\n",
           nframes, total_ms, total_ms / nframes, (render_ns / 1e6) / nframes);
    printf("50 Hz needs <= 20 ms/frame: %s\n", (total_ms / nframes) <= 20.0 ? "OK" : "TOO SLOW");
    return 0;
}

/* Dump `count` consecutive rendered frames starting at frame `start` to /tmp/seq_*.ppm */
static int run_seq(int start, int count)
{
    /* hold fire + move right so the game enters active gameplay (spawns sprites) */
    pm_mouse_down(0);
    pm_joy_hold(1, 0);
    for (int f = 0; f < start; f++) {
        uint32_t t = 0; while (t < FRAME_CYCLES) { pm_step_slice(2000); t += 2000; }
    }
    for (int f = 0; f < count; f++) {
        uint32_t t = 0; while (t < FRAME_CYCLES) { pm_step_slice(2000); t += 2000; }
        int w = 0, h = 0;
        uint8_t *rgb = pm_render_frame(&pm.disp, 320, &w, &h);
        if (w != 320 || h != 200) printf("FRAME %d: unusual size %dx%d\n", start + f, w, h);
        char fn[64]; snprintf(fn, sizeof fn, "/tmp/seq_%04d.ppm", start + f);
        FILE *fp = fopen(fn, "wb");
        if (fp) { fprintf(fp, "P6\n%d %d\n255\n", w, h); fwrite(rgb, 1, (size_t)w * h * 3, fp); fclose(fp); }
        free(rgb);
    }
    printf("dumped %d frames starting at %d -> /tmp/seq_*.ppm\n", count, start);
    return 0;
}

/* Controlled progression test: mash fire like a player (hold 10f, release 20f)
 * and log PC + game_state@0x20A + render every K frames to /tmp/ft_*.ppm. */
static int run_firetest(int nframes)
{
    const uint32_t GS = 0x8080 - 0x7e76;   /* game_state @0x20A (A6=0x8080) */
    for (int f = 0; f < nframes; f++) {
        int phase = f % 30;
        if (phase == 0) pm_mouse_down(0);
        if (phase == 10) pm_mouse_up(0);
        uint32_t t = 0; while (t < FRAME_CYCLES) { pm_step_slice(2000); t += 2000; }
        if ((f % 10) == 0 || f == nframes - 1) {
            uint32_t pc = pm_get_reg(R_PC);
            printf("f=%3d PC=%06x game_state=%02x intreq=%04x%s\n",
                   f, pc, ram_r8(GS), pm.intreq, pc >= 0x1000000u ? "  <<ESCAPED" : "");
            fflush(stdout);
        }
        if ((f % 20) == 0) {
            int w = 0, h = 0;
            uint8_t *rgb = pm_render_frame(&pm.disp, 320, &w, &h);
            char fn[64]; snprintf(fn, sizeof fn, "/tmp/ft_%04d.ppm", f);
            FILE *fp = fopen(fn, "wb");
            if (fp && rgb && w > 0 && h > 0) { fprintf(fp, "P6\n%d %d\n255\n", w, h); fwrite(rgb, 1, (size_t)w*h*3, fp); fclose(fp); }
            free(rgb);
        }
        if (pm_get_reg(R_PC) >= 0x1000000u) { printf("PC escaped at frame %d\n", f); return 1; }
    }
    return 0;
}

/* Deterministic input proof for the *current* profile: auto-navigate to gameplay,
 * then measure chip-RAM change over 30 frames with no input (control) vs with
 * right+fire held. A large input diff proves the game reads the joystick. */
static int run_inputdiff(void)
{
    static uint8_t snap[0x100000];
    /* phase 1: mash fire to reach active gameplay */
    for (int f = 0; f < 120; f++) {
        int ph = f % 30;
        if (ph == 0) pm_mouse_down(0); else if (ph == 10) pm_mouse_up(0);
        uint32_t t = 0; while (t < FRAME_CYCLES) { pm_step_slice(2000); t += 2000; }
    }
    pm_mouse_up(0);
    /* control: 30 frames, no input */
    memcpy(snap, pm_ram, 0x100000);
    for (int f = 0; f < 30; f++) { uint32_t t = 0; while (t < FRAME_CYCLES) { pm_step_slice(2000); t += 2000; } }
    int ctrl = 0; for (int i = 0; i < 0x100000; i++) if (pm_ram[i] != snap[i]) ctrl++;
    /* input: 30 frames, hold right + fire */
    memcpy(snap, pm_ram, 0x100000);
    pm_mouse_down(0);
    pm_joy_hold(1, 0);
    for (int f = 0; f < 30; f++) { uint32_t t = 0; while (t < FRAME_CYCLES) { pm_step_slice(2000); t += 2000; } }
    pm_mouse_up(0);
    pm_joy_release();
    int inp = 0; for (int i = 0; i < 0x100000; i++) if (pm_ram[i] != snap[i]) inp++;
    printf("profile=%s  control(no-input) diff=%d bytes   input(right+fire) diff=%d bytes\n",
           g_prof->name, ctrl, inp);
    printf("input changes game state: %s\n", inp > ctrl ? "YES" : "NO");
    return 0;
}

/* Headless audio proof: navigate to gameplay, then generate 100 frames of Paula
 * audio and report peak amplitude + non-zero sample count. */
static int run_audiotest(void)
{
    paula_reset();
    for (int f = 0; f < 120; f++) {                 /* mash fire -> gameplay */
        int ph = f % 30;
        if (ph == 0) pm_mouse_down(0); else if (ph == 10) pm_mouse_up(0);
        uint32_t t = 0; while (t < FRAME_CYCLES) { pm_step_slice(2000); t += 2000; }
    }
    pm_mouse_up(0);
    int16_t buf[2048 * 2];
    long nonzero = 0; int peak = 0; const int n = 44100 / 50;
    FILE *raw = fopen("/tmp/audio.raw", "wb");
    for (int f = 0; f < 100; f++) {
        pm_mouse_down(0); pm_joy_hold(1, 0);      /* hold fire + move: trigger SFX */
        uint32_t t = 0; while (t < FRAME_CYCLES) { pm_step_slice(2000); t += 2000; }
        paula_gen_frame(buf, n, 44100);
        if (raw) fwrite(buf, sizeof(int16_t), n * 2, raw);
        for (int i = 0; i < n * 2; i++) {
            if (buf[i] != 0) nonzero++;
            int a = buf[i] < 0 ? -buf[i] : buf[i];
            if (a > peak) peak = a;
        }
    }
    pm_mouse_up(0);
    if (raw) fclose(raw);
    printf("audiotest: peak=%d (of 32767)  nonzero=%ld/%d samples over 100 frames (firing)\n",
           peak, nonzero, 100 * n * 2);
    printf("audio produces sound during gameplay: %s\n", peak > 0 ? "YES" : "NO");
    return 0;
}

/* Save-state round-trip test: a loaded state must reproduce the exact frame,
 * and continuing from it must match the original timeline frame-for-frame. */
static int run_statetest(void)
{
    const char *path = "/tmp/sw_statetest.bin";
    int w = 0, h = 0;
    pm_mouse_down(0); pm_joy_hold(1, 0);          /* fire + right, as in run_seq */
    for (int f = 0; f < 60; f++) { uint32_t t = 0; while (t < FRAME_CYCLES) { pm_step_slice(2000); t += 2000; } }
    uint8_t *A = pm_render_frame(&pm.disp, 320, &w, &h);   /* frame @60 */
    if (pm_save_state(path) != 0) { printf("statetest: save failed\n"); return 1; }
    for (int f = 0; f < 10; f++) { uint32_t t = 0; while (t < FRAME_CYCLES) { pm_step_slice(2000); t += 2000; } }
    uint8_t *B = pm_render_frame(&pm.disp, 320, &w, &h);   /* frame @70 (original timeline) */
    if (pm_load_state(path) != 0) { printf("statetest: load failed\n"); return 1; }
    uint8_t *C = pm_render_frame(&pm.disp, 320, &w, &h);   /* immediately after load: must equal A */
    for (int f = 0; f < 10; f++) { uint32_t t = 0; while (t < FRAME_CYCLES) { pm_step_slice(2000); t += 2000; } }
    uint8_t *D = pm_render_frame(&pm.disp, 320, &w, &h);   /* +10 after load: must equal B */
    int dAC = memcmp(A, C, (size_t)320 * 200 * 3);
    int dBD = memcmp(B, D, (size_t)320 * 200 * 3);
    printf("statetest: frame after load == saved frame:      %s\n", dAC == 0 ? "YES" : "NO");
    printf("statetest: +10 frames after load == original:    %s\n", dBD == 0 ? "YES" : "NO");
    printf("statetest: %s\n", (dAC == 0 && dBD == 0) ? "PASS" : "FAIL");
    free(A); free(B); free(C); free(D);
    return (dAC == 0 && dBD == 0) ? 0 : 1;
}

int main(int argc, char **argv)
{
    int frames = (argc > 1) ? atoi(argv[1]) : 120;
    int want_sdl = 0, want_inputtest = 0, want_perf = 0, want_seq = 0;
    g_debug = getenv("SW_DEBUG") ? 1 : 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--sdl")) want_sdl = 1;
        if (!strcmp(argv[i], "--inputtest")) want_inputtest = 1;
        if (!strcmp(argv[i], "--title")) g_prof = &profile_title;
        if (!strcmp(argv[i], "--state3")) g_prof = &profile_state3;
    }

    pm_init();
    if (getenv("SW_DATA")) g_data_dir = getenv("SW_DATA");
    load_data(g_prof->cram_path, 0x000000);
    load_data(g_prof->bram_path, 0xC00000);
    /* Kickstart ROM is optional: the snapshot resumes mid-game after the game has
     * taken over the hardware, so no ROM is required. Load one only if provided. */
    { const char *kick = getenv("SW_KICK");
      if (kick) load_file(kick, 0xF80000);
      else load_optional("kickstart.rom", 0xF80000); }
    restore_hw_state(g_prof);
    set_cpu_state(g_prof);
    if (g_debug) printf("profile=%s start PC=%06x\n", g_prof->name, pm_get_reg(R_PC));

    if (g_debug) printf("start PC=%06x A6=%06x A7=%06x\n",
           pm_get_reg(R_PC), pm_get_reg(R_A0+6), pm_get_reg(R_A0+7));

    /* --dumpram FILE FRAMES DX DY : run frames with per-frame mouse delta, dump CHIP+BOGO */
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--dumpram") && i + 4 < argc) {
            const char *fn = argv[i+1];
            int nf = atoi(argv[i+2]), dx = atoi(argv[i+3]), dy = atoi(argv[i+4]);
            int fire = (i + 5 < argc) ? atoi(argv[i+5]) : 0;   /* frames to hold fire at start, then release */
            for (int f = 0; f < nf; f++) {
                if (fire > 0 && f == 0) pm_mouse_down(0);
                if (fire > 0 && f == fire) pm_mouse_up(0);
                pm_joy_hold(dx, dy);
                uint32_t t = 0; while (t < FRAME_CYCLES) { pm_step_slice(2000); t += 2000; }
            }
            char fn2[256]; FILE *fp;
            snprintf(fn2, sizeof fn2, "%s.chip", fn);
            fp = fopen(fn2, "wb"); if (fp) { fwrite(pm_ram, 1, 0x100000, fp); fclose(fp); }
            snprintf(fn2, sizeof fn2, "%s.bogo", fn);
            fp = fopen(fn2, "wb"); if (fp) { fwrite(wrap_bogo(), 1, 0x80000, fp); fclose(fp); }
            printf("dumped %s.chip/.bogo after %d frames (dx=%d dy=%d) mouse=(%d,%d)\n",
                   fn, nf, dx, dy, pm.mouse_x, pm.mouse_y);
            return 0;
        }
    }

    if (want_inputtest) return run_inputtest();
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--blttest")) return pm_blt_selftest();
        if (!strcmp(argv[i], "--perf")) want_perf = 1;
        if (!strcmp(argv[i], "--seq")) want_seq = 1;
        if (!strcmp(argv[i], "--firetest")) return run_firetest(frames > 0 ? frames : 300);
        if (!strcmp(argv[i], "--inputdiff")) return run_inputdiff();
        if (!strcmp(argv[i], "--audiotest")) return run_audiotest();
        if (!strcmp(argv[i], "--statetest")) return run_statetest();
    }
    if (want_seq) return run_seq(frames > 0 ? frames : 0, 12);
    if (want_perf) return run_perf(frames > 0 ? frames : 200);
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--fire")) { pm_mouse_down(0); printf("(holding fire)\n"); }
    if (want_sdl) return run_sdl(argc, argv);

    /* validate renderer against the captured snapshot before running the CPU */
    render_ppm("frame0.ppm");

    for (int f = 0; f < frames; f++) {
        uint32_t total = 0;
        while (total < FRAME_CYCLES) {
            pm_step_slice(2000);
            total += 2000;
            uint32_t pc = pm_get_reg(R_PC);
            if (pc >= 0x1000000u) { printf("PC escaped %#x at frame %d\n", pc, f); return 1; }
        }
        if (f % 10 == 0)
            printf("frame %3d PC=%06x A6=%06x intreq=%04x\n",
                   f, pm_get_reg(R_PC), pm_get_reg(R_A0+6), pm.intreq);
    }
    printf("done %d frames, final PC=%06x\n", frames, pm_get_reg(R_PC));

    /* diagnostic: dump the display state the game established */
    printf("--- display state after %d frames ---\n", frames);
    printf("cop1lc=%08x cop2lc=%08x\n", pm.disp.cop1lc, pm.disp.cop2lc);
    printf("bplcon0=%04x bplcon1=%04x diwstrt=%04x diwstop=%04x ddfstrt=%04x ddfstop=%04x\n",
           pm.disp.bplcon0, pm.disp.bplcon1, pm.disp.diwstrt, pm.disp.diwstop,
           pm.disp.ddfstrt, pm.disp.ddfstop);
    printf("bpl1mod=%04x bpl2mod=%04x\n", pm.disp.bpl1mod, pm.disp.bpl2mod);
    for (int i = 0; i < 6; i++) printf("bplpt[%d]=%08x\n", i, pm.disp.bplpt[i]);
    printf("palette:");
    for (int i = 0; i < 16; i++) printf(" %03x", pm.disp.color[i]);
    printf("\n");
    printf("dmacon=%04x intena=%04x intreq=%04x\n", pm.dmacon, pm.inten, pm.intreq);

    render_ppm("/datadisk/Silkworm/port/frame.ppm");
    return 0;
}
