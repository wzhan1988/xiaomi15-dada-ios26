#!/usr/bin/env python3
"""给 iOS 26.6.2 (23G90) CommCenter 打 nx789j 蜂窝放行补丁并保留原 entitlements 重签。

仅修改两处 Internet PDP postponement 守卫分支（文件偏移 0x8c444、0x8f4d0）：
  `cbz w0, +0x10` (80 00 00 34) -> `b -0x30` (f4 ff ff 17)
跳回 `mov w0, #0; b epilogue`，使 requiresPostponement() 返回 0 并跳过 *outReason=-2。

用法：
  python3 patch_commcenter_bb.py <原版 CommCenter> <输出 CommCenter> [--no-sign]
"""
import hashlib
import os
import struct
import subprocess
import sys
import tempfile

EXPECTED_SHA256 = "c76326e730aa4c4f027ea160782e20f4ba1f26385e614b9585fc62d859c2a058"
PATTERN_20B = bytes.fromhex("10093fd78000003428008012680200b920008052")
PATTERN_OFFSETS = (0x8C440, 0x8F4CC)
PATCH_OFFSETS = (0x8C444, 0x8F4D0)
ORIG_INSN = bytes.fromhex("80000034")
PATCH_INSN = bytes.fromhex("f4ffff17")
TARGET_8B = bytes.fromhex("000080520f000014")


def main(argv):
    if len(argv) < 3:
        raise SystemExit(__doc__)
    src, dst = argv[1], argv[2]
    sign = "--no-sign" not in argv[3:]
    orig = open(src, "rb").read()
    sha = hashlib.sha256(orig).hexdigest()
    if sha != EXPECTED_SHA256:
        raise SystemExit(f"CommCenter SHA-256 不匹配: {sha} (期望 {EXPECTED_SHA256})")
    for off in PATTERN_OFFSETS:
        if orig[off:off + 20] != PATTERN_20B:
            raise SystemExit(f"0x{off:x} 的守卫签名不匹配: {orig[off:off+20].hex()}")
    for off in PATCH_OFFSETS:
        if orig[off:off + 4] != ORIG_INSN:
            raise SystemExit(f"0x{off:x} 原指令不是 cbz: {orig[off:off+4].hex()}")
        if orig[off - 0x30:off - 0x30 + 8] != TARGET_8B:
            raise SystemExit(f"0x{off-0x30:x} 目标块不匹配: {orig[off-0x30:off-0x30+8].hex()}")
    buf = bytearray(orig)
    for off in PATCH_OFFSETS:
        buf[off:off + 4] = PATCH_INSN
    diff = [i for i, (a, b) in enumerate(zip(orig, buf)) if a != b]
    if len(diff) != 8:
        raise SystemExit(f"补丁后差异字节数异常: {len(diff)}")
    os.makedirs(os.path.dirname(os.path.abspath(dst)), exist_ok=True)
    open(dst, "wb").write(buf)
    os.chmod(dst, 0o755)

    if sign:
        ent = tempfile.NamedTemporaryFile(suffix=".plist", delete=False)
        ent.close()
        try:
            with open(ent.name, "wb") as f:
                subprocess.run(["codesign", "-d", "--entitlements", ":-", src], stdout=f, check=True)
            subprocess.run([
                "codesign", "-f", "-s", "-", "-i", "com.apple.coretelephony",
                "--entitlements", ent.name, dst,
            ], check=True)
        finally:
            os.unlink(ent.name)
    print(f"patched {dst}: {len(orig)} -> {len(buf)} bytes, sha256={hashlib.sha256(buf).hexdigest()}")


if __name__ == "__main__":
    main(sys.argv)
