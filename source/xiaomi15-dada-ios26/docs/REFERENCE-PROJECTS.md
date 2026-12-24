# 同类处理器开源项目参考（SM8750 / HackiOS 生态）

2026-12-24 调研。目的：为 dada（小米 15，SM8750）iOS 26.6.2（23G90）移植找参考实现，
重点是蜂窝数据链路（当前卡点：CommCenter 已收到激活 IND、WDA Bind Mux 成功，但不发 WDS Start）。

## 一、项目清单

### 同 SoC（SM8750 / 骁龙 8 Elite）

| 项目 | 设备 | 状态 | 对本项目的价值 |
| --- | --- | --- | --- |
| [iola1999/hackios-redmi-k90-annibale](https://github.com/iola1999/hackios-redmi-k90-annibale) | Redmi K90（annibale） | iOS 26.6.2 进桌面；**5G SA、VoNR、短信、蜂窝双栈数据 ✅**（2026-12-20）；后续做 SSR/传感器 | 工程流程教科书（docs/plan、docs/analysis、docs/progress 三套文档 + 全过程 RCA） |
| [iola1999/hackios-xnu-kernel](https://github.com/iola1999/hackios-xnu-kernel)（分支 k90-port） | 同上（内核/用户态子模块） | **蜂窝数据真机跑通的完整内核源码** | 直接研究对象：`xnu/files/bsd/dev/annibale/`（modem/IPA/QMUX/QRTR/Sahara）+ `tools/tests/` 宿主回归 |
| [iola1999/hackios-xnu-userland](https://github.com/iola1999/hackios-xnu-userland)（分支 k90-port） | 同上 | 配套用户态 | `userland/mkjobs.py`（CommCenter 双变体选择）、`src/inject/inject_cellular.inc`（蜂窝状态注入） |
| [superboyyy/hakios-arm64e-dada](https://github.com/superboyyy/hakios-arm64e-dada) | **小米 15（dada）** | 进桌面、GPU/音频/蓝牙可用；**基带尚未开始**（README 口径，落后于本仓库） | 本仓库 base-dada 的直接上游；kernel/ 下 `xnu-12377.121.6-dada.patch` |
| [to-mid/haotian-ios26-port](https://github.com/to-mid/haotian-ios26-port) | 小米 15 Pro（haotian，SM8750） | 准备阶段文档 | 基底选型对比表、GitHub Actions macos-14 构建 arm64e 的方案、IPSW 直链 |

### 同源/同架构（HackiOS 生态）

| 项目 | 设备/SoC | 状态 | 价值 |
| --- | --- | --- | --- |
| [oosexgang/hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel) | POCO X5 Pro（redwood，SM7325） | Darwin 16.5 进桌面；蜂窝：modem 起来、SIM 绑定、看到网络，注册未完成 | 全体 HackiOS 的上游；本仓库大量 `redwood_*` 命名来源于此 |
| [GIT-LINCC/nx789j-hakios-ios26](https://github.com/GIT-LINCC/nx789j-hakios-ios26) | NX789J（高通） | **独立 WDS + IPA 数据通路已实现**；APNs 软件证书身份方案 | 本仓库 `hakios_nx789j_modem.c` 的上游；K90 文档直接引用其就绪条件（IPA DATA_READY + DPM 打开 + WDA/WDS 在线） |
| [breezeczz/unixnu-xigua](https://github.com/breezeczz/unixnu-xigua) | 一加 Ace 2 Pro（SM8550） | iOS 27 下 **CommCenter 兼容桥 + 蜂窝数据跑通**（UniXNU 生态） | 另一条架构路线：CBD `0x4f` 双卡、NAS `0x0044→0x0040` 运营商名桥接、Skywalk `pdp_ip` |
| UniXNU（unixnu.com，[QcomBaseband/QcomSdx70Baseband](https://github.com/UniXNU/QcomSdx70Baseband)） | SC7180 / SM8550 | iPadOS 17 / iOS 27 数据通路 | 适配指南（porting/baseband）对 CommCenter 协议的描述最完整：BSP 激活、0xa000/0xe00d/0xa001 运营商包、ADT 节点与 `compatible` 身份 |
| [iola1999/DroidOnDarwin](https://github.com/iola1999/DroidOnDarwin) | — | Linux/Android on Darwin | 与蜂窝无关，备查 |

已浅克隆到 `/Volumes/BB2DROID/refs/`：`hackios-xnu-kernel`（k90-port）、`nx789j-hakios-ios26`、`unixnu-xigua`。

## 二、K90（同 SoC + 同 iOS 版本）蜂窝跑通的关键经验

来源：`docs/analysis/2026-12-01-rca-p13-baseband-sahara-sbl.md`（276 KB，已存
`/private/tmp/k90-p13-baseband.md`）与 `docs/plan/2026-12-20-cellular-p13-remainder-design.md`。

1. **数据会话不走 CommCenter，走内核独立 WDS 路径**。
   内核等 MPSS NAS 注册（`reg=1`）后自己发起数据会话：不带 APN（用 modem 默认档案），
   Start 成功拿到会话句柄后再 `0x002D` 查当前网络参数；响应必须带非零 IPv4 才发布
   `DATA_CONNECTED` 并调 `annibale_ipa_configure_v4`。`bb=1` 桥模式下 WDS 反而交给
   CommCenter、独立路径停用——而 CommCenter 接管在他们那边也长期未通（AppleIPAppender
   的 selector 4/6/9/20 全部 unsupported，ApplePDPHelper 需要传输配置实现）。
   **对本项目的启示：不要再等 CommCenter 发 `0x0020`，激活判定（isActivated/
   mobileactivationd）不是数据会话的前置条件。**

2. **WDS Start 报错误 70（INVALID_OPERATION）的完整解法**（他们踩过的坑）：
   - 必须先 `0x00AF` Bind Subscription（主订阅）→ WDA `0x00A2` Bind Mux Data Port
     （用真实端点 + MUX ID）→ DPM（`0x2F`）Open Port 成功，再发 `0x0020`；
   - Start 请求 TLV 编码：IP Family=`0x19`、Technology Preference=`0x30`、
     3GPP Profile Index=`0x31`、Call Type=`0x35`，各 1 字节；`0x10` 是应答里的首选 DNS；
     成功应答 `0x01` 是 32 位会话句柄。旧实现把技术偏好写成 4 字节、mux 反推档案都会失败；
   - 桥内同一客户端首次 Bind/Start 失败后进入本地 `wds_failed` 粘滞态，后续请求根本
     不出桥（本地直接回 `0x46`）——统计失败时要区分本地拒绝和基带拒绝；
   - 档案用 `0x27` 创建 / `0x28` 修改 / `0x2A` 列表查询，结果要看返回索引 + 完整列表。

3. **IPA v5.5 数据面 bring-up 顺序**（K90 与 NX789J 一致，本仓库 `hakios_ipa_v55.c`
   就是同源代码）：
   互连投票（7 个 BCM：SN3/SN0/SH0/SH1/MC0/ACV/CN0）→ IP0 时钟（RPMh DRV2，120 MHz）
   → SMMU AP SID `0x4a0` 映射 → GSI 事件环 → 端点配置（IPA_HW_v5_5，偏移 base
   `0x1000` stride `0x80`）→ IPA-QMI（服务 `0x31`，`INIT_MODEM_DRIVER 0x0021` →
   `MASTER_DRIVER_INIT_COMPLETE`）→ DPM Open Port。
   K90 的 IPA 表：AP 发送 `APPS_WAN_PROD` ep2/ch11、接收 `APPS_WAN_CONS` ep24/ch1、
   聚合接收 ep23/ch4，寄存器 `0x03e00000 + 0x140000`，GSI `0x03e04000`——dada 应近似。

4. **设置里的「蜂窝网络」入口**：MobileGestalt `cellular-data` 能力最终查设备树
   `/baseband` 节点；内核在 launchd 启动前发布该节点即可（本仓库 `dada_cc=1` 已做）。
   SIM PIN 界面走 CoreTelephony `getSIMStatus:`，与激活状态无关。

5. **调试手段**：CommCenter/用户态日志用 `OS_ACTIVITY_DT_MODE` 环境变量打到
   console（会丢行，作旁证）；内核侧全部用 `say()` 计数器 + 宿主回放测试
   （`tools/tests/test-annibale-*.py`，C11/C++17 ASan/UBSan 跑在宿主机上）。

## 三、对本项目当前卡点的直接结论

本仓库 V97i/V97k 内核**已经包含** NX789J 的独立数据通路（`bsd/dev/hakios_nx789j_modem.c`
16079 行 + `bsd/dev/hakios_ipa_v55.c`，均随 `current/v97i-from-base.patch` 编入）：

- `mpss_m4_smoke_step()` 状态机：WAIT_IPA（IPA DATA_READY + DPM open + WDA/WDS 在线）
  → WAIT_NET（注册/PS 附着）→ WDA_GET → Bind → Start → UP（PDP v4/v6 同步）；
- 触发方式：`sysctl hw.nx789j_ipa_smoke=1`，状态读 `hw.nx789j_ipa_smoke_status`；
  **没有任何 boot-arg 自动触发**——V97k 六轮真机日志从未出现
  `mpss-ipa: smoke START requested`，说明从未被触发过；
- V97k 日志里 `dms=1 nas=1 uim=1 wds=1 wda=1 dpm=1 ipa_rdy=1`、`D96i net reg=1 cs=1
  ps=1`——smoke 的两个前置条件（IPA DATA_READY、注册+附着）在 04:00 前后均已满足，
  一旦触发就会直接走完整拨号链。

下一步（优先级）：
1. **触发 smoke**：改 `net_test` 加 `-smoke` 参数（`sysctlbyname("hw.nx789j_ipa_smoke")`）
   由 netdiag LaunchDaemon 开机自动执行；或用 patch97k 在内核里加 boot-arg `ipa_smoke=1`。
   重打包 ramdisk 后复测，观察 `mpss-ipa: smoke ...` 全链路日志与 `pdp_ip0`。
2. 对照 K90 坑清单核对 smoke 的 WDS TLV 编码与本仓库实现（`mpss_m4_wds_encode_bind_mux`
   等），先在宿主跑 `tools/tests/` 同类回归（K90 的 test-annibale-modem-wds.py 可直接借用）。
3. 若 smoke 通了，数据面成立；CommCenter 显示层（运营商名、信号格）再参考 K90 的
   `inject_cellular.inc` 与 UniXNU 的 NAS `0x0044→0x0040` 桥接做状态注入。

## 四、其他可参考资产

- K90 全套 RCA 文档（基带 Sahara/SBL、APNs、传感器、休眠等）：
  `hackios-redmi-k90-annibale` → `docs/analysis/`（约 180 篇，按日期索引）。
- UniXNU 适配指南（中文）：`unixnu.com/zh/porting/baseband` —— CommCenter 协议细节
  （BSP 激活 TLV `0x42/0x43` 要求 BCD 阅读序、运营商包 PRI/GRI 分段应答、
  VINYL Tape 请求、ABM 每通道 1024 帧缓冲）。
- IPSW（iPhone 17 / iPhone18,3 / V57AP / 23G90）直链见 haotian 准备清单。
- 构建参考：K90 用 macOS runner 构建 arm64e（本仓库已用 Linux VM 打通，见
  `docs/XNU-LINUX-BUILD.md`）。
