# 小米 15 V97k 桥接诊断（上机实测）

2026-12-24。V97k 是在 V97j（23G90 激活指示补齐）之上打的两处**二进制**补丁，用于在不重编内核的前提下
把内核里的激活/WDS 统计读出来，并放开 60 秒超时门，取得足够长的观察窗口。

## 补丁与镜像

`patch97k.py`（本目录）：

1. 把 `mpss_probe_timeout` 超时门 `b.ne @ 0xfffffff007bc47b0`（原 `41000054`）NOP 化，接受任意超时值；
2. 在 V97j 激活槽剩余 NOP 空间 `0xfffffff007ba7028..0xfffffff007ba7120`（248 字节）注入诊断桩，
   把 `d96j_bridge_snapshot` 的 `bl bb_format_stats` 改成 `bl 0xfffffff007ba7028`；
   桩按快照节奏各打印两行（`X…` / `Y…`），再尾调原 `bb_format_stats`。

关键修正（三次迭代）：

- `g_bb` → `struct hakios_bb_runtime` 内 `qmux` 的偏移是 **16**（`IOLock *lock` + `thread_call_t complete_call`），
  先前误用 `0x4c4d4`，读出的全是垃圾；
- `say()` 是变参函数，Darwin arm64 变参 ABI 要求调用方把可变参数写进**自己 sp 起的栈槽**
  （8 字节/参数）；只填 `x1..x7` 时读到栈上残留；
- 桩体积压到 242 字节（196 字节代码 + 46 字节格式串），格式前缀由 `D97x/D97y` 缩为 `X/Y`。

产物：

| 文件 | SHA-256 |
|---|---|
| `k97k-fix2.bin`（内核） | `918b216263a8746e649dbe96e179519b378ace78341ba525d96618f8b790c2df` |
| `dada97k4-bridge-diag-test.bin`（payload，211,830,824 字节） | `c03f479697020669dc0cc3631bf1f9a229410c9ece1150451b09834d1be54aff` |

payload = `k97k-fix2.bin` + `dada-bridge-diag2-ram.img`（含 `LaunchDaemons/com.redwood.netdiag.plist`）
+ cmdline 追加 `mpss_probe=5 bb=1 bb_uim_prov=1 bb_efs=1 bb_ipa=1 mpss_ssr_max=0 mpss_keep=0
mpss_probe_timeout=300 dada_cc=1 dada_slot=1`。

## 上机结果（`logs/run-v97k8-diag/live1..4.log`）

03:57:48 冷启动（先退回 Android 清除 SMP2P item 435 残留），MPSS `READY in 607 ms`，
`M3 baseband bridge -> modem_ready=1 (+1894 ms, dms=1 nas=1 uim=1 wds=1 wda=1 dpm=1 ipa_rdy=1)`。
三轮 `d96j_bridge_snapshot` 的诊断值：

```
X0/0/0 0/0,0,0        Y0/0,0/0,0/0,0        (phase 0/1 前)
X1/0/7  0/0,2,5        Y0/0,0/0,10/0,0       (phase 1)
X1/0/7  1/1,4,6        Y0/0,0/0,10/0,0       (phase 2)
X1/0/12 1/1,5,8        Y0/0,0/0,15/0,0       (phase 3)
```

字段含义：`X<act_registered>/<act_channel>/<act_cid> <iccid_valid_mask>/<imsi_valid_mask>,
<bsp_b00c_ind>,<bsp_b001>`；`Y<wds_0020_ok>/<wds_0020_err>,<wds_002d_ok>/<wds_002d_err>,
<wds_00a2_ok>/<wds_00a2_err>,<wds_00c7_translated>`。

同轮其它统计：

```
D97i status phase=3 enabled=1 primary=1 other=0 invalid=1 reads=1 skipped=0 attempted=1 response=1 result=0 error=0 gate=0
D96j opens phase=3 bb=32 fail=0 ctrl=0 open=0 ifaces=3b channels=0 resets=31 image=0 sahara=4
D96j local phase=3 ready=1 servers=55 clients=70 ctl_reqs=224 local_handled=115 dropped=0 qmux1_tx=970 qmux1_rx=602
D96i net round=3 reg=1 cs=1 ps=1 rat=8
D96i sim round=3 slots=2 card0=1 usim0=7 primary=7
D97h policy phase=3 prov=0 slot=0 dds=0 attach=2 coex=20 nas_local=20 nas_route=17 reset=1 map=3
D97g qmux phase=3 matched=1 blocked=0 bad_svc=0 remote=166 route=547 assigned=31 forwarded=31
```

## 结论

**激活指示通路已走通**：CommCenter 确实发出 BSP `0xB00C ActivationRegister`
（`act_registered=1`、`act_channel=0`、`act_cid=7→12`），内核按 23G90 布局回送激活 IND 并多次广播
（`bsp_b00c_ind=2→4→5`），ICCID/IMSI 均由 UIM 读应答捕获（`mask=1/1`）；BSP `0xB001 GetChipIdSerial`
也被请求 8 次（`bsp_b001=8`）；UIM `CHANGE_PROVISIONING_SESSION` 成功（`result=0 error=0 gate=0`）。
V97j 关于「缺 `0x52`、缺 ICCID/IMSI 导致无 carrier bundle/APN」的推断到此已被证伪为**当前**瓶颈：
23G90 要求的激活结果和卡身份都已交付并被读取。

**瓶颈在 CommCenter 未发起 WDS Start Network**：`wds_0020_ok=0`、`wds_002d_ok=0`、
`wds_00c7_translated=0`，没有 `pdp_ip*`，`channels=0`；而 `wds_00a2_ok=10→15` 说明
QMI/WDA 侧的消息应答是通的，`D96i net reg=1 cs=1 ps=1 rat=8` 说明注册与 PS 附着正常。

日志中其它可疑点：CommCenter 反复 `failed lookup: name = com.apple.kvsd, error = 3: No such process`；
`netdiag` LaunchDaemon 把 `net_test[19]` 拉起后立即 `shutting down`（`net_test` 的输出未进入内核日志）；
`ifaces=3b`、`channels=0`（CommCenter 未打开 QMI 客户端数据通道）。这些是下一轮排查重点。

`cellular_data_verified` 仍为 **false**：未建立用户数据会话、短信、语音，均未验证。

## 补充分析：为什么 CommCenter 停在 APN 之前

对 `versions/dada-port97i/hakios_bb_qmux.c` 与用户态注入源码的核对，把范围缩小到「iOS 认为自己未被激活」：

- QMI 桥里 `0x00C8`（attach APN 配置）永远本地回 OK，不向 MPSS 写 APN；`0x00CD`
  （DeleteAllProfiles）回 NOT_SUPPORTED，让 iOS 26.6.2 的 QMIProfileManager 走内置回退；
  `0x00C7`（ResetAndModifyProfileSettings）被映射到 `0x0028`。本轮 `wds_00c7_translated=0`，
  说明 CommCenter **还没走到配置 profile/APN 这一步**，不是桥把这些消息答错了。
- `D97h policy ... attach=2` 与 V97j 报告里记录的两次 `0x00C8` 相符，但 APN 表里没有内容；
  `channels=0`、`ifaces=3b` 说明 QMI 客户端数据通道和 `pdp_ip` 接口都未打开。
- 用户态日志 `logs/run-v97k6-diag/live1.log:2170`：
  `redwood26: -[SBLockdownManager isActivated]: not found`、
  `SpringBoard: activation NOT replaced, setup assistant refused`。
  即 `userland/src/inject26.c:914` 的 `swizzle("SBLockdownManager","isActivated",...)`
  在 23G90 上没找到该 selector，强制返回 YES 的补丁**没生效**。
- `userland/userland/mkjobs.py` 的记录：`mobileactivationd` 起来后只能回答
  `Code=-8 "Device is not activated: Unactivated"`（激活链需要本机没有的 Secure Enclave），
  App Store 的 bag 也拿不到；`com.apple.kvsd` 是 `syncdefaultsd`，被 DENY 是因为它在
  `uncontainerizedSyncedPreferencesDirectoryURL` 为 nil 时必崩，与蜂窝链路无直接关系。

因此下一步的最优先项不是继续改 QMI 桥，而是**在用户态把激活判定补齐**：定位 23G90 上
SpringBoard/CommCenter 实际使用的激活查询入口（新 selector 或 MobileActivation XPC），
让它返回已激活，再看 CommCenter 是否会发 `0x00C7`/`0x0020` 并带出 carrier bundle/APN。

## 设备与操作注意

- 同一电源周期内二次启动会被 `mpss_m1: ABORT: SMP2P item 435 already exists` 拦下；
  必须 `fastboot -s xnuloader reboot` 回 Android 等约 1 分钟重新枚举后再走完整 DSU 流程。
- `mpss_probe=5` 的 probe 在启动后约 50 秒才调度，`mpss_keep=0` 时 `mpss_probe_timeout=300`
  后 orderly shutdown；日志环形缓冲上限约 1,318,468 字节，长窗口要分段抓取
  （`fastboot -s xnuloader oem log` 后 `get_staged`）。
- 设备发热明显（曾达电池 47.2°C、CPU 60–63°C），多轮重刷出现 24 秒卡死；回 Android 降温后再刷恢复正常。

## 下一步

1. 用户态激活判定：修 `inject26.c` 的 `isActivated` swizzle（23G90 上 selector 已变），
   或给 `mobileactivationd` 提供等价的已激活应答，观察 CommCenter 是否进入 APN/profile 配置；
2. 并行用已打通的源码构建环境把 WDS/QMI 诊断编进内核：
   打印 `0x0021/0x0022/0x0028/0x00C7` 命中与拒绝、UIM 读卡计数、IPA/GSI 数据面与 `pdp_ip` 接口状态；
3. 核对 carrier bundle/APN 设置、`net_test show/store` 的接口列表、IPA `BindMuxDataPort`
   与 `channels=0`；`com.apple.kvsd` 已排除为直接原因。
