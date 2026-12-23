V97i DSU 临时启动包（小米 15 / dada / SM8750，iOS 26.6.2 23G90）
================================================================

本包不包含 DSU 系统卷（system_gsi），假设手机已通过 Android DSU 安装器
装好 23G90 系统卷。全程临时启动，不刷写任何分区，重启手机即回到 Android。

文件清单
--------
  dada92-usb.img               临时 EFI/xnuloader 引导器（2,236,416 字节）
  dada97i-dsu-varfix.bin       默认启动包：修复 var.skel 截断，并在 cmdline 追加
                               dadagpu_preempt=0 避开 GPU 双 ring 抢占死锁
                               （98,985,896 字节，2026-12-23 实测可进桌面）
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
内核、cmdline 未改动（仅 var.skel 修复版如此）；RAM 盘用仓库自带
mkapfs.py 原样重建（同为 19,514 块 × 4096 字节，卷名
com.apple.fairplayd.H2 与权限不变）。当前默认包在此之上又给 cmdline
追加了 dadagpu_preempt=0，详见下节。
源码 current/userland/v49/init.c 的 skeleton 缓冲同时由 16384 扩为 65536，
供以后重编 init 时根治；本镜像里仍是原 init 二进制，仅改数据。

关于撤销 usermanagerd 禁用
--------------------------
上一版 nopersona 包在内核 cmdline 的 exec_deny 里加入 usermanagerd，以压制
persona manifest 崩溃循环。var.skel 修复后 /private/var/keybags/persona.kb
恢复，usermanagerd 能正常启动，不再出现该崩溃；此时若继续 exec_deny
usermanagerd，SpringBoard 主线程会卡在 UMUserSessionDataMigrationSetup 的同步
XPC 上。因此恢复原始 cmdline（不再禁用 usermanagerd），文件名改为
dada97i-dsu-varfix.bin，原始 dada97i-dsu.bin 保留作对照。之后为越过
GPU 抢占死锁，又给该包 cmdline 追加了 dadagpu_preempt=0。

关于 dadagpu_preempt=0（GPU 双 ring 抢占死锁）
--------------------------------------------
只修 var.skel、不改 cmdline 时，SpringBoard 能进入 CoreAnimation 更新循环，
但随后 GPU 驱动会卡死：
  dgpu: gpu: no answer: submission ... is the last, done ...
  dgpu: gpu: PREEMPTION FAULTED: the switch from ring 1 to ring 0 is not over
       after 10 s ... no more switches / preemption timed out
之后 MiniIOMobileFramebuffer 以 "the GPU is not done with surface ... after
500 ms; keeping previous frame" 停在最后一帧，屏幕冻结在苹果标志/进度条。
在 cmdline 追加 dadagpu_preempt=0 回退为单 ring 提交后（驱动源码
versions/dada-port97b/rm-hakios_dada_gpu.c 记载的开关，作者早期
native-mesh-single-ring 变体也使用），实测该故障完全消失并进入桌面：
  - 全程 0 次 PREEMPTION FAULTED / preemption timed out / the GPU is not done
  - 启动期帧率 55~58 fps，静止桌面 3 fps，触摸操作时 25 fps
  - PosterBoard 正常 spawn，DADA_APPS 注册 21 个应用容器
  - +90 s 采样 SpringBoard t0 在 QuartzCore 渲染，+150 s 主线程与
    backboardd t0 均已回到 mach_msg 空闲循环

验证状态
--------
  - 2026-12-23 从 Android 重新按官方流程启动（adb reboot bootloader →
    fastboot boot dada92-usb.img → oem dsu 确认 system_gsi 21,474,836,480 B
    → stage → oem run），使用本包 dada97i-dsu-varfix.bin 实测进入主屏幕：
    桌面出现、触摸/滑动有响应、可打开应用。本次日志中 var.skel 检查通过
    （146 dirs / 20 files），无 GPU 抢占死锁，无上次卡在
    FBSystemShellInitialize / DMPerformMigration 的现象。
  - 尚未解决（与作者 V97i 记录一致，不标为完整度已验证）：
    * 主屏幕没有壁纸：PosterBoard 仅有 LockScreen 1 张与 Ambient 7 张
      海报，PRPosterRoleBackdrop 为 0 张（PBFPosterExtensionDataStore
      错误 -2203）；+[SBSUIWallpaperService restoreDefaultWallpaper] 已在
      +40 s 调用但仍未生成主屏壁纸。当前 cmdline 没有作者 daily 版的
      ufs_native=1 ufs_write=1 var_store=1 dada_system=darwin var_fs=hfs
      （/private/var 持久化，跨启动保留布局/壁纸数据），待进一步验证。
    * 偶发闪屏（README.md 已列为 V97i 显示项待确认限制）。
    * 蜂窝基带约第 54 秒复位；高负载图标消失、控制中心卡顿。

残余的 kpersona_find_by_type() failed / Unable to find persona 报错源于内核
设计取舍（无 persona，需重编译内核才能根治）。exec_deny 仍含
spaceattributiond 等，launchd 会每 10 秒重试一次（噪声，不阻塞桌面）。

注意
----
  - 不要把 dada97i-daily.bin 与本包混用：daily 是独立分区模式，
    本包从 DSU 系统卷读取。
  - 这是开发版 V97i：蜂窝基带 iOS 桥接尚未通过（约第 54 秒复位），
    高负载下图标偶发消失、偶发闪屏、控制中心卡顿；主屏幕壁纸目前
    不显示（原因见上「验证状态」）。
  - 详细打包与刷入原理见仓库根 AGENTS.md 与 source/xiaomi15-dada-ios26/ 下脚本。
