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

## 上机实测（2026-12-24 16:08–16:32，payload `/private/tmp/dada97l-sim-test3.bin`）

镜像 = 重链内核（`/private/tmp/rebuilt-kernel-v97l`，19,244,992 B，
SHA `68a0d3800b2bd6d125d6e88bea9b9f94558ce420a8dcae1a3e7784b1a7247fd1`）+ poster 盘 RAM 盘
（`/private/tmp/root-new3.apfs`）+ 蜂窝 cmdline。日志 `logs/run-v97l-sim/`。

### 结论 1：蜂窝盘必须带完整 modem profile

`mpss_m1_run()` 在桥接 + `bb_uim_prov=1` 时只接受一种组合（`hakios_nx789j_modem.c` 14407）：

```
mpss_probe=5  且  mpss_keep=0  mpss_ssr_max=0  mpss_probe_timeout=60  bb_ipa=1
```

缺一个就打印 `D97i invalid profile` 并在碰硬件前返回——这正是现役 poster / sim 盘
「完全没有蜂窝」的直接原因（此前打包只加了 `bb=1 bb_uim_prov=1 bb_efs=1 dada_slot=1
dada_cc=1 mpss_probe=5`）。

### 结论 2：boot-args 只剩约 940 字节

内核把 `debug=0x8 lowdma=… ufs_shared_pa=…`（约 76 字节）拼在 loader cmdline 前面，
整个 boot-args 缓冲 1024 字节。cmdline 写 954 字节时，尾部 `bb_ipa=1`、
`loader_return_after=…`、`rec_*` 被静默截断（launchd 打印的 boot-args 停在
`mpss_ssr_max=0`），于是 modem profile 又失效、运行也不会按时结束。
现用 cmdline 937 字节（去掉默认值的 `dadagpu_bin=0xe8`、`dadahaptic=1`）。

### 结论 3：modem 能起，但被 EFS 校验拦下

补齐 profile 后重链内核上机：

```
mpss-m1: === START M1 RESIDENT MPSS MODE (mode=5, keep=0, timeout=60s, ssr_max=0,
         bb_uim_prov=1, bb=1, bb_ipa=1, bb_ims_q=1, ZERO LUN5 writes) ===
mpss-l1: [1/5] … PASS   [2/5] … PASS (ok=44 fail=0 …)
D96f live preflight passed
bb_efs: LUN5 RO snapshot ready (4 parts, 25600 KiB RAM shadow, sha256 recorded)
bb_efs: VERIFY SHA-256 MISMATCH on modemst1 (lba 256..2303, 8388608 bytes)
bb_efs: VERIFY SHA-256 MISMATCH on modemst2 (lba 2304..4351, 8388608 bytes)
bb_efs: VERIFY SHA-256 MISMATCH on fsg (lba 4352..6399, 8388608 bytes)
D96 bridge stopped: no verified EFS RAM snapshot
```

即 `hakios_bb_efs_load()` 与紧接着的 `hakios_bb_efs_verify()` 两次读同一段 LUN5 得到不同
字节（fsc 256 KiB 通过，三个 8 MiB 分区全部不一致）。同代码的 V97i 交付内核在 V97k
各轮里没有出现过该校验失败，因此怀疑是重链内核的 UFS mailbox 读（`ufs_read_mailbox`）
在系统高负载下不具确定性，待定位。桥接在 EFS 校验处中止，所以 SIM 仍未被识别。

### 结论 4：交付内核无法用于本轮取证

同一 cmdline 换成 V97i 交付内核（`/private/tmp/v97i-kernel.bin`）后，loader 只回
32767 字节的装载日志，没有任何内核日志或录制缓冲——交付内核不含 loader 日志回交功能，
所以蜂窝链路的现场只能靠重编内核观察。

### 下一步

1. 定位 EFS 校验失败：在 `hakios_bb_efs_verify()` 里对不一致分区做一次重读/多数票并打印
   两次 sha（不含明文），确认是读不稳定还是快照本身错；必要时修 `ufs_read_mailbox`
   的 DMA/缓存同步。
2. EFS 通过后重跑同一 payload，看 `D96i sim` / `D97i status` 与 CommCenter 是否开始读卡
   （`bsp_b00c_ind`、`0x42/0x43`、`uim_0020`），再抓锁屏状态栏与 `oem recording`。
3. 确认后再把新内核打进 poster / 日常盘，并把蜂窝 cmdline 写进打包脚本。

