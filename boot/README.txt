V97i DSU 临时启动包（小米 15 / dada / SM8750，iOS 26.6.2 23G90）
================================================================

本包不包含 DSU 系统卷（system_gsi），假设手机已通过 Android DSU 安装器
装好 23G90 系统卷。全程临时启动，不刷写任何分区，重启手机即回到 Android。

文件清单
--------
  dada92-usb.img    临时 EFI/xnuloader 引导器（2,236,416 字节）
  dada97i-dsu.bin   V97i DSU 模式 XNUP 启动包（98,985,880 字节）
  SHA256SUMS.txt    上述两个文件的 SHA-256 校验基准
  boot.sh           macOS / Linux 一键启动脚本
  boot.bat          Windows 一键启动脚本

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
  fastboot stage dada97i-dsu.bin
  fastboot oem run

取回运行日志：
  fastboot oem log
  fastboot get_staged run.log

回到 Android：
  fastboot reboot   （或长按电源键重启）

注意
----
  - 不要把 dada97i-daily.bin 与本包混用：daily 是独立分区模式，
    dada97i-dsu.bin 才是从 DSU 系统卷读取的启动包。
  - 这是开发版 V97i：蜂窝基带 iOS 桥接尚未通过（约第 54 秒复位），
    高负载下图标偶发消失、控制中心卡顿等问题仍存在。
  - 详细打包与刷入原理见仓库根 AGENTS.md 与 source/xiaomi15-dada-ios26/ 下脚本。
