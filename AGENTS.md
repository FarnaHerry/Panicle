# Paniterm AI 开发规范

> **单一事实来源（SSOT）**：所有在本仓库工作的 AI Agent 与开发者均以本文件为最高协作规范；`CLAUDE.md` 通过 `@AGENTS.md` 引用本文件，不维护第二份规则。

阅读、修改或评审代码前先读本文件，再按任务读取相关技能与记忆；任务范围变化时重新匹配，不一次性读取整个目录。

## 仓库结构地图

| 入口 | 职责 |
| --- | --- |
| [mcpp.toml](mcpp.toml)、[build.mcpp](build.mcpp) | 包声明、依赖、平台入口、`huxerui.rules` 构建图与打包规则 |
| [src/ssh/](src/ssh/) | SSH 会话、主机密钥校验与 `TerminalBackend` 传输适配（C 头文件隔离在 `.cpp`） |
| [src/session/](src/session/) | 终端标签页状态、连接配置与非 UI 会话模型 |
| [src/ui/app.cppm](src/ui/app.cppm) | HuxerUI 主窗口、`Terminal` 视图、主题、快捷键与资源接入 |
| [platform/](platform/) | Linux / Windows / macOS（及后续移动端）平台进程入口与打包资产 |
| [resources/strings/](resources/strings/) | 中英文界面文案，由 `hrc` 编译为 `app.resources` 模块 |
| [tests/](tests/) | `mcpplibs.mtest` 单元测试与无头布局/传输验证 |
| [project-memory/](project-memory/README.md) | 架构现状、设计决策与已验证坑点 |
| [.github/workflows/](.github/workflows/) | 三平台 CI（`ci.yml`）、Tag 发布（`release.yml`）与 Pages / APT / RPM 源（`pages.yml`） |

## 按任务必读

| 任务/触及范围 | 必须先读 |
| --- | --- |
| 构建、依赖、模块图、测试、打包、修改后验证或调用 `mcpp` | [paniterm-build-and-test](project-skills/paniterm-build-and-test/SKILL.md) 并先在上下文载入 `mcpp --agent-skill-doc` |
| HuxerUI 界面、状态、控件、布局、主题、文案或快捷键 | [paniterm-ui](project-skills/paniterm-ui/SKILL.md) 与官方 HuxerUI Skill |
| SSH 协议、libssh2、认证、HostKey、PTY 或 `TerminalBackend` | [paniterm-ssh-terminal](project-skills/paniterm-ssh-terminal/SKILL.md) |
| 版本升级、`docs/releases/`、打包校验与发布流水线 | [paniterm-release](project-skills/paniterm-release/SKILL.md) |
| 了解设计取舍、现状边界或排查构建/平台坑点 | [共享记忆索引](project-memory/README.md) |

## 全局底线

- 修改前检查 `git status`，保留用户已有改动；不擅自 reset、restore 或清理无关文件。未经明确授权，不提交、打标签、推送或发布。
- 延续纯 C++23 Modules 架构：`src/` 下 `.cppm` 接口与 `src/ui/` 禁止 `#include` / `#if` / `#pragma`；`libssh2` 等 C 头文件严格隔离在独立 `.cpp` 实现单元的全局模块片段内。
- 单文件行数上限：源码与测试单文件不超过 **1,000 行**；超限按职责拆分，且 Composable `.cppm` 文件名 stem 全局唯一。
- 非 Composable 文件（如 `build.mcpp`、`src/session/`、`src/ssh/`）禁止包含区分大小写的 `Use` 子串，防止 `hcg` 误扫描。
- 保持 `[build] sources = []`，由 `huxerui.rules::configure` 接管源码发现与 `hcg` / `hrc`；不手改 `target/`、`.mcpp/`、`.huxerui/` 或 `mcpp.lock`。
- 使用 `mcpp`（构建、测试、打包、依赖调整或排错）时，必须先执行 `mcpp --agent-skill-doc` 保证其在当前上下文中；涉及具体子命令、依赖包、构建决策或报错码时，按需补充 `mcpp <cmd> --agent-skill-doc`、`mcpp info <pkg> --agent-skill-doc`、`mcpp why` 与 `mcpp explain`。
- 阻塞网络 I/O 与 SSH 握手放入任务线程/协程，不阻塞 UI 线程；回调捕获状态句柄或 `weak_ptr`，不在组合期写 `State`。
- SSH 安全底线：不得为“连通”默认关闭服务器 HostKey 校验；已知主机校验失败须明确提示并交由用户确认；密钥口令与认证凭据不写入明文日志。
- 错误必须明确传播，不吞异常、不伪造成功；未在目标平台实测的功能不得宣称为已验收。
- 测试沿用 `mcpplibs.mtest`（不另写测试 `main`），严禁依赖本机用户配置或外部真实 SSH 服务器；使用本地回环或内存 `TerminalBackend` 隔离验证。

## 最低验证命令

在仓库根执行；纯文档修改只校验链接、篇幅与规范守卫，不强跑编译：

```bash
mcpp build
mcpp test
```

规范守卫（均应无异常匹配输出）：

```bash
rg -n "^#" src/ui/ src/session/*.cppm src/ssh/*.cppm src/transport/*.cppm src/cli/*.cppm
rg -n "Use" build.mcpp src/session/ src/ssh/ src/transport/ src/cli/*.cpp src/cli/cli.cppm
find src tests -type f \( -name '*.cpp' -o -name '*.cppm' -o -name '*.hpp' \) -exec sh -c 'for f; do n=$(wc -l < "$f"); [ "$n" -gt 1000 ] && echo "$f: $n"; done' _ {} +
```

## 规范维护

- 根 `AGENTS.md` 最多 **150 行、6,000 字符**（按 LF 换行统计）；`CLAUDE.md` 只保留 `@AGENTS.md` 入口。
- `project-skills/` 下每个 `SKILL.md` 最多 **100 行**（含 frontmatter 与空行）；长细节与坑点沉淀到 `project-memory/`。
- 目录、构建、依赖或发布流程变化时同步更新本文件、对应技能、记忆与 README；删除过时结论，不记录会话流水账。
