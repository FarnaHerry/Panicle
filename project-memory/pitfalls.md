# Paniterm 已知坑点与生态备忘

来源于对 `Lychee`、`Hxlings`、`Irasio` 及 `Lib-Terminal` 的实测经验记录；随本仓库实际验证持续修订。

## 1. Linux 下 `glib` / `fontconfig` 链接库与运行时加载库不一致
- **原因**：`huxerui.huxerui` 链接 `xim` 中的 `glib` / `fontconfig` 时默认未注入 rpath，可能导致链接 `2.88.3` 而在运行时解析到宿主其他版本，被 `mcpp` 运行时闭包校验拒绝。
- **处理**：在 [mcpp.toml](../mcpp.toml) 的 Linux workspace 显式声明 `xim:glib` 与 `xim:fontconfig`，并在 [build.mcpp](../build.mcpp) 通过 `link_linux_xpkg_closure()` 追加 `-L` 与 `-Wl,-rpath`。

## 2. `huxerui.huxerui` 补丁变体冲突与 macOS `mcpp test`
- **原因**：`mcpp` 要求同一构建图中指向同一依赖的所有边必须拥有相同的 `patches`，故根 `mcpp.toml` 不能单边挂载补丁。此外在 macOS 上，`huxerui.rules@0.5.5` 会无条件读取 `graph.json` 中的 `paniterm` app 目标并生成 `${mcpp.target_file:paniterm}` bundle 边，但 `mcpp test` 激活的目标集合仅包含测试目标，从而触发 `unknown target(s): paniterm`。
- **处理**：在 [build.mcpp](../build.mcpp) 中识别 macOS 测试构建（`MCPP_DEP_MCPPLIBS_MTEST_DIR` 非空），临时将测试用 `graph-test.json` 副本中的根包 `targets` 置空后再调用 `configure()`，保留 `hcg`/`hrc` 同时跳过缺失的 app bundle 步骤；`mcpp build` 与打包流程不受影响。

## 3. Linux 下 `compat.libssh2` 静态 `zlib` 与运行时 `libz.so.1` 符号重叠
- **现象**：若启用 `compat.libssh2` 默认 `zlib` 特性，静态 `compat.zlib@1.3.2` 会与 Linux GTK4 运行时加载的 `libz.so.1` 产生 10 个符号重叠告警。
- **处理**：已在 [mcpp.toml](../mcpp.toml) 中对 `compat.libssh2` 设置 `default-features = false`（SSH 默认使用无压缩协商），消除链接符号重叠告警。

## 4. HuxerUI `hcg` 对 `Use` 子串的扫描约束
- **原因**：HuxerUI 代码生成器对源码中出现 `Use` 子串的单元会执行 Composable 转换检查；若普通模块实现单元（`.cpp`）触发 `hcg`，`huxerui.rules` 不会将所属模块接口回写到该单元的 `imports`，导致编译失败。
- **处理**：在非 Composable 单元（`build.mcpp`、`src/session/`、`src/ssh/`、`src/transport/`、`src/cli/*.cpp`、`src/cli/cli.cppm`）中禁止出现区分大小写的 `Use` 子串（含注释与标识符）；需调用 `UseApplicationTaskScope()` 的 CLI 协程调度器隔离在独立接口单元 `src/cli/cli_task_runner.cppm`，并用 `AGENTS.md` 中的 `rg` 守卫持续检查。

## 5. `nlohmann.json` 在 C++23 模块下的结构化绑定限制
- **原因**：`import nlohmann.json;` 下对 `obj.items()` 使用 `for (const auto& [k, v] : obj.items())` 会触发 `get` 重载查找失败。
- **处理**：统一改用 `item.key()` 与 `item.value()`，并将 `nlohmann.json` 限制在实现单元内使用。

## 6. `huxerui.terminal` 模块生成开关说明
- **事实**：上游 `Lib-Terminal 0.1.0` 因头文件中的数字分隔符 `10'000` 触发 `strip_noncode()` 解析问题，已在包内设置 `cpp_modules_gen = false` 并手写 `modules/terminal.cppm` 导出全部 25 个公开实体。本仓库直接 `import huxerui.terminal;` 即可使用。

## 7. `compat.libssh2`（`compat.mbedtls` 后端）密钥算法支持边界
- **事实**：`compat.libssh2@1.11.1` 内置 `mbedtls` 加密后端编译期配置为 `LIBSSH2_RSA = 1`、`LIBSSH2_ECDSA = 1`、`LIBSSH2_ED25519 = 0`。
- **处理**：应用内密钥生成器生成 PEM `ECDSA P-256`（`ecdsa-sha2-nistp256`）密钥对与 OpenSSH `.pub` 文件，并提示用户使用 PEM 格式 RSA/ECDSA 私钥进行客户端认证。

## 8. Clang 23.1.6 模块下避免重复具象化跨 BMI 公共模板成员
- **现象**：当存在导入关系的两个模块同时具象化 `State<TextEditingValue>`（默认 `TextEditingValue::operator==`）或共享接口导出 `std::vector<std::uint64_t>` 等与测试框架重叠的模板特化时，Clang 23.1.6 在 LLVM IR 阶段可能触发 `ASTContext::mergeExtParameterInfo` 崩溃。
- **处理**：UI 面板模块之间保持平行解耦，通过根组件（`app.cppm`）回调打开弹窗（如 `on_open_keys`）；若子模块已导入具象化 `State<TextEditingValue>` 的模块，将其输入状态收敛在表单结构体字段内，跨模块数据集合优先使用具名业务结构体（如 `RemovedTabEntry`）而非裸整数 `vector`。

## 9. CI 打包 `libgtk-4.so.1`（4.16.13）在 KWin Wayland `zwp_linux_dmabuf_v1` v6 下段错误与 32 位 GIO 模块误加载
- **现象**：Linux `.rpm`/`.deb` 安装后在 KDE Wayland 下启动立即于 `gdk_wayland_display_query_registry+0x23c`（`dmabuf_feedback_tranche_done`）空指针解引用崩溃（`SIGSEGV at 0x8`），且加载 `/usr/lib/gio/modules/libdconfsettings.so` 报 `wrong ELF class: ELFCLASS32`。原因是 CI 工具链打包的 `libgtk-4.so.1` 绑定了 `zwp_linux_dmabuf_v1` v6，而 v6 协议废弃 `main_device` 后 KWin 未再下发该事件，导致 GTK 4.16.13 未初始化反馈状态。
- **处理**：
  - 在 [platform/linux/main.cpp](../platform/linux/main.cpp) 的 GUI 启动路径中调用 `g_set_prgname("paniterm")`（对齐桌面 `app_id`/`WM_CLASS` 图标），并通过 `HasBundledGtk()` 检测到邻近 `../lib/libgtk-4.so.1` 存在（即 `self-contained` 便携模式）且 `GDK_BACKEND` 未显式指定、`DISPLAY` 存在时默认设置 `GDK_BACKEND=x11,wayland`（规避捆绑 `libgtk-4.so.1` 崩溃，而 `--mode system` 使用宿主机系统 GTK4 时保留原生 Wayland），同时将未设置的 `GIO_MODULE_DIR` 指向首个存在的 64 位目录（`/usr/lib/x86_64-linux-gnu/gio/modules` 或 `/usr/lib64/gio/modules`）。
  - 在 [package_desktop.py](../.github/scripts/package_desktop.py) 的 `linux_runtime()` 对 `self-contained` 便携包捆绑的 `lib/**/*.so*` 执行 `strip --strip-debug` 剥离约 `34.82 MiB` DWARF 调试段并在 `refresh_metadata()` 自动重算 `mcpp-package.json` 校验和；而 [package_linux.py](../.github/scripts/package_linux.py) 构建的 `.deb`/`.rpm` 已采用 `mcpp --mode system` 并在 [build.mcpp](../build.mcpp) 声明宿主机包依赖（注：当前 `mcpp` 仍绑定 `xim-x-glibc 2.44`，故 `--mode system` 原生 `.deb`/`.rpm` 现阶段需宿主具备 `glibc >= 2.43` 与 `gtk4 >= 4.14`，后续待 `HuxerUI` 支持 `--sysroot path:/` 后向下兼容老发行版）。

## 10. `Lib-DeviceIO` 上游编译宏与串口能力边界
- **现象**：上游 `HuxerUI/Lib-DeviceIO` 存在三处跨平台编译问题：(1) `build.mcpp` 在 Windows 下向 Clang 传递 MSVC 风格 `/DDEVICEIO_USB_BACKEND` 导致扫描依赖失败；(2) `src/usb_transport.cpp` 包含 `<libusb.h>` 前未定义 `NOMINMAX`，导致 Windows 下 `std::min` / `std::max` 被 `<windows.h>` 宏展开报错；(3) `third_party/libusb/config.h` 在非 Android Linux 分支遗漏 `#define HAVE_CLOCK_GETTIME 1` 导致链接缺符号。此外，`Lib-DeviceIO` 仅提供 `EnumerateAsync()` + `OpenAsync(SerialPortId, SerialSettings)`，仅枚举硬件串口（不支持 `/dev/pts/*` 等伪终端路径直连），且 `SerialSettings` 不支持 `1.5` 停止位与软/硬流控。
- **处理**：由于 `Lib-DeviceIO` 在本项目中为单边依赖（无双变体冲突），通过 [mcpp.toml](../mcpp.toml) 挂载 [lib-deviceio.patch](../patches/lib-deviceio.patch) 统一修正为 `-DDEVICEIO_USB_BACKEND`、补充 `NOMINMAX` 并补齐 `HAVE_CLOCK_GETTIME`；因仓库 `.gitattributes` 约定 `*.patch text eol=lf`，[desktop.yml](../.github/workflows/desktop.yml) 在 Windows 下克隆依赖前先执行 `git config --global core.autocrlf false`，防止 CRLF 导致 `mcpp` 补丁行尾不匹配；串口 UI 移除 `1.5` 停止位与流控选项并在 `ValidateSerialConfig` 中显式拒绝不支持参数。
