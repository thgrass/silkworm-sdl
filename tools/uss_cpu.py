#!/usr/bin/env python3
"""Parse the 'CPU ' block of an FS-UAE .uss save state (68000 layout).
Prints D0-D7, A0-A6, PC, USP, ISP, SR. Usage: uss_cpu.py <state.uss>"""
import struct, sys

def find_tag(data, want):
    start = 0
    while True:
        i = data.find(want, start)
        if i < 0:
            return None
        if i + 12 <= len(data):
            chunklen = struct.unpack('>I', data[i+4:i+8])[0]
            flags = struct.unpack('>I', data[i+8:i+12])[0]
            if 12 <= chunklen <= len(data)-i and (flags & 0xff) == 0:
                return data[i+12:i+chunklen]
        start = i + 1

def main():
    data = open(sys.argv[1], 'rb').read()
    cpu = find_tag(data, b'CPU ')
    if not cpu:
        print('no CPU block'); return
    model = struct.unpack('>I', cpu[0:4])[0]
    regs = struct.unpack('>15I', cpu[8:8+60])
    pc = struct.unpack('>I', cpu[68:72])[0]
    usp = struct.unpack('>I', cpu[76:80])[0]
    isp = struct.unpack('>I', cpu[80:84])[0]
    sr  = struct.unpack('>H', cpu[84:86])[0]
    names = ['D0','D1','D2','D3','D4','D5','D6','D7','A0','A1','A2','A3','A4','A5','A6']
    print(f'{sys.argv[1]}  (cpu_model={model})')
    for i, n in enumerate(names):
        print(f'  {n} = {regs[i]:#010x}')
    print(f'  PC = {pc:#010x}')
    print(f'  USP= {usp:#010x}  ISP={isp:#010x}  SR={sr:#06x}')

if __name__ == '__main__':
    main()
