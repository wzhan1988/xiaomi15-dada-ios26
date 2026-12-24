# 在 Linux 上重编 V97i XNU 内核

本文记录 2026-12-24 在 macOS 宿主（Apple silicon）上用 Colima 虚拟机搭起的可复现构建环境、
踩过的坑，以及一次完整编译链接的实测结果。目标是能从 `current/` 的干净源码与补丁重新产出
arm64e 的 XNU 内核，而不是只能对现成二进制打补丁。

## 1. 宿主与虚拟机

外置盘 `/Volumes/BB2DROID` 同时放 Colima 的 VM 数据、干净源码树和补丁后的源码树：

```sh
export COLIMA_HOME=/Volumes/BB2DROID/.colima
colima start --vm-type=vz --arch aarch64 --cpu 6 --disk 20        # aarch64 / Ubuntu 24.04.4
colima ssh -- bash -lc 'cat /etc/os-release | head -2'
```

VM 内系统盘 19G，构建完成后剩余约 14G。宿主与 VM 之间用 `colima ssh -- bash -lc '...'` 传命令、
用 `colima ssh -- ... > file` 或 `cp`（virtiofs 挂载）传文件。

## 2. VM 内需要装的东西

| 组件 | 安装方式 | 用途 |
|---|---|---|
| clang 21 | apt.llvm.org 的 `llvm.sh 21` + `libclang-common-21-dev` | 交叉编译 XNU（`-target arm64e-apple-darwin`） |
| gawk | `apt install gawk` | `SETUP/kextsymboltool` 之前的 `makesyscalls.sh` 依赖 awk 保留 `\(`，mawk 会吃掉反斜杠，导致 `init_sysent.c: expected expression` |
| 其他 apt 包 | `uuid-dev ninja-build cmake build-essential flex bison libssl-dev python3` | 主机工具与依赖 |
| theos Linux 工具链 | `https://github.com/L1ghtmann/llvm-project/releases/latest/download/iOSToolchain-aarch64.tar.xz` 解到 `~/theos/toolchain/linux/iphone/bin` | cctools 的 `ld`/`ld64`、`nm`、`strip`、`lipo` 等 Mach-O 工具 |
| iPhoneOS16.5.sdk | theos/sdks 稀疏检出 | `xnu-deps/sdk/iPhoneOS16.5.xnu.sdk` 的基础 |
| MacOSX26.5 SDK DriverKit 头 | 宿主 `/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk/System/Library/Frameworks/Kernel.framework/Versions/A/Headers/DriverKit` 的 35 个头 | xnu-12377/iOS 26 的 `.iig` 比 13.3 SDK 新，需覆盖 `xnu-deps/MacOSX13.3.sdk/.../Headers/DriverKit` |

把仓库 `source/xiaomi15-dada-ios26/base-dada/base` 拷到 VM 的 `~/xnu-build/base-dada/base`；
`xnu-deps/setup.sh` 会在这里生成 SDK、host 工具和静态库（都不入库）。

## 3. 源码树

宿主外置盘上准备干净树与 V97i 树：

```sh
python3 tools/prepare_v97i.py /Volumes/BB2DROID/ios26-build/xnu-clean /Volumes/BB2DROID/ios26-build/xnu-dada-v97i
python3 tools/prepare_v97i.py /Volumes/BB2DROID/ios26-build/xnu-dada-v97i   # PASS 175 V97i source files
```

`current/v97i-from-base.patch` 已把 5 行兼容声明移到 `#include <sys/systm.h>` 之后（原先在文件头，
Linux clang 会报 `unknown type name 'uint32_t'`）；`current/sources.json` 的
`bsd/dev/hakios_dada_cpu.c` 基准已同步为 `2de0d3dc…`。把 `xnu-dada-v97i` 拷到 VM
的 `~/xnu-build/xnu-v97i`（约 104M，175 个校验文件）。

## 4. 依赖阶段与已知修补

仓库脚本已合入下列修复，从干净环境直接跑即可：

```sh
cd ~/xnu-build/base-dada/base
THEOS=$HOME/theos bash xnu-deps/setup.sh --stage1          # 下载源、编 mig/migcom/unifdef/tcsh、装 SDK
DRIVERKIT_HEADERS=<26.5 SDK 的 DriverKit 目录> THEOS=$HOME/theos bash xnu-deps/setup.sh --stage1
XNU_SRC=$HOME/xnu-build/xnu-v97i XNU_ARCH=arm64e XNU_SDK_VERSION=26.0 \
  THEOS=$HOME/theos bash xnu-deps/setup.sh --stage2        # libfirehose_kernel.a、libpthread_kext.a
PATH=$PWD/xnu-deps/host/bin:$PATH THEOS=$HOME/theos bash tools/mk-ath12k.sh
```

- `xnu-env.sh` 末尾 `true`：`setup.sh` 在 `set -e` 下 source 该文件，Linux 上最后一条
  `[ … = Darwin ] && export …` 返回 1，会让 setup 直接退出。
- `xnu-deps/host/bin/xnu-clang`：过滤 Apple 私有 SME 开关、`-idirafter` clang resource include、
  `-D__PTRAUTH_INTRINSICS__=1`、按 `XNU_ARCH` 选 target、`--ld-path=ld64`。
- `xnu-deps/setup.sh`：stage2 导出头需 `-DXNU_KERNEL_PRIVATE=1`；`host/bin/awk` 指向 gawk；
  `DRIVERKIT_HEADERS` 可覆盖新版 DriverKit 头。
- `xnu-deps/host/bin/iig`：没有预生成头时，为 xnu 内部测试类 `TestDextRematch` 生成最小
  `*_Methods`/`*_KernelMethods` 宏头（否则 `TestDextRematch_Methods` 未定义）。
- `xnu-deps/iig-impl/OSObject.iig.cpp`：补 6 个 `kIOReturnUnsupported` 桩
  （`TestDextRematch::Start/Stop/MetaClass::Dispatch`、`IOExtensiblePaniclog::Dispatch`、
  `IOService::_Dispatch`），消除链接未定义符号。
- `tools/mk-ath12k.sh`：Linux v7.0.14 稀疏克隆默认改用 GitHub `gregkh/linux`（kernel.org
  限速，19 分钟仅 56MB），失败再退回 kernel.org；`LINUX_GIT_URL` 可覆盖。产出
  `xnu-deps/build/ath12k/out/ath12k.o`（810,024 字节），由 `xnu-build.sh` 自动链接。

## 5. 编译内核

```sh
cd ~/xnu-build/base-dada/base
XNU_SRC=$HOME/xnu-build/xnu-v97i XNU_ARCH=arm64e XNU_SDK_VERSION=26.0 \
  RC_DARWIN_KERNEL_VERSION=12377.121.6 ./xnu-build.sh -j6 build
```

要点：

- `RC_DARWIN_KERNEL_VERSION` 必填，否则 `MakeInc.kernel:299: Could not determine xnu version`；
  值取自 `BUILD/obj/xnuVersion`（`12377.121.6`）。
- 用显式目标 `build`：`default: all` 会再跑 `config_all` 的 `check_all_exports`，
  `kextsymboltool` 会因 iig 替身缺少约 266 个 DriverKit Invoke 方法而报
  `exported name not in import list`（内核二进制本身已链接完成）。这些符号属于 kext 符号集，
  对重编内核与打补丁不阻塞；`BUILD_EXIT=0` 只在使用 `build` 目标时成立。

实测（2026-12-24 04:03）：

| 产物 | 大小 | SHA-256 |
|---|---:|---|
| `mach.development.bcm2837.unstripped.noctf` | 23,711,600 | `f6afe3ea83b2b6ed2064a1d5143edd370bd066843677cf04a6916c2716a98842` |
| `mach.development.bcm2837`（strip 后） | 19,245,840 | — |

`file` 结果为 `Mach-O 64-bit executable arm64e`，`__text` 起始 `0xfffffff0072a0000`，
内核符号齐全（`d96j_bridge_snapshot`、`bb_format_stats`、`g_bb`、`hakios_bb_qmux_*` 等）。
与 V97i 交付内核（19,055,648 字节、`__TEXT_EXEC` `0xfffffff0072a4000`）并非逐字节一致：
工具链与 iig 替身不同，地址会漂移，因此 V97k 那种按固定 VA 注入的二进制补丁必须对**重编产物**
重新定位，不能直接复用 V97i 的地址常量。

### 重编内核首次上机（2026-12-24 07:57）

用同一 DSU payload 格式（XNUP + kernel/ramdisk/cmdline 三段）把 `mach.development.bcm2837`
替换进 `dada97k4` 的诊断盘，其余 ramdisk/cmdline 不变，得到
`/private/tmp/dada97i-rebuilt-src-test.bin`（212,020,992 字节，
SHA `4437f85d61605ee5b29a1ab93d4520b4a66ee02b712237e7cfbdf268cb5a2474`）。
`fastboot boot dsu-kit/dada92-usb.img` → `oem dsu` → `stage` → `oem run` 后：

- 加载器正常识别三段：`payload entry 'kernel' size 125ab10`（19,245,840）、
  `ramdisk size b7d8000`、`cmdline size 399`；`kernel va fffffff007004000..fffffff0086dab10`、
  PAC 自测与 83e8 个指针签名全部通过；
- 内核确实启动并打印了**自己**的版本串：
  `Darwin Kernel Version 12377.121.6: Thu Dec 24 03:33:43 CST 2026; weizhehuanionghan:xnu-v97i/BUILD/obj/DEVELOPMENT_ARM64_BCM2837`；
- 走到 `bsd_init` → `bsd_autoconf` → `loopattach`，停在 `[74.944712] mld_domifattach`
  （lo0 的 IPv6 MLD 附着），此后 2 分钟内日志不再增长（连续三次 `oem log` +
  `get_staged` 得到完全相同的 32,767 字节快照），未到 launchd/桌面。日志副本：
  `logs/run-rebuilt-src/live1..3.log`；已 `fastboot -s xnuloader reboot` 回 Android。

结论：**构建环境能产出可被 xnuloader 加载、能执行到 BSD 初始化的真内核**，但重编产物还不能直接
日常使用；`mld_domifattach` 挂起需要先定位（优先看是否存在 panic/栈回溯、DEVELOPMENT 配置差异、
以及 iig 替身缺失符号对 IOKit/网络初始化的影响），修好后再谈把 V97j/V97k 改动编进源码。

### 重编内核第二次上机（2026-12-24 12:13，越过 mld_domifattach）

外置卷源码给 `dlil.c`/`mld6.c` 加调试打印、`debug.c` 把 panic 文本转给 loader（`loader_return`）
后重编 `rebuilt-kernel-stripped3`（19,245,960 字节，SHA-256 `3512c541906c00ec…`），打包为
`/private/tmp/dada97i-rebuilt-src-test3.bin`（varfix 盘，cmdline 追加 `cpus=1 loader_return_after=120`）。
`fastboot boot dsu-kit/dada92-usb.img` → `oem dsu` → `stage` → `oem run`：

- 加载器与 PAC 正常；内核启动并打印 `Darwin Kernel Version 12377.121.6 … xnu-v97i`；
- `mld_domifattach` 本次**正常返回**（`dlil_dbg: mld_domifattach returned 0xfffffff6ef589260`、
  `lo0: attached`、`ifnet_attach … threads scheduled`），上次挂起已不再复现；
- 前进到 `bsd_init: calling ether_family_init` → `SK[0]: nxdom_prov_add … (com.apple.feth) dom netif`
  → 最后一条停在 `SK[0]: nxdom_prov_ext_init`（未写完），此后 2 分钟日志完全不变
  （`live10.log` 与 `final.log` 逐字节相同，`get_staged` 32,767 字节上限）；未到 launchd/桌面；
- 无 `panic`/`EARLY PANIC`/`== PANIC` 行；已 `fastboot -s xnuloader reboot` 回 Android
  （电量 46%、电池 23.6 °C）。日志副本：`logs/run-rebuilt-src4/live1..10.log`、`final.log`。

结论：挂起点由 `mld_domifattach`（lo0 MLD 附着）后移到 `ether_family_init` 的 Skywalk 域初始化
（`com.apple.feth` 外部 domain provider 的 `nxdpi_init` 路径，代码在
`bsd/skywalk/nexus/nexus_kern.c:nxdom_prov_ext_init`）。注意本轮加了 `cpus=1`，与上次 `cpus=8`
不同，判断修复是否只靠源码改动前需保持参数一致复测。

### 重编内核第三次上机（2026-12-24 13:36，定位到 ld64 链接缺陷）

先解释上一轮「日志停在 `nxdom_prov_ext_init`」：并不是死机。loader 在设备上没有名为
`logdump` 的分区（`find_log_partition` 返回 NULL），`write_logs` 走的是把内核日志用
`put_char` 回显进 loader 自己 `log_buf[32768]` 的分支，所以内核返回后的日志在 32,767 字节处
被截断（正好停在第二个 `nxdom_prov_ext_init`，即 `com.apple.headless`）；而运行中 `oem log`
是直接读内核环形缓冲的 live 日志，不受此限。为此在内核 `osfmk/arm64/loader_return.c` 的
`loader_jump` 加了 boot-arg `loader_log_tail=<bytes>`：返回时只把日志最后 N 字节交给 loader
（`N` 取 23000 可让 loader log+分隔符+内核日志完整放进 32,768 字节）。

在 `bsd/skywalk/nexus/nexus_kern.c`（`nxdpi_init` 前后）、`bsd/kern/bsd_init.c`
（`ether_family_init` 之后每个 `*_init()` 前后）加打印后，以 VM 内 `xnu-build.sh build` 重编为
`rebuilt-kernel-stripped4`（19,246,400 字节），打包 `/private/tmp/dada97i-rebuilt-src-test4.bin`
（cmdline 追加 `cpus=1 loader_return_after=120 loader_log_tail=23000`）上机：

- 所有后续初始化都正常返回并走到 `bsd_init: vfs_mountroot`、`load_init_program: attempting to
  load /usr/appleinternal/sbin/launchd.development`（约 67.8 s）；
- 随即 panic：`Kernel data abort. at pc 0xfffffff007480edc, lr ...`，`far: 0x4000`；
  用 unstripped 内核 + `atos` 符号化为 `_bcopyout + 192 ← copyout + 200 ←
  load_init_program_at_path + 84`——就是给 launchd 路径字符串做 `copyout(path, 0x4000, len)`
  时写未映射的用户页。
- 正常情况下 `copyout` 构造故障应经 `osfmk/arm64/sleh.c:find_copyio_recovery_entry()` 查
  `__TEXT,__copyio_vectors`（`copyio_recover_table`）恢复返回 `EFAULT`，不应 panic。
  对比作者交付内核（`dsu-kit/dada97i-dsu-varfix.bin` 内 kernel），该表 10×24 字节是正常的
  相对偏移（如 0x2b9367…）；重编内核的表值是 `0xff92d1406` 之类垃圾（且恰好等于正确值加常数
  `0xff9008000`）。
- 最小复现：`clang -target arm64e -mkernel` 汇编 `.quad L1 - _copyio_recover_table`，用 theos
  工具链的 cctools-port `ld64-609` 加 `-pie -image_base 0xfffffff007004000 -rename_section
  __TEXT __text __TEXT_EXEC __text` 链接，表值就变错；换 macOS 宿主自带的 `ld` 链接同样的目标
  文件则正确。结论：**cctools-port ld64-609 在跨段（`__TEXT` ↔ `__TEXT_EXEC`）符号差值重定位上
  有缺陷**，与源码和编译器无关；此前三轮「挂起/缓慢」的元凶也是这张表失效导致 copyin/copyout
  故障处理异常。

### 宿主重链接修复（2026-12-24 13:52，稳定进桌面）

把 VM 编好的目标文件复制到宿主可读的外置卷，用 macOS 的 `ld` 重新做最后一步链接：

```sh
source/xiaomi15-dada-ios26/tools/host-relink-kernel.sh /private/tmp/rebuilt-kernel-host4
```

脚本会 `colima ssh` 把 `BUILD/obj/DEVELOPMENT_ARM64_BCM2837` 的对象、`link.filelist`、
`linkarguments/linkarchives`、SDK 里的 `libfirehose_kernel.a`/`libpthread_kext.a` 和 `ath12k.o`
同步到 `/Volumes/BB2DROID/ios26-build/hostlink`，重写路径后用 `xcrun clang++`（Apple ld）
按 XNU 的链接参数链接，再 `xcrun strip -S`。产出 19,245,008 字节
（SHA-256 `578405c1e88ed820188322c882eac68f9ca893bf4811c698381fdd4c3f35cd8f`），
`__TEXT,__copyio_vectors` 表值恢复正常（第 7 条 `_bcopyout` 区间 0x2d5bd6..0x2d5cae → 恢复点
`copyio_error` 0x2d59ee）。

上机验证（`fastboot boot dada92-usb.img` → `oem dsu` → `stage` → `oem run`）：

- **test5**（cmdline 追加 `cpus=1 loader_return_after=120 loader_log_tail=23000`）：
  `logs/run-rebuilt-src6/live1..16.log`。约 34 s 起 live 日志出现 launchd/xpcproxy/cfprefsd/
  backboardd/wifid 用户态日志；120 s 定时返回前 SpringBoard 已启动，`MiniIOMobileFramebuffer`
  报告 5000 ms 内 267 帧（约 53 fps），`ath12k stage 6 scans 1, networks seen 10`；
  无 panic。120 s 到点后按 boot-arg 返回 loader。
- **test6**（只追加 `cpus=1`，不设 `loader_return_after`）：`logs/run-rebuilt-src7/live1..24.log`。
  约 60 s 起用户态拉起，之后连续 3.5 分钟以上日志持续更新（SpringBoard 1721 次、帧率
  45–53 fps、`DADA_SCANOUT_ROWS` 持续写入、Wi‑Fi 扫描持续），无 panic/无返回，系统稳定停留
  在桌面；随后 `fastboot -s xnuloader reboot` 回 Android（电量 81%、电池 30 °C）。

结论：**从 `current/` 源码重编的 arm64e 内核已能稳定启动 iOS 并进入 SpringBoard 桌面**，
前提是最后一步链接改用 macOS 宿主 `ld`（脚本已入库）。本轮加入的调试打印
（`dlil.c`、`mld6.c`、`debug.c`、`nexus_kern.c`、`bsd_init.c`、`loader_return.c`、`BCM2837.h`）
在 `/Volumes/BB2DROID/ios26-build/xnu-dada-v97i` 源码树里，尚未整理成仓库补丁；
`cpus=1` 是否仍必要（上轮 `cpus=8` 挂起是否也源于同一张表）待用宿主链接内核复测。

### 屏幕取证：`oem screenshot` 不行，用内核录制（2026-12-24 15:04）

`oem screenshot` 交给宿主的是 loader 记下的 GOP 帧缓冲（`getvar screen` 报 1200 2670 4800），
它不是 iOS 实际扫描输出的那块内存：dump 出来基本全黑，只有顶部几条错行撕裂的白色条带
（内核 cmdline 里 `fbwidth=1206`，与 GOP 的 1200 也不一致），不能用来判断桌面。

真正可用于取证的是内核显示驱动自带的录制：cmdline 加
`rec_secs=6 rec_start=80 rec_mb=480`（`rec_step` 默认 3，即 1/3 分辨率、RGB 三字节），
内核会把合成后的每一帧序列化到一块物理连续内存（`RWREC003` 头 + 每帧时间戳与像素），
返回 loader 后 `oem recording` + `fastboot get_staged` 取回，再用
`base/tools/recording.py`（或按头结构自己解 PNG）取出帧。本轮 test7 在
`cpus=1 loader_return_after=125 rec_secs=6 rec_start=80 rec_mb=480` 下取回
193 帧（402×890，`logs/run-rebuilt-src8/rec7.bin`，207,156,196 字节），最后一帧就是
iOS 锁屏：状态栏绿色充电电池 90%、中文日期「12月15日周二 · 丙午年冬月初七」、
大时钟 04:40、底部「向上轻扫以打开」和 Home 指示条——见
[`img/xnu-rebuilt-lockscreen.png`](img/xnu-rebuilt-lockscreen.png)。这张锁屏背景是黑的，
因为 test4~test7 的镜像都是基于 `dsu-kit/dada97i-dsu-varfix.bin` 打包的，它的 RAM 盘里没有
PosterBoard 注入库（`/redwood/r4` 的 `inject_poster26`），所以没有渐变墙纸；与内核无关。

### 墙纸恢复：改用 poster 盘的 RAM 盘重打包（2026-12-24 15:30）

按 `dsu-kit/README-dada97i-dsu-poster.txt`（poster 盘与 varfix 盘内核相同，差异只在
`fbwidth=1200` 与 RAM 盘新增的 `/redwood/r1~r4`、505 B `/etc/inject.conf`），用 poster 盘的
RAM 盘和 cmdline（保留它原有的 `fbwidth=1200`、`dadagpu_preempt=0` 等）加上宿主重链内核重新
打包 test8（`/private/tmp/dada97i-rebuilt-src-test8.bin`，99,236,792 B，SHA-256
`9e03bb73…1b941b5`；cmdline 追加 `cpus=1 loader_log_tail=23000 loader_return_after=125
rec_secs=6 rec_start=80 rec_mb=480`）。上机后取回录制 120 帧（400×890，
`logs/run-rebuilt-src9/rec8.bin`，128,160,992 字节），锁屏已有紫蓝渐变墙纸、电池 95%、
04:40——见 [`img/xnu-rebuilt-lockscreen-wallpaper.png`](img/xnu-rebuilt-lockscreen-wallpaper.png)。
之后 `fastboot -s xnuloader reboot` 回 Android（电量 97%，27.0 °C）。

（观察：poster 盘下锁屏底部的「向上轻扫以打开」提示文字未出现，仅有 Home 指示条；
test7 的 varfix 盘有该文字。不影响壁纸，待后续排查 PosterBoard/SpringBoard 的注入差异。）

### 默认时间改为当地时间（2026-12-24 15:46）

锁屏原先显示「12月15日 04:40」，有两个原因：

1. **时区是 UTC**：RAM 盘 `/etc/var.skel` 把 `/private/var/db/timezone/localtime`
   链到 `/var/db/timezone/zoneinfo/Etc/UTC`（`build.sh` 按构建机时区生成，Colima 构建机为 UTC）。
2. **时钟停在打包时刻**：手机没有 RTC 驱动，`init.c` 用 cmdline 的 `epoch=SECONDS` 调
   `settimeofday()`；原镜像的 `epoch=1797309520`（2026-12-15 04:38:40 UTC）是旧打包值。

修复：在 `/private/tmp/v97i-root3`（由 poster 根目录 `v97i-root2` 复制）把 var.skel 的
localtime 链接目标改成 `/var/db/timezone/zoneinfo/Asia/Shanghai`，用
`mkapfs.py -z --plain fw -o root-new3.apfs com.apple.fairplayd.H2=v97i-root3`
重建 RAM 盘（79,990,784 字节）；打包时把 cmdline 的 `epoch=` 刷新为当前时间。重打包
`dsu-kit/dada97i-dsu-poster.bin`（新 SHA-256 `28db6cd8…3712f7`）与 test9 镜像
（`/private/tmp/dada97i-rebuilt-src-test9.bin`，重编内核 + root-new3 + `epoch=1798098205`
+ 录制参数）。test9 上机取回录制最后一帧（`logs/run-rebuilt-src10/rec9.bin`，92 帧）显示
「12月24日周四 15:44」，即当时北京时间——见
[`img/xnu-rebuilt-lockscreen-localtime.png`](img/xnu-rebuilt-lockscreen-localtime.png)。
之后已回 Android（电量 99%，27.0 °C）。

### 蜂窝：poster 根盘必须带 Mav25 固件与 `apticket.der`（2026-12-24 17:30）

要让 `CommCenter` 真的去拉基带，poster 根盘除了
`<uuid>/usr/local/standalone/firmware/Baseband/Mav25`（27 个文件，197 MB，来自 23G90 的
bbfw，见 `versions/dada-port97l/report.md`）还必须带上
`<uuid>/System/Library/Caches/apticket.der`（150 字节，
SHA-256 `7962fd11d46c2eea8b70862bdee4cfda12b6c604d5080da43ccd1298890b009c`）。
两张盘都补上后，`mkapfs.py -z --plain fw` 出来的根盘约 213 MB，上机可见
Sahara 交换完成、QMUX 客户端建立、桥接把 QMUX 转发到真实 modem：

```
D97d sahara phase=1 ... hello=10 reads=40 pops=40 writes=30 queued=0
D97f exchange phase=1 ... done=10 errors=0
D96j local phase=1 ... clients=71 qmux1_tx=624 qmux1_rx=331
D97g qmux phase=1 matched=1 ... assigned=31 forwarded=31
```

注意：pack 后若隔很久才启动，时钟仍会停在 pack 时刻（无 RTC）；每次重打包时需把
`epoch=` 更新为 `date +%s`。

## 6. 后续

1. 重编内核已能稳定进桌面（`cpus=1`，宿主 `ld` 链接）。下一步：把 V97k 诊断确认的蜂窝缺口
   （`hakios_ipa_boot_init` 未被调用、`pdp_ip` 地址/路由配置缺失）编进源码并在真机复测；
   同时用 `cpus=8` 复测确认 SMP 是否也已正常。
2. 若要让 `config_all`/kext 符号集也通过，需要给 iig 替身补齐全量 DriverKit 方法实现，
   或在 macOS 上用真 `iig` 生成 `.iig.cpp`。
3. 蜂窝数据通路：V97k5~k10 已用 `net_test` 的 smoke 步（`sysctl hw.nx789j_ipa_smoke=1`）把
   内核独立 WDS/IPA 状态机走通到 IPv4 会话 UP（见 `versions/dada-port97k/report.md` 与
   `.workbuddy/memory/2026-12-24.md`），剩余是内核侧创建 `pdp_ip` 接口并配置地址/路由，以及
   `mobileactivationd`/CommCenter 的激活判定问题（V97k 结论）。有了可用的源码内核，这些修复
   可直接改源码重编验证。
