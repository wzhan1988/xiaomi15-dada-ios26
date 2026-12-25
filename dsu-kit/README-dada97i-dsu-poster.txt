dada97i-dsu-poster.bin 说明
==========================

2026-12-23。在 dsu-kit/dada97i-dsu-varfix.bin 基础上加入主屏壁纸修复与
分辨率修正的 V97i DSU 测试镜像。按根 .gitignore 约定，*.bin 不入库，
本文件与 SHA256-dada97i-dsu-poster.txt 留作记录。

2026-12-24 更新：修正默认时区与时钟（见文末「时区与时间」）。

2026-12-24 17:40 更新：蜂窝修复（见文末「蜂窝」）。镜像改用 V97l 重编内核 +
带 Mav25 固件与 apticket.der 的根盘，并追加蜂窝 boot-args。

2026-12-24 18:26 更新：内核换为 V97l 修正版重编内核（激活指示 TLV 对照
ios-27.2-on-xiaomi15ultra 修正：补 0x53/0x54=1、0x58/0x59/0x63/0x64=0，去掉 0x52）。
根盘与 cmdline 不变。

2026-12-24 21:36 更新：内核换为 v97l4（见文末「信号与闪屏修复」），根盘换成
root-new6（含激活 hook 的新 libredwood26.dylib），cmdline 仍 897 字节仅刷新 epoch。

2026-12-25 07:36 更新：内核换为 v97l6（见文末「基带 MPSS 启动健壮化」），
根盘不变，cmdline 不变（仅刷新 epoch）。

2026-12-25 12:26 更新：内核换为 v97l7（见文末「IPA 后置与 MPSS READY 超时对照」），
根盘不变，cmdline 仅把 mpss_keep=0 改为 mpss_keep=1（modem 常驻，不再 60 秒关断）。

文件信息
--------
  文件名   dsu-kit/dada97i-dsu-poster.bin
  大小     232,152,952 字节
  SHA-256  7f1b64d4803aa32c6da89a8bf2176e6b7995beb503b13ecc513089219810bb12

与 dada97i-dsu-varfix.bin 的差异
--------------------------------
  - 内核：完全相同（含 dadagpu_preempt=0 的单 ring 规避）。
  - cmdline：仅把 fbwidth=1206 改为 fbwidth=1200，使帧缓冲几何与面板一致：
      MiniIOMobileFramebuffer: display 1200x2670 on a panel of 1200x2670
      (4800 bytes per row)
    其余参数（fb_hz=120、dadascan=1、dadascan_zc=1、dadascan_zc_slots=3、
    dadascan_zc_pipe=1、fb_scanout_parallel=1 等）不变。
    此前 1206 行宽与面板 4800 字节/行不匹配，出现彩色横向撕裂条纹。
  - RAM 盘（APFS 79,990,784 字节，较 varfix 79,929,344 字节多 61,440）：
      * 在 varfix /var.skel 修复（原 9,847 字节，146 目录 / 20 文件）基础上，
        将 localtime 链接改为 Asia/Shanghai（9,853 字节，见文末「时区与时间」）。
      * 新增 /redwood/r1、r2、r3：原有 libredwood26.dylib、
        libredwood26_settings.dylib、libredwood26_persona.dylib 的副本
        （原 /redwood/lib/libredwood26*.dylib 仍保留）。
      * 新增 /redwood/r4：由参考项目
        https://github.com/GIT-LINCC/nx789j-hakios-ios26
        的 userland/inject_poster26.c 编译的 PosterBoard 注入库
        （arm64e，install_name=/r4，ad-hoc 签名，89,552 字节）。
      * /etc/inject.conf 重写为 505 字节（内核上限 511 字节，无换行）：
        /redwood/r1 backboardd SpringBoard PosterBoard;
        /redwood/r2 Preferences SpringBoard Spotlight;
        /redwood/r3 lsd runningboardd containermanagerd containermanagerd_system
          installd installcoordinationd com.apple.MobileInstallationHelperService
          PosterBoard MobileSafari com.apple.WebKit.WebContent com.apple.WebKit.GPU
          com.apple.WebKit.Networking SpringBoard backboardd PhotosPicker
          PhotosPosterProvider assetsd;
        /redwood/r4 PosterBoard SpringBoard CollectionsPoster
          GradientPosterExtension MercuryPosterExtension
        注意：路径必须是 /redwood/r1..r4。若误写成 /r1..r4，四个库都加载
        失败（原 r1~r3 也一并失效），会出现 SpringBoard/backboardd 异常、
        无触摸、黑屏等问题。

启动方式
--------
与 dada97i-dsu-varfix.bin 相同（全程临时启动，不写分区）：
  fastboot boot dsu-kit/dada92-usb.img
  fastboot -s xnuloader oem dsu        # 确认 system_gsi 卷
  fastboot -s xnuloader stage dsu-kit/dada97i-dsu-poster.bin
  fastboot -s xnuloader oem run
或直接运行 boot/boot.sh（其默认仍为 varfix，手动把 PAYLOAD 换成
dada97i-dsu-poster.bin 与对应 SHA-256 即可）。

2026-12-23 实测结果
-------------------
  通过：
  - 正常启动进入锁屏与主屏幕，触摸与滑动正常（dtouch 有上报）。
  - 壁纸出现：redwood-poster26 日志
      [redwood-poster26] 3A-2: default LockScreen ->
      com.apple.GradientPoster.GradientPosterExtension:hero
      PosterBoard: role PRPosterRoleLockScreen: 1 posters
    截屏可见紫蓝渐变锁屏壁纸；主屏幕同样正常（4 列图标、状态栏、Dock）。
  - 彩色横向条纹消失（fbwidth=1200 后每行 4800 字节对齐面板）。
  - 启动期 55~60 fps；操作期 38~46 fps；无 GPU 抢占死锁与 TU 错误。
  - 日志注入生效：init: library insertion: /redwood/r1 ... /redwood/r4 ...；
    SpringBoard 加载 r1/r2/r3/r4，backboardd 加载 r1/r3，PosterBoard 加载 r4。

  未解决 / 已知限制：
  - 偶发闪屏仍在（V97i 已知限制，作者 v74 笔记已记录；零拷贝 DPU 槽位
    同步问题，后续 v77~v80 的显示同步改动未进入 V97i 内核）。
  - PRPosterRoleBackdrop 仍为 0 张（PBFPosterExtensionDataStore 错误 -2203），
    主屏壁纸依赖 PosterBoard 的 LockScreen 默认海报注入。
  - SBRendererService 一次 SIGABRT、AegirPoster 反复崩溃（基线也存在）。
  - 勿用 dadascan_zc=0 的 CPU 复制回退版本：实测卡死在搜索界面，帧率
    仅 9 fps，每帧等 GPU 25.8 ms、驱动 7.4 ms，且内核卡死后 oem stop
    无法让 loader 返回，stage 也刷不进去。

时区与时间（2026-12-24 修正）
----------------------------
  - 原因：RAM 盘 /etc/var.skel 里
      /private/var/db/timezone/localtime -> /var/db/timezone/zoneinfo/Etc/UTC
    是构建机（UTC）的时区，所以锁屏一直按 UTC 显示；另外手机没有 RTC 驱动，
    时间来自 cmdline 的 epoch=SECONDS（由 init 调 settimeofday 设置），
    原镜像打包于 12-15 所以时钟停在 12 月 15 日 04:38 UTC。
  - 修复：
      * /etc/var.skel 的 localtime 链接改为
        /var/db/timezone/zoneinfo/Asia/Shanghai；
      * cmdline 的 epoch 在重打包时更新为打包时的当前 Unix 时间
        （本次为 1798098508）。
  - 验证：用改了同样时区的 poster 盘 RAM 盘 + 宿主重链的源码内核启动，
    锁屏显示「12月24日周四 15:44」，即当前本地时间（北京时间）。

注意：设备没有 RTC，若镜像打包后过了很久才启动，显示的仍是打包时刻。
每次重新打包时请把 cmdline 的 epoch= 更新为 `date +%s`。


蜂窝（2026-12-24 17:40）
------------------------
目的：让 iOS 侧真正连上基带并识别 SIM。三处改动：

  1. 内核换成 V97l 的重编内核（宿主 ld 重链，修正版
     SHA-256 dfa8d147916e3114f1e785d449ed928670b3be67bcfe2e66c28dc39232c63c5c，
     19,245,024 字节）。带 V97l 激活指示修复：BSP 0xb00c 的 TLV 0x50 线值 3、
     0x53/0x54=1、0x58/0x59/0x63/0x64=0，去掉 0x52，副卡 0x51/0x46/0x47。
  2. RAM 盘换成 212,905,984 字节的新根盘：
     - 新增 <uuid>/usr/local/standalone/firmware/Baseband/Mav25（27 个文件，
       197 MB，23G90 的 bbfw）；
     - 新增 <uuid>/System/Library/Caches/apticket.der（150 字节，
       SHA-256 7962fd11d46c2eea8b70862bdee4cfda12b6c604d5080da43ccd1298890b009c）。
       缺这张 ticket 时 CommCenter 会在 Sahara 阶段停住：只发 HELLO、不读应答
       （D97d hello=16 reads=0、D97f requests=0），QMUX 一个字节都没有。
     - 保留 Asia/Shanghai 时区与 /redwood/r1~r4、/etc/inject.conf 注入。
  3. cmdline 追加蜂窝参数（总长 897 字节，仍低于 boot-args 的约 940 字节上限）：
       bb=1 bb_uim_prov=1 bb_efs=1 dada_slot=1 dada_cc=1
       mpss_probe=5 mpss_keep=0 mpss_ssr_max=0 bb_ipa=1

  上机（2026-12-24 17:30，payload 无录制参数）：
    D97c source=0 via_link=0            （固件路径找到）
    D96j paths preboot=0 firmware=0
    D97d sahara hello=10 reads=40 pops=40 writes=30 queued=0
    D97f exchange done=10 errors=0
    D96j local phase=1 clients=71 qmux1_tx=624 qmux1_rx=331
    D97g qmux matched=1 assigned=31 forwarded=31
    M3 baseband bridge -> modem_ready=1（dms/nas/uim/wds/wda/dpm/ipa 全 1）
    D96i net reg=1 cs=1 ps=1 rat=8；D96i mode op=0
    UIM provisioning gate=assigned（真实 modem EFS 里 GW primary 已分配，属正常）

  尚未确认：界面上是否显示运营商/信号（本轮没抓到屏幕帧）。在拿到画面确认前，
  不要把这个镜像的 cellular 状态标记为已验证。

  2026-12-24 18:14 复测（修正版内核，payload 只在测试包里加了调试参数）：
    D97d sahara hello=10 reads=40 pops=40 writes=30 queued=0
    D96j local phase=4 ready=1 servers=55 clients=70 ctl_reqs=162
         local_handled=119 qmux1_tx=763 qmux1_rx=491
    D97i status phase=1..4 enabled=1 primary=2 reads=2 gate=7
    （fresh read 2 次均 rc=0；日志未出现 bsp_b00c 计数打印）

  注意：复测用的 /private/tmp/dada97l-sim-test12.bin 带调试参数
  `cpus=1 loader_return_after=190 rec_secs=8 rec_start=110`，会在约 190 秒后
  自动有序返回 Android——这不是崩溃。交付盘（本文件对应的 poster.bin）是
  cpus=8、无 loader_return_after，不会自动返回。


信号与闪屏修复（2026-12-24 21:36）
----------------------------------
内核 v97l4（19,245,056 字节，SHA-256
66881a3e16449f6d299ee3fccb1e06c14dc5217318ebfa6dc12823a0f4b1afce）包含：

  1. 信号：对照 ios-27.2-on-xiaomi15ultra 补齐激活指示（0x43/0x47 独立于
     ICCID、0x51 增加 present/imsi1 条件、0x53/0x54=1 等）、UIM CardStatus
     present 条件（state==1 && card_error==0）与槽位有效标志过滤；新增
     D96k 诊断（act/b00c/id/u20/cap）。根盘 root-new6 的 libredwood26.dylib
     增加 SpringBoard SBLockdownManager _setupActivationState hook（状态置 2）。
     test16/17 实机状态栏显示「中国移动 5G」与信号格。
  2. 闪屏/上滑闪回/控制中心卡顿：修复 dadascan_zc_slots=3 把 boot framebuffer
     （slot 2，0xfc800000）提供为零拷贝槽位导致的 panel_busy 永久丢帧。
     零拷贝槽位固定为 2 个（0xfd500000、0xfe200000），boot framebuffer 只给
     CPU 合成路径；dadascan_zc_slots>=3 仍接收但保持 2 槽。
     test17 实机 D93 panel_busy 从 3328 次降为 0，5 秒帧率由 23~60 fps
     提升到 47~120 fps（多数 120 fps），录制锁屏帧正常显示中国移动 5G。

未验证项：未做上滑/控制中心的人工交互录屏；主屏壁纸（PRPosterRoleBackdrop）
与高负载图标问题不在本次修复范围。在进一步人工确认前不要把本镜像标记为
release_ready。

交付盘冒烟（2026-12-24 21:39，直接 stage 本 poster.bin，cpus=8）：
  ddpu: dadascan_zc_slots=3: keeping 2 slots, the boot framebuffer stays with the CPU
  ddpu: splash buffers 0xfd500000..0xfef00000 ... (zc_slots=2)
  D96k radio phase=3 act=1/0 b00c=3/5 id=0x1/0x1 u20=18/0/14 cap=4/0/2/2
  D96i net round=3 reg=1 cs=1 ps=1 rat=8
  redwood26: SpringBoard: activation state set to 2, setup assistant refused
  日志中 panel_busy= 为 0 次。

闪屏残余修复（2026-12-24 22:42，v97l5）
---------------------------------------
现象：v97l4 固定 2 槽后 `panel_busy` 已为 0，但仍有闪屏；原因是
`IOMobileFramebuffer::defaultSurface()` 通过 `MiniIOSurfaceCreateSimple()`
创建的内核默认表面（sid 2）也满足零拷贝资格，占用了 slot 1。CoreAnimation
真正交替显示的是 sid 1 和 sid 3，sid 3 无槽可用后回退到 show() 的 CPU
单缓冲写 boot framebuffer，导致画面撕裂/闪屏。

修复（`versions/dada-port97l/MiniIOSurface.cpp.patch`）：
`MiniIOSurfaceCreateSimple()` 给默认表面加 `HakiosNoSplashZeroCopy=1`，
`surfaceCreate()` 零拷贝资格判断中要求该键为 0，默认表面不再抢占 splash 槽。

内核 v97l5（19,245,088 字节，SHA-256
0906725d20753ca7b966e0d1716aa1477e7976392b5d329e02165386c146cbbd）。

test18 上机（v97l5 + root-new6，poster 同参数，无 cpus=1/自动返回）：
  MiniIOSurface: zero-copy splash slot 0 at 0xfd500000 (13139968 bytes)
  MiniIOSurface: zero-copy splash slot 1 at 0xfe200000 (13139968 bytes)
  （slot 1 由第二个 13139968 字节显示表面占用，不再是 12828672 字节的默认表面）
  MiniIOMobileFramebuffer: 601/1201/1801/2401/3001/3601/4201/4801 frames shown
  - 全部 zero-copy，surface 1 与 surface 3 交替；ddpu: 5121 frames flipped
  (5121 zero-copy, 2 not taken within 40 ms)；panel_busy= 0 次；约 108~120 fps。

当时的交付 poster 盘（232,152,088 字节，SHA-256
a1e8d62534d46a4c1ef91ce488576c0e328e00fd1ee83bc79bd4192c7ad0fedc）：
内核 v97l5（0906725d…）+ root-new6.apfs + 897 字节 cmdline（仅刷新 epoch）。
该盘已被文末「基带 MPSS 启动健壮化（v97l6）」的交付盘取代。

未验证项：仍未做人手上滑/控制中心人工交互录屏；在人工确认前不要把本镜像
标记为 release_ready。

基带 MPSS 启动健壮化（2026-12-25，v97l6）
----------------------------------------
背景：v97l5 偶发/经常不识别 SIM、无信号；失败 boot 的内核日志停在
`boot #N MPSS READY timeout (crash="(none)")`（modem 从未创建 SMP2P item 435，
无 rmtfs/EFS/注册/SIM 日志）。2026-12-25 05:46 后连续 20+ 轮 Android→loader→poster
（含 ipa=1/ipa=0 交替 12 轮、冷机 24.6°C 到电池 40°C/cpu 83°C）全部成功、0 次超时，
偶发失败未能复现，根因未定位。

内核 v97l6（19,245,984 字节，SHA-256
42b486b936c0b95400003c581148a5c4c984d6a54bef6343b827516eeb56239b；
补丁 versions/dada-port97l/modem_mpss_ready_fix.patch，对应
bsd/dev/hakios_nx789j_modem.c）：
  1. pre-quiesce 仅在本内核仍标记对应 PAS 活跃时才轮询 -3145800；PAS 空闲时一次返回
     （每个新 boot 少等 10 秒）。
  2. 首次（attempt #0）SMP2P READY 等待由 10 秒放宽到 20 秒，避免慢启动被超时关断误杀。
  3. READY 超时后在同一个 boot 内完整 teardown 并重试，最多 2 次（不受 mpss_ssr_max=0 影响）。
  4. READY 超时时只读打印 SMP2P out(428) 的 master-kernel/ipa 值与 MSS(0x04080000)
     寄存器前 0x60 字节，供复发时定位。
  5. 加载后读回 carveout FNV-1a（pre-zero/post-load，仅日志）。

上机验证（测试盘 /private/tmp/poster-m1fix3.bin，即本 poster 盘同一内核与根盘，
cmdline 仅 epoch 不同）：5 轮（m3-1..m3-5）全部 SUCCESS——
  boot #0 PAS pre-quiesce: modem rc=-3145800(retries=0) dtb rc=-3145800(retries=0)
  MPSS READY in 586 / 585 / 605 / 601 / 678 ms
  D96h directory ready count=8 mask=0x3f；rmtfs OPEN modem_fs1/fs2；
  EFS golden fsg locked read-only post-boot；
  M3 baseband bridge -> modem_ready=1（dms/nas/uim/wds/wda/dpm/ipa_rdy 全 1）
  D96i net reg=2 cs=2 ps=2 rat=8（m3-2 rat=0 属既有轮询顺序）
  D96i sim card0=1 usim0=7 primary=7（m3-2 首轮 usim0=1 primary=-1 后由 D97i fresh read 修正）

局限：失败未复现，本次属「减少误杀 + 自动重试 + 复发诊断」的健壮化，不保证根除；
若复发，用新增 timeout diag 行继续定位。未把本镜像标记为 device_tested / release_ready / complete。

IPA 后置与 MPSS READY 超时对照（2026-12-25，v97l7）
----------------------------------------------
v97l6 上机后又复现 MPSS READY 超时：交付盘（keep=0，v97l6 内核）在 07:45（ui1）、
11:51（rec10）、12:03（rec11）三轮 `boot #0/#1/#2 MPSS READY timeout (crash="(none)")`
→ retries exhausted → `END M1`（modem 没起来，iOS 显示无服务/无注册）。对照成功轮
（m1fix5-A.log）与失败轮（rec11）首个 boot 尝试的 `mpss` 行逐行 diff：从 START M1 到
`modem (PAS 0x4): PAS_AUTH_AND_RESET rc=0 ans=0x0` 完全一致（固件 fnv 0x1d0d1fd2675e033a、
ok=44 fail=0），唯一差别在 TZ 返回后 modem 核始终不创建 SMP2P item（失败：
`D96g status=1 bytes=0 valid=0 total=0`、`D96h directory count=4 mask=0x39`；成功：
`bytes=340 valid=2 slave=1`、`count=8 mask=0x3f` → `READY in 591 ms`）。
参考同类项目 haotian-hakios（小米 15 Pro / SM8750）的 register 模式不启 IPA 即可
`SMP2P READY +745 ms → SIM READY → NAS 注册`；而我们流程在 modem PAS 之前有一段
IPA BEFORE_POWERUP（ipa_fws PAS 0xf 认证 + IPA hw_start + SMMU/GSI + 8 路 rails）。

对照实验：
  rec13（同 m1fix5 内核、cmdline `bb_ipa=0` 去掉 `bb_uim_prov`、keep=1）：
    `boot #0 MPSS READY in 594 ms`、`modem_ready=1 (+1983 ms, ... ipa_rdy=0)`、
    `D96i net round=1..3 reg=1 cs=2 ps=1 rat=12`、`sim usim0=7 primary=7`、
    `D97f exchange requests=12 done=12 errors=0`，无 END M1。
  rec14（v97l7：把整段 IPA BEFORE_POWERUP 搬到 `MPSS READY` 之后执行；保留 SSR 重试的
    `hakios_ipa_ssr_before_powerup()` 在认证前调用；`bb_ipa=1 bb_uim_prov=1 keep=1`）：
    `MPSS READY in 657 ms`（之前不再有 mpss-ipa 行）→ `mpss-ipa: HW start OK` →
    `state -> DATA_READY` → `modem_ready=1 (+1975 ms, dms=1 nas=1 uim=1 wds=1 wda=1
    dpm=1 ipa_rdy=1)` → `D96i net round=1..3 reg=1 cs=2 ps=1 rat=12`、`usim0=7 primary=7`、
    `D97h attach=3 nas_local=19 nas_route=14`、`requests=12 done=12 errors=0`，无 END M1。

内核 v97l7（19,245,944 字节，SHA-256
e54d013df67ea0d17c1a0fc2acec83e4c59e9c825d1c5dabc9f3f03209b630f9；
补丁 versions/dada-port97l/modem_mpss_ready_fix.patch，orig→当前往返校验一致，
含 v97l6 全部健壮化 + v97l7 IPA 后置 + keep=1 profile 放宽）。
交付盘 cmdline：在 v97l6 基础上仅 `mpss_keep=0` → `mpss_keep=1`。

局限（如实）：
- rec13 / rec14 各 1 轮成功、超时本身是偶发（3/16 左右），还不足以统计证明根因为 IPA 前置，
  但方向与 haotian 的既有真机证据一致（其 modem 注册链路完全不依赖前置 IPA）。
- keep=1 + IPA 后置下 UI 状态栏是否在 60 秒后持续显示信号，尚未在亮屏状态下录到证据
  （录制帧停在 80 秒锁屏：SBRendererService 79 秒 abort 后无新全屏帧）；需用户亮屏确认。
- 未把本镜像标记为 device_tested / release_ready / complete。
