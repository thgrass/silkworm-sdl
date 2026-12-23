#!/usr/bin/env python3
"""Extract memory blocks (CRAM=chip RAM, BRAM=bogo/slow RAM) from an
FS-UAE/WinUAE uncompressed save state (.uss, 'ASF ' format).

Block layout (savestate.cpp save_chunk):
  [0:4]  tag (ASCII)
  [4:8]  chunklen = total block size incl. 12-byte header (big-endian u32)
  [8:12] flags|compress (big-endian u32); compress=0 -> raw payload
  [12:chunklen] payload  (payload_len = chunklen - 12)

Usage: uss_extract.py <state.uss> <outdir> [tag ...]
Writes <outdir>/<tag>.bin for each requested tag found (default CRAM BRAM).
"""
import struct, sys, os

def walk(data):
    """Yield (offset, tag, flags, payload) walking blocks from offset 0."""
    off = 0
    n = len(data)
    while off + 12 <= n:
        tag = data[off:off+4]
        chunklen = struct.unpack('>I', data[off+4:off+8])[0]
        flags = struct.unpack('>I', data[off+8:off+12])[0]
        if chunklen < 12 or off + chunklen > n:
            break
        payload = data[off+12:off+chunklen]
        yield off, tag, flags, payload
        off += chunklen

def find_tag(data, want):
    """Robustly locate a tag by scanning (in case header walk misaligns)."""
    out = []
    start = 0
    while True:
        i = data.find(want, start)
        if i < 0:
            break
        if i + 12 <= len(data):
            chunklen = struct.unpack('>I', data[i+4:i+8])[0]
            flags = struct.unpack('>I', data[i+8:i+12])[0]
            if 12 <= chunklen <= len(data) - i and (flags & 0xff) == 0:
                out.append((i, chunklen, flags, data[i+12:i+chunklen]))
        start = i + 1
    return out

def main():
    uss = sys.argv[1]
    outdir = sys.argv[2]
    tags = sys.argv[3:] or ['CRAM', 'BRAM']
    data = open(uss, 'rb').read()
    os.makedirs(outdir, exist_ok=True)
    print(f'file {uss} size {len(data)} ({hex(len(data))})')
    print('--- block walk from 0 ---')
    for off, tag, flags, payload in walk(data):
        print(f'  @{off:#08x} tag={tag!r:8} flags={flags:#x} payload={len(payload)} ({hex(len(payload))})')
    for t in tags:
        tb = t.encode('latin1')
        found = find_tag(data, tb)
        for j, (i, chunklen, flags, payload) in enumerate(found):
            fn = os.path.join(outdir, f'{t}{"" if j==0 else j}.bin')
            open(fn, 'wb').write(payload)
            print(f'  EXTRACT {t} @{i:#08x} chunklen={chunklen} -> {fn} ({len(payload)} bytes)')

if __name__ == '__main__':
    main()
