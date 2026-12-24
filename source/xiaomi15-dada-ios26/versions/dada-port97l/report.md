# 小米 15 V97l 电话卡识别修复（BSP 0xb00c 卡预配状态）

2026-12-24。只改内核源码 `hakios_bb_qmux_build_activation_ind()`，未上机验证前状态不置真。

## 问题

iOS 界面无法识别 SIM：设置里没有蜂窝/运营商，桥接参数齐全时 CommCenter 也不进入 APN 配置。
V97j 补上了 23G90 激活指示的 `0x52`（激活结果）与 `0x42/0x43`（卡 1 ICCID/IMSI），
但该改动一直没编进内核（V97k 只是在 V97i 内核上做二进制诊断桩），所以现役镜像仍是 V97i 的
旧布局。对照 K90（annibale）的 `annibale_bb_activation.h`，旧布局里还有第二处错误：

- **TLV `0x50`（卡预配状态）在 23G90 的线值是 3**：MCommandDrivers 把 3 映射成 2
  （`kCardProvisionedStateProvisioned`）；线值 2 会落到
  `kCardProvisionedStateProvisioningFailed`。
- V97i 与 V97j 都发 2，即 CommCenter 认为**卡的预配失败**，因此不认卡、不建 carrier bundle。
- 副卡同理：`0x51` 用线值 3，且 `0x46/0x47`（副卡 ICCID/IMSI）按 `0x51` 一起发。

## 本轮改动

`versions/dada-port97l/hakios_bb_qmux.c` 基于 V97i 源码，只重写
`hakios_bb_qmux_build_activation_ind()`：

- TLV 集合与 K90 一致：`0x01=0`、`0x4f=2`、`0x50=3`、`0x56=1`、`0x57=1`、`0x52=0`；
- 卡 1 `0x42`（ICCID 10B）在 UIM Read Transparent 应答捕获后发送，`0x43`（IMSI 8B）随 ICCID 一起；
- 卡 2 `0x51=3`、`0x46`、`0x47` 在副卡 ICCID 已知时发送；
- 不再发送 iPadOS 17 桥遗留的 `0x53/0x54/0x58/0x59/0x63/0x64`（23G90 无此依据）；
- TLV 缓冲 64 → 96 字节（双卡身份全量需要 69 字节，64 会静默截断副卡字段）。

`hakios_bb_bridge_set_sim_identity()` 抓到 ICCID/IMSI 后会重建并重发指示，无需改动。

## 离线验证

`test97l.c`（V97j 测试追加断言，宿主 Apple clang，`-I <xnu>/bsd`）：

```
PASS V97l activation indication (0x52 result, card provisioned wire 3, ICCID/IMSI gated)
PASS both channels: preserve subscription, local attach, 33 COEX cases, 96 pure/mixed/malformed NAS extension cases each, response routing, DMS passthrough
```

断言覆盖：`0x50=3`、遗留 TLV 不存在、无身份时不发 `0x42/0x43`、仅 ICCID 时不发 `0x43`、
双卡时 `0x51=3` + `0x46/0x47` 字节一致。

## 待办

- 用 Colima Linux 构建环境把本文件替换进 `xnu-dada-v97i`，重编内核 + 宿主 ld 重链；
- 打包带蜂窝参数（`bb=1 bb_uim_prov=1 bb_efs=1 bb_ipa=1 dada_cc=1 dada_slot=1 mpss_probe=5`）
  的 poster 盘上机，抓 `D96i sim`/`D97i status` 与 CommCenter 日志，确认不再出现 “no SIM”；
- 未上机确认前，`cellular_*` 状态保持 false。
