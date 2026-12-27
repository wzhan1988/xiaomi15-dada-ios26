dada97m-dsu-imu.bin 说明
========================

2026-12-27。在 v97l7 poster 盘（dada97i-dsu-poster.bin）基础上合入
source/xiaomi15-dada-ios26/versions/dada-port97m 的「自动旋转 + 9 轴原生指南针」
整合包并实机启动验证的 DSU 测试镜像。

文件信息
--------
  文件名   dsu-kit/dada97m-dsu-imu.bin
  大小     246,491,656 字节
  SHA-256  8a99e6d48448785e32610409b0976d0f1f71a21f1ef5465a641e96cd11f04b19
  其余目录约束、启动方式与 dada97i-dsu-poster.bin 相同（全程临时启动）：
    fastboot boot dsu-kit/dada92-usb.img
    fastboot -s xnuloader oem dsu
    fastboot -s xnuloader stage dsu-kit/dada97m-dsu-imu.bin
    fastboot -s xnuloader oem run

组成
----
  1. 内核：V97i（12377.121.6）合入 IMU 补丁后 VM 增量编译 + 宿主 ld 重链 + strip
     19,420,680 字节
     SHA-256 a8cbbf8114afb929e5a413d81cc64b01e9f4cd4bde21ce65bcb5b935c203300b
     * 补丁脚本 versions/dada-port97m/kernel/dada_imu.py（本机驱动
       tools/apply_imu_v97m.py，修了 _replace_once 传 bytes 与 adsp 误判两处）。
     * 新增/合入：dada_sensors.c/.h（/dev/annibale-sensors，QMI SNS_CLIENT 400）、
       dada_adsp_fastrpc.c（FastRPC sensorspd/apps_std 监听 + /redwood/sensors/
       配置零配置供给）、DadaSPU.cpp（AppleSPUHIDDevice 虚拟 SPU + FastPath）、
       IORegistryEntry::setRegistryEntryID。
     * 宿主重链与 VM 重编复现出逐字节相同内核（a8cbbf81…）。
  2. RAM 盘：227,069,952 字节，卷名 com.apple.fairplayd.H2
     SHA-256 046d3c55a03e20cf878f5e064cd0d44766669ca6ccde861cb0c945cf3ae7539c
     * 在 v97l 交付根盘上合入 versions/dada-port97m/prebuilt-ramdisk：
       /redwood/bin/{dada-sensors-service,orientd}、lib/{AppleSPULib.plugin,
       IOHIDLib.plugin}、LaunchDaemons/com.redwood.sensors.plist、83 个 ODM +
       2 个 vendor 传感器配置。
     * 本机适配两处（否则 DSU 启动下该守护进程不会被 launchd 加载）：
       a) com.redwood.sensors.plist 移除 UserName=root：本机 launchd 把所有
          LaunchDaemons 作业导入 user/501 域，带 UserName=root 的 plist 被静默
          跳过（日志无任何 com.redwood.sensors 行）。移除后与 wifi/demo/varstore
          一样以 501 域用户运行。
       b) init.c 新增 overlay_launchdaemons()：DSU 启动路径（stage0dsu 直接切到
          手机存储里的 iOS 卷）不经过 flash_root()，卷自带的
          /System/Library/LaunchDaemons 没有 com.redwood.sensors；改为把 RAM 盘的
          /redwood/LaunchDaemons 以 bindfs+MNT_UNION 叠在 /System/Library/LaunchDaemons
          上（readdir 取上层完整列表，仅卷内独有的文件按名回落）。同时 init 在
          /private/var 下创建 /private/var/dada 并 chown 501:501，供守护进程持久化
          磁力计偏置。补丁见 versions/dada-port97m/init-dsu-launchdaemons.patch；
          新 init 由 base-dada init.c 在宿主用 clang -arch arm64e -static -nostdlib
          编 mini/start/init 三对象后以 Apple ld 链接（与原 init 同为无签名静态
          arm64e Mach-O）。
  3. cmdline：897 字节（相对 v97l 基线仅刷新 epoch；保留 adsp=1 dadaadsp=1 等）。
     交付盘去掉了测试用的 loader_return_after=300，不会到点自动返回（与
     dada97i-dsu-poster.bin 交付盘一致）。

实机验证（2026-12-27，测试盘 poster-v97m-imu-test4.bin，cpus=8，
loader_return_after=300，内核/根盘与交付盘相同，仅 cmdline 多该参数）
------------------------------------------------------------------------
  通过（fastboot get_staged 全程日志 1,318,471 字节，12,059 行）：
  - 内核：Darwin 12377.121.6 xnu-v97i；dada-sensors: /dev/annibale-sensors ready
    (ADSP SSC only, K90 GPIO bitbang disabled; accel=1 gyro=1 mag=1)；
    dada-fastrpc: FastRPC sensorspd listener started；无 panic（仅 300 秒到点
    loader 关停阶段的收尾信号，与之前基线一致）。
  - init：38 checks, 0 failed；新增 `[ ok ] our launchd jobs, over the iOS volume's`。
  - launchd：成功导入并在 user/501 域拉起 com.redwood.sensors，xpcproxy 生成
    dada-sensors-service[14]；Wi-Fi/无线、demo、varstore、thermald、metal-primer、
    SpringBoard、backboardd 等原有作业全部正常启动。
  - dada-sensors-service：starting → HID probe done (saw_reset=1) → 13 个 SPU
    bind rc=0（accel/orientation/spu motion 4/8/26/20/1/7/3/5）→
    published prox/accel/gyro/orient/mag/spu9/spu6 →
    DeviceOpenedByEventSystem（accel type=13、gyro type=20、mag type=21、
    orientation type=10、8 个 SPU 服务 spu=4/8/26/20/1/7/3/5 全被 event system
    打开）→ 心跳持续输出（ori=5 竖屏为主，末段出现 ori=4；a/g/m/spu6/spu9 计数
    持续推进；hdg 由 178° 变到 158°；cal=0 pts 由 1 增到 9）。
  - 内核 DadaSPU：newUserClient OK #14..#19 type=0x61736864（AppleSPULib.plugin
    与 CoreMotion/Compass 接通）；DADA_APPS 注册记录含 com.apple.compass。
  - 自 17:17:42 启动到 300 秒到点关停前，守护进程一直存活（269,090 ms 后收到
    关停信号 exit(1)，随后 KeepAlive 重拉）；无 FAILED to create HID service。

未验证 / 局限（如实）
--------------------
  - 本轮全程无人手操作：未在屏幕上人工确认自动旋转/水平仪/指南针 UI 指向，
    ori=5→4 变化的物理含义也未与屏幕方向逐帧对照；cal=0(R=0) 表示尚未完成
    硬铁球面校准，按整合包 README：若运行在只读内存模式（var_store=0，本盘
    /private/var 为内存根，重启不保留 mag_bias），首次打开指南针后需在空中
    划 3~5 秒 3D「8」字校准。
  - 整合包 README 要求向 /LaunchDaemons/com.apple.jetsamproperties.V53.plist
    写入 com.redwood.sensors 的 64MB Jetsam 限制；本 23G90 系统卷/默认根盘
    中不存在该文件（launchd.ios 引用的是 /System/Library/LaunchDaemons 下的
    com.apple.jetsamproperties.NonUI.plist 等，也不存在），本轮未配置；
    守护进程实测工作集很小，未出现 jetsam 击杀。
  - 交付盘相对实测盘仅少了 cmdline 的 loader_return_after=300，未单独再上机。
  - 未把任何 device_tested / release_ready / complete 状态标记为 true。

后续复测建议
------------
  1. 用交付盘启动，手动转动机身确认自动旋转/水平仪，打开指南针划「8」字后看
     指向是否稳定。
  2. 若长驻使用需要内存上限，可在合适位置补 com.redwood.sensors 的
     JetsamProperties（埋在系统卷或作业 plist 的 JetsamProperties 键）。
