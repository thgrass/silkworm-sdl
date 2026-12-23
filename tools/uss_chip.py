#!/usr/bin/env python3
"""Parse the 'CHIP' block (save_custom, full=0) of an FS-UAE .uss save state.
Prints copper ptrs, DIW/DDF, DMACON/INTENA, BPLCON, BPLxPT, palette."""
import struct, sys

def find_tag(data, want):
    start=0; out=[]
    while True:
        i=data.find(want,start)
        if i<0: break
        if i+12<=len(data):
            clen=struct.unpack('>I',data[i+4:i+8])[0]
            flags=struct.unpack('>I',data[i+8:i+12])[0]
            if 12<=clen<=len(data)-i and (flags&0xff)==0:
                out.append(data[i+12:i+clen])
        start=i+1
    return out

def u16(p,o): return struct.unpack('>H',p[o:o+2])[0]
def u32(p,o): return struct.unpack('>I',p[o:o+4])[0]

def parse(p):
    # offsets derived from save_custom(full=0) SW/SL sequence (see custom.cpp:9442)
    r={}
    r['chipset_mask']=u32(p,0)
    r['cop1lc']=u32(p,132); r['cop2lc']=u32(p,136)
    r['diwstrt']=u16(p,146); r['diwstop']=u16(p,148)
    r['ddfstrt']=u16(p,150); r['ddfstop']=u16(p,152)
    r['dmacon']=u16(p,154); r['intena']=u16(p,158); r['intreq']=u16(p,160)
    r['bplpt']=[u32(p,164+4*i) for i in range(8)]
    r['bplcon0']=u16(p,196); r['bplcon1']=u16(p,198); r['bplcon2']=u16(p,200)
    r['bpl1mod']=u16(p,204); r['bpl2mod']=u16(p,206)
    r['palette']=[u16(p,228+2*i) for i in range(32)]
    return r

for fn in sys.argv[1:]:
    data=open(fn,'rb').read()
    blocks=find_tag(data,b'CHIP')
    if not blocks:
        print(f'{fn}: no CHIP block'); continue
    p=blocks[0]
    r=parse(p)
    print(f'=== {fn}  (CHIP payload {len(p)} bytes) ===')
    print(f"  cop1lc={r['cop1lc']:#010x} cop2lc={r['cop2lc']:#010x}")
    print(f"  diwstrt={r['diwstrt']:#06x} diwstop={r['diwstop']:#06x} ddfstrt={r['ddfstrt']:#06x} ddfstop={r['ddfstop']:#06x}")
    print(f"  dmacon={r['dmacon']:#06x} intena={r['intena']:#06x} intreq={r['intreq']:#06x}")
    print(f"  bplcon0={r['bplcon0']:#06x} bplcon1={r['bplcon1']:#06x} bplcon2={r['bplcon2']:#06x} bpl1mod={r['bpl1mod']:#06x} bpl2mod={r['bpl2mod']:#06x}")
    print(f"  bplpt={[hex(x) for x in r['bplpt']]}")
    print(f"  palette[0:8]={ [hex(x) for x in r['palette'][:8]] }")
