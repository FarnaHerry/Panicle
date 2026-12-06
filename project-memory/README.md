# Paniterm 项目共享记忆

这里保存跨会话可复用的项目事实，不是任务日志。
规范入口是 [AGENTS.md](../AGENTS.md)，操作流程按其索引读取 `project-skills/`。

| 文件 | 内容 | 何时读取 |
| --- | --- | --- |
| [architecture.md](architecture.md) | 当前能力、模块职责分工、构建边界与测试范围 | 开始改 SSH、会话模型、UI 或平台配置前 |
| [decisions.md](decisions.md) | 命名渊源（Paniterm）、已落地的核心技术选型与架构取舍 | 了解品牌背景或计划替换后端、模块结构、打包路径前 |
| [pitfalls.md](pitfalls.md) | mcpp、HuxerUI、Lib-Terminal 与 libssh2 的已验证坑点 | 排查构建、模块图、链接闭包或渲染异常时 |

## 维护原则

- 仅记录由当前源码、包定义或实际命令观测支撑的结论；推测须显式标明。
- 版本和能力变化时直接更新对应条目，删除过时结论，不保留会话流水账或个人绝对路径。
