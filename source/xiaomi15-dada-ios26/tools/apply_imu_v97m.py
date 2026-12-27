#!/usr/bin/env python3
"""Apply the v97m IMU pack (rotation + 9-axis compass) to the V97i/v97l XNU tree in the Colima VM.

Modes (run inside the VM):
  patch    apply the 4 source patches and copy the new bsd/dev sources into the XNU tree
  build    incremental xnu-build.sh build (link is expected to fail until the extra objects
           are put in link.filelist; objects/link arguments are what we need)
  prepare  compile IORegistryEntry replacement, DadaSPU.cpp, dada_adsp_fastrpc.c and
           dada_sensors.c with cached compile records, stage them under BUILD/obj/.../imu,
           rewrite link.filelist (replace IORegistryEntry.cpo, append the 3 extra objects)
  all      patch + build + prepare

The final link is done on the macOS host with Apple's ld via tools/host-relink-kernel.sh
(the Linux ld64-609 corrupts the cross-segment copyio table).
"""
from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import subprocess
import sys
from pathlib import Path

KERNEL_SOURCES = ('dada_sensors.h', 'dada_sensors.c', 'dada_adsp_fastrpc.c', 'DadaSPU.cpp')
BUILD_TARGET = 'mach.development.bcm2837'


def sha16(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()[:16]


def do_patch(xnu: Path, kernel_dir: Path) -> None:
    sys.path.insert(0, str(kernel_dir))
    import dada_imu

    edits = (
        ('bsd/kern/bsd_init.c', dada_imu.bsd_init_source, b'dada_sensors_init'),
        ('osfmk/arm64/loader_return.c', dada_imu.loader_return_source, b'dada_sensors_quiesce'),
        ('bsd/dev/redwood_adsp.c', dada_imu.adsp_source, b'adsp-glink: CHANNEL_FASTRPC open'),
        ('bsd/dev/hakios_nx789j_modem.c', dada_imu.modem_lowdma_source, b'dada_fastrpc'),
    )
    for rel, fn, marker in edits:
        p = xnu / rel
        old = p.read_bytes()
        if marker in old:
            print(f'[patch] {rel}: already patched')
            continue
        new = fn(old.decode('utf-8')).encode('utf-8')
        p.write_bytes(new)
        print(f'[patch] {rel}: {sha16(old)} -> {sha16(new)}')

    for name in KERNEL_SOURCES:
        dst = xnu / 'bsd/dev' / name
        shutil.copy2(kernel_dir / name, dst)
        print(f'[copy] {dst}')


def do_build(xnu: Path, work: Path) -> None:
    base = xnu.parent / 'base-dada/base'
    env = os.environ.copy()
    env.update(
        XNU_SRC=str(xnu),
        XNU_ARCH='arm64e',
        XNU_SDK_VERSION='26.0',
        RC_DARWIN_KERNEL_VERSION='12377.121.6',
    )
    work.mkdir(parents=True, exist_ok=True)
    log = work / 'build.log'
    print(f'[build] {base}/xnu-build.sh -j6 build')
    with log.open('wb') as f:
        rc = subprocess.run(['bash', './xnu-build.sh', '-j6', 'build'], cwd=base, env=env,
                            stdout=f, stderr=subprocess.STDOUT).returncode
    lines = log.read_text(errors='replace').splitlines()
    print('\n'.join(lines[-40:]))
    print(f'[build] rc={rc} log={log}')
    # An undefined-symbol link failure (dada_sensors_init / FastRPC) is the expected state
    # until `prepare` registers the extra objects.
    obj = xnu / 'BUILD/obj/DEVELOPMENT_ARM64_BCM2837'
    print('[build] objects:', {p.name: p.stat().st_size for p in [
        obj / 'iokit/DEVELOPMENT/IORegistryEntry.cpo',
        obj / 'bsd/DEVELOPMENT/redwood_adsp.o',
        obj / 'bsd/DEVELOPMENT/bsd_init.o',
        obj / 'bsd/DEVELOPMENT/hakios_nx789j_modem.o',
        obj / 'osfmk/arm64/DEVELOPMENT/loader_return.o',
    ] if p.exists()})


def do_prepare(xnu: Path, kernel_dir: Path, work: Path) -> None:
    sys.path.insert(0, str(kernel_dir))
    import dada_imu

    obj_root = xnu / 'BUILD/obj/DEVELOPMENT_ARM64_BCM2837'
    work.mkdir(parents=True, exist_ok=True)
    replacements, extra = dada_imu.prepare_and_compile(xnu, obj_root, work, os.environ)

    imu = obj_root / 'imu'
    imu.mkdir(exist_ok=True)
    filelist = obj_root / 'link.filelist'
    lines = filelist.read_text().splitlines()

    for old, new in replacements.items():
        dst = imu / Path(old).name
        shutil.copy2(new, dst)
        hits = [i for i, line in enumerate(lines) if line.strip() == old]
        if len(hits) != 1:
            hits = [i for i, line in enumerate(lines) if old in line]
        if len(hits) != 1:
            raise SystemExit(f'link.filelist: expected 1 entry for {old}, found {len(hits)}')
        lines[hits[0]] = str(dst)
        print(f'[filelist] replace {Path(old).name} -> {dst}')

    for src in extra:
        dst = imu / Path(src).name
        shutil.copy2(src, dst)
        lines.append(str(dst))
        print(f'[filelist] append {dst}')

    filelist.write_text('\n'.join(lines) + '\n')

    # host-relink-kernel.sh checks the VM kernel exists as a "build done" sentinel; when the
    # Linux-link step failed (expected), touch a placeholder so the host relink can proceed.
    sentinel = obj_root / f'{BUILD_TARGET}.unstripped.noctf'
    if not sentinel.exists():
        sentinel.touch()
        print(f'[prepare] touched sentinel {sentinel}')
    for need in (obj_root / f'{BUILD_TARGET}.link/{BUILD_TARGET}.linkarguments',
                 obj_root / f'{BUILD_TARGET}.link/{BUILD_TARGET}.linkarchives'):
        print(f'[prepare] {"OK" if need.exists() else "MISSING"} {need}')


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('mode', choices=('patch', 'build', 'prepare', 'all'))
    parser.add_argument('--xnu', type=Path, default=Path.home() / 'xnu-build/xnu-v97i')
    parser.add_argument('--kernel-dir', type=Path, default=Path.home() / 'imu-work/kernel')
    parser.add_argument('--work', type=Path, default=Path.home() / 'imu-work/work')
    args = parser.parse_args()
    xnu = args.xnu.resolve()
    kernel_dir = args.kernel_dir.resolve()
    work = args.work.resolve()
    if args.mode in ('patch', 'all'):
        do_patch(xnu, kernel_dir)
    if args.mode in ('build', 'all'):
        do_build(xnu, work)
    if args.mode in ('prepare', 'all'):
        do_prepare(xnu, kernel_dir, work)


if __name__ == '__main__':
    main()
