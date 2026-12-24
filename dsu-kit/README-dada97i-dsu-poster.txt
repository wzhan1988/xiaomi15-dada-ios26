dada97i-dsu-poster.bin 说明
==========================

2026-12-23。在 dsu-kit/dada97i-dsu-varfix.bin 基础上加入主屏壁纸修复与
分辨率修正的 V97i DSU 测试镜像。按根 .gitignore 约定，*.bin 不入库，
本文件与 SHA256-dada97i-dsu-poster.txt 留作记录。

2026-12-24 更新：修正默认时区与时钟（见文末「时区与时间」）。

文件信息
--------
  文件名   dsu-kit/dada97i-dsu-poster.bin
  大小     99,047,336 字节
  SHA-256  28db6cd8de19a6744d7fa11c5c2c9b84a9cd3e4df58130113cab77bed03712f7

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
