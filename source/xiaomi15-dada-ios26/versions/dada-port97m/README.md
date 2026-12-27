# Xiaomi 15 (`dada`) iOS 26.6.2 (`23G90`) 自动旋转 + 9 轴原生指南针独立整合包

本整合包提取自 Xiaomi 15（SM8750 / `dada`）实机验证通过（Test #11 自动旋转 & 水平仪通过、Test #14 原生 9 轴指南针通过）的完整内核与用户态传感器栈。

## 包含内容

### 1. `kernel/` — 内核驱动与补丁
- `dada_adsp_fastrpc.c`：ADSP FastRPC `sensorspd` / `apps_std` 监听服务，从 `/redwood/sensors/` 向 ADSP 零配置提供小米 15 传感器配置文件（含虚拟 `/sys/class/mi_display/disp-DSI-0/panel_info`）。
- `dada_sensors.h` / `dada_sensors.c`：高通 ADSP SSC QMI `SNS_CLIENT` 驱动（`/dev/annibale-sensors`），以 25 Hz 订阅 `accel`、`gyro`、`mag`，同时订阅 `mag_cal`、`proximity`、`ambient_light`。
- `DadaSPU.cpp`：`IOHIDEventService` + FastPath（`sel=0/1/2`）内核 SPU 桥，供 `CoreMotion` / `locationd` / 原生指南针 / 测距仪水平仪实时读取 6 轴（`0xff0c/5`）和 9 轴（`0xff0c/4`）融合帧。
- `dada_imu.py`：内核树自动合入脚本（补丁 `IORegistryEntry`、编译链接 `DadaSPU.cpp`、`dada_adsp_fastrpc.c`、`dada_sensors.c`）。

### 2. `userland/` — 用户态融合服务与 CFPlugIn 垫片源码
- `dada_sensors_service.c`：独立传感器 HID 虚拟服务守护进程（零冲突，不注入 `SpringBoard`）：
  - **LSM6DSV（加速度 + 陀螺仪）芯片到机身坐标系矩阵**：`(-oy, +ox, +oz)`（`det = +1`，经小米 15 安卓实测与 iOS 竖屏/左横屏/右横屏/水平仪验证）。
  - **AK0991X（磁力计）芯片到机身坐标系矩阵**：`(+oy, -ox, +oz)`（`det = +1`，逆向自 `sm8750_ak991x_0.json` `.orient` 并经实机地磁倾角与南北方向验证）。
  - 发布虚拟 HID 设备：`proximity`、`accel`、`gyro`、`mag`、`orientation`（`0x0020/0x008a`，带防抖状态机）以及 8 个 `0xff0c` SPU 虚拟服务（含 `usage 4` 9 轴与 `usage 5` 6 轴）。
- `dada_motion_fusion9.h` / `dada_motion_fusion9.c`：
  - 精确实现 iOS 26.6.2（`23G90`）`CoreMotion` `CLSensorFusionServiceSPU::populateDeviceMotion` 期望的 **100 字节 type-2 9 轴 SPU 数据包**（`XMagneticNorthZVertical` 四元数 `qx,qy,qz,qw`、原始地磁、硬铁偏置、航向角、航向精度与校准等级）。
  - 负反馈 9 轴互补姿态融合 + 静止陀螺零偏追踪。
  - **重力倾角约束 + 5×5 IRLS（Huber/Tukey）抗干扰硬铁球面校准**（96 点空间均匀采样 + 异常强磁离群点自动抑制与淘汰 + `/private/var/dada/mag_bias.bin` 持久化）。
- `input26_motion_fusion.h` / `input26_motion_fusion.c`：6 轴 SPU（`0xff0c/5`，52 字节 type-3）融合模块，支撑测距仪水平仪。
- `apple_spu_shim.c` / `iohidlib_shim.c`：`AppleSPULib.plugin` 与 `IOHIDLib.plugin` CFPlugIn 垫片。
- `orientd.c`：辅助方向服务。
- `com.redwood.sensors.plist` / `dada_sensors_service.entitlements` / `build_imu_userland.sh`。

### 3. `prebuilt-ramdisk/` — 可直接放入 Ramdisk（`/redwood/...`）的已签名成品
所有二进制均已按 `arm64e` iOS 26 ad-hoc 签名并带完整 entitlements（与 Test #14 实测镜像逐字节一致）：
- `bin/dada-sensors-service` -> `/redwood/bin/dada-sensors-service`
- `bin/orientd` -> `/redwood/bin/orientd`
- `LaunchDaemons/com.redwood.sensors.plist` -> `/redwood/LaunchDaemons/com.redwood.sensors.plist`
- `lib/AppleSPULib.plugin/{AppleSPULib,Info.plist}` -> `/redwood/lib/AppleSPULib.plugin/`
- `lib/IOHIDLib.plugin/{IOHIDLib,Info.plist}` -> `/redwood/lib/IOHIDLib.plugin/`
- `sensors/odm/etc/sensors/config/*`（83 个小米 15 ODM 传感器配置）-> `/redwood/sensors/odm/etc/sensors/config/`
- `sensors/vendor/etc/sensors/*`（2 个 Vendor 传感器注册表配置）-> `/redwood/sensors/vendor/etc/sensors/`

## 集成要点
1. **内核侧**：通过 `kernel/dada_imu.py` 将 `dada_adsp_fastrpc.c`、`dada_sensors.c`、`DadaSPU.cpp` 合入 XNU 并启动 `dada_sensors_init()` / `dada_adsp_fastrpc_init()`，确保 boot-args 包含 `adsp=1 dadaadsp=1`。
2. **Ramdisk 侧**：将 `prebuilt-ramdisk/` 下所有文件按相对路径写入 Ramdisk 根目录（挂载后位于 `/redwood/`）。
3. **Jetsam 配置**：在 `/LaunchDaemons/com.apple.jetsamproperties.V53.plist` 的 `Version4.Daemon.Override` 中为 `com.redwood.sensors` 设置：
   - `ActiveHardMemoryLimit = 64`、`InactiveHardMemoryLimit = 64`、`JetsamPriority = 100`。
4. **首次使用指南针**：如运行在只读内存模式（`var_store=0`），每次重启打开原生指南针后，远离电脑/音箱在空中划 3–5 秒 3D“8”字即可完成硬铁校准并稳定指向真实磁北。

## 本机合入与实测记录（2026-12-27，DSU 启动）

- 内核按 `kernel/dada_imu.py` 合入并重编（19,420,680 字节，SHA-256 `a8cbbf8114afb929e5a413d81cc64b01e9f4cd4bde21ce65bcb5b935c203300b`），宿主重链与 VM 重编复现逐字节一致。
- Ramdisk 合入 `prebuilt-ramdisk/`，并做两处本机适配后才能由 DSU 启动下的 launchd 拉起：
  1. `prebuilt-ramdisk/LaunchDaemons/com.redwood.sensors.plist` 与 `userland/com.redwood.sensors.plist` 移除 `UserName=root`（本机 launchd 把 LaunchDaemons 导入 user/501 域，带 `UserName=root` 的作业被静默跳过，日志无任何该作业记录）。
  2. `init.c` 增加 `overlay_launchdaemons()`：DSU 路径不经过 `flash_root()`，用 bindfs `MNT_UNION` 把 RAM 盘 `/redwood/LaunchDaemons` 叠到卷的 `/System/Library/LaunchDaemons` 上；并创建 `/private/var/dada`（chown 501:501）。补丁见 `init-dsu-launchdaemons.patch`。
- 实机（`poster-v97m-imu-test4.bin`，`loader_return_after=300`）日志确认：init `38 checks, 0 failed` 且新增检查通过；launchd 在 user/501 域成功拉起 `com.redwood.sensors` → `dada-sensors-service`；13 个 SPU bind rc=0、各虚拟 HID/SPU 服务被 EventSystem 打开、心跳持续（ori=5/4、hdg 变化、cal=0 待划“8”字校准）、DadaSPU newUserClient OK；全程无崩溃/无 `FAILED to create HID service`。
- 尚未人工在屏幕上交互确认旋转/水平仪/指南针指向；JetsamProperties（64MB）因系统卷无 `com.apple.jetsamproperties.V53.plist` 未配置；未标记 device_tested/release_ready。交付镜像见 `dsu-kit/dada97m-dsu-imu.bin`（说明：`dsu-kit/README-dada97m-dsu-imu.txt`）。

## WiFi 稳定性修复与实测（2026-12-27 后续，同一 `dada-port97m` 分支）

连接 WiFi 后日志显示 WPA2 四次握手和连接成功，随后 `dwifi/ath12k: System error detected` → `MHI_CB_EE_RDDM`，固件进入 RDDM 恢复并重启接口，UI WiFi 列表被清空。两处修复均在内核侧：

1. **DMA 空闲链表被覆盖导致内核 data abort（提交 `1cdf0e5`）**
   - 位置：[hakios_dada_wifi.c](../dada-port97b/hakios_dada_wifi.c) 的 `hp_alloc`/`hp_free`。
   - 恢复路径把固件仍可能写入的块重新放入空闲链表；下次弹出时把被改写的数据当偏移，`hp_alloc+0x64` 读取 `base_va+0x930b1ffe` 触发 data abort（`pc=0xfffffff0074b9b9c`, `far=0xfffffff4e14d9ffe`, `esr=0x96000006`），随后 panic 停 ADSP，心跳停止 50 s 被 loader 判 hung。
   - 修复：新增 `hp_link_ok()`，只跟随位于堆内、符合该 class 对齐、`hp.big` class 一致（≥4 KB）或长度头一致（<4 KB）的链接；不合法时丢弃该 class 链表并从 bump 区分配，不再解引用损坏地址；日志统计新增 `overwritten links`。
   - 验证：修复后内核 `6e4d0dbb…`（19,420,696 B）在 RDDM 恢复期间未再 panic，传感器心跳正常；日志捕获到 `219 overwritten links`。
2. **旧预编译 ath12k 对象无条件请求 `firmware statistics 37` 触发固件崩溃**
   - 根因：实际链入 v97m 的旧 `ath12k.o`（含 `gen/src/nw_sta.c`）在连接后第 10 秒心跳、以及空闲时无条件调用 `nw_wifi_htt_stats(37/5/45/15/8)`；每次 `firmware statistics 37 requested: 0` 后数秒内即出现 `System error detected` → RDDM。仓库 `current/wifi/nw_sta.c` 已有 `hakios_dada_wifi_htt_stats()` 保护（默认关闭，命令行 `dadawifi_httstats`）及其他稳定性改动，但此前只重编了 `hakios_dada_wifi.o`，没有重建 `gen/src/nw_sta.o` 和 `ath12k.o`。
   - 修复/重编：把 `current/wifi/nw_sta.c` 覆盖到 VM 的 `xnu-deps/build/ath12k/gen/src/nw_sta.c`，按 mk-ath12k 相同 clang 参数重编 `nw_sta.o`，再用宿主 `ld64 -r` 重链并应用 `exported.txt` 导出符号，得到 `ath12k.o`（810,432 B；新增未解析符号仅 `hakios_dada_wifi_htt_stats/quiet_diag/tx_pace_ms`，当前内核均已提供）；随后 `xnu-build.sh build` + `apply_imu_v97m.py prepare` + `tools/host-relink-kernel.sh` 重链内核。
   - 新内核：19,420,816 B，SHA-256 `cafa6afccf9db7d8e3f0523aa02243efb0e0652b292d9020ade25acdad394d39`。
3. **25 分钟 WiFi 常驻实测（`poster-v97m-imu-wifi2-test.bin`，无 `loader_return_after`，设备留在 DSU）**
   - 18:17:55 启动，抓取至超时 25 分钟；设备持续 running，未出现 `System error detected` / `MHI_CB_EE_RDDM`（保留窗口内 0 次）。
   - WiFi 连续在线：末尾 `last second 10 frames 10 beacons`（9–14 帧/秒持续），`rx reo 14039 248293 37841 6286 err 0 push 0 0 0 0 reo0=449`（14039 帧约等于 23–25 分钟 × 10 fps，期间未重置）；传感器心跳持续（`hb ori=5 ... hdg=186 cal=2(pts=96 R=37)`）。
   - DMA 堆稳定：`DMA 65129 KiB of 75 MB used, 3572 live, 0 out-of-memory, 178 overwritten links`，无 panic、无 OOM。`178 overwritten links` 计数仍需后续排查是否会长期泄漏（当前余量约 10 MB，未耗尽）。
   - 交付镜像已更新为同实测镜像：`dsu-kit/dada97m-dsu-imu.bin`（246,491,784 B，SHA-256 `c4338804f96230942233ae16c17966847237ac5df0b5c3ad1661b3f2731a47b0`，内核/根盘/897 B cmdline 与本轮实测镜像逐字节一致，无 `loader_return_after`）。
