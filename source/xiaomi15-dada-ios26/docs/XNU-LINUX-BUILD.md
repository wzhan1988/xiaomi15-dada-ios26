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

## 6. 后续

1. 已能加载到 `bsd_init` 且越过 `mld_domifattach`，当前卡在 `ether_family_init` 的
   `nxdom_prov_ext_init`（com.apple.feth）；先在 `nxdom_prov_ext_init` 前后加精确打印、核对
   `com.apple.feth` 的 `nxdpi_init` 符号/回调来源，再决定是否仍需 `cpus=1`。未上机通过前不得把
   `status.json` 的 `device_tested`、`release_ready` 标成 true。
2. 若要让 `config_all`/kext 符号集也通过，需要给 iig 替身补齐全量 DriverKit 方法实现，
   或在 macOS 上用真 `iig` 生成 `.iig.cpp`。
3. 蜂窝数据通路当前卡在 CommCenter 未发 WDS `0x0020 Start Network`（见
   `versions/dada-port97k/report.md`）。有了源码构建环境后，可直接把新的 WDS/QMI 诊断或修复
   编进内核，而不是继续在二进制里找 NOP 空间。
