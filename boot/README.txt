V97i DSU 临时启动包（小米 15 / dada / SM8750，iOS 26.6.2 23G90）
================================================================

本包不包含 DSU 系统卷（system_gsi），假设手机已通过 Android DSU 安装器
装好 23G90 系统卷。全程临时启动，不刷写任何分区，重启手机即回到 Android。

文件清单
--------
  dada92-usb.img               临时 EFI/xnuloader 引导器（2,236,416 字节）
  dada97i-dsu-nopersona.bin    默认启动包：已修复 var.skel 截断并禁用 usermanagerd
                               的 persona 崩溃循环（98,985,880 字节）
  dada97i-dsu.bin              交接包原始 DSU 启动包（备用，98,985,880 字节）
  SHA256SUMS.txt               上述镜像的 SHA-256 校验基准
  boot.sh                      macOS / Linux 一键启动脚本
  boot.bat                     Windows 一键启动脚本

前置条件
--------
  1. 解锁 Bootloader，开启 USB 调试，已安装 Android platform-tools（adb / fastboot）
  2. 手机已安装 DSU 系统卷（可用 fastboot oem dsu 检查 system_gsi 是否存在）
  3. 建议电量 >= 30%，温度 5~40 °C，并备份 Android 数据

使用方法
--------
  macOS / Linux：  chmod +x boot.sh && ./boot.sh
  Windows：        双击 boot.bat（或命令行执行）

等价的手动命令：
  adb reboot bootloader
  fastboot boot dada92-usb.img
  fastboot oem dsu          # 只读确认 system_gsi 存在
  fastboot stage dada97i-dsu-nopersona.bin
  fastboot oem run

取回运行日志：
  fastboot oem log
  fastboot get_staged run.log

回到 Android：
  fastboot reboot   （或长按电源键重启）

关于默认启动包的改动
--------------------
本移植版不实现 personas（kpersona_find_by_type() 返回 ESRCH，见
source/xiaomi15-dada-ios26/base-dada/base/xnu/redwood.patch）。iOS 26 的
com.apple.mobile.usermanagerd 因此每 10 秒 SIGABRT「Daemon failed to load
persona manifest」。nopersona 改动仅离线修改 XNUP 的 cmdline（ramdisk 的 var.skel 修复另见下节）：在内核
exec_deny 列表中加入 usermanagerd（并移除 128 字节上限下溢出的
AssetCacheLocatorService），使该 daemon 在 exec 前被 EPERM 拒绝，消除
SIGABRT 循环。未修改内核二进制。

实机对比（同 DSU 槽，约 1 分钟日志）：
  Daemon failed to load persona manifest:  18 -> 0
  hakios: posix_spawn 错误:                46 -> 22
  <Error>:                                532 -> 459
  PANIC:                                    0 -> 0

残余的 kpersona_find_by_type() failed / Unable to find persona 报错源于内核
设计取舍，需重编译内核才能从根上消除；当前环境无 XNU 源码与 arm64e 工具链。
如需对照，可手动 stage 原始 dada97i-dsu.bin。

关于「加载很慢 / 卡在启动界面」的修复（var.skel）
----------------------------------------------
init 把 /etc/var.skel（模板 + build.sh 追加的条目，共 20,175 字节）读入
16384 字节的静态缓冲，超过 16383 字节的尾部被静默丢弃，正好把
ByHost/com.apple.migration.plist 一行劈成两半并截断后面 39 行。结果：
  - 迁移标记 com.apple.migration.plist / com.apple.DataMigration.plist 未写入
  - iOS 26 的 purplebuddy（SetupDone）、.GlobalPreferences.plist、
    springboard.plist、/private/var/mobile/tmp、keybags/persona.kb、
    zoneinfo 符号链接等 39 项全部缺失
  - 日志出现 "init: ... does not fit in 16383 bytes" 与
    "[FAIL] create the directories of the data volume"
  - SpringBoard 线程卡在 FBSystemShellInitialize，backboardd 线程卡在
    DMPerformMigration，PosterBoard 一直未被拉起，桌面长时间不出现
本版镜像离线裁剪了 /etc/var.skel：删去 /private/var/MobileAsset/
PreinstalledAssetsV2/InstallWithOs 下 56 行空资产目录条目（约 10 KB，
运行时按需创建无害），使文件降至 9,765 字节，全部关键条目完整保留。
内核、cmdline 未改动；RAM 盘用仓库自带 mkapfs.py 原样重建（同为
19,514 块 × 4096 字节，卷名与权限不变）。源码
current/userland/v49/init.c 的 skeleton 缓冲同时由 16384 扩为 65536，
供以后重编 init 时根治；本镜像里仍是原 init 二进制，仅改数据。

该修复尚未上机复测（device_tested=false）：脚本与哈希已更新，直接重新执行
boot.sh / boot.bat 即可；抓日志复查 init 段不再出现 does not fit，且
SpringBoard 能进入桌面。

注意
----
  - 不要把 dada97i-daily.bin 与本包混用：daily 是独立分区模式，
    本包从 DSU 系统卷读取。
  - 这是开发版 V97i：蜂窝基带 iOS 桥接尚未通过（约第 54 秒复位），
    高负载下图标偶发消失、控制中心卡顿等问题仍存在。
  - 详细打包与刷入原理见仓库根 AGENTS.md 与 source/xiaomi15-dada-ios26/ 下脚本。
