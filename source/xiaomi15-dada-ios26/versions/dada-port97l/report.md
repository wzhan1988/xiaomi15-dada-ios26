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

### 结论 4：干净电源周期下 EFS 校验通过，modem 全链路就绪

退到 Android（重新上电）后用同一 payload 重跑（`logs/run-v97l-sim/r4-live2/3.log`），
EFS 校验不再失败：

```
mpss-m1:   QRTR NEW_SERVER -> node 0: core=4/4 (pd64/rmtfs14/dhms52/ssreq53), tftp4096=16/16, ipa49=1/1
mpss-m1:   rmtfs OPEN "/boot/modem_fs1" -> caller=1 (EFS-RAM-shadow, sz=8388608 B, reconn=0, zero LUN5 writes)
mpss-m1:   M3 baseband bridge -> modem_ready=1 (+1862 ms, dms=1 nas=1 uim=1 wds=1 wda=1 dpm=1 ipa_rdy=1)
D96i sim round=3 slots=2 card0=1 usim0=7 primary=7
mpss-m1:   bounded run complete (60 s, mpss_keep=0) -> orderly shutdown
mpss-m1:   EFS LUN5 verify (shutdown): CLEAN (0 disk bytes modified)
```

所以上一轮的 SHA 不一致是同一电源周期内多次启动/反复刷写后的暂态，干净上电即消失。

### 结论 5：iOS 侧根本没碰基带——poster 盘缺 Mav25 固件目录

同轮 `D97i`/`D97g` 全是 0：

```
D97i status phase=3 enabled=1 primary=0 other=0 invalid=0 reads=0 skipped=0 attempted=0 response=0 result=-1 error=-1 gate=3
D97g qmux   phase=3 matched=1 blocked=0 bad_svc=0 remote=0 route=0 assigned=0 forwarded=0
```

即 CommCenter 从未发起 UIM provisioning / QMUX 请求。对照资源路径打印：

| 运行 | `D97c source=` | `D96j paths firmware=` |
|---|---|---|
| V97k 桥接盘（`run-v97k8-diag`） | 0（找到） | 0（找到） |
| 本轮 poster 盘（`run-v97l-sim/r4`） | 2（ENOENT） | 2（ENOENT） |

poster 盘（`root-new3.apfs`，来自 v97i-root3）没有
`/usr/local/standalone/firmware/Baseband/Mav25`（23G90 Mav25 固件与票据）以及
`/private/preboot` 链接，AppleBaseband 因此不会把基带拉起来，CommCenter 也就没有
任何 QMUX 流量。V97k 用的桥接盘（`dada-bridge-diag2-ram.img`）里带着这套固件，所以
那时能走到激活注册。

### 结论 6：交付内核无法用于本轮取证

同一 cmdline 换成 V97i 交付内核（`/private/tmp/v97i-kernel.bin`）后，loader 只回
32767 字节的装载日志，没有任何内核日志或录制缓冲——交付内核不含 loader 日志回交功能。

### 结论 7：补进 Mav25 固件后基带全链路就绪，但 CommCenter 的 Sahara HELLO 没有应答

把桥接盘里的 `/726564…/usr/local/standalone/firmware/Baseband/Mav25`（27 个文件，
含 `Info.plist`、`bbcfg.mbn`、`qdsp6sw.mbn`，共 197 MB）复制进 poster 根
`/private/tmp/v97i-root3`，用
`mkapfs.py -z --plain fw -o root-new4.apfs com.apple.fairplayd.H2=v97i-root3`
重做根盘（212,901,888 字节，SHA-256
`6c6de005f6fcaea04a6bce85e6612cf95a8835d71dd50d723438c71726ae8126`），
配重链内核 + 蜂窝 cmdline（937 B）打包 `/private/tmp/dada97l-sim-test5.bin`
（232,147,928 字节，SHA-256 `7e986088e13e2099146f6a9e2f911f03560a97b3e7d86bf15901b100985bec7b`）。
为拿到 100 s 之后的日志，另把 `loader_log_tail` 提到 1,400,000（`test6`，
cmdline 939 B，SHA-256 `4cc2ed01…`），一次干净上电（先 `fastboot -s xnuloader reboot`
回 Android 再重新引导）后取回 1.4 MB 完整内核日志（`logs/run-v97l-sim2/full-clean-run.log`）。

固件缺口确实补上了：

```
D97c source=0 via_link=0
D96j paths preboot=0 firmware=0
mpss-m1:   M3 baseband bridge -> modem_ready=1 (+1968 ms, dms=1 nas=1 uim=1 wds=1 wda=1 dpm=1 ipa_rdy=1)
HakiosBaseband: modem_ready=1 in_reset=0 bootstage=2 servers=55
D96i sim round=3 slots=2 card0=1 usim0=7 primary=7
```

即 `AppleBaseband` 已经接受这棵树、modem 在 129.8 s 就绪、SIM 在 modem 侧被认到
（`card0=1 usim0=7`）。但 iOS 侧仍在 Sahara 阶段停住，CommCenter 一共发了 16 次
HELLO、一次应答都没读到，此后不再重试（同一计数在全部 4 个 phase 完全不变）：

```
D97d sahara phase=0 opened=3 opens=16 owner=0 hello=16 retries=0 reads=0 pops=0 writes=0 in=0 out=16 queued=1 dropped=0 last=0
D97f exchange phase=0 requests=0 left=0 chunks=0 done=0 errors=0     <- 一次 BHI 交换都没发生
D97e transport phase=0 visible=1 in=16 out=16 other=0 sync=0 sent=32 failed=0 short=16 long=0
D96j opens phase=0 bb=43 fail=0 ctrl=0 open=0 ifaces=3 channels=0 resets=46 image=0 sahara=1
D96j local phase=1 ready=1 in_reset=0 bootstage=2 servers=55 clients=0 ctl_reqs=0 local_handled=0 dropped=0 qmux1_tx=0 qmux1_rx=0 qmux2_tx=0 qmux2_rx=0
D97i status phase=3 enabled=1 primary=0 other=0 invalid=0 reads=0 skipped=0 attempted=0 response=0 result=-1 error=-1 gate=3
HakiosBaseband: AppleBaseband reset sel=1 in0=0x1 fake=0 stage=0 prev_blk=0x0 proc=CommCenter[17] rc=0x0
```

对照 V97k 用**交付 V97i 内核**跑桥接盘时的同一组计数
（`logs/run-v97k8-diag/live4.log`）：

```
D97d sahara phase=0 ... hello=8 ... reads=32 pops=32 writes=24 ... queued=0 last=5
D97f exchange phase=0 requests=8 left=0 chunks=8 done=8 errors=0
D96j local phase=1 ... clients=71 ctl_reqs=149 ... qmux1_tx=541 qmux1_rx=268
D97i status phase=2 ... reads=1 ... attempted=1 response=1 result=0 error=0 gate=0
```

两次的唯一实质差别是内核：V97k 是交付 V97i 内核 + 二进制诊断桩，本轮是源码重编内核
（宿主 `ld` 重链，SHA `68a0d380…`）。也就是说，**重编内核的虚拟基带没有把 Sahara
HELLO 的应答交回 CommCenter**（`D97f requests=0`、`D97d reads=0`，一个应答卡在
`queued=1`），CommCenter 重试 16 次后放弃，于是没有 QMUX、没有 `uim_0020`，
`mpss_bb_uim_prov_req` 一直为 0，D97i 的三次 fresh read 也就从未发出。
这不是激活指示 TLV 的问题——本轮 builder 的 `0x50=3/0x52` 修复还没被用到。

同时确认两点：poster 根盘只加 197 MB 固件后从 80 MB 涨到 213 MB，上机加载、进桌面都正常；
`bb_fake_boot=1` 的旁路镜像（`test7`）上机后日志里完全没有 `mpss-*`/`D97*` 行，不能作为
绕过 Sahara 的捷径，本轮不采用。

### 下一步

1. 用**交付 V97i 内核** + 本轮的新根盘（含 Mav25）与蜂窝 cmdline 复跑一次，只按屏幕
   （状态栏/Settings→蜂窝）判断 Sahara 是否通过，以确认「Sahara 无应答」是重编内核
   独有的回归，而不是根盘差异。
2. 若确认是重编内核回归：重点查虚拟基带的 BHI/Sahara 交换路径
   （`hakios_bb_qmux.c` 的 `hakios_bb_sahara_*` 与 AppleBasebandPCI 的
   UserClient 读写/中断投递），并与交付内核同函数反汇编对比；此前重编内核已经因
   `copyio` 表链接缺陷出过同类问题，优先怀疑宿主重链/工具链差异。
3. Sahara 打通后才轮到激活指示：确认 `bsp_b00c_ind` 增长、`uim_0020` 读卡、
   `D97i attempted=1 result=0`，再抓屏幕确认运营商显示。


