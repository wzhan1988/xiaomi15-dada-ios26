#!/usr/bin/env bash
# V97i DSU 临时启动脚本（macOS / Linux）
# 全程临时启动，不刷写任何分区；手机重启后自动回到 Android。
# 前置条件：手机已通过 USB 调试连接，且 DSU 系统卷（system_gsi）已安装。
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
LOADER="$HERE/dada92-usb.img"
PAYLOAD="$HERE/dada97i-dsu-nopersona.bin"
SUMS="$HERE/SHA256SUMS.txt"

expect_loader=5993bb645712f9aa42b2f0bd4f319125a8d050f6a448e1932c9dd7d0cd89b656
expect_payload=59d96f6c70209e409d1082d9a21b49cfa65098983867b6811d8b5a2604132acf

say() { printf '\n== %s\n' "$*"; }
die() { printf '\n错误：%s\n' "$*" >&2; exit 1; }

sha256_of() {
  if command -v shasum >/dev/null 2>&1; then shasum -a 256 "$1" | awk '{print $1}';
  elif command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | awk '{print $1}';
  else die "缺少 shasum / sha256sum，无法校验镜像"; fi
}

for t in adb fastboot; do
  command -v "$t" >/dev/null 2>&1 || die "找不到 $t，请先安装 Android platform-tools"
done
[ -f "$LOADER" ] || die "缺少 $LOADER"
[ -f "$PAYLOAD" ] || die "缺少 $PAYLOAD"
[ -f "$SUMS" ] || die "缺少 $SUMS"

say "校验镜像 SHA-256"
got_loader=$(sha256_of "$LOADER")
got_payload=$(sha256_of "$PAYLOAD")
[ "$got_loader" = "$expect_loader" ] || die "dada92-usb.img 校验失败：$got_loader"
[ "$got_payload" = "$expect_payload" ] || die "dada97i-dsu-nopersona.bin 校验失败：$got_payload"
echo "dada92-usb.img  OK ($got_loader)"
echo "dada97i-dsu-nopersona.bin OK ($got_payload)"

wait_fastboot() {
  local want="$1" secs="$2" out i=0
  while [ "$i" -lt "$secs" ]; do
    out=$(fastboot devices 2>/dev/null || true)
    if [ -n "$out" ]; then
      case "$want" in
        any) echo "$out"; return 0 ;;
        *) case "$out" in *"$want"*) echo "$out"; return 0 ;; esac ;;
      esac
    fi
    sleep 1; i=$((i + 1))
  done
  return 1
}

if adb devices 2>/dev/null | grep -qE '^[[:space:]]*[0-9A-Za-z]+[[:space:]]+device'; then
  dev=$(adb devices | awk '$2=="device" {print $1; exit}')
  say "设备 $dev 处于 Android，检查前置条件"
  product=$(adb -s "$dev" shell getprop ro.product.device | tr -d '\r')
  [ "$product" = "dada" ] || die "设备不是 dada（当前 $product）"
  battery=$(adb -s "$dev" shell dumpsys battery | awk '/^[[:space:]]*level:/ {print $2; exit}')
  temp=$(adb -s "$dev" shell dumpsys battery | awk '/^[[:space:]]*temperature:/ {print $2; exit}')
  echo "电量 ${battery}%  温度 $((temp / 10))°C  当前槽位 $(adb -s "$dev" shell getprop ro.boot.slot_suffix | tr -d '\r')"
  if [ "${battery:-0}" -lt 30 ]; then echo "提示：电量低于 30%，建议先充电再启动"; fi
  say "重启进入 fastboot"
  adb -s "$dev" reboot bootloader
fi

wait_fastboot any 60 >/dev/null || die "未检测到 fastboot 设备"
say "fastboot 已连接：$(fastboot devices)"

say "临时启动引导器 dada92-usb.img"
fastboot boot "$LOADER"
wait_fastboot xnuloader 75 >/dev/null || die "引导器未进入 xnuloader（可尝试 fastboot oem log）"
echo "xnuloader 已常驻：$(fastboot devices)"

say "只读检查 DSU 系统卷"
fastboot oem dsu
fastboot oem log >/dev/null
fastboot get_staged "$HERE/.dsu-check.log" >/dev/null
cat "$HERE/.dsu-check.log" 2>/dev/null || true
rm -f "$HERE/.dsu-check.log"

say "载入 dada97i-dsu-nopersona.bin 并启动 iOS"
fastboot stage "$PAYLOAD"
fastboot oem run

cat <<'EOF'

已发出启动命令。手机重启即自动回到 Android，不会修改任何分区。

取回运行日志：
  fastboot oem log && fastboot get_staged run.log

回到 Android：
  fastboot reboot   （或长按电源键重启）
EOF
