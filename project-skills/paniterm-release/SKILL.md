---
name: paniterm-release
description: 准备 Paniterm 版本发布、更新版本号、编写双语发版说明，或修改 .github/workflows/ci.yml 与 release.yml 时使用。
---

# 发版与 CI/Release 流程

本技能约束发版准备与流水线维护；**提交、打 Tag、推送与发布必须获得用户明确授权**，读取本技能不代表发布授权。

## 版本与发版说明同步

1. 检查 `git status` 确保工作区干净；确认目标版本遵循语义化版本 `X.Y.Z`（或 `X.Y.Z-prerelease`）。
2. 在同一提交中同步更新：
   - [mcpp.toml](../../mcpp.toml) 的 `[package] version`
   - `docs/releases/vX.Y.Z.md`（必须包含 `## 中文` 与 `## English` 双语分节，如实记录变更与已知边界）
   - 若打包或安装方式有变化，同步更新 `README.md` 与 `README.en.md`。
3. 本地执行构建与测试门禁：`mcpp build && mcpp test`。

## CI 与 Tag 发布流水线

- [.github/workflows/ci.yml](../../.github/workflows/ci.yml)：对 `main` 的 push / PR 执行 `actionlint` 校验、Python 打包边界单测，并调用三平台桌面矩阵（含 Linux `.deb` / `.rpm` 构建与载荷校验）。
- [.github/workflows/release.yml](../../.github/workflows/release.yml)：仅由 `v*` Tag 触发，校验 Tag 与 `mcpp.toml` 版本一致，收集 7 项桌面产物与 `SHA256SUMS`，先草稿后公开，稳定版自动触发 [pages.yml](../../.github/workflows/pages.yml)。
- [.github/workflows/pages.yml](../../.github/workflows/pages.yml)：校验专用 GPG 密钥与 `website/paniterm.asc` 一致后，生成下载站与签名 APT（`apt/`）和 RPM（`rpm/`）源并部署到 GitHub Pages。
- 禁止覆盖或强推已公开的 Git Tag；不得为重跑生成新的发行签名身份，私钥仅保存在 Actions Secrets（`REPOSITORY_GPG_PRIVATE_KEY` / `REPOSITORY_GPG_PASSPHRASE`）。
