# AGENTS.md — 仓库协作规范

本仓库是小米 15（dada / SM8750）移植 iOS 26.6.2（23G90）的 V97i 源码与交接资料。
任何在本仓库中工作的 AI 代理或开发者都必须遵守以下规则。

## 强制规则：每次修改都必须提交 commit

**每一次对仓库文件的新增、修改或删除，都必须在同一轮工作中立即执行 `git add` 与 `git commit`，不得留下未提交的改动。**

具体要求：

1. 完成一处（或一组逻辑相关的）修改后，立即提交，不要把改动积累到下一轮或等用户再次要求。
2. 提交前检查 `git status --short`，确认本次改动范围；提交后再次确认工作区干净（无未提交改动）。
3. 提交信息用简洁中文说明「改了什么」以及必要的原因，例如：
   - `修复基带槽位映射解析`
   - `新增离线检查脚本`
4. 禁止使用 `--no-verify` 跳过钩子；禁止 `git reset --hard`、`git push --force` 等破坏性操作，除非用户明确要求。
5. 创建或修改的文件本身（包括本规范文件）也属于修改，同样必须提交。
6. 只有用户明确要求「不要提交」时才可以例外，并需在回复中说明。

标准提交流程：

```sh
git status --short
git add -A
git commit -m "简明描述本次改动"
git status --short   # 应为空
```

## 仓库注意事项

- `source/xiaomi15-dada-ios26/` 下的 `sources.json`、`daily-files.json`、`verified97i.json` 等包含精确字节的 SHA-256 校验基准。根 `.gitattributes` 已设置 `* -text`，请勿改为自动换行转换，以免破坏散列校验。
- `dsu-kit/` 中的大型系统镜像分卷（约 10 GB）与二进制产物不入库，规则见根 `.gitignore`；需要时从原始交接 zip 提取。
- `.workbuddy/` 保存项目相关数据，不得删除，也不提交到 Git。
- 版本报告与 `status.json` 记录真机验证与未验证项；修改源码后如未上机复测，不要将 `device_tested`、`release_ready`、`complete` 等状态标记为 `true`。
