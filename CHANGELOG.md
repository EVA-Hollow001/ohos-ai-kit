# Changelog

## v1.0.0 (2026-12-31) — 初始正式版

`ohos-ai-kit` 首个正式发行版本，采用浅色 / 深色双模一体化内嵌工作面（`#F1F1F3` / `#0F0F11`），提供 100% 原创的 HarmonyOS 7（`aarch64`）底层兼容层、跨沙箱二进制帧桥接套件、三端本地界面与三语言零依赖 SDK。

### 三端本地界面
- **平板本地 Web 界面（`ohos-ui-server` + `webui/index.html`）**：
  - 一体化外壳 + 单一内嵌工作面、顶栏居中 `Ctrl+K` 指令条、左侧组件分组过滤与右侧属性检查器（身份头、核心参数、20 柱延迟读数、ELF 摘要与白名单快捷命令），底部停靠控制台支持 `bridge.log`、`ui-server.log`、`终端输出`、`原始 JSON` 切换及单行 `$` 命令直执；
  - `fork()` 并发架构（上限 `16` + `503` 限流 + `SIGCHLD` 防竞态），回环 `Host` / `Origin` 校验，fail-closed 必填令牌（无硬编码回退），常量时间 `X-OHOS-UI-Token` 鉴权，新增 `POST /api/bridge/restart` 与实时 `tool_sizes` / `ui_workers` 字段，支持引号参数解析 `parseArgs()`，脱敏日志查看器（支持 UTF-8/残缺首行保护及 `?token=`/`&token=` 脱敏），JSON UTF-16 代理对（Emoji）解码与 `/proc/<pid>/cmdline` 防 PID 复用；
  - 自动 5s 轮询、ELF `PT_LOAD` 分段条（仅真实异常配淡色提示）与自适应 SVG 流程图。
- **Windows 桌面 Studio（`desktop/` → `dist/win/OhosAiKitStudio.exe`）**：
  - 统一外壳与内嵌产物表，内置 6 尺寸应用图标、`PerMonitorV2` 高 DPI 清单与版本元数据（`1.0.0.0`，C# 5 `/warn:4 /warnaserror` 零警告）；
  - 自动跨盘探测 DevEco SDK（含 `DevEco Studio` 根目录）与工具链，跟随系统深浅色，支持 Win11 半屏贴靠响应式；
  - 点击产物行实时联动右侧检查器（完整 64 位分段 SHA-256 与复制按钮、编译参数、源码映射）；白名单推送 + 自定义 `hdc fport` USB 端口转发与动态端口直开平板 Web 界面；协议联调页同步 20 柱 RTT 读数与 36 项测试列表；
  - `CultureInfo.InvariantCulture` 免疫逗号小数区域 JSON 损坏、`localhost` IPv4 快速连接、PowerShell `-EncodedCommand`、`taskkill /T /F` 超时进程树回收、Zip Bomb 有界解压扫描（8 MiB/项、64 MiB 总预算）与 256 MB 拖放 SHA-256 校验。
- **鸿蒙原生 ArkTS App（`app-harmony/`）**：
  - `com.ohosaikit.toolbox`（仅申请 `INTERNET` 与 `GET_NETWORK_INFO` 两个普通权限，零受限 ACL），`512×512` 图标 + 浅/深双启动背景（`#F1F1F3` / `#0F0F11`）；
  - 20 柱中性延迟 `Canvas` 读数（含「清空」），一多三断点自适应（`sm`/`md`/`lg`），动态避让区监听，`ApplicationContext.setColorMode` 全设备主题联动（**0 `ArkTS:WARN`**），`128 KB` 终端输出截断、「保存并探测」、`SIGTERM` 中断与弹性 Web 工具台。

### 原生 CLI 核心套件与三语言 SDK
- **6 个 `clang -O2 -Wall -Wextra` 零警告自签 AArch64 产物**：
  - `ohos-cli-bridge`（`protocol: 1`，fail-closed 必填令牌，`chdir` 失败返回 `125`，`O_NONBLOCK` STDIN 缓冲防双向管道死锁，断连 3s `SIGTERM→SIGKILL` 升级，信号白名单，15s 写超时，32 并发上限）；
  - `ohos-cli-client`（`localhost` 映射、5s 非阻塞连接超时、TTY 立即发送 `STDIN_EOF`、严格参数漏值校验）；
  - `libohos_sigsys.so`（`-fno-builtin` 零外部 libc 符号，流式读 `/proc/self/environ`，完整清零 glibc AArch64 128 字节 `sigset_t`）；
  - `ohos-elf-audit`（`--dir` 递归扫描跳过软链、溢出守卫、`st_size < 0` 防护、`--json` JSONL）；
  - `probe_mmap`（通用 5 项内核 `mmap`/`mprotect` 兼容性探测）；
  - `ohos-ui-server`（单二进制内嵌离线双主题 Web 界面）。
- **三语言零依赖 SDK**：`sdk/arkts/OhosBridgeClient.ets`（offset 零冗余解帧 + 120ms 延时关 socket）、`sdk/node/ohos-bridge.mjs`（`StringDecoder` 跨帧 UTF-8）、`sdk/python/ohos_bridge.py`，统一端口校验（`1..65535`）与 `localhost` IPv4 快速回环。
- **8 个纯 LF POSIX 运维脚本**（含 `install-hishell.sh --write-profile`、`uninstall-hishell.sh`、`check-env.sh --report`、`ohos-run.sh --selftest/--jitless`、`ohos-ui.sh`、`xdg-open-tty.sh`；`start`/`stop`/`ohos-ui` 均校验 `/proc/<pid>/cmdline` 防 PID 复用，并采用 UUID/`/dev/urandom` 原子写入 600 Token）。

### 自动化验证与 CI
- **36/36 自动化协议与运行时测试全绿**：Python SDK（11 项）+ Node.js SDK（12 项）+ Windows Studio C# 反射实测（13 项，涵盖分片 TCP、3 字节跨帧中文/Emoji、非美区 `de-DE` JSON、`ReadStreamBounded`、Unicode 转义与 PowerShell Base64 往返）。
- **原生 C 后端端到端测试（`tests/test_native_c_e2e.py`）+ GitHub Actions CI（`.github/workflows/ci.yml`）**：Linux 侧以 `clang -O2 -Wall -Wextra -Werror` 编译全部 C 源码并验证 fail-closed 令牌、`chdir=125`、`256 KB` 双向管道防死锁、断连进程组清理、Web UI `Origin`/`Host`/`tool_sizes`/`restart` 与合成 ARM64 ELF64 体检；Windows 侧自动构建 Studio 并运行 36 项测试。
