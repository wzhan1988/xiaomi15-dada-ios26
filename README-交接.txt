小米 15 / V97i DSU 调试交接包
打包日期：2026-12-17

内容
- source/xiaomi15-dada-ios26/ 完整源码仓库快照，含项目内成功验证记录、构建说明、离线检查和 DSU 启动工具。未包含 Git 内部历史目录。
- dsu-kit/dada97i-dsu.bin DSU 启动镜像。
- dsu-kit/dada97i-daily.bin、dada97i-daily.apfs、dada92-usb.img 及 dada-eight-core-loader-usb.img 等现有启动与验证产物。
- dsu-kit/dsu-system-template-23G90.gz.part01 至 part19 是完整 23G90 DSU 系统模板的分卷，全部分卷都要保留。
- dsu-kit/SHA256SUMS-v97i-dsu.txt、parts.json 和其他 SHA256 文件用于校验。

Windows 合并系统分卷
在 dsu-kit 目录运行：
  copy /b dsu-system-template-23G90.gz.part* dsu-system-template-23G90.gz
合并后的压缩包 SHA-256：760681aa544b8e5bf7a3594972ef8f76ec5f44a1d7cbac40ee392972c441ce06

源码入口见 source/xiaomi15-dada-ios26/current/README.md。项目报告和版本索引记录各项验证结果及未验证部分。DSU 启动包和系统模板是已构建产物。仓库说明了从干净环境全量构建仍依赖 Apple 固件、SDK 和交叉编译工具链。
