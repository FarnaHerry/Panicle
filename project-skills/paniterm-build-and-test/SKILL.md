---
name: paniterm-build-and-test
description: 修改 Paniterm 构建配置、mcpp 依赖、模块图、平台入口、单元测试，或执行改动后最小验证时使用。
---

# 构建、依赖与验证

命令在仓库根执行；首次使用 `mcpp` 前先执行 `mcpp --agent-skill-doc` 载入工具契约，再读 [mcpp.toml](../../mcpp.toml) 与 [build.mcpp](../../build.mcpp)，不切换用户默认工具链；排错或查子命令时配合 `mcpp <cmd> --agent-skill-doc`、`mcpp why` 与 `mcpp explain`。

## 构建边界

- 保持 `[build] sources = []`，由 `huxerui.rules::configure({ .resources = "resources" })` 接管源码扫描、`hcg` 转换与 `hrc` 资源编译。
- 不将原始 `src/` 与 `.huxerui/generated/` 重复加入编译；不手改 `target/`、`.mcpp/`、`.huxerui/` 或 `mcpp.lock`。
- Linux 下 [mcpp.toml](../../mcpp.toml) 的 `xim:glib` / `xim:fontconfig` workspace 声明与 [build.mcpp](../../build.mcpp) 的 `link_linux_xpkg_closure()` 必须同步维护，确保链接库与运行时 rpath 一致。
- 因为 `huxerui.terminal` 传递依赖未打补丁的 `huxerui.huxerui = "0.5.5"`，根 `mcpp.toml` 不可单独为 `huxerui.huxerui` 挂载 `patches`，否则触发双变体图冲突。
- 增删 `.cppm` 模块导入后若遇到 P1689 模块图分歧报错，仅针对性执行 `mcpp clean` 后重建，不清理全局 `~/.mcpp` 缓存。

## 最小验证选择

| 改动范围 | 执行命令 |
| --- | --- |
| 纯文档 / 技能 / 记忆 | 校验相对链接、`AGENTS.md` 行数/字符数、`SKILL.md` 行数 |
| SSH 传输 / 会话模型 | `mcpp build && mcpp test ssh && mcpp test workspace` |
| UI 界面 / 文案 / 样式 | `mcpp build && mcpp test` 并核对 `hcg` / `Use` 守卫；交互改动需实窗启动 `mcpp run` 验证 |
| 依赖 / `build.mcpp` / 平台入口 | `mcpp build && mcpp test` 及 `mcpp run --print-launch --message-format json` |

- `tests/` 使用 `mcpplibs.mtest` 的 `UTest`，不写独立 `main()`。
- 规范守卫：
  - `rg -n "^#" src/ui/ src/session/*.cppm src/ssh/*.cppm src/transport/*.cppm src/cli/*.cppm`
  - `rg -n "Use" build.mcpp src/session/ src/ssh/ src/transport/ src/cli/*.cpp src/cli/cli.cppm`
  - 检查 `src/`、`tests/` 单文件均 ≤ 1,000 行。
