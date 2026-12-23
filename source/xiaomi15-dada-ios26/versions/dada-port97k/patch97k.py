#!/usr/bin/env python3
"""V97k binary patch on top of V97j for the V97i kernel.

Two independent changes, no kernel rebuild required:

1. Timeout gate (always): the V97i mpss_m1_run() profile check rejects any
   bounded bridge run whose mpss_probe_timeout is not exactly 60 s
   (`if (... timeout_s != 60U ...) { say("D97i invalid profile"); return; }`).
   The check is the `b.ne` at 0xfffffff007bc47b0; replacing it with a NOP
   lets `mpss_probe_timeout=...` (already clamped to 5..3600 by the same
   function) extend the bounded modem window while keeping keep=0,
   ssr_max=0 and the existing orderly-shutdown path.

2. Diagnostic hook (default, disable with --no-diag): d96j_bridge_snapshot()
   calls bb_format_stats() for the basic D96j counters.  Redirect that one
   call to a small injected stub placed in the leftover NOP padding of the
   V97j activation slot (0xfffffff007ba7028..0xfffffff007ba7120, 248 bytes).
   The stub prints two extra lines through the modem say():

     X<act_reg>/<act_ch>/<act_cid> <iccid_mask>/<imsi_mask>,<b00c_ind>,<b001>
     Y<wds20_ok>/<wds20_err>,<wds2d_ok>/<wds2d_err>,<wdsa2_ok>/<wdsa2_err>,<xlat>

   then tail-calls the original bb_format_stats() so D96j local is unchanged.
   This exposes BSP 0xB00C activation registration without a rebuild.

   Darwin arm64 note: variadic arguments are passed on the stack (the caller
   stores them at its own sp), so each say() call spills x1..x7 into the
   8-byte vararg slots at [sp, #0..#0x30] before the call.

Usage: python3 patch97k.py [--no-diag] [output-kernel]
Output defaults to build/radio97k-kernel.bin next to this script.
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
sys.path.insert(0, str(HERE.parent / 'dada-port97j'))
sys.path.insert(0, str(SRC / 'tools'))
from patch97j import patch_v97j

V97I_KERNEL_SHA = '192787a7a194cedb260460b6f531c817f2c9fb503b5dbe0a194a91d08f9038d4'
V97J_KERNEL_SHA = '436d3acbe5ae6c74c2861fb4106d2bdedbeeb616a669f3d6293c2f6a05456b05'
KERNEL_LEN = 19055648
TEXT_BIAS = 0xfffffff007004000          # file offset = VA - TEXT_BIAS

TIMEOUT_GATE_VA = 0xfffffff007bc47b0     # b.ne guarding timeout_s != 60
TIMEOUT_GATE_ORIG = '41000054'
NOP = bytes.fromhex('1f2003d5')

SNAPSHOT_CALL_VA = 0xfffffff007b9c144    # bl bb_format_stats(stats, 280)
SNAPSHOT_CALL_ORIG = 0x940000da
STUB_VA = 0xfffffff007ba7028             # activation blob is 0x140, old slot is 0x238
SLOT_END_VA = 0xfffffff007ba7120
STUB_CAP = SLOT_END_VA - STUB_VA         # 248 bytes
SAY_VA = 0xfffffff007bc054c              # static say() used by hakios_nx789j_modem.c
BBFMT_VA = 0xfffffff007b9c4ac            # bb_format_stats(char *, size_t)
GBB_SLOT_VA = 0xfffffff00814ce38         # g_bb pointer slot (anonymous namespace)
QMUX_IN_RUNTIME = 16                     # lock(8) + complete_call(8) precede qmux

FMT1 = b'X%u/%u/%u %u/%u,%u,%u\n\0'      # 23 bytes
FMT2 = b'Y%u/%u,%u/%u,%u/%u,%u\n\0'      # 23 bytes

# x22 = runtime + 0x1000, so field offsets are (offsetof(qmux field) + 16 - 0x1000)
def qoff(field_offset):
    return field_offset + QMUX_IN_RUNTIME - 0x1000


FIELDS1 = [
    ('act_registered', qoff(5013), 'b'),
    ('act_channel', qoff(5014), 'b'),
    ('act_cid', qoff(5015), 'b'),
    ('iccid_valid_mask', qoff(5016), 'b'),
    ('imsi_valid_mask', qoff(5017), 'b'),
    ('bsp_b00c_ind', qoff(5324), 'w'),
    ('bsp_b001', qoff(5320), 'w'),
]
FIELDS2 = [
    ('wds_0020_ok', qoff(5352), 'w'),
    ('wds_0020_err', qoff(5356), 'w'),
    ('wds_002d_ok', qoff(5360), 'w'),
    ('wds_002d_err', qoff(5364), 'w'),
    ('wds_00a2_ok', qoff(5344), 'w'),
    ('wds_00a2_err', qoff(5348), 'w'),
    ('wds_00c7_translated', qoff(5148), 'w'),
]


def off(va):
    return va - TEXT_BIAS


def adrp_enc(pc, rd, target):
    imm = ((target >> 12) - (pc >> 12)) & 0x1fffff
    return 0x90000000 | ((imm & 3) << 29) | (((imm >> 2) & 0x7ffff) << 5) | rd


def add_enc(rn, rd, imm12):
    return 0x91000000 | (imm12 << 10) | (rn << 5) | rd


def build_stub():
    """Assemble the diagnostic stub with its adrp/add targets resolved."""
    insns = []
    fmt_calls = []

    def emit(s):
        insns.append(s)

    def adrp_add(rd, target):
        insns.append(['ADRP', rd, target])
        if target is None:
            fmt_calls.append(len(insns) - 1)

    # Frame: [sp,#0..0x30] variadic slots for say(), #0x38 x0, #0x40 x1,
    # #0x48 x22, #0x50 x30.
    emit('sub sp, sp, #0x60')
    emit('str x30, [sp, #0x50]')
    emit('str x0, [sp, #0x38]')
    emit('str x1, [sp, #0x40]')
    emit('str x22, [sp, #0x48]')
    adrp_add(8, GBB_SLOT_VA)
    emit('ldr x8, [x8]')                 # caller already verified g_bb != NULL
    emit('add x22, x8, #0x1000')         # runtime + 0x1000 (q+0xff0)
    adrp_add(0, None)
    for n, (_name, o, kind) in enumerate(FIELDS1, start=1):
        assert 0 <= o < 4096, o
        if kind == 'b':
            emit('ldrb w%d, [x22, #%d]' % (n, o))
        else:
            emit('ldr w%d, [x22, #%d]' % (n, o))
    # Darwin arm64: spill the 7 variadic args into the caller stack slots.
    emit('stp x1, x2, [sp, #0]')
    emit('stp x3, x4, [sp, #0x10]')
    emit('stp x5, x6, [sp, #0x20]')
    emit('str x7, [sp, #0x30]')
    adrp_add(16, SAY_VA)
    emit('blr x16')
    adrp_add(0, None)
    for n, (_name, o, _kind) in enumerate(FIELDS2, start=1):
        assert 0 <= o < 4096, o
        emit('ldr w%d, [x22, #%d]' % (n, o))
    emit('stp x1, x2, [sp, #0]')
    emit('stp x3, x4, [sp, #0x10]')
    emit('stp x5, x6, [sp, #0x20]')
    emit('str x7, [sp, #0x30]')
    adrp_add(16, SAY_VA)
    emit('blr x16')
    emit('ldr x30, [sp, #0x50]')
    emit('ldr x0, [sp, #0x38]')
    emit('ldr x1, [sp, #0x40]')
    emit('ldr x22, [sp, #0x48]')
    emit('add sp, sp, #0x60')
    adrp_add(16, BBFMT_VA)
    emit('br x16')                       # tail call back into the original callee

    asm = ['.text', '.globl _diag97k', '_diag97k:']
    idx = 0
    positions = {}
    for k, x in enumerate(insns):
        if isinstance(x, list):
            positions[k] = idx
            asm += ['    .inst 0x90000000', '    .inst 0x91000000']
            idx += 2
        else:
            asm.append('    ' + x)
            idx += 1

    with tempfile.TemporaryDirectory() as td:
        sfile = P(td) / 'stub.s'
        ofile = P(td) / 'stub.o'
        sfile.write_text('\n'.join(asm) + '\n')
        subprocess.run(['clang', '-target', 'arm64-apple-darwin', '-c', str(sfile), '-o', str(ofile)],
                       check=True)
        b = ofile.read_bytes()
        ncmds = struct.unpack_from('<I', b, 16)[0]
        p = 32
        text = None
        for _ in range(ncmds):
            cmd, cmdsize = struct.unpack_from('<II', b, p)
            if cmd == 0x19:
                nsects = struct.unpack_from('<I', b, p + 64)[0]
                sp = p + 72
                for _i in range(nsects):
                    s = struct.unpack_from('<16s16sQQIIIIIIII', b, sp)
                    if s[0].rstrip(b'\0') == b'__text':
                        text = b[s[4]:s[4] + s[3]]
                    sp += 80
            p += cmdsize
    assert text is not None and len(text) == idx * 4, (None if text is None else len(text), idx)

    words = [struct.unpack_from('<I', text, k * 4)[0] for k in range(idx)]
    fmt1_va = STUB_VA + len(text)
    fmt2_va = fmt1_va + len(FMT1)
    targets = {fmt_calls[0]: fmt1_va, fmt_calls[1]: fmt2_va}
    for k, x in enumerate(insns):
        if isinstance(x, list):
            pos = positions[k]
            target = targets[k] if x[2] is None else x[2]
            pc = STUB_VA + pos * 4
            words[pos] = adrp_enc(pc, x[1], target)
            words[pos + 1] = add_enc(x[1], x[1], target & 0xfff)
    code = b''.join(struct.pack('<I', w) for w in words)
    return code + FMT1 + FMT2


def main():
    argv = sys.argv[1:]
    no_diag = '--no-diag' in argv
    args = [a for a in argv if a != '--no-diag']
    out = P(args[0]) if args else HERE / 'build/radio97k-kernel.bin'
    out.parent.mkdir(parents=True, exist_ok=True)
    from check_v97i import unpack
    src = unpack((ROOT / 'dsu-kit/dada97i-dsu-varfix.bin').read_bytes())['kernel']
    assert len(src) == KERNEL_LEN and hashlib.sha256(src).hexdigest() == V97I_KERNEL_SHA
    k = bytearray(patch_v97j(src))
    assert hashlib.sha256(k).hexdigest() == V97J_KERNEL_SHA

    o = off(TIMEOUT_GATE_VA)
    assert k[o:o + 4].hex() == TIMEOUT_GATE_ORIG, k[o:o + 4].hex()
    k[o:o + 4] = NOP

    expected = [(off(0xfffffff007ba6ee8), off(SLOT_END_VA)),
                (off(TIMEOUT_GATE_VA), off(TIMEOUT_GATE_VA) + 4)]
    if not no_diag:
        stub = build_stub()
        assert len(stub) <= STUB_CAP, (len(stub), STUB_CAP)
        so = off(STUB_VA)
        assert k[so:off(SLOT_END_VA)] == NOP * (STUB_CAP // 4), 'V97j slot padding changed'
        k[so:so + len(stub)] = stub
        k[so + len(stub):off(SLOT_END_VA)] = b'\0' * (STUB_CAP - len(stub))
        co = off(SNAPSHOT_CALL_VA)
        assert struct.unpack_from('<I', k, co)[0] == SNAPSHOT_CALL_ORIG
        d = (STUB_VA - SNAPSHOT_CALL_VA) >> 2
        assert -(1 << 25) <= d < (1 << 25)
        struct.pack_into('<I', k, co, 0x94000000 | (d & 0x3ffffff))
        expected += [(co, co + 4), (so, off(SLOT_END_VA))]
    changed = [i for i in range(KERNEL_LEN) if src[i] != k[i]]
    for i in changed:
        assert any(a <= i < b for a, b in expected), hex(i)
    out.write_bytes(k)
    print('PASS V97k binary patch', out, len(k), hashlib.sha256(k).hexdigest())


if __name__ == '__main__':
    main()
