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

（本节现象后来由结论 8 定位：不是内核，是根盘缺 `apticket.der`；此处保留现场记录。）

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

两次的差别不在内核，而在**根盘**——见下面结论 8，问题已定位并修复。

同时确认两点：poster 根盘只加 197 MB 固件后从 80 MB 涨到 213 MB，上机加载、进桌面都正常；
`bb_fake_boot=1` 的旁路镜像（`test7`）上机后日志里完全没有 `mpss-*`/`D97*` 行，不能作为
绕过 Sahara 的捷径，本轮不采用。

### 结论 8：Sahara 无应答的真因是 poster 根盘缺 `apticket.der`（已修复）

用重编内核分别配两种根盘做对照（同一 cmdline、同一次干净上电）：

| 根盘 | `D97d sahara` | `D97f exchange` | `D96j local` | `D97g qmux` |
|---|---|---|---|---|
| poster（`root-new4`，只有固件） | hello=16 **reads=0** queued=1 | **requests=0** | clients=0 qmux1_tx=0 | matched=1 其余 0 |
| 桥接盘（`dada-bridge-diag2-ram.img`） | hello=11 reads=44 pops=44 queued=0 | done=11 | clients=70 qmux1_tx=964 | forwarded/assigned 有值 |

所以不是重编内核的虚拟基带坏了，而是 poster 根盘缺东西。逐文件比对
`/private/tmp/dada-bridge-diag-tree` 与 `/private/tmp/v97i-root3` 后只有三处差异：
`<uuid>/System/Library/Caches/apticket.der`（150 B）、两个诊断用
`LaunchDaemons/com.redwood.{netdiag,smoke}.plist`（桥接盘独有），以及 poster 盘独有
`r1~r4` 注入库。把那张 150 字节的 `apticket.der`（SHA-256
`7962fd11d46c2eea8b70862bdee4cfda12b6c604d5080da43ccd1298890b009c`）按同样路径
加进 poster 根并重做根盘（`root-new5.apfs`，212,905,984 字节，SHA-256
`fc355aaa…` 的 payload `test9`）后，Sahara 立刻恢复：

```
D97c source=0 via_link=0
D96i ... 
D97d sahara phase=1 opened=3b opens=10 owner=0 hello=10 reads=40 pops=40 writes=30 ... queued=0 last=5
D97f exchange phase=1 requests=10 left=0 chunks=10 done=10 errors=0
D96j local phase=1 ready=1 in_reset=0 bootstage=2 servers=55 clients=71 ctl_reqs=161 local_handled=82 ... qmux1_tx=624 qmux1_rx=331 ...
D97g qmux phase=1 matched=1 blocked=0 bad_svc=11 remote=113 route=330 assigned=31 forwarded=31
D97h policy phase=1 ... attach=2 coex=14 nas_local=13 nas_route=7 reset=1 map=0
mpss-m1:   M3 baseband bridge -> modem_ready=1 (+1959 ms, dms=1 nas=1 uim=1 wds=1 wda=1 dpm=1 ipa_rdy=1)
D96i mode round=2 op=0 restricted=-1
D96i net round=2 reg=1 cs=1 ps=1 rat=8
D97i status phase=2 ... reads=1 ... attempted=0 ... gate=7
mpss-m2:   UIM provisioning gate=assigned
```

即：带宽的 ticket 之后 CommCenter 完成 Sahara 与 QMUX 客户端建立，桥接把 QMUX
转发到真实 modem（`forwarded=31 assigned=31`），DMS 报 `op=0`（online）、
`reg=1 rat=8`，`D97i` 的 fresh read 也发出（`reads=1`）。`gate=7` 是
`M2_PROV_DENY_ALREADY_ASSIGNED`——真实 modem 的 EFS 里 GW primary 本来就已分配
（`idx_gw_pri != 0xFFFF`），所以不再重复 CHANGE_PROVISIONING_SESSION，这是正常状态，
不是失败。

到这一步 iOS 侧的蜂窝链路第一次在**重编内核 + poster 盘**的组合上完整起来，
与 V97k（交付内核 + 桥接盘）持平；剩下的只是「界面上是否显示运营商/信号」这一步
视觉确认。

### 结论 9：修复已固化进交付 poster 盘并上机冒烟

按用户选择只更新 poster 盘：`dsu-kit/dada97i-dsu-poster.bin` 重做为
232,151,992 字节（SHA-256
`9ef548c43642ff71a1a8d4523abe47b6866cb82cc36c154a649b9649855b3bce`），
内核 = V97l 重编内核（`68a0d380…`），RAM 盘 = `root-new5.apfs`（212,905,984 字节，
含 Mav25 固件与 `apticket.der`），cmdline 追加蜂窝参数后 897 字节（保留原有
`dadahaptic=1`、`dadagpu_bin=0xe8`）。说明与 SHA 记录同步更新为
`dsu-kit/README-dada97i-dsu-poster.txt`、`dsu-kit/SHA256-dada97i-dsu-poster.txt`。

冒烟上机（2026-12-24 17:52，同一镜像）确认修复随交付盘生效：

```
D97c source=0 via_link=0
D97d sahara phase=0 ... hello=8 reads=32 pops=32 writes=24 queued=0
D97d sahara phase=2 ... hello=10 reads=40 pops=40 writes=30 queued=0
D96j local phase=2 ... clients=70 ctl_reqs=162 ... qmux1_tx=731 qmux1_rx=445
mpss-m1:   M3 baseband bridge -> modem_ready=1 (+1860 ms, dms=1 nas=1 uim=1 wds=1 wda=1 dpm=1 ipa_rdy=1)
D96i net round=2 reg=1 cs=1 ps=1 rat=8
mpss-m2:   UIM provisioning gate=assigned
D97i status phase=2 ... primary=1 ... reads=1 ... gate=7
```

### 结论 10：对照 ios-27.2-on-xiaomi15ultra（同 SM8750/Mav25）修正激活指示 TLV

参考开源项目 <https://github.com/Chiron525/ios-27.2-on-xiaomi15ultra>
（Xiaomi 15 Ultra / SM8750 / iOS 27.2，蜂窝与双卡在其真机上已跑通）。
它的内核态桥接 `package/qcom-baseband/baseband/` 就是 Mav25 版本，
`coachz_bb_data.h` / `coachz_bb_mav25.h` 把 Apple 侧语义写得很明确：

- `TLV 0x01` ActivationState：0=kActivated；
- `TLV 0x4f` legacy 服务预配：2=kProvisioned；
- `TLV 0x50/0x51` 每槽卡预配：**线值 3 → kProvisioned，线值 2 → kNotProvisioned**
  ——与我们结论 1 的判断一致；
- `TLV 0x56/0x57` Slot1/2 accepted：非零即接受；slot 1 不被接受时 CommCenter 每次
  激活查询都会打 “Baseband activation result is unexpected!” 和
  “BB activated, but there is no SIM”；
- `TLV 0x42` 必须带 slot 1 ICCID（10 字节，reading-order BCD 补 F），否则同样是
  “BB activated, but there is no SIM”；`0x43` 是 IMSI（8 字节），`0x46/0x47` 是 slot 2；
- 它的 `cbm_activation()` 还会发 **`0x53=1`、`0x54=1`、`0x58=0`、`0x59=0`、`0x63=0`、
  `0x64=0`**，并不发 `0x52`。

此前 V97l 把 `0x53/0x54/0x58/0x59/0x63/0x64` 当成「iPadOS 17 桥遗留」删掉了，
但同一套 CommCenter 在 iOS 27.2 上仍按 mutable TLV 解析这些字段，缺 `0x53/0x54`
就会被按「未接受」处理。本轮据此改 `versions/dada-port97l/hakios_bb_qmux.c`：
去掉 `0x52`，补回 `0x53=1`、`0x54=1`、`0x58/0x59/0x63/0x64=0`，
其余（`0x01=0`、`0x4f=2`、`0x50=3`、`0x56/0x57=1`、`0x42/0x43`、`0x51/0x46/0x47`）不变；
TLV 缓冲 96 字节仍然够（双卡全量 84 字节）。

宿主测试（`test97l.c`）已同步断言并通过：

```
PASS V97l activation indication (accepted 0x53/0x54, card provisioned wire 3, ICCID/IMSI gated)
PASS both channels: preserve subscription, local attach, 33 COEX cases, 96 pure/mixed/malformed NAS extension cases each, response routing, DMS passthrough
```

已按 `docs/XNU-LINUX-BUILD.md` 重编并宿主重链，得到修正版内核
`/private/tmp/rebuilt-kernel-v97l2`（19,245,024 字节，SHA-256
`dfa8d147916e3114f1e785d449ed928670b3be67bcfe2e66c28dc39232c63c5c`）。

### 结论 11：修正版内核上机（test11/test12），链路正常，无崩溃

上机镜像 `test11`（修正版内核 + `root-new5`，cmdline 915 字节，无录制参数）：

```
D97d sahara phase=0 hello=8 reads=32 pops=32 writes=24 queued=0
D97d sahara phase=4 hello=10 reads=40 pops=40 writes=30 queued=0
D96j local phase=4 ready=1 servers=55 clients=70 ctl_reqs=162
     local_handled=119 qmux1_tx=763 qmux1_rx=491
D97i status phase=1..4 enabled=1 primary=2 reads=2 skipped=0 attempted=0
     response=0 result=-1 error=-1 gate=7
D97i fresh read=1 rc=0 / fresh read=2 rc=0
```

- Sahara、D96j、D96i 状态与上一轮一致，`reads=2` 表明读 ICCID 已发生；
- 日志里没有 `panic` / `watchdog` 记录，日志结尾是 adsp 有序关闭（`END OF LOG`）；
- 未确认项：`bsp_b00c` 计数没有打印出来（`b00c=` 只出现在 sysctl 统计里），
  界面是否出现运营商/信号仍未确认。

`test12`（带 `cpus=1 loader_return_after=190 rec_secs=8 rec_start=110`）用于取屏幕
帧，用户反馈「点几个 App 就重启、回落到 Android」——核实是该调试镜像
`loader_return_after=190` 到点自动有序返回（Android `uptime` 约 4 分钟，与
18:14 打包、约 18:17 启动、18:20 返回吻合），不是崩溃；`cpus=1` 单核会让 App
启动变慢。交付盘不含这两个参数（`cpus=8`、无 `loader_return_after`）。

### 固化

已把修正版内核写入交付 poster 盘：`dsu-kit/dada97i-dsu-poster.bin` 重做为
232,152,024 字节（SHA-256
`96025fd6e2e01760054acc9ad5825ba963f2dc78035f58be8151431f6981e0aa`），根盘与
cmdline（897 字节）不变，仅换内核（`dfa8d147…`）。说明与 SHA 记录同步更新为
`dsu-kit/README-dada97i-dsu-poster.txt`、`dsu-kit/SHA256-dada97i-dsu-poster.txt`。

### 下一步

1. 用交付 poster 盘（无 `cpus=1`/`loader_return_after`）正常使用，确认长时间
   运行不重启、界面是否出现运营商/信号；要看画面可另做带 `rec_*` 的测试包。
2. 若需要 `bsp_b00c` 证据：在 `HakiosBaseband.cpp` 的 `D96j local` 行附近补
   `bsp_b00c=%u` 计数打印后重编复测。
3. 未上机看到运营商前不要把 `cellular_*`、`device_tested`、`release_ready` 置真；
   `dada97i-daily.bin` 仍为旧盘，需要时可同样用 `root-new5` + 修正版重编内核重做。

### 结论 12：对照 Ultra 补齐激活/卡状态，实机出现运营商与信号（test16）

- SpringBoard 23G90 没有 `SBLockdownManager isActivated`，改为 swizzle
  `_setupActivationState` 把本地激活状态（+8）置 2（源码快照 `inject26.c`）；
  日志 `redwood26: SpringBoard: activation state set to 2, setup assistant refused`。
- `hakios_bb_qmux.c` 对齐 Ultra：`0x43`/`0x47` 独立于 ICCID 发送；`0x51=3`
  增加 UIM present / imsi1 条件；UIM CardStatus present 需 `state==1 && card_error==0`，
  并按有效标志 TLV（IND 0x11 / RESP 0x12）清对应槽 pres/ready；读透明非
  EF_ICCID/EF_IMSI 计 `uim_0020_bad`；新增 `bsp_b00c_req` 与 `uim_cap_*` 计数。
- `HakiosBaseband.cpp` 的 `D96k` 输出 `act/b00c/id/u20/cap`。

test16 上机（内核 `/private/tmp/rebuilt-kernel-v97l3` + `root-new6.apfs`）：

```
D96k radio phase=3 act=1/1 b00c=3/5 id=0x1/0x1 u20=18/0/11 cap=4/0/2/2
D96i net round=3 reg=1 cs=1 ps=1 rat=8
D96a act=0x4 svc=0x66 card=0x6c slot1=1 slot2=0
```

录制最后一帧状态栏显示“中国移动 + 信号格 + 电量 89%”。

### 结论 13：闪屏 / 上滑闪回 / 控制中心卡顿的根因与修复（test17）

根因：`hakios_dada_dpu.c` 在 `dadascan_zc_slots=3` 时把 boot framebuffer
（slot 2，0xfc800000）也提供为零拷贝槽位。启动后 3 个全屏 surface 占满
slot 0/1/2，boot framebuffer 被活 IOSurface 持有；CPU 合成路径（多层/非零拷贝帧）
需要 `hakios_dada_scanout_hold_panel()` 抢 `DADA_BOOT_BIT`（slot 2），从此永远失败，
每帧丢弃并保留上一张零拷贝帧：

```
MiniIOSurface: zero-copy splash slot 0 at 0xfd500000 / slot1 0xfe200000 / slot2 0xfc800000
D93 panel_busy=1/384/512/.../3328 keeping previous frame
```

修复（`hakios_dada_dpu.c.patch`）：零拷贝槽位固定为 `BUFFERS_COPY=2`
（0xfd500000、0xfe200000），boot framebuffer 永不提供给 IOSurface；
`dadascan_zc_slots>=3` 仍解析但只打印一次提示并保持 2 槽。2 槽路径在
`MiniIOMobileFramebuffer` 里本来就有对应处理（`swapWait`/`fb_swap_wait_is_pending`）。

重编并宿主重链内核 `/private/tmp/rebuilt-kernel-v97l4`
（19,245,056 字节，SHA-256 `66881a3e16449f6d299ee3fccb1e06c14dc5217318ebfa6dc12823a0f4b1afce`）。

test17 上机（内核 v97l4 + `root-new6.apfs`，完整 live 日志）：

```
ddpu: dadascan_zc_slots=3: keeping 2 slots, the boot framebuffer stays with the CPU
ddpu: splash buffers 0xfd500000..0xfef00000 armed ... (zc_slots=2)
MiniIOSurface: zero-copy splash slot 0 at 0xfd500000 / slot 1 at 0xfe200000
MiniIOMobileFramebuffer: swap 2 is copied by the CPU (surfaces 3 0 0 0)
```

- `panel_busy=` 0 次（test16 为 3328 次，即 3328 帧被丢）；
- 5 秒统计从 test16 的 23~60 fps 提升到 47~120 fps（多数 120 fps，
  驱动约 1.4 ms，0 swap 等 GPU）；
- 录制最后一帧仍为锁屏，状态栏“中国移动 5G + 信号格 + 电量 90%”；
  `D96k radio phase=3..4 act=1/0 b00c=2/4 id=0x1/0x1 u20=19/0/15 cap=4/0/2/2`，
  `D96i net round=3 reg=1 cs=1 ps=1 rat=8`（信号修复保持）。

未验证项：未做实机上滑/控制中心的人工交互录屏；因此仍不把
`device_tested`、`release_ready`、`complete` 置真。

交付 poster 盘冒烟（2026-12-24 21:39，直接 stage `dsu-kit/dada97i-dsu-poster.bin`，cpus=8）：
`ddpu: ... keeping 2 slots`、`zc_slots=2`、`panel_busy=` 0 次；
`D96k radio phase=3 act=1/0 b00c=3/5 id=0x1/0x1 u20=18/0/14 cap=4/0/2/2`；
`D96i net round=3 reg=1 cs=1 ps=1 rat=8`；SpringBoard 激活状态置 2。

### 固化（结论 12/13 之后）

交付 poster 盘重做为 232,152,056 字节（SHA-256
`33b07afbb96456b15e43e8c1d7c29f6eabb27ab32a363d40c9734f4788360bb6`）：
内核换成 v97l4（`66881a3e…`），根盘换成 `root-new6.apfs`
（212,905,984 字节，含激活 hook 更新后的 `libredwood26.dylib`），cmdline 仍为
897 字节（仅刷新 `epoch`）。记录同步更新为
`dsu-kit/README-dada97i-dsu-poster.txt`、`dsu-kit/SHA256-dada97i-dsu-poster.txt`。

### 结论 14：残余闪屏根因——默认表面抢占第二个零拷贝槽（test18）

v97l4 固定 2 槽后 `panel_busy` 已为 0，但 2 槽中有一个被
`IOMobileFramebuffer::defaultSurface()` 通过 `MiniIOSurfaceCreateSimple()`
创建的默认表面（sid 2，1200x2670，12828672 字节）占用。CoreAnimation
实际交替提交显示的是 sid 1 和 sid 3（各 13139968 字节）；sid 3 无槽可用后
`scanout` 走路径 2 失败，落回 `show()` 的 CPU 合成单缓冲写 boot framebuffer，
画面因此仍有撕裂/闪屏。

修复（`MiniIOSurface.cpp.patch`，源码快照 `MiniIOSurface.cpp`）：
- `MiniIOSurfaceCreateSimple()` 给默认表面设置 `HakiosNoSplashZeroCopy=1`；
- `surfaceCreate()` 的零拷贝资格判断要求该键为 0，默认表面不再申请 splash 槽。

重编并宿主重链内核 `/private/tmp/rebuilt-kernel-v97l5`
（19,245,088 字节，SHA-256 `0906725d20753ca7b966e0d1716aa1477e7976392b5d329e02165386c146cbbd`）。

test18 上机（内核 v97l5 + `root-new6.apfs`，poster 同参数、无 `cpus=1`）：

```
ddpu: dadascan_zc_slots=3: keeping 2 slots, the boot framebuffer stays with the CPU
MiniIOSurface: zero-copy splash slot 0 at 0xfd500000 (13139968 bytes)
MiniIOSurface: zero-copy splash slot 1 at 0xfe200000 (13139968 bytes)
MiniIOMobileFramebuffer: swap 1 (#0): surfaces 1 0 0 0 ... 1 frames shown (1 zero-copy, pipe 1)
MiniIOMobileFramebuffer: 601 frames shown (601 zero-copy, pipe 601), surface 1
MiniIOMobileFramebuffer: 1201 frames shown (1201 zero-copy, pipe 1201), surface 3
... 1801/2401/3001/3601/4201/4801 frames shown，全部 zero-copy，surface 1/3 交替
ddpu: 5121 frames flipped (5121 zero-copy, 2 not taken within 40 ms)
```

- 两个槽分别由 sid 1、sid 3 占用（大小均为 13139968 字节），默认表面不再占槽；
- 稳定态 `frames shown` 每约 5 秒 600 帧，全部 zero-copy，surface 1 与 3 交替；
- `panel_busy=` 0 次；5 秒统计约 108~120 fps；
- 启动初期有一次 `swap 3 is copied by the CPU (surfaces 4 0 0 0)`（三缓冲过渡），
  随后 CoreAnimation 稳定在 sid 1/3 双缓冲零拷贝，无持久 CPU 回退。

未验证项：仍无人工上滑/控制中心交互录屏；不把 `device_tested`、`release_ready`、
`complete` 置真。

### 固化（结论 14 之后）

交付 poster 盘重做为 232,152,088 字节（SHA-256
`a1e8d62534d46a4c1ef91ce488576c0e328e00fd1ee83bc79bd4192c7ad0fedc`）：
内核换成 v97l5（`0906725d…`），根盘仍为 `root-new6.apfs`，cmdline 897 字节
（仅刷新 `epoch`）。同步更新 `dsu-kit/README-dada97i-dsu-poster.txt`、
`dsu-kit/SHA256-dada97i-dsu-poster.txt`，并保存 `MiniIOSurface.cpp` 与
`MiniIOSurface.cpp.patch`。

### 结论 15：残余闪屏取证——不在翻转时机或 CPU 回退（v97l6，test19/test21）

v97l5 后仍有「不规则、但明显变少」的轻微闪烁，集中出现在滑动桌面/翻页与切换 App、多任务。
为区分「驱动层撕裂」与「内容/节奏问题」，在 `hakios_dada_dpu.c` 加了两个观测点（源码与补丁已更新）：

1. `hakios_dada_scanout_present_slot()` 也按 `dadascan_latch_stride` 采样翻转被取走的时刻：
   `ddpu: latch: flip=N observed_us=… age_us=… frame=… line=…`。
2. `hakios_dada_scanout_release_slot()`：若释放时该槽正是屏幕在扫的槽且翻转尚未取走，则把这一位留在
   `display_owned`，等下一次 `await_scanout_flush()` 再归还，防止「新表面写进正在扫描的内存」。
   触发时会打印 `slot N freed while the display still shows it; kept until the next flip`。

内核 v97l6：19,245,128 字节，SHA-256
`f97fac6d8fce7da58fdc72531b93c8b9937f9c5fcf09927cbe363c682585cff5`。

上机（test19：`dadascan_latch_stride=1`；test21：`rec_secs=12 rec_start=20 loader_return_after=170`）：

- 锁存行号分布（手机滑动期间 3811 次采样）：<200 行 1419 次、200-600 行 2279 次、600-1400 行 113 次、
  1400 行以上 0 次。即 97% 的翻转在帧起始 2 ms 内被取走，没有中段撕裂缝。
- `slot … freed while the display still shows it` 0 次：桌面滑动与切换 App 期间没有「槽位提前归还」的竞争；
  该保护只作为防御保留。
- `frames shown` 全程 `zero-copy`（`pipe` 数相等），`copied by the CPU` 0 次，`panel_busy` 0 次。
- 手势期间帧间隔：95% 在 13~18 ms 以内（约 100-120 fps），偶发 30-81 ms 的单帧空档。
- 屏幕录制（400x890，471 帧，8.36 s）逐帧检查：4 个 surface id 轮换（1/3/4/14），同一帧会在 1-3 ms 内
  以两个 sid 各记录一次（像素差仅状态栏几个点）；无黑帧、无整屏跳变，抽取的大变化帧（翻页、App 打开动画）
  目视没有横向撕裂或缺行；整段约 56 fps。

结论：残余闪烁不是「翻转锁存在帧中段」「CPU 合成回退」或「槽位被抢」造成的；驱动层没有撕裂证据。
剩下的可疑点转为帧节奏（过渡动画里偶发的 30-81 ms 空档，会让翻页/App 打开看起来「闪一下」）
与面板级表现（亮度/PWM），需要另外的取证手段（例如在过渡动画期间对同一段做 1:1 分辨率录制）。

test19/test21 用的 v97l6 只多了上述观测点与防御，不影响画面；交付 poster 盘仍是 v97l5。

### 结论 16：帧节奏归因——空档来自提交侧，驱动没有在等（test22，`fb_vsync_trace=1`）

`MiniIOMobileFramebuffer` 里已有 `fb_vsync_trace=1`：触摸前后 850 ms 内每个 swap 打
`tl: begin ID at US`、`tl: w ID start/stale/fence US`（`start`：presenter 拿到帧；
`stale`：等「这张图就是上一张」的新提交之后；`fence`：GPU 完成之后）。本轮直接用它，不必新加插桩；
`tl: v`（shown/done）需要 `touch_lat=1`，本轮未开。

payload `t22-rhythm.bin`：内核 v97l7（`/private/tmp/rebuilt-kernel-v97l7`，19,245,128 B，SHA-256
`9431d48908ac01e72541fc270cfb6c84911ef97407839bc545cf66765a4b0f6d`），cmdline 893 B
（去掉 `pandora_tu_debug`/`m2v-dyn-fb`/`tu-autotune`/`dadascan_zc_slots`，加
`loader_log_tail=1400000 loader_return_after=150 fb_vsync_trace=1`），日志
`logs/run-v97l7-rhythm/t22-live.log`（1,407,901 B），归因输出 `rhythm.txt`。上机后按提示持续滑页/切 App。

- 3639 个 swap 跨 65.2 s：间隔中位 8.35 ms，p90 12.65，p99 29.8；分布 <3 ms 131、3-6 ms 486、
  6-10 ms 2119、10-16 ms 820、16-30 ms 46、≥30 ms 36。
- **38 个 20–400 ms 空档，`wait_stale` 全部 ≈0（最大 0.1 ms），`wait_gpu` 全部 ≤9 ms**：
  presenter 没有等 GPU、没有等「别再用旧图」的新提交，也没有等锁存——是这段时间里**根本没有帧被交上来**。
  （旧记录此处写作「≤9 µs」，是当时 `rhythm.py` 列名 `waited_gpu_us` 的单位误标；原始值
  `fence 106675679 − stale 106672732 = 2947 µs ≈ 2.9 ms`，实际单位一直是 ms。下一轮起列名与单位已统一为 ms。）
- 按 swap ID 跳变再分两类：30 个空档 `id_delta=1`（CoreAnimation 期间一帧都没产出）；
  8 个 `id_delta>1`（7/13/18/20/24/32/40，其他客户端在交换，只是这块全屏表面没更新）。
- 大空档与落指同时：例如 swap 10467→10485 的 149 ms 空档，日志里紧跟两条
  `redwood26: input: DOWN finger 0 at 31784 47028 (48% 72%)`，即 SpringBoard 起手手势时渲染侧停顿。
- 同轮 `5401 frames shown (5401 zero-copy, pipe 5401), 17 us avg (latch 5893 us, pipe_wait 245 us)`，
  `not taken within 40 ms` 0 次：翻转本身 17 µs，锁存等待在 retire 线程，不在上屏路径上。

结论：残余「闪一下/顿一下」的节奏根源在**提交侧**（render server / CoreAnimation / Turnip），
不在 DPU 翻转、锁存或 CPU 回退。下一步必须在用户态把「CA 没提交」与「GPU 没画完」分开。

### 结论 17：面板级 1:1 取证——全帧 1:1 录制不可用，条带录制可行，未见撕裂（test23/test24）

改动（`MiniIOMobileFramebuffer.cpp.rec11.patch`，对 V97i 树）：

1. `rec_step` 下限 2 → 1，取样偏移由固定 `+1` 改为 `REC_STEP/2`（step=1 取第 0 个像素，step=3 仍是 1，
   旧的 1/3 录制行为不变）。
2. 新增 `rec_top=Y rec_rows=N`：只录第 Y 行起的 N 行，全宽 1:1；`rec_rows=0`（默认）仍是整帧。

- **test23 全帧 1:1 不可用**：`rec_step=1 rec_ring=1 rec_mb=480 rec_start=60 rec_secs=100`，
  得到 52 帧 1200x2670（每帧 9.6 MB），时间标签覆盖 68.47 s→74.52 s，即 **6.05 秒只录到 52 帧（8.6 fps）**。
  拷贝把上屏拖到个位数帧率，录到的东西不能代表真实现象，这条路排除。
- **test24 条带可行**：内核 v97l8（`/private/tmp/rebuilt-kernel-v97l8`，19,245,608 B，SHA-256
  `cd5e81854078f0268c48d31c813bf9ffe221e6827019989c98bfa8a7f80938a2`），
  `rec_step=1 rec_ring=1 rec_start=60 rec_secs=110 rec_top=1000 rec_rows=320`，
  得到 **436 帧 1200x320（1.15 MB/帧）** 环形录制 `t24-rec.bin`（502,275,520 B，未入库）；
  逐帧分析见 `logs/run-v97l8-panel/t24-frames.txt`，样帧 `t24f407.png`。
- 内容检查：1:1 下文字、开关、模糊背景完整清晰（导出 `t24f405..408.png` 目视），
  无横向撕裂、无行错位、无黑帧、无花屏；逐帧扫「帧内相邻行跳变 − 前一帧同位置跳变」，
  最大值都落在内容边缘（屏幕行 1071-1092 的文字行、1196-1204 的卡片边缘），超出量 16–25 灰度级，
  是正常内容边缘，不是撕裂缝。**1:1 细节下仍没有驱动层撕裂证据。**
- 但本轮与全帧 1:1 轮都呈「两帧约 1.2 ms 内连续翻转，然后约 40 ms 空档」的成对节奏
  （<3 ms 间隔占 44%，且成对的两帧 sid 不同、`drawn` 相同）；而正常配置的 test22 里 <3 ms 只占 3.6%，
  几乎不与长空档相邻。两轮录制都去掉了 `dadagpu_mhz=1100` 且有拷贝开销，故**成对节奏只记为
  录制/降配条件下的现象**，不作为正常使用的证据；要确认需用原 cmdline + 条带录制复测。
- 附带发现：这两轮带录制时 `oem log` 只回到 32,767 字节（cmdline 里 `loader_log_tail=1400000`
  完整收到），原因已在结论 18 查明：内核返回 loader 后再取只能拿到 loader 串口副本上限 32,767 B，
  并非 `loader_log_tail` 失效；内核仍运行时 `oem log` + `get_staged` 可取到 1.3 MB 实时日志。

### 结论 18：给 GPU 提交打时间戳——20–400 ms 空档是提交前链路延迟，GPU 执行仅 ~4 ms（test25）

改动（`gpusubmit_trace.patch`，对 V97i 树）：

1. `MiniIOSurface` 追加 `drawnAt`（`nextZero` 之后，`init()` 清零）：命名该表面的最近一次 GPU 提交时刻
   （`mach_absolute_time()`），与 `drawn` 配套——提交侧先写 `drawnAt` 再 `__atomic_store_n(&drawn, fence, RELEASE)`，
   `show()` 侧 `__atomic_load_n(&drawnAt, ACQUIRE)`。
2. `RedwoodGPU.cpp`：`submit()` 成功取得 fence 后记录 `submittedAt`；触摸窗口内
   （`fb_vsync_trace_active(submittedAt)`，即 `fb_vsync_trace=1` 且距上次触摸 ≤850 ms）打印
   `tl: g FENCE at US pid P comm NAME bos N cmds N words W surf S0 S1 S2 S3`（最多 4 个去重 surface ID，
   进程名在 `start()` 缓存）；所有提交照常更新 `surface->drawnAt`。
3. `MiniIOMobileFramebuffer.cpp`：`tl: w` 追加 `gpu US surf S0 S1 S2 S3`（`gpu` 为各 surface `drawnAt` 最大值，
   `surf` 为 surface ID，`0` 为无）；导出 `fb_vsync_trace_active()` 给 GPU 侧共用。
4. `hakios_dada_gpu.c`：`gpu_log` 原有的 `tl: q FENCE took US`（`time_taken()`/`times_add()`）在触摸窗口内也打印
   （`gpu_log || fb_vsync_trace_active(mach_absolute_time())`）。本轮 `dadagpu_preempt=0`，走单 ring `times_add()`。
5. `rhythm.py`：解析 `tl: g`/`tl: q` 与新 `tl: w` 字段；每个空档分解为
   `prev_wait`（上一帧 presenter 等 GPU）+ `ca`（上一帧 fence done → 下一帧 draw 提交 GPU）+ `sub`（draw 提交 → 下一帧 swap 到达），
   并单列 `took`（下一帧 GPU 执行）与下一帧 swap 的 GPU wait。

构建：内核 `/private/tmp/rebuilt-kernel-v97l9`，19,245,696 B，SHA-256
`a9c82f11cd7e7cc3e6c379fb8217dfd9addfbc88bf58472ab9b049967b845524`；payload `/private/tmp/t25b-gpusubmit.bin`，
232,152,680 B，SHA-256 `afc89074a862c636f4d265fa6a0c24d6795ed9118e0496bcc1b50d44a39667f7`，
cmdline 893 B（与 test22 相同，仅 `loader_return_after=220`）。日志 `logs/run-v97l9-gpu/t25-live.log`
（1,318,440 B；在内核仍运行时 `fastboot oem log` + `get_staged` 取得实时环形日志），分析输出 `logs/run-v97l9-gpu/rhythm.txt`。
用户持续滑页/切 App。

- 3241 个 swap 跨 36.2 s：间隔中位 8.40 ms，p90 13.51，p99 25.50，max 2833.6；≥20 ms 空档 44 个
  （20–400 ms 39 个，与 test22 同量级；观测开销可忽略）。
- 捕获 GPU 提交 3583 次（3582 个拿到 `took`）：`backboardd` 3330、`iconservicesagen` 147、`SpringBoard` 106；
  空档内下一帧全屏 surface 的 draw 全部由 `backboardd` 提交。
- 39 个 20–400 ms 空档的分解（逐条 `gap − (prev_wait + ca + sub) = 0.00 ms`）：
  - `prev_wait` 中位 3.76 ms（p90 9.20，max 10.53），其中 GPU wait 3.76 ms、stale ≤0.04 ms；
  - `fence done → 下一帧 draw 提交`（`ca`）中位 **42.94 ms**（p90 242.39，max **362.76**，min −2.78）；
  - `draw 提交 → 下一帧 swap`（`sub`）中位 0.10 ms（p90 2.62，max 17.74）；
  - 下一帧 draw 的 GPU 执行（`took`）中位 4.47 ms（p90 8.62，max 10.09）；下一帧 swap 的 GPU wait 中位 4.01 ms（max 10.59）。
  - kind：`D×33`、`L×6`、`S×0`、`N×0`——每个空档的下一帧 surface 都有新鲜的 GPU 提交，不是旧图复用或从未绘制。
    38 个有 `tl: g` 的 draw 全是 `backboardd`；另 1 个（126.7 ms 空档）的 draw 发生在触摸窗口打开前，
    只留下 `drawnAt` 时间戳、没有 `tl: g` 行，故 `took` 缺。
  - 空档内 GPU 提交共 46 次：44 次 `backboardd`、2 次 `SpringBoard`；12 个空档在最终 draw 之前还有中间提交，
    前帧余留 GPU wait + 中间提交 `took` 之和中位 4.09 ms、max 31.56 ms，GPU 大部分时间空闲。
- 对照 baseline 3–20 ms（3065 个）：间隔中位 8.44 ms；`prev_wait` 3.63 ms（max 11.04）；`ca` **4.35 ms**
  （p90 6.87，max 16.53）；`sub` 0.11 ms；`took` 3.91 ms；`D×3038`、`L×27`，draw 全部 `backboardd`。
- 最大空档 1213.9 ms（21.99 s，idjump 145）：`prev_wait` 3.24、`ca` 1210.59、`sub` 0.12、`took` 3.82。
- 取日志更正：test23/test24 及 test25 首次（`loader_return_after=150`）只拿到 32,767 B，并非 `loader_log_tail` 失效，
  而是内核返回 loader 后再取只能拿到 loader 自带串口缓冲副本（上限 32,767 B）；内核运行中 `oem log` + `get_staged`
  取得实时内核环形日志（本次 1.32 MB），故 t25b 改为 `loader_return_after=220` 并在运行中取回。

结论：空档不在 GPU 执行，也不在 presenter 等待——`fence done` 之后的提交前窗口从基线 4.35 ms 升至 42.94 ms
（最长 362.76 ms），这段全部落在 `backboardd` 的提交链上（CoreAnimation 合成/编码与 Turnip 用户态构建命令、
提交 ioctl 的延迟，内核提交转交本身很快）；GPU 硬件执行中位 ~4 ms、max ~10 ms 与基线一致，
空档中 GPU 绝大多数时间空闲。因此结论 16 的「提交侧」可进一步归到提交前的 render server（`backboardd`）链路，
不是 Turnip/GPU 执行或驱动锁存瓶颈；下一步要在 `backboardd` 内把 CA commit 与 Turnip 提交前准备再细分。

后续可选（按价值排序）：

1. 用「翻转时 / 锁存后对同一槽做校验和」的采样检查代替整帧录制，直接检测「显示正在扫的内存被改写」，
   开销可控且没有观察者效应。
2. 试验让零拷贝翻转也按面板刷新打拍（现在是 `gOnTheBeat && !fScan`，扫描输出时不打拍），
   避免一个刷新周期内连续两次翻转，可把提交侧抖动摊平，代价是最多多等一个刷新。
3. 在 `backboardd` 内（CoreAnimation commit / Turnip ioctl 前）继续细分「ca」42.9 ms 的构成。

分析脚本：`rhythm.py`（`tl:` 时间线归因，含 GPU 提交/耗时与 surface 对照）、`panel1to1.py`（1:1/条带逐帧内容与时间标签）；
本轮内核改动补丁：`gpusubmit_trace.patch`。
交付 poster 盘随后在结论 19 更新为 v97l6；本轮均为临时镜像取证，未把任何状态标记置真。

### 结论 19：基带偶发「MPSS READY timeout」的排查与 MPSS 启动健壮化（v97l6，2026-12-25）

失败指纹（v97l5 交付镜像，偶发/经常不识别 SIM、无信号）：
- `D96g rx ms=0 status=1 bytes=0`：整个等待期 modem 从未创建 SMP2P in item 435；
- `D97b handshake polls=889 first_item_ms=-1 ready_ms=-1 mask=0x3f`、
  `boot #N MPSS READY timeout (crash="(none)")`、`mpss-ipa: fault_dump(ready_timeout)`、
  `D96h timeout count=4`；之后没有任何 rmtfs OPEN / EFS / 网络注册 / SIM 日志。
- 成功 boot 的对应日志（`D96g rx … slave=1 state=0x4` → READY、`D96h directory ready`、
  `rmtfs OPEN`、`EFS golden fsg`、`D96i net reg` / `sim`）在失败 boot 中全部缺失。
- 已排除：TZ 所有 PAS 调用 rc=0/ans=0、固件 carveout 写入 FNV 跨 boot 一致、EFS 正常
  （失败时根本没走到 rmtfs/EFS）、Android 侧基带/SIM 正常。

复现尝试（本次）：
- 2026-12-25 05:46 起，用 m1fix2 测试盘（ipa=1）与 noipa 测试盘（ipa=0）交替 A/B 共 12 轮
  （a3..a9 / b3..b9），加上此前 check 系列共 20+ 轮 Android→loader→poster，全部 `MPSS READY in`，
  0 次超时；覆盖 Android 冷机 24.6°C 到 40°C（电池）/ cpu 83°C / mdmss ~65°C、vbat 4.24→3.90 V。
  温度、电量、IPA 均不能解释 04:04–05:37 的失败簇；历史统计 ipa=1 约 17 成功 / 7 失败、
  ipa=0 约 8 成功 / 0 失败，Fisher 检验不显著。
- 结论：本次环境下根因**无法复现**（历史只在特定时段聚簇，属低频偶发）。

与官方内核对比（dada-v-oss：`q6v5_pas.c` / `q6v5.c` / `smp2p.c` / `mdt_loader.c`）：
- `sun_mpss_resource` 无 `proxy_pd_names`、`uses_elf64=true`、`dma_phys_below_32b=true`；
- `adsp_start` 顺序（prepare → DSM assign → pd/clk/regulator → dtb `PAS_AUTH_AND_RESET(0x26)` →
  modem init_image + mem_setup + load → `PAS_AUTH_AND_RESET(4)` → `wait_for_start(5000)`）
  与本实现顺序一致；SMP2P in(435) 由 modem 创建，AP 只查找，没有其它 AP→modem 启动交握；
- 实机确认 -3145800 = 0xFFCFFFB8 是 TZ 对「该 PAS 未激活/空闲」的返回（所有全新 boot 的
  attempt #0 都如此），并不是「解密忙」；旧 pre-quiesce 每次都空转 50×100ms×2 = 10 秒。

改动（补丁 `modem_mpss_ready_fix.patch`，合并 m1fix1+m1fix2+m1fix3，基线为 v97l5 的
`bsd/dev/hakios_nx789j_modem.c`）：
1. `mpss_pas_prequiesce()`：仅当本内核 `mpss_pas_active_mask` 仍置着对应 PAS 位时才轮询 -3145800，
   PAS 空闲时一次返回（每个新 boot 少等 10 s，不再把「空闲」当「解密中」）。
2. attempt #0 的 SMP2P READY 等待 10 s → 20 s（`MPSS_M1_READY_WAIT_FIRST_MS`），重试轮仍 10 s；
   避免 modem 首次冷启动（EFS/校准读取）慢于 10 s 时被超时关断误杀。
3. READY 超时（非 crash/fatal/ssreq，且关断与 DSM 归还都成功）时在同一 boot 内重试：
   完整 teardown（PAS shutdown core+dtb、DSM 归还、proxy 释放、AOP off、IPA post-shutdown、
   TCSR lock、DHMS）→ 重新 pre-quiesce / DSM assign / proxy / AOP on / SMP2P / IPA SSR /
   重载 dtb+modem，最多 2 次（`MPSS_M1_READY_TIMEOUT_RETRY_MAX`），不受 `mpss_ssr_max=0` 影响。
4. READY 超时只读现场：`mpss_m1_timeout_diag()` 打印 SMP2P out(428) 的 master-kernel/ipa 值、
   MSS 寄存器窗口 0x04080000 前 0x60 字节（QDSP6SS），并保留既有 IPA fault dump。
5. 加载后读回 carveout FNV-1a（pre-zero / post-load）确认镜像写入与归零完整（m1fix2，仅日志）。

真机验证（m1fix3 测试盘 `/private/tmp/poster-m1fix3.bin`；内核 19,245,984 字节，
SHA-256 42b486b936c0b95400003c581148a5c4c984d6a54bef6343b827516eeb56239b；
cmdline 与 v97l5 相同，仅 epoch 刷新）。5 轮 Android → bootloader → dada92-usb loader →
stage poster → oem run（m3-1..m3-5）全部 SUCCESS：
- `boot #0 PAS pre-quiesce: modem rc=-3145800(first=-3145800,retries=0) dtb rc=-3145800(first=-3145800,retries=0)`（5/5，不再空转）；
- `MPSS READY in` 586 / 585 / 605 / 601 / 678 ms；`D97b handshake polls=53/53/54/54/61`，
  `first_item_ms≈ready_ms`，mask=0x0；
- `D96i net round=1 reg=2 cs=2 ps=2 rat=8`（m3-2 rat=0：D97i fresh read 晚于 net 轮询，属既有顺序）；
  `D96i sim round=1 slots=2 card0=1 usim0=7 primary=7`（m3-2 首轮 usim0=1 primary=-1，
  随后 `D97i fresh read=1 rc=0` 修正，与历史 smoke7 相同既有行为）；
- m3-1 全链路：`D96h directory ready count=8 mask=0x3f`、`rmtfs OPEN modem_fs1/fs2`、
  `EFS golden fsg locked read-only post-boot`、
  `M3 baseband bridge -> modem_ready=1 (+1853 ms, dms/nas/uim/wds/wda/dpm/ipa_rdy 全 1)`、
  `per-client RPMh proxy drop (handover, prev=0x3f dropped=0x3f rem=0x0)`；其余 4 轮
  `M3 baseband bridge -> modem_ready=1` 分别 +1934 / +1912 / +1910 / +2119 ms，各模块全 1。

局限：
- 失败自 05:46 后未再出现，无法证实偶发超时的根因；本次是「减少误杀 + 自动重试 + 复发诊断」的健壮化，
  不保证根除。若复发，新增 `timeout diag SMP2P out(428) ...` 与 `timeout diag MSS +0x00..+0x50`
  行可直接判断 TZ 是否放行 modem（428 是否建立、MSS 是否脱离复位）；若仍出现 `retries exhausted`，
  下一步需要往 TZ/QDSP6 复位握手继续取证。
- 交付盘 `dsu-kit/dada97i-dsu-poster.bin` 已同步换为 v97l6（同内核 42b486b9…，232,152,984 字节，
  SHA-256 f850c69f90e8927615db81d66fedb7884254aa1bf8fc9ef730c360ef6296c503，cmdline 仅 epoch 刷新）；
  未把 `device_tested` / `release_ready` / `complete` 置真。

### 结论 20：READY 超时首次复现、自诊断 panic 修正、与「无服务」的直接原因——mpss_keep=0 的 60 s 有界关断（m1fix4，2026-12-25 07:56）

1. **READY 超时真正复现（07:45）**：重走 v97l6 交付盘（ui1 轮）得到
   `mpss-m1:   boot #0 MPSS READY timeout (crash="(none)")`，随后
   `mpss-m1:   timeout diag SMP2P out(428) off=0xeb070 sz=340 ok=1 flags=0x0 valid=2 total=16 master-kernel=0:0x0 ipa=1:0x3`，
   紧接着 `== PANIC: Unhandled implementation specific error`（没有 MSS +0x.. 行，也没有 `retry 1/2` 行）。
   即：超时后访问 MSS/QDSP6SS 0x04080000 寄存器窗口触发总线异常 → 内核 panic，m1fix3 的自诊断本身
   把 m1fix1 的 in-boot 重试路径堵死了。复现日志 `/private/tmp/panic-ui1-mssdiag.log`。
   该轮所有 TZ 步骤 rc=0/ans=0（pre-quiesce rc=-3145800 retries=0、proxy held=0x3f、rails 8/8、AOP on、
   `ipa_fws`/`modem_dtb`/`modem` 的 PAS_AUTH_AND_RESET rc=0）、FNV post_load 正确；但 `D96g` 的 item 435
   始终未建（rx 0/2009/4012/6017/10032/12037/14039/16041 status=1 bytes=0）、
   `D97b handshake polls=1699 first_item_ms=-1 ready_ms=-1 mask=0x3f`、`D96h timeout count=4 mask=0x39`
   → 固件在 TZ auth 后从未产出 READY，也无 crash reason。失败机制仍未明，此次样本与成功轮的可见差异仅此。

2. **用户可见「无服务」的直接原因**：交付盘 cmdline 为 `mpss_probe=5 mpss_keep=0 mpss_ssr_max=0
   mpss_probe_timeout=60 bb_ipa=1 bb_uim_prov=1`；profile 校验（原 modem.new.c 14546-14550）在
   `bb_bridge && uim_prov` 时强制 `keep==0`，M1 事件循环 `bounded_deadline = t_sess + 60 s`，到点打印
   `mpss-m1:   bounded run complete (60 s, mpss_keep=0) -> orderly shutdown` 并关断真实 modem。
   m3-5 成功轮日志显示 M1 成功（`MPSS READY in`、`sim usim0=7 primary=7`、`net reg=1`），但 07:34:55 关断，
   用户随后看到「无服务」；昨天 test16 出现信号也是落在 M1 的 60 s 窗口内（录制 +50~64 s）。
   旁证：m3-5 轮 iOS 侧桥在 M1+~20 s 后 QMI 转发计数冻结（`D97f requests=14 done=14`、`D97g route=405→406`、
   `D97h nas_local=13 nas_route=10 attach=2` 冻结），`D97i` 因 modem NV 已持久化 primary 分配而
   `gate=7(ALREADY_ASSIGNED)` 不再做 provisioning；此为独立遗留问题，待查。

3. **m1fix4 改动**（基于 m1fix1/2/3，补丁 `modem_mpss_ready_fix.patch` 已重新生成，orig→当前源码往返校验一致）：
   - `mpss_m1_timeout_diag()` 删除 MSS 0x04080000（QDSP6SS）寄存器 dump，只保留 SMP2P out(428) 快照，
     并在注释中注明超时时该窗口会 panic；IPA fault dump / crash reason 保留；
   - profile 校验放宽为 `(keep != 0U && keep != 1U)`，允许 `mpss_keep=1`（常驻 modem，不再 60 s 关断）；
   - keep=1 时 `bounded_deadline=0`，D97i 读卡窗口改为 `t_sess + timeout_s*1000 - 5000`（会话起 55 s），
     避免原 `bounded_deadline - 5000U` 下溢成极大值。
   内核 19,245,944 字节，SHA-256 `7b62315b086d8a843cb52b6a906cd9abb508e1e772d6f1144956e2da83d11bca`；
   测试盘 `/private/tmp/poster-m1fix4-keep1.bin`（cmdline 以 `mpss_keep=1` 替换 `mpss_keep=0`，
   232,152,952 字节，SHA-256 `29db91c64926ebbce28ebd0d870b4756304b1a4e04e9b28a9e5aeaa7b0ca7d75`）
   与 `/private/tmp/poster-m1fix4.bin`（keep=0，SHA-256 `9a9e357d2a313dce04a446cf82aa7d89a3e22b9ece470ecd68ffa2975d2568b6`）。

4. **keep=1 首轮真机（k1-1）：SUCCESS**
   `mpss-m1: === START M1 RESIDENT MPSS MODE (mode=5, keep=1, timeout=0s, ssr_max=0, ...)`、
   `boot #0 MPSS READY in 581 ms`、`D96h directory ready count=8 mask=0x3f`、`rmtfs OPEN modem_fs1/fs2`、
   `EFS golden fsg locked read-only post-boot`、`M3 baseband bridge -> modem_ready=1 (+1863 ms, 全 1)`、
   `mpss-m2: UIM provisioning gate=assigned`、`D97i fresh read=1/2 rc=0`；
   M1 启动 +2 min 后两次 `oem log` 抓取仍无 `bounded run complete` / `END M1`（modem 常驻），无 panic。
   注意：keep=1 时 `d96i_poll` 的 `!keep` 门控（modem.new.c 15463）使内核侧 D96i/D97i/D97h 周期轮询与
   快照打印休眠，QMI 由 iOS 侧 CommCenter 经桥接管（预期行为，但使内核日志对 UI 注册进度不可见）。

待办/局限：
- UI 状态栏是否在 60 s 之后持续显示信号需实机屏幕确认；确认后把交付盘换成 keep=1 版并更新 SHA/README。
- 交付盘暂未替换（仍 v97l6）；`device_tested` / `release_ready` / `complete` 仍未置真。
- READY 超时根因（TZ rc=0 但固件不出 READY）仍需安全诊断手段（不能用会 panic 的 QDSP6SS 读）。


### 结论 21：MPSS READY 超时复现、与 IPA 前置的对照及 v97l7（IPA 后置）（2026-12-25）

1. **复现**：v97l6 交付盘（keep=0）与 keep=1 录制盘（m1fix5）在 07:45 ui1、11:51 rec10、
   12:03 rec11 一轮/多轮出现 `boot #0/#1/#2 MPSS READY timeout (crash="(none)")` →
   retries exhausted → `END M1 (state=m1_stopped)`（modem 未起，iOS 桌面状态栏灰色信号格、
   无注册）。修 m1fix3 的 MSS 诊断后不再 panic，3 次重试完整跑完。
2. **逐行 diff**（成功 m1fix5-A.log vs 失败 rec11，首个 boot 尝试的 mpss 行）：START M1 →
   `modem (PAS 0x4): PAS_AUTH_AND_RESET rc=0 ans=0x0` 完全一致（固件 fnv
   0x1d0d1fd2675e033a、ok=44 fail=0），唯一差别是 TZ 返回后 modem 核不创建 SMP2P item：
   失败 `D96g status=1 bytes=0 valid=0 total=0`、`D96h count=4 mask=0x39`；成功
   `bytes=340 valid=2 slave=1 state=0x4→0x6`、`count=8 mask=0x3f` → READY 591 ms。
   超时诊断：`SMP2P out(428) ... master-kernel=0:0x0 ipa=1:0x3`（重试轮 ipa=1:0x0）。
3. **参考与假设**：haotian-hakios（Xiaomi 15 Pro / SM8750，DADA_NETWORK.md 以本仓库 dada
   V97i modem 驱动为参考）register 模式不启 IPA 即 `SMP2P READY +745 ms → SIM READY →
   NAS 注册 4 bars`；我们流程在 modem PAS 之前有整段 IPA BEFORE_POWERUP（ipa_fws PAS 0xf +
   hw_start + SMMU/GSI + rails）。
4. **对照实验**：
   - rec13（m1fix5 内核，`bb_ipa=0` 并去掉 `bb_uim_prov`，keep=1）：`READY in 594 ms`、
     `modem_ready=1 (+1983 ms, ipa_rdy=0)`、`reg=1 rat=12`、`usim0=7`、requests 12 done 0 err，
     无 END M1 —— 不启 IPA 时 READY 正常且已注册。
   - **v97l7 代码改动**：把 IPA BEFORE_POWERUP 整段从 modem 认证前搬到 `MPSS READY` 之后；
     认证前仅保留 SSR 重试时的 `hakios_ipa_ssr_before_powerup()`；其余不动。内核
     `/private/tmp/rebuilt-kernel-v97l7`（19,245,944 B，SHA-256
     e54d013df67ea0d17c1a0fc2acec83e4c59e9c825d1c5dabc9f3f03209b630f9）。
   - rec14（v97l7，`bb_ipa=1 bb_uim_prov=1 keep=1`）：`READY in 657 ms`（之前无 mpss-ipa 行）
     → `mpss-ipa: HW start OK` → `DATA_READY` → `modem_ready=1 (+1975 ms, 全 1, ipa_rdy=1)`
     → `D96i net round=1..3 reg=1 cs=2 ps=1 rat=12`、`usim0=7 primary=7`、
     `D97h attach=3 nas_local=19 nas_route=14`、requests 12 done 12 err 0，无 END M1。
5. **交付**：交付盘更新为 v97l7（keep=1，232,152,952 B，SHA-256
   7f1b64d4803aa32c6da89a8bf2176e6b7995beb503b13ecc513089219810bb12），
   patch 重生成（orig→当前，431 行，往返校验一致），README/SHA 已同步；commit 见下。
6. **局限**：rec13/14 各 1 轮，超时本身偶发，尚不能统计证明根因就是 IPA 前置；UI 状态栏在
   60 s 后是否持续显示信号仍未在亮屏下录到（SBRendererService 79 s abort 导致 80 s 后无新
   全屏帧；去掉 `exec_deny=...SBRendererService` 的 m1fix5 录制轮已能看到 142 s 帧，但那轮
   状态栏为灰色无信号/或 M1 超时，需在 v97l7 成功轮再次亮屏确认）；未置
   device_tested / release_ready / complete。

### 结论 22：按 nx789j 接线 `hakios_ipa_boot_init`（v97l8，2026-12-25）

1. **缺口**：对照参考仓库 `GIT-LINCC/nx789j-hakios-ios26`，其
   `bsd/dev/redwood_input.c` 在 `redwood_input_init()` 里无条件调用
   `hakios_ipa_boot_init()`；我方同位置只调用了 `hakios_nx789j_modem_init()`，导致
   驱动里的 `hakios_ipa_boot_init()`（`bb_ipa=1` 时 `hakios_ipa_init` + 挂载
   `pdp_ip0..3` ifnet）是死代码，iOS 侧一直看不到 PDP 网卡。
2. **改动**：`prefix/dada-port97l/ipa_boot_init_wire.patch`（基线 `bsd/dev/redwood_input.c`
   sha256 前缀 `cb60113a`）在 `redwood_input_init()` 的
   `redwood_wifi_init()/redwood_adsp_init()` 之后、`mpss_probe` 分支之前补：
   `extern void hakios_ipa_boot_init(void);` 与 `hakios_ipa_boot_init();`。
   它只做幂等 init 与 ifnet/proto_plumber 挂载，不启动 IPA 硬件，因此不破坏
   v97l7「IPA 启动移到 MPSS READY 之后」的时序。
3. **构建**：VM `xnu-build.sh -j6 build` 成功（`/private/tmp/build-v97l8.log`，EXIT=0），
   宿主 Apple ld 经 `tools/host-relink-kernel.sh` 重链 + `strip -S` 得
   `/private/tmp/rebuilt-kernel-v97l8`（19,245,944 B，SHA-256
   `e828d10e9d999813076d20afdda858172c8e30fdc395b048355e8956bf1d77a4`）。
4. **实机验证（完整日志，未加 `loader_log_tail`）**：payload
   `/private/tmp/poster-v97l8-full.bin`（232,152,968 B，SHA-256
   `701579343dcf144740c459efa3ca22b4c34acf8a244a99fbc282b8d68678ed46`，v97l8 内核 +
   容器根盘 + 交付版蜂窝 cmdline、`loader_return_after=240`），
   返回日志 `/private/tmp/v97l8-full.bin`（1,547,924 B，SHA-256
   `31aad2dc08883513d86e30ee200dcb0e0a8c2a37263448a3a1d18f84b9d28ce4`）：
   - `ipa-v55: boot_init enabled (bb_ipa=1, pdp_ip0..3 attached)` 出现 1 次；
   - 后续 `interface pdp_ip0 congested_link set to 0` 多次出现，说明 pdp_ip0 已接入 BSD 协议栈；
   - 无回归：`boot #0 MPSS READY in 627 ms`（115.22 s）、`modem_ready=1`（117.15 s，
     `ipa_rdy=1`）、`D96i net reg=1 cs=2 ps=1 rat=12`、`usim0=7 primary=7`、
     `D97f requests=12 done=12 errors=0`、`D97g assigned=31 forwarded=31`、
     `D97h attach=3`、`D97i gate=7(ALREADY_ASSIGNED)`，无 panic，240 s 正常
     `loader_return_after expired`。
   - **仍未打通数据面**：全量日志中 `WDS` / `wds_` / `AppleIPAppender` 仍为 0，
     `AppleBaseband` 侧没有 PDP 激活或地址/路由配置请求。说明「ifnet 不存在」是必要缺口
     但非唯一缺口；下一步需查 CommCenter 为何在已注册后不发 WDS 激活（参考 nx789j
     `docs/baseband/m0_commcenter_re.md` 的双 postponement 守卫、`mk_commcenter_bb.py`
     及 `inject_bb26.c`），并实测 `net_test show` 是否列出 pdp_ip0..3（本轮替换的
     `/redwood/bin/net_test` 为 smoke 版，`show` 无输出）。

### 结论 23：独立 WDS 配置 IPv4 地址/路由成功，并定位 READY 超时的跨启动状态（v97l9–v97l13，2026-12-25）

1. **内核独立 WDS 联网（v97l9net）**：
   - 诊断轮确认 CommCenter 只发 WDS `BindMux(0x00a2)` / `SetClientIpFamilyPref(0x004d)`，
     从不发 `StartNet(0x0020)`；BSP `b00c` 已发 Activated ind（`act=1/1 b00c=5/3`）。
     参考 K90/UniXNU 结论，不再等 CommCenter，走内核独立 WDS 路径。
   - 新增 `hakios_ipa_set_pdp_ipv4(mux_id, addr, mask, gw)`（`bsd/dev/hakios_ipa_v55.c` +
     `bsd/sys/hakios_ipa_v55.h`）：`in_control(SIOCAIFADDR)` 配置 `pdp_ip0` 地址/掩码/
     对端，`rtrequest(RTM_ADD)` 加默认路由；在 `hakios_nx789j_modem.c` 的 WDS
     `GET_CUR_SETTINGS` 成功后调用。补丁：`ipa_pdp_ipv4_netcfg.patch`（ipa）与
     `modem_pdp_netcfg.patch`（modem 净增 6 行）。
   - 实机日志 `/private/tmp/v97l9net-full.bin`（SHA-256
     `3056adcee6a7183743a14fcbe75726b6c563b6cba5d894671510c80f6f491e76`）：
     `mpss-ipa: smoke netcfg v4=0x0a0dfd45 mask=0xffffffff gw=0x0a0dfd45 rc=0`；
     `net_test: pdp_ip0: ... inet 10.13.253.69 netmask 255.255.255.255`；
     `net_test: tcp 223.5.5.5 port 80: connected in 0.04 s`、`157 bytes in 0.07 s,
     the answer begins "HTTP/1.0 404 Not Found"`。证明 IPA/WDS 上下行数据面真实可用。
2. **自动拨号与去诊断（v97l10–v97l12）**：
   - 干净重建后多次上机出现 `boot #0 MPSS READY timeout`；先怀疑第 3 次 FNV 全盘扫描
     拖慢固件加载，已在 `modem_auto_data_fastload.patch` 中把 246 MiB carveout 的
     2 次全量 FNV 预扫与 228 MiB 装载后 FNV 改为端点 4 KiB 抽检，dtb→modem
     `PAS_AUTH_AND_RESET` 间隔由 15.3 s 降到 0.5 s；同时在 `D96i` NAS `reg=1/ps=1`
     时自动置 `mpss_ipa_smoke_req=1`（默认开启，`bb_auto_data=0` 可关）。
   - 但 v97l12 在加载仅 0.5 s 时仍超时，说明 FNV 不是 READY 超时根因。
3. **READY 超时不是温度、也不是 FNV 或源码回归，而是 18:20 后跨启动持续状态**：
   - **温度根因已证伪**：虽然成功轮 `batt=330..380`、部分失败轮 `batt=420..450`，但冷却至
     35.8 °C 的 v97l12 轮（`/private/tmp/v97l12-auto-full.bin`，SHA-256
     `d4b7544acb0bfca56a3552e25b9ff91aa81580afa7aa61fd122f559fbea17457`）仍 READY 超时；
     v97l13 轮 `batt=360..400` 同样超时。温度不是原因，报告旧版本的“≥42 °C 根因”作废。
   - **同一成功 payload 复测也失败**：18:06 成功的 `poster-v97l9net.bin`
     （`/private/tmp/v97l9net-full.bin` SHA-256
     `3056adcee6a7183743a14fcbe75726b6c563b6cba5d894671510c80f6f491e76`）在 18:40 重新 stage
     同一文件仍超时（`/private/tmp/v97l9net-retest-full.bin` SHA-256
     `97d8c63893cb2ba836b23d166d1539b644408c54eaab76528442ee1e32eb7829`）；日志显示加载
     固件哈希、PAS rc/ans、代理投票、EFS gate、modem_a 分区均相同，排除 clean 构建回归。
   - v97l12 产物：内核 `/private/tmp/rebuilt-kernel-v97l12`（19,246,200 B，SHA-256
     `14a4652c78fa4a7fbf792e02743d11f3679bc246bb979f6080522732fbfccb32`）；payload
     `poster-v97l12-auto.bin`（232,165,512 B，SHA-256
     `ad44a6fd28c8e5481bf20b29527b76eb76a3290a6f79a39e9f93175e13350b55`，不含手动
     smoke 的 root-new11）。
4. **v97l13：抄 K90 预启动流程也未恢复 READY（19:22）**：
   - 按 K90 `annibale_modem_boot.inc` 补齐：每次启动前先向 AOP 发 `load_state=on` 前先发
     `load_state=off`；每次启动重建 SMP2P out(428)（原只在冷启动）；每次 PAS 鉴权前清 GLINK
     SMEM 描述符（原只在重试时）。内核 `/private/tmp/rebuilt-kernel-v97l13`（SHA-256
     `cd530b1ddbeac08d589c37d15433727f4c4df9617658f389b54ab7eab557a7f2`），payload
     `poster-v97l13-auto.bin`（SHA-256
     `77abc572ca2ca38ba851c3e90d7bd8417f8d490d22d016027089685cf3130fd9`）。
   - 实机日志 `/private/tmp/v97l13-auto-full.bin`（SHA-256
     `b9eee5d8dc9afbbfe4ad9d0900368f4ef851be726a508480e4a551bd2d18c6d9`）：
     `boot #0/#1/#2` 均 `PAS_AUTH_AND_RESET rc=0 ans=0x0`、`D96g handshake ... aop=1 out=1`，
     但 `first_item_ms=-1 ready_ms=-1`，`MPSS READY timeout`，与 18:20 后各轮一致。
     日志还显示 Android 重启进入 DSU 时 `PAS pre-quiesce` 返回 `-3145800`（未鉴权），
     `EFS gate load ready=1`，`rmtfs OPEN`/QMI 均未走到（说明 MPSS 在 READY 前就未执行）。
   - 结论：现有证据指向 **18:20 后设备侧跨启动持久硬件/固件状态**（AOP/modem 子系统 warm
     boot 状态），不是温度、不是 FNV、不是本次源码删除；下一步需要一次彻底断电冷启动
     （关机后音量下+电源进 fastboot）再验证，或对照 Android 实际 PIL/AOP 状态机。
     在此之前不置 device_tested / release_ready / complete。
5. **待办**：彻底断电冷启后复跑 `poster-v97l13-auto.bin` 验证 MPSS READY 与自动拨号
   (`auto data trigger` → `smoke netcfg rc=0` → `pdp_ip0 inet` → TCP)；随后再接
   configd/DNS、K90 用户态状态栏注入与 CommCenter 激活。

### 结论 24：构建审计与「成功」口径纠正（2026-12-25）

用户质疑「从第一版编译起就没有成功过、先查编译错误」。离线审计结果：

1. **重编链路没有编译/链接错误**：
   - v97l13 的 `/private/tmp/build-v97l13.log` 无 `error:`，只有 make 的
     `jobserver unavailable: using -j1` 警告；`hakios_nx789j_modem.o` 时间戳 19:20:02
     随本次源码重编，`mach.development.bcm2837` 19:20:02 同步重链；
   - `rebuilt-kernel-v97l13` 中可检出本轮新增字符串
     `AOP load_state=off->on=OK`、`pre-boot GLINK desc zeroed`、`smoke netcfg v4=`，
     证明改动确实编译并链接进内核；
   - `prepare_v97i.py` 相对 `current/sources.json` 列出 13 个改动文件，全部是本项目
     既有补丁/调试改动（modem/ipa/qmux/GPU/mini/input/Baseband 等），不是源码缺失；
     但发现宿主 `xnu-dada-v97i` 与 VM `xnu-v97i` 的 `hakios_dada_dpu.c` 存在不一致，
     后续重编前必须先统一两边源码树。
2. **「成功」口径纠正**：
   - `current/README.md` 第 15 行（作者原文）写的是：蜂窝「日用版不开启蜂窝诊断，
     桥接版只运行约 60 秒」——V97i 源码本身不是常驻可用蜂窝，而是 60 s 诊断桥；
   - 结论 12 的「中国移动 + 信号格」来自 test16 的 60 s M1 窗口内录制；结论 23 的
     `smoke netcfg`/TCP 是 `net_test` 手动触发，不是 iOS 常驻蜂窝；
   - 因此「界面持续有信号/可日用数据」从未达成；此前把窗口内出现信号写成“成功”不准确。
3. **下一步转向**：停止改自写 M1 诊断路径并停止无结论试机；直接移植参考项目已验证的
   完整蜂窝实现（优先 nx789j `inject_bb26` + `mk_commcenter_bb.py` 的 23G90 CommCenter
   补丁与 K90 用户态蜂窝注入），先静态构建、离线校验并提交，再决定上机验证。
