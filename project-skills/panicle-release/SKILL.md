---
name: panicle-release
description: 准备 Panicle 版本发布、更新版本号、编写双语发版说明，或修改 .github/workflows/ci.yml 与 release.yml 时使用。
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

- [.github/workflows/ci.yml](../../.github/workflows/ci.yml)：对 `main` 的 push / PR 执行 `actionlint` 工作流语法校验，并调用三平台桌面矩阵（`linux-x86_64`、`windows-x86_64`、`macos-arm64`）完成编译、`mcpp test`、资源与便携包校验。
- [.github/workflows/release.yml](../../.github/workflows/release.yml)：仅由 `v*` Tag 触发，首先校验 Tag 与 `mcpp.toml` 版本严格一致，再构建三平台发布归档，生成 `SHA256SUMS`，并优先使用 `docs/releases/vX.Y.Z.md` 创建草稿 Release，确认全部资产齐全后转公开。
- 禁止覆盖或强推已公开的 Git Tag；需要修复时递增新版本（如 `v0.1.1`）。
- 未在对应平台真实执行签名（macOS 公证 / Windows 代码签名）的产物，必须在 Release 说明中明确标注未签名状态与安装提示。
