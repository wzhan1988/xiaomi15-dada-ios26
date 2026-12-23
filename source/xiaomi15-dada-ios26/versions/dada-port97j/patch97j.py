#!/usr/bin/env python3
"""V97j binary patch: swap only hakios_bb_qmux_build_activation_ind in the V97i kernel.

No kernel rebuild is required: the V97i kernel in dsu-kit/dada97i-dsu-varfix.bin
keeps full symbols; the old function at 0xfffffff007ba6ee8 is 0x238 bytes and
its replacement (activation97j.c, -Os) fits at the same address with an inline
literal pool placed inside the old slot.  Only that slot changes.

Usage: python3 patch97j.py [output-kernel]
Output defaults to build/radio97j-kernel.bin next to this script.
"""
from pathlib import Path as P
import hashlib, struct, subprocess, sys, tempfile

HERE = P(__file__).resolve().parent
ROOT = HERE
while not (ROOT / 'dsu-kit/dada97i-dsu-varfix.bin').exists():
    if ROOT.parent == ROOT:
        raise SystemExit('repository root not found')
    ROOT = ROOT.parent
SRC = ROOT / 'source/xiaomi15-dada-ios26'
V97I_KERNEL_SHA = '192787a7a194cedb260460b6f531c817f2c9fb503b5dbe0a194a91d08f9038d4'
OUT_SHA = '436d3acbe5ae6c74c2861fb4106d2bdedbeeb616a669f3d6293c2f6a05456b05'
FUNC_VA = 0xfffffff007ba6ee8
SLOT = 0x238                     # 0xfffffff007ba7120 - 0xfffffff007ba6ee8
TEXT_FILE_OFF = 2752512          # __TEXT_EXEC fileoff
TEXT_VMADDR = 0xfffffff0072a4000
FUNC_OFF = TEXT_FILE_OFF + (FUNC_VA - TEXT_VMADDR)
CODE_LEN = 0x120                 # two-.text layout for this source+clang, checked below
LIT0_OFF, LIT1_OFF, LIT2_OFF = 0x120, 0x128, 0x138

def u32(b, o):
    return struct.unpack_from('<I', b, o)[0]

def patch_v97j(src: bytes) -> bytes:
    """Return a copy of the V97i kernel with only the activation slot replaced."""
    assert len(src) == 19055648 and hashlib.sha256(src).hexdigest() == V97I_KERNEL_SHA
    assert src[FUNC_OFF:FUNC_OFF + 4] == bytes.fromhex('7f2303d5')  # pacibsp
    with tempfile.TemporaryDirectory() as td:
        obj = P(td) / 'activation97j.o'
        subprocess.run(['clang', '-target', 'arm64-apple-darwin', '-Os',
                        '-fno-stack-protector', '-fno-builtin', '-ffreestanding',
                        '-I', str(SRC / 'versions/dada-port96f/newinc'),
                        '-c', str(HERE / 'activation97j.c'), '-o', str(obj)], check=True)
        b = obj.read_bytes()
        # __text: fileoff 488, addr 0, size CODE_LEN; literal8 at 0x120 (16B); literal16 at 0x130 (16B)
        code = bytearray(b[488:488 + CODE_LEN])
        lit0 = b[776:784]        # lCPI0_0  -> placed at slot+0x120
        lit2 = b[784:792]        # lCPI0_2  -> placed at slot+0x138
        lit1 = b[792:808]        # lCPI0_1  -> placed at slot+0x128
        assert len(code) == CODE_LEN and len(lit0) == len(lit2) == 8 and len(lit1) == 16
    # Relocate the three adrp/ldr literal references to the inline pool.
    def adrp(instr_off, target_off):
        ia = FUNC_VA + instr_off
        ta = FUNC_VA + target_off
        imm = ((ta >> 12) - (ia >> 12)) & 0x1fffff
        return 0x9000000b | ((imm & 3) << 29) | (((imm >> 2) & 0x7ffff) << 5)
    def setw(off, expect, new):
        cur = u32(code, off)
        assert cur == expect, (hex(off), hex(cur), hex(expect))
        struct.pack_into('<I', code, off, new)
    setw(0x80, 0x9000000b, adrp(0x80, LIT0_OFF))
    setw(0x84, 0xfd400160, 0xfd400160 | (1 << 10))   # ldr d0,[x11,#8]
    setw(0x98, 0x9000000b, adrp(0x98, LIT1_OFF))
    setw(0x9c, 0x3dc00160, 0x3dc00160 | (1 << 10))   # ldr q0,[x11,#0x10]
    setw(0xa4, 0x9000000b, adrp(0xa4, LIT2_OFF))
    setw(0xa8, 0xfd400160, 0xfd400160 | (4 << 10))   # ldr d0,[x11,#0x20]
    blob = bytes(code) + lit0 + lit1 + lit2
    assert len(blob) == 0x140
    nop = bytes.fromhex('1f2003d5')
    patched = bytearray(src)
    patched[FUNC_OFF:FUNC_OFF + SLOT] = blob + nop * ((SLOT - len(blob)) // 4)
    diffs = [i for i in range(len(src)) if src[i] != patched[i]]
    assert diffs and diffs[0] >= FUNC_OFF and diffs[-1] < FUNC_OFF + SLOT
    sha = hashlib.sha256(patched).hexdigest()
    assert sha == OUT_SHA, sha
    return bytes(patched)

def main():
    out = P(sys.argv[1]) if len(sys.argv) > 1 else HERE / 'build/radio97j-kernel.bin'
    out.parent.mkdir(parents=True, exist_ok=True)
    sys.path.insert(0, str(SRC / 'tools'))
    from check_v97i import unpack
    payload = unpack((ROOT / 'dsu-kit/dada97i-dsu-varfix.bin').read_bytes())
    patched = patch_v97j(payload['kernel'])
    out.write_bytes(patched)
    print('PASS V97j binary patch', out, len(patched), hashlib.sha256(patched).hexdigest())

if __name__ == '__main__':
    main()
