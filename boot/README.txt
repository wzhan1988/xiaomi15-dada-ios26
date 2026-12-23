V97i DSU 临时启动包（小米 15 / dada / SM8750，iOS 26.6.2 23G90）
================================================================

本包不包含 DSU 系统卷（system_gsi），假设手机已通过 Android DSU 安装器
装好 23G90 系统卷。全程临时启动，不刷写任何分区，重启手机即回到 Android。

文件清单
--------
  dada92-usb.img               临时 EFI/xnuloader 引导器（2,236,416 字节）
  dada97i-dsu-varfix.bin       默认启动包：已修复 var.skel 截断导致的启动卡死
                               （98,985,880 字节，cmdline 与原始包一致）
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
  fastboot stage dada97i-dsu-varfix.bin
  fastboot oem run

若 xnuloader 里已有旧内核在跑，需先结束旧会话再重新加载：
  fastboot oem stop         # 等 1~2 秒
  fastboot stage dada97i-dsu-varfix.bin
  fastboot oem run

取回运行日志：
  fastboot oem log
  fastboot get_staged run.log

回到 Android：
  fastboot reboot   （或长按电源键重启）

关于「加载很慢 / 卡在启动界面」的修复（var.skel）
------------------------------------------------
init 把 /etc/var.skel（iOS 26 模板 + build.sh 追加条目，共 20,175 字节）
读入 16384 字节的静态缓冲，超出 16383 字节的尾部被静默丢弃，正好把
ByHost/com.apple.migration.plist 一行劈成两半并截断其后 39 行。结果：
  - 迁移标记 com.apple.migration.plist / com.apple.DataMigration.plist 未写入
  - com.apple.purplebuddy.plist（SetupDone）、.GlobalPreferences.plist、
    com.apple.springboard.plist、/private/var/mobile/tmp、keybags/persona.kb、
    zoneinfo 符号链接等全部缺失
  - 日志出现 "init: ... does not fit in 16383 bytes" 与
    "[FAIL] create the directories of the data volume"
  - SpringBoard 主线程卡在 FBSystemShellInitialize、backboardd 卡在
    DMPerformMigration，PosterBoard 不被拉起，桌面长时间不出现；
    /private/var/keybags/persona.kb 缺失还使 usermanagerd 每 10 秒
    SIGABRT「Daemon failed to load persona manifest」

本版镜像离线修复了 /etc/var.skel：
  1. 删去 /private/var/MobileAsset/PreinstalledAssetsV2/InstallWithOs 下
     56 行空资产目录条目（约 10 KB，运行时按需创建无害）；
  2. 补上 markers 所需的 /private/var/db/diagnostics/timesync 与
     /private/var/db/uuidtext 目录，使数据卷检查真正通过；
  3. 按「父目录先于子目录/文件」重排条目（原模板中
     /private/var/containers/Shared/SystemGroup 排在 /private/var/containers
     之前，会导致中途 mkdir ENOENT 并中断后续所有条目）。
最终 var.skel 为 9,847 字节：146 个目录 + 20 个文件 + 符号链接，全部关键条目
完整保留；启动日志显示 "146 directories, 20 files" 与
"[ ok ] create the directories of the data volume"。
内核、cmdline 未改动；RAM 盘用仓库自带 mkapfs.py 原样重建（同为
19,514 块 × 4096 字节，卷名 com.apple.fairplayd.H2 与权限不变）。
源码 current/userland/v49/init.c 的 skeleton 缓冲同时由 16384 扩为 65536，
供以后重编 init 时根治；本镜像里仍是原 init 二进制，仅改数据。

关于撤销 usermanagerd 禁用
--------------------------
上一版 nopersona 包在内核 cmdline 的 exec_deny 里加入 usermanagerd，以压制
persona manifest 崩溃循环。var.skel 修复后 /private/var/keybags/persona.kb
恢复，usermanagerd 能正常启动，不再出现该崩溃；此时若继续 exec_deny
usermanagerd，SpringBoard 主线程会卡在 UMUserSessionDataMigrationSetup 的同步
XPC 上。因此默认包恢复为原始 cmdline（不再禁用 usermanagerd），
文件名改为 dada97i-dsu-varfix.bin，原始 dada97i-dsu.bin 保留作对照。

验证状态
--------
  - 2026-12-23 已上机实测（设备 c76356a0，xnuloader USB 启动）：
    var.skel 检查通过；datamigrator 正常运行 18.8 秒后退出；PosterBoard 被
    spawn 并生成海报；SpringBoard 主线程进入 CoreAnimation/UIKit 更新循环并
    创建多块 IOSurface，AXSpringBoardServer 可被 AccessibilityUI 查到
    （查找失败从 93 次降至 1 次）。修复前同一阶段卡在
    FBSystemShellInitialize / DMPerformMigration，PosterBoard 从未 spawn。
  - 尚未完成完整桌面稳定性复测（图标/壁纸/控制中心等长期观察），
    不把完整度标为已验证。

残余的 kpersona_find_by_type() failed / Unable to find persona 报错源于内核
设计取舍（无 persona，需重编译内核才能根治）。exec_deny 仍含
spaceattributiond 等，launchd 会每 10 秒重试一次（噪声，不阻塞桌面）。

注意
----
  - 不要把 dada97i-daily.bin 与本包混用：daily 是独立分区模式，
    本包从 DSU 系统卷读取。
  - 这是开发版 V97i：蜂窝基带 iOS 桥接尚未通过（约第 54 秒复位），
    高负载下图标偶发消失、控制中心卡顿等问题仍存在。
  - 详细打包与刷入原理见仓库根 AGENTS.md 与 source/xiaomi15-dada-ios26/ 下脚本。
