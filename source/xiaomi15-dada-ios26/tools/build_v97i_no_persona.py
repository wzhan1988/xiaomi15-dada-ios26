"""Offline V97i XNUP rebuild: stop the usermanagerd persona-manifest crash loop.

The port has no personas (kpersona_find_by_type() returns ESRCH by design), so
iOS 26's com.apple.mobile.usermanagerd aborts every ~10 s with
"Daemon failed to load persona manifest", producing hundreds of persona lookup
errors and posix_spawn failures. The kernel's boot-arg exec_deny=NAME[,NAME...]
refuses a program by its exec file name (TUNABLE_STR buffer is 128 bytes), so
adding "usermanagerd" there stops the crash loop without rebuilding the kernel.

The existing exec_deny value is 121 chars; appending ",usermanagerd" would
overflow the 128-byte kernel buffer. Drop AssetCacheLocatorService (25 chars,
not involved in any observed boot error) to keep the value at 109 chars.
"""
from __future__ import annotations
import argparse
import hashlib
import struct
from pathlib import Path

from check_v97i import unpack

DROP_NAMES = {"AssetCacheLocatorService"}
ADD_NAMES = ["usermanagerd"]
MAX_EXEC_DENY = 127  # TUNABLE_STR(..., 128, ...) leaves one byte for NUL


def build(raw: bytes) -> tuple[bytes, str]:
    parts = unpack(raw)
    cmd = parts["cmdline"].rstrip(b"\0").decode("ascii")
    words = cmd.split()
    idx = next((i for i, w in enumerate(words) if w.startswith("exec_deny=")), None)
    if idx is None:
        raise ValueError("no exec_deny boot-arg in input XNUP")
    names = [n for n in words[idx].split("=", 1)[1].split(",") if n]
    if "usermanagerd" in names:
        return raw, " ".join(words)
    names = [n for n in names if n not in DROP_NAMES] + ADD_NAMES
    value = "exec_deny=" + ",".join(names)
    if len(value) > MAX_EXEC_DENY:
        raise ValueError(f"exec_deny too long ({len(value)} > {MAX_EXEC_DENY}): {value}")
    words[idx] = value
    new_cmd = " ".join(words)
    if len(new_cmd) + 91 >= 1024:
        raise ValueError("cmdline too long for the kernel boot-args buffer")
    parts["cmdline"] = new_cmd.encode("ascii") + b"\0"

    body = bytearray()
    for key, data in parts.items():
        body += struct.pack("<16sII", key.encode(), len(data), 0)
        body += data + bytes(-len(data) % 16)
    body += bytes(24)
    packed = struct.pack("<4sI", b"XNUP", len(body)) + body
    if unpack(packed) != parts:
        raise ValueError("XNUP round trip failed")
    return packed, new_cmd


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("input", type=Path, nargs="?", default=Path("../../../dsu-kit/dada97i-dsu.bin"))
    ap.add_argument("output", type=Path, nargs="?", default=Path("../../../dsu-kit/dada97i-dsu-nopersona.bin"))
    args = ap.parse_args()
    data, cmd = build(args.input.read_bytes())
    with args.output.open("xb") as f:
        f.write(data)
    print(hashlib.sha256(data).hexdigest(), args.output)
    print("exec_deny:", next(w for w in cmd.split() if w.startswith("exec_deny=")))


if __name__ == "__main__":
    main()
