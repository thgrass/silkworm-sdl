/* musashi_wrap.c — Silkworm: Musashi m68k core + Amiga memory map.
 *
 * Memory map (from the running original / FS-UAE A500 1MB):
 *   0x000000-0x0FFFFF  chip RAM   (1 MB)  <- CRAM dump
 *   0xC00000-0xC7FFFF  slow RAM   (512KB) <- BRAM dump (stack/data live here)
 *   0xF80000-0xFFFFFF  Kickstart ROM (256KB)
 *   0xBF0000-0xBFFFFF  CIA-A/B    -> hw hook
 *   0xDFF000-0xDFFFFF  custom     -> hw hook
 * Everything else -> hw hook (returns 0).
 */
#include <stdint.h>
#include <string.h>
#include "m68k.h"

#define CHIP_SIZE 0x100000u
#define BOGO_BASE 0xC00000u
#define BOGO_SIZE 0x080000u
#define ROM_BASE  0xF80000u
#define ROM_SIZE  0x080000u

static uint8_t CHIP[CHIP_SIZE];
static uint8_t BOGO[BOGO_SIZE];
static uint8_t ROM[ROM_SIZE];

typedef unsigned int (*rd_fn)(uint32_t addr, int size);
typedef void (*wr_fn)(uint32_t addr, uint32_t val, int size);
static rd_fn hw_rd;
static wr_fn hw_wr;

void wrap_set_hw(rd_fn r, wr_fn w, uint32_t base) { (void)base; hw_rd = r; hw_wr = w; }

static int region(uint32_t a, uint8_t **ptr, uint32_t *off)
{
    if (a < CHIP_SIZE)                 { *ptr = CHIP; *off = a;         return 1; }
    if (a >= BOGO_BASE && a < BOGO_BASE + BOGO_SIZE) { *ptr = BOGO; *off = a - BOGO_BASE; return 1; }
    if (a >= ROM_BASE  && a < ROM_BASE + ROM_SIZE)   { *ptr = ROM;  *off = a - ROM_BASE;  return 2; }
    return 0;
}

/* ---- Musashi memory callbacks (big-endian) ---- */
unsigned int m68k_read_memory_8(unsigned int a)
{
    uint8_t *p; uint32_t o; int r = region(a, &p, &o);
    if (r) return p[o];
    return hw_rd ? hw_rd(a, 1) : 0;
}
unsigned int m68k_read_memory_16(unsigned int a)
{
    uint8_t *p; uint32_t o; int r = region(a, &p, &o);
    if (r == 1) return (p[o] << 8) | p[o+1];
    if (r == 2) return (p[o] << 8) | p[o+1];
    return hw_rd ? hw_rd(a, 2) : 0;
}
unsigned int m68k_read_memory_32(unsigned int a)
{
    uint8_t *p; uint32_t o; int r = region(a, &p, &o);
    if (r) return ((unsigned)p[o]<<24)|((unsigned)p[o+1]<<16)|((unsigned)p[o+2]<<8)|p[o+3];
    return hw_rd ? hw_rd(a, 4) : 0;
}
void m68k_write_memory_8(unsigned int a, unsigned int v)
{
    uint8_t *p; uint32_t o; int r = region(a, &p, &o);
    if (r == 1) { p[o] = (uint8_t)v; return; }   /* ROM (r==2) read-only */
    if (hw_wr) hw_wr(a, v, 1);
}
void m68k_write_memory_16(unsigned int a, unsigned int v)
{
    uint8_t *p; uint32_t o; int r = region(a, &p, &o);
    if (r == 1) { p[o] = (uint8_t)(v>>8); p[o+1] = (uint8_t)v; return; }
    if (hw_wr) hw_wr(a, v, 2);
}
void m68k_write_memory_32(unsigned int a, unsigned int v)
{
    uint8_t *p; uint32_t o; int r = region(a, &p, &o);
    if (r == 1) { p[o]=(uint8_t)(v>>24); p[o+1]=(uint8_t)(v>>16); p[o+2]=(uint8_t)(v>>8); p[o+3]=(uint8_t)v; return; }
    if (hw_wr) hw_wr(a, v, 4);
}

/* ---- lifecycle / control ---- */
void wrap_init(void) { m68k_init(); m68k_set_cpu_type(M68K_CPU_TYPE_68000); }
void wrap_reset(void) { m68k_pulse_reset(); }
int  wrap_execute(int cycles) { return m68k_execute(cycles); }
void wrap_set_irq(unsigned int level) { m68k_set_irq(level); }
uint32_t wrap_get_reg(int reg) { return m68k_get_reg(NULL, (m68k_register_t)reg); }
void wrap_set_reg(int reg, uint32_t v) { m68k_set_reg((m68k_register_t)reg, v); }

/* ---- direct host access ---- */
uint8_t *wrap_ram(void) { return CHIP; }          /* chip RAM (renderer/hooks) */
uint8_t *wrap_bogo(void) { return BOGO; }
uint8_t *wrap_rom(void) { return ROM; }
uint32_t wrap_ram_size(void) { return CHIP_SIZE; }
void wrap_load(uint32_t addr, const uint8_t *data, uint32_t len)
{
    uint8_t *p; uint32_t o; int r = region(addr, &p, &o);
    if (r && o + len <= (r==1?CHIP_SIZE:(r==2?ROM_SIZE:BOGO_SIZE)) && addr+len>=addr) {
        /* only load into the region containing addr; clamp len */
        uint32_t region_size = (addr < CHIP_SIZE) ? CHIP_SIZE : (addr >= ROM_BASE ? ROM_SIZE : BOGO_SIZE);
        if (o + len > region_size) len = region_size - o;
        memcpy(p + o, data, len);
    }
}
void wrap_memset(uint32_t addr, uint8_t v, uint32_t len)
{
    uint8_t *p; uint32_t o; int r = region(addr, &p, &o);
    if (r == 1) memset(p + o, v, len);
}
