# 小米 15 V97j 激活指示补齐

2026-12-24。本轮只改源码，未重编内核；后续以二进制补丁形式在 V97k 上机验证。

## 背景

V97i 完整桥接盘（基于基础盘补回票据与 27 个 23G90 Mav25 固件）的运行日志
`logs/run-bridge-full-0011-latest.log` 显示：

- 第 2、3 轮采样 `D96i net reg=1 cs=1 ps=1 rat=8`（NR5G-SA 注册、PS 附着成功）；
- `D97h policy ... attach=2 coex=20 nas_local=20 nas_route=19 reset=1 map=2`，说明 CommCenter 已发出两次 WDS `0x00C8`（附着 APN 配置）；
- 但没有任何 `pdp_ip` 数据会话，`cellular_data_verified` 仍不能置真。

基于 varfix 的完整桥接盘（可进桌面）那轮，50~120 秒的 D96i/D97h 段被内核日志环形缓冲覆盖，注册与 WDS 计数尚未在 varfix 盘上直接确认。

## 对照上游 23G90 实现

上游 K90 的 23G90 桥接实现（`iola1999/hackios-xnu-kernel`，提交 `4c88b01`）：

- `annibale_bb_qmux.h` L597：`BBQ_WDS_ATTACH_APN 0x00c8` 同样只做本地成功应答（“Attach APN is taken without being sent”），并不转发给 MPSS。因此 V97i 把 `0xC8` 答成功不是本轮阻塞点，无需改动。
- `annibale_bb_activation.h` 说明 23G90 的 BSP `0xb00c` 激活指示：
  - 基础五项：`0x01` ActivationState=0、`0x4f` 服务预配=2、`0x50` 卡预配=2、`0x56`/`0x57` SIM 锁接受=1；
  - 23G90 扩展：`0x52` 激活结果=0（CommCenter 只接受 0 或 2，否则记录 “Baseband activation result is unexpected!”）、`0x42` 卡 1 ICCID（10 字节）、`0x43` 卡 1 IMSI（8 字节，随 ICCID 一起）；
  - 没有 ICCID/IMSI 时 CommCenter 报 “BB activated, but there is no SIM”，不匹配运营商 bundle，从而没有 APN、没有数据上下文。
- V97i 的 `hakios_bb_qmux_build_activation_ind()` 缺少 `0x52`，还发送了上游没有的 `0x51/0x53/0x54/0x58/0x59/0x63/0x64` 以及副卡身份 `0x46/0x47`，这些字段没有 23G90 依据。

## 本轮改动

`hakios_bb_qmux.c` 的 `hakios_bb_qmux_build_activation_ind()` 按 23G90 布局重写：

- `0x01=0`、`0x4f=2`、`0x50=2`、`0x56=1`、`0x57=1`、`0x52=0`；
- 仅当卡 1 ICCID 已由 UIM Read Transparent 应答捕获时发送 `0x42`；仅当 ICCID 与 IMSI 都已捕获时再发送 `0x43`；
- 移除无依据的 `0x51/0x53/0x54/0x58/0x59/0x63/0x64` 与副卡 `0x46/0x47`；
- TLV 缓冲从 128 收窄为 64 字节并按原有方式清零。

`HakiosBaseband.cpp` / `hakios_nx789j_modem.c` 无需改动：`hakios_bb_bridge_set_sim_identity()` 在抓到 ICCID/IMSI 后会重建并重发激活指示。

## 离线验证

- 新增 `test97j.c`（在 `test97h.c` 基础上追加激活指示断言）：`0x52=0` 存在、基础五项正确、无身份时不发 `0x42/0x43`、仅 ICCID 时不发 `0x43`、两者齐备时字节一致。
- 结果见 `test97j.log`：

  ```
  PASS V97j activation indication (0x52 result, ICCID/IMSI gated)
  PASS both channels: preserve subscription, local attach, 33 COEX cases, 96 pure/mixed/malformed NAS extension cases each, response routing, DMS passthrough
  ```

- 以 V97j 的 `hakios_bb_qmux.c` 替换 V97i 源码后，V97i 的 4 组 C 测试（`test_control`、`test_qmux`、`test97h`、`test_map`）全部通过。
- 5 组 Python harness（`test_reopen`、`test97e`、`test97f`、`test97g`、`test97i`）依赖 Linux 的 `clang-21` 与 `-fno-pie/-no-pie`，本机 macOS 只有 Apple clang，未能原样运行；其中 qmux 部分已由上述 C 测试覆盖。

## 后续进展（2026-12-24）

- Linux（Colima VM）内核构建环境已打通，可从干净源码重编 arm64e 内核，见
  [docs/XNU-LINUX-BUILD.md](../../docs/XNU-LINUX-BUILD.md)。
- V97k 在 V97j 补丁之上做了二进制诊断并上机实测，见
  [dada-port97k/report.md](../dada-port97k/report.md)：CommCenter 已发出 `0xB00C ActivationRegister`，
  内核按 23G90 布局回送激活 IND（`0x52=0` + 卡 1 ICCID/IMSI），`iccid_valid_mask=1`、
  `imsi_valid_mask=1`、`bsp_b00c_ind=5`；UIM provisioning 成功、NR5G-SA 注册与 PS 附着正常。
  **但 `wds_0020_ok=0`、`wds_00c7_translated=0`、无 `pdp_ip`**：CommCenter 未发起
  WDS Start Network。因此「激活指示缺字段」已不是当前阻塞点，瓶颈后移到 APN/数据上下文建立。
- 下一步：用已打通的源码构建环境把 WDS/QMI 诊断编进内核，查 carrier bundle/APN、
  `mobileactivationd`、`com.apple.kvsd`、`net_test show/store` 接口列表与 IPA/GSI 状态；
  未实测成功前 `cellular_data_verified` 保持 false。
- 设备注意：本轮测试时手机运行 iOS 约 90 分钟、发热明显；后续真机验证应限时并在采集日志后立即重启回 Android。
