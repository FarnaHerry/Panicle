---
name: paniterm-ui
description: 修改或评审 Paniterm 的 HuxerUI 界面、标签页、终端视图样式、主题、中英文文案、焦点或快捷键时使用。
---

# UI、终端视图与 HuxerUI 约定

修改 UI 或任务作用域前，先定位当前缓存中 HuxerUI 官方文档并按需查阅：

```bash
find ~/.mcpp/xpkgs/huxerui-x-huxerui -path '*/skills/huxerui-app-development/SKILL.md'
```

重点参考 `cpp-modules-and-mcpp.md`、`fundamentals.md`（`Lifecycle and tasks`）与 `dsl-style.md`。

## 组合与状态边界

- `src/ui/` 保持 100% 纯 C++23 Modules（`import std; import huxerui; import huxerui.terminal; import app.resources;`），禁止 `#include` / `#if` / `#pragma`。
- 调用 `UseState`、`UseTheme`、`UseTaskScope`、`UseApplicationTaskScope`、`UseViewHandle` 或 `Lifecycle` 的视图函数必须标注 `[[huxerui::composable]]`；文件 stem 保持全局唯一。
- `Application` 注册必须包含 `huxerui::terminal::Install` 到 `.application_hooks`，否则 `Terminal()` 视图缺少终端运行时支持。
- 每个 `TerminalSession` 同一时刻最多挂载一个交互式 `Terminal(session)` 视图，使用稳定 `.Key(tab.id)`，标签切换或移除不销毁后台会话，关闭标签时显式 `CloseAsync()`。
- 组合期只读 `State` 与声明视图；修改状态放进事件回调或异步任务完成回调中。

## 文案、主题与可访问性

- 界面文案统一通过 `app::strings::*` 引用，源文件为 [default.properties](../../resources/strings/default.properties) 与 [zh.properties](../../resources/strings/zh.properties)；新增键须中英同步并核对占位符。
- 终端字体默认 `Font::Monospace()`，前景色/背景色优先跟随 `UseTheme()`，仅在用户显式配置配色方案时覆写 `TerminalStyle`。
- 切换标签或点击工具栏按钮后注意归还终端 `ViewHandle` 焦点，保持快捷键（复制/粘贴/中断/标签切换）可用。
