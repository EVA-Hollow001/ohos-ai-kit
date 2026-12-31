# 常见问题（FAQ · v1.0.0）

### 1. 使用 `ohos-ai-kit` 需要 root 或解锁 Bootloader 吗？
不需要。所有组件均运行在普通用户态终端 `~/.local/bin/` 与 `~/.local/lib/` 下，不修改系统分区。

### 2. 工具箱里包含任何 AI 账号、API 额度或第三方闭源安装包吗？
**完全不包含**。只包含 100% 原创的 C 工具源码、预编译自签产物、三端 GUI 源码、三语言 SDK 与辅助脚本。外部 CLI 工具需由用户从官方渠道自行获取并登录。

### 3. `v1.0.0` 初版包含哪些核心能力与三端界面？
- **6 个零警告自签 AArch64 原生产物**：`ohos-cli-bridge`（并发回环守护进程）、`ohos-cli-client`（纯 C 客户端）、`libohos_sigsys.so`（`-nostdlib` 零外部 libc 符号 SIGSYS 拦截库）、`ohos-elf-audit`（`--dir` 递归兼容性体检）、`probe_mmap`（通用 5 项内核探测）、`ohos-ui-server`（并发内嵌 Web GUI）；
- **三端本地界面**：浅色 / 深色双模一体化内嵌工作面（`#F1F1F3` / `#0F0F11`），包含平板免侧载 Web 界面、Windows 桌面 Studio（`OhosAiKitStudio.exe`）与鸿蒙原生 ArkTS App（`app-harmony/`）；
- **三语言零依赖 SDK 与 36 项自动化测试**：ArkTS / Node.js / Python 客户端 + Windows Studio C# 反射端到端验证。

### 4. `libohos_sigsys.so` 对所有 Linux 二进制都有效吗？
不一定。它主要针对触发 HarmonyOS seccomp `SIGSYS` 且运行在兼容 AArch64 `ucontext_t` / glibc `struct sigaction` 布局上的工具。若运行 `--selftest` 无预期输出或程序使用 musl/其他布局，请通过 `ohos-run --no-sigsys` 关闭预加载。

### 5. `ohos-cli-bridge` 默认支持转发哪些命令？能扩展吗？
默认白名单为 `agy,traecli`（位于 `~/.local/bin/` 下）。可通过 `OHOS_CLI_BRIDGE_ALLOWLIST="agy,traecli,other"` 动态扩展，但严格限制 `[A-Za-z0-9._-]` 字符集防止路径穿越。

### 6. 守护进程监听在 `127.0.0.1:19380` 安全吗？
守护进程仅绑定回环地址 `INADDR_LOOPBACK`（`127.0.0.1`），默认通过 `--token-file ~/.local/share/ohos-cli-bridge.token`（权限 `600`）读取随机口令，并使用常量时间比对校验，避免局域网/公网访问与屏幕录像泄露。

### 7. GitHub 开源版和预编译发行包有什么区别？
GitHub 开源版（MIT 协议）包含全部原创 C 源码、三端 GUI 源码、三语言 SDK、协议文档、测试与运维脚本，有 DevEco Studio 的开发者可直接免费自行编译。预编译发行包提供已编译自签好的 6 个 AArch64 产物、单文件 `OhosAiKitStudio.exe` 与详尽的 `TROUBLESHOOTING.md` 排障宝典，省去环境搭建时间。

### 8. Windows 下编辑 `.sh` 后在平板执行报 `not found` 怎么办？
通常是换行符变成了 CRLF（`\r\n`）。执行 `sed -i 's/\r$//' ~/.local/bin/*.sh` 即可恢复 LF。

### 9. 我想把 `ohos-cli-bridge` 接进自己的鸿蒙 ArkTS 应用，怎么开始？
直接把 `sdk/arkts/OhosBridgeClient.ets` 复制到你的工程中，参考顶部示例调用 `client.ping()`、`client.info()` 或 `client.exec(...)`，完整帧协议见 `docs/PROTOCOL.md`。

### 10. 报错了想反馈到 GitHub Issues，该贴什么信息？
运行 `ohos-check --report`（自动脱敏 Token）连同 `ohos-elf-audit --json <目标文件>` 输出和最后 10 行日志贴进 Issue 即可，**切勿粘贴个人真实 Token 或私钥**。

### 11. 三端 GUI 怎么选？
- **最省事推荐平板 Web 界面**：在 HiShell 运行 `ohos-ui start`，平板浏览器打开 `http://127.0.0.1:19381/?token=...` 即用，免侧载零依赖，浅/深双模、`Ctrl+K`、组件检查器、并发请求与脱敏日志查看；
- **有 Windows 电脑**：双击 `dist/win/OhosAiKitStudio.exe`（高 DPI + 半屏贴靠 + 右侧 SHA-256 检查器），支持自定义 `hdc fport`、拖放算 SHA-256、Zip Bomb 防护扫描与 36 项测试；
- **想要原生鸿蒙 App**：用 DevEco Studio 打开 `app-harmony/` 配置签名编译安装，20 柱 `Canvas` 延迟读数、一多三断点与 2in1 悬停态（详情见 `docs/GUI_GUIDE.md`）。
