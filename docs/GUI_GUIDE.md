# ohos-ai-kit v1.0.0 三端界面使用指南

三端采用统一的一体化浅色 / 深色双模工作面（浅色 `#F1F1F3` 外壳配 `#FFFFFF` 内嵌面，深色 `#0F0F11` 外壳配 `#161619` 内嵌面），减少无意义的边框堆叠，保持信息集中、直接可用。

---

## 一、平板本地 Web 界面（零依赖、免侧载、最推荐）

由纯 C 单二进制 `ohos-ui-server` 提供（支持 `fork()` 并发、`16` 上限 + `503` 限流），**严格仅监听 `127.0.0.1:19381`**，校验回环 `Host` 头防 DNS Rebinding，所有 `/api/*` 接口使用常量时间校验 `X-OHOS-UI-Token`。

```sh
# 1. 启动（首次自动在 ~/.local/share/ohos-ui.token 生成 chmod 600 随机口令）
ohos-ui start

# 2. 复制终端打印的 http://127.0.0.1:19381/?token=... 在平板浏览器打开
#    页面会自动把 token 写入 sessionStorage 并清除地址栏明文

# 3. 查看状态 / 重新获取带 token 的链接 / 停止
ohos-ui status
ohos-ui url
ohos-ui stop
```

包含 5 个视图，全局支持 `Ctrl+K` 指令面板与浅/深外观切换：
- **总览**：左侧 6 个原生组件列表（支持按 `全部 / 运行中 / 诊断` 过滤，点击行切换右侧检查器），右侧属性检查器（核心参数、20 柱回环延迟读数、ELF 摘要与白名单快捷命令），底部停靠控制台（支持 `bridge.log`、`ui-server.log`、`终端输出`、`原始 JSON` 切换，带自动跟随、单行 `$` 命令输入与行号展示）。
- **命令运行台**：白名单指令执行、参数与工作目录输入、`Ctrl+Enter` 快捷发送与会话历史回填。
- **ELF 体检**：递归扫描 ARM64 ELF64 `PT_LOAD` 段对齐与动态映射兼容性，异常项高亮提示。
- **SIGSYS 防护**：seccomp `SIGSYS` 拦截流程说明、`ohos-run` 命令拼装器与在线自检。
- **环境诊断**：运行 `ohos-check --report`，展示健康度进度条并一键复制脱敏报告。

---

## 二、Windows 桌面 Studio（`OhosAiKitStudio.exe`）

双击 `dist/win/OhosAiKitStudio.exe` 即可打开（内置 6 尺寸应用图标、`PerMonitorV2` 高 DPI 清单、跟随系统深浅色与半屏贴靠响应式适配），包含 5 页：
1. **编译与产物**：跨 `%APPDATA%` / 环境变量 / 多盘常见目录 / `PATH` 自动探测 `clang`/`hdc`/`java`/`python`，支持「更改目录」持久化；点击 6 行产物列表在右侧检查器查看完整 64 位 SHA-256（一键复制）、编译参数与源码映射；底部停靠构建输出与集成测试页签，一键调用 `build-ohos-tools.ps1`（`-EncodedCommand` 防特殊字符，`taskkill /T /F` 超时清理）；
2. **HDC 与转发**：安全校验路径白名单推送 6 个原生产物 + `scripts/*.sh`，内置快捷与**自定义本地→远端 `hdc fport` USB 端口转发**，动态按转发规则直开平板 Web 界面；
3. **协议联调**：纯 C# 5 字节帧 TCP 客户端（`InvariantCulture` 免疫逗号小数区域、`localhost` IPv4 快速回环、引号感知参数解析、`Ctrl+Enter`、20 柱 RTT 读数）；
4. **校验与测试**：**拖放 `.zip` 秒算本地 SHA-256（256 MB 保护）**、有界 Zip Bomb 防护扫描（反斜杠 / `.pyc` / 品牌残留），一键运行 **36 项**跨语言协议与 C# 反射测试；
5. **关于与合规**：组件矩阵与快捷打开仓库/目录。

如需自行从源码重新编译桌面端：
```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\desktop\build-desktop.ps1
```

---

## 三、鸿蒙原生 ArkTS App（`app-harmony/`）

100% 独立的 HarmonyOS Stage 工程（包名 `com.ohosaikit.toolbox`，仅申请 `INTERNET` 与 `GET_NETWORK_INFO` 两个普通权限，零受限内核 ACL 权限）。

- **HarmonyOS 原生适配与双模外观**：浅/深双启动背景（`#F1F1F3` / `#0F0F11`）、`sm`（`<600vp`）/ `md`（`600..839vp`）/ `lg`（`>=840vp`）三断点、动态 `avoidAreaChange` 安全区、2in1 `HoverEffect.Highlight` 悬停态与原生 Toast（`clean assembleHap` **0 `ArkTS:WARN`**）；
- **4 个原生 Tab**：桥接总览（偏好持久化 + 「保存并探测」 + 20 柱 `Canvas` 延迟读数与「清空」）｜控制台（`128 KB` 截断 + 防连点 + `SIGTERM (15)` 中断 + 历史回填）｜Web 工具台（URL 校验持久化 + 进度条 + 离线引导页）｜速查合规（9 条常用命令一键复制）。
- **编译安装**：用 DevEco Studio 打开 `app-harmony/` 目录 → `File → Project Structure → Signing Configs` 配置自己的调试签名 → Run 到设备即可（发行包不分发第三方已签安装包）。
