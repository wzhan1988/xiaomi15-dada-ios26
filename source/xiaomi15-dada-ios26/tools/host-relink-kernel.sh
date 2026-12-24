#!/bin/bash
# Re-link the XNU kernel built inside the Colima VM with the macOS host's ld.
#
# Why this exists:
#   The theos Linux toolchain ships cctools-port ld64-609. For a -pie kernel link
#   with -rename_section (code moved to __TEXT_EXEC), it resolves cross-segment
#   symbol-difference relocations (.quad label - _copyio_recover_table) to wrong
#   values, corrupting __TEXT,__copyio_vectors. The first recoverable copyin /
#   copyout fault (e.g. load_init_program_at_path copying launchd's path to a
#   scratch page) then brings the kernel down with "Kernel data abort" instead of
#   returning EFAULT. The object files are fine; only the final link is wrong.
#   Re-linking the same objects with Apple's ld (via xcrun clang++) fixes the table
#   and the kernel boots to SpringBoard (verified 2026-12-24, see docs/XNU-LINUX-BUILD.md).
#
# Usage (on the macOS host, after `./xnu-build.sh build` succeeded in the VM):
#   source/xiaomi15-dada-ios26/tools/host-relink-kernel.sh [out]
#
# Environment overrides: COLIMA_HOME, BUILD, KERNEL, HOSTLINK.
set -euo pipefail

export COLIMA_HOME=${COLIMA_HOME:-/Volumes/BB2DROID/.colima}
BUILD=${BUILD:-DEVELOPMENT_ARM64_BCM2837}
KERNEL=${KERNEL:-mach.development.bcm2837}
OUT=${1:-/private/tmp/$KERNEL.host}
HOSTLINK=${HOSTLINK:-/Volumes/BB2DROID/ios26-build/hostlink}

# 1. Stage objects, link filelist, archives and argument files on the shared volume.
colima ssh -- env HL="$HOSTLINK" BLD="$BUILD" KRN="$KERNEL" bash -s <<'REMOTE'
set -euo pipefail
XNU="$HOME/xnu-build/xnu-v97i"
BASE="$HOME/xnu-build/base-dada/base"
O="$XNU/BUILD/obj/$BLD"
SDK="$BASE/xnu-deps/sdk/iPhoneOS16.5.xnu.sdk/usr/local/lib/kernel"
ATH="$BASE/xnu-deps/build/ath12k/out/ath12k.o"
[ -f "$O/$KRN.unstripped.noctf" ] || { echo 'VM kernel not built yet' >&2; exit 1; }
rm -rf "$HL" && mkdir -p "$HL/kernellib" "$HL/obj"
cp -a "$SDK"/* "$HL/kernellib/"
cp "$ATH" "$HL/"
rsync -a --exclude='*.a' --exclude='*.dSYM' "$O/" "$HL/obj/"
sed -i "s#$O#$HL/obj#g" "$HL/obj/link.filelist"
cp "$O/$KRN.link/$KRN.linkarguments" "$O/$KRN.link/$KRN.linkarchives" "$HL/obj/"
sed -i "s#$SDK#$HL/kernellib#g; s#$ATH#$HL/ath12k.o#g" \
  "$HL/obj/$KRN.linkarguments" "$HL/obj/$KRN.linkarchives"
REMOTE

# 2. Link on the host with Apple's ld, mirroring the XNU make rule:
#    $(LD) $(LDFLAGS_KERNEL) $(LDFLAGS_KERNEL_ONLY) -filelist link.filelist
#          lastkerneldataconst.o lastkernelconstructor.o nonlto.o version.o
#          -o <kernel> $(LD_KERNEL_LIBS) $(LD_KERNEL_ARCHIVES)
#    linkarguments = "$(LDFLAGS_KERNEL) $(LD_KERNEL_LIBS) $(EXTRA_KC_LINKARGS)".
cd "$HOSTLINK/obj"
ARGS=$(cat "$KERNEL.linkarguments")
ARGS=${ARGS% -Wl,-rename_segment,__LASTDATA_CONST,__LAST}
ARGS=${ARGS% -lcc_kext}

if ! xcrun clang++ $ARGS \
    -Wl,-add_split_seg_info -Wl,-kernel \
    -Wl,-alias_list,"$HOSTLINK/obj/all-alias.exp" \
    -Wl,-sectcreate,__LINKINFO,__symbolsets,"$HOSTLINK/obj/symbolsets.plist" \
    -Wl,-segprot,__LINKINFO,r--,r-- \
    -filelist link.filelist lastkerneldataconst.o lastkernelconstructor.o nonlto.o version.o \
    -o "$HOSTLINK/$KERNEL.unstripped" \
    -lcc_kext -L"$HOSTLINK/kernellib" -L"$HOSTLINK/kernellib/platform" \
    -lfirehose_kernel -lpthread_kext "$HOSTLINK/ath12k.o" \
    > "$HOSTLINK/link.log" 2>&1; then
  tail -40 "$HOSTLINK/link.log" >&2
  exit 1
fi

# 3. Strip debug symbols like the DEVELOPMENT build (STRIP_FLAGS = -S).
xcrun strip -S "$HOSTLINK/$KERNEL.unstripped" -o "$OUT"
echo "host-linked: $OUT"
ls -l "$OUT"
shasum -a 256 "$OUT"
