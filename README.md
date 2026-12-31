<div align="center">
  <img src="docs/screenshots/icon.png" width="96" height="96" alt="ohos-ai-kit icon" />
  <h1>ohos-ai-kit</h1>
  <p><strong>HarmonyOS 7（<code>aarch64</code>）原创兼容层、跨沙箱二进制帧桥接套件与三端本地界面</strong></p>
  <p>
    <a href="LICENSE"><img src="https://img.shields.io/badge/License-MIT-1F9453.svg" alt="License: MIT" /></a>
    <img src="https://img.shields.io/badge/Platform-HarmonyOS%207%20%2F%20aarch64-18181B.svg" alt="Platform" />
    <img src="https://img.shields.io/badge/Release-v1.0.0-1F9453.svg" alt="Version" />
    <img src="https://img.shields.io/badge/GUI-Web%20%7C%20Windows%20%7C%20ArkTS-52525B.svg" alt="GUI" />
    <a href="https://github.com/EVA-Hollow001/ohos-ai-kit/actions/workflows/ci.yml"><img src="https://github.com/EVA-Hollow001/ohos-ai-kit/actions/workflows/ci.yml/badge.svg" alt="CI" /></a>
  </p>
</div>

> **100% 原创、零第三方闭源分发**。提供浅色 / 深色双模一体化内嵌工作面（`#F1F1F3` / `#0F0F11`）、`6` 个自签 AArch64 原生产物、`8` 个纯 LF POSIX 运维脚本与 `3` 语言零依赖 SDK（**36/36** 自动化测试通过）。

---

## 界面预览

| 平板本地 Web 界面（`127.0.0.1:19381` · 浅色默认） | Windows 桌面 Studio（`OhosAiKitStudio.exe` · 浅色默认） |
| :---: | :---: |
| ![Web GUI 浅色预览](docs/screenshots/webui-light.png) | ![Windows Studio 浅色预览](docs/screenshots/studio-light.png) |

<details>
<summary>展开查看深色外观与 ELF64 PT_LOAD 体检视图</summary>

| 平板本地 Web 界面（深色外观） | Windows 桌面 Studio（深色外观） |
| :---: | :---: |
| ![Web GUI 深色预览](docs/screenshots/webui-dark.png) | ![Windows Studio 深色预览](docs/screenshots/studio-dark.png) |

**ARM64 ELF64 `PT_LOAD` 内存段与映射兼容性体检（`ohos-elf-audit`）：**

![ELF64 体检图](docs/screenshots/webui-elf.png)

</details>

---

## 组件全景（v1.0.0）

| 形态 | 入口 | 说明 |
| :--- | :--- | :--- |
| **平板本地 Web 界面** | `ohos-ui start` → `http://127.0.0.1:19381` | 浅/深双模内嵌工作面、左侧组件过滤、右侧属性检查器（20 柱延迟读数）、停靠日志与单行命令输入、`fork()` 并发 + 503 限流、`Ctrl+K` 与 ELF 段图 |
| **Windows 桌面 Studio** | `dist/win/OhosAiKitStudio.exe`（源码 `desktop/`） | 一体外壳与内嵌产物表、右侧检查器（完整 64 位 SHA-256 与编译参数）、`PerMonitorV2` 高 DPI、半屏贴靠、多路径 SDK 探测、自定义 `hdc fport` 与拖放校验 |
| **鸿蒙原生 ArkTS App** | `app-harmony/`（`com.ohosaikit.toolbox`） | 浅/深双启动背景（`#F1F1F3` / `#0F0F11`）、20 柱延迟读数 `Canvas`、一多三断点（`sm`/`md`/`lg`）、沉浸式安全区、2in1 悬停、`128 KB` 截断、`SIGTERM` 中断（仅 2 个普通权限，0 警告） |
| **CLI 原生套件** | `ohos-cli-bridge` / `client` / `elf-audit` / `probe_mmap` / `libohos_sigsys.so` | 全部 `clang -O2 -Wall -Wextra` 零警告编译并自签；零 `atoi()`，`libohos_sigsys.so` 零外部 libc 符号并完整清零 128B `sigset_t` |
| **三语言零依赖 SDK** | `sdk/arkts/` · `sdk/node/` · `sdk/python/` | 遵循 [docs/PROTOCOL.md](docs/PROTOCOL.md)（`protocol: 1`），ArkTS 零冗余解帧与超时竞态修复，**36/36** 自动化测试通过 |

---

## 架构一览

```mermaid
flowchart LR
    subgraph Clients["三端界面 & SDK"]
      WebUI["平板 Web 界面 (ohos-ui-server :19381)"]
      WinGUI["Windows Studio (.exe)"]
      ArkApp["HarmonyOS ArkTS App (app-harmony)"]
      SDKs["ArkTS / Node / Python SDK"]
    end

    subgraph Bridge["127.0.0.1:19380 回环 · 随机 Token · 5 字节帧"]
      Daemon["ohos-cli-bridge v1.0.0"]
    end

    subgraph HiShell["HiShell 用户态终端 (~/.local)"]
      Run["ohos-run --jitless + libohos_sigsys.so"]
      Audit["ohos-elf-audit --dir / probe_mmap"]
      Tools["白名单 CLI (默认 agy, traecli)"]
    end

    WebUI --> Daemon
    WinGUI --> Daemon
    ArkApp --> Daemon
    ArkApp -.-> WebUI
    SDKs --> Daemon
    Daemon --> Run --> Tools
    HiShell --- Audit
```

---

## 30 秒上手

```sh
# 1. 一键安装 6 个 AArch64 二进制/库与短命令软链（可选 --write-profile 写入 PATH/TMPDIR）
sh ./scripts/install-hishell.sh --write-profile

# 2. 启动桥接守护（自动 600 随机 Token + PING 验活）
ohos-bridge-start --sigsys

# 3. 启动平板本地 Web 界面（浏览器打开终端打印的带 Token 链接）
ohos-ui start

# 4. 全链路体检 + 递归批量扫描 ELF + Node 防闪退启动
ohos-check --sigsys-test
ohos-elf-audit --dir ~/.local/bin
ohos-run --jitless node -v
```

## 从源码一键构建三端

```powershell
# 1. 6 个 HarmonyOS AArch64 原生产物（含内嵌 WebUI 的 ohos-ui-server）
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\build-ohos-tools.ps1

# 2. Windows 桌面端 Studio（OhosAiKitStudio.exe）
powershell -NoProfile -ExecutionPolicy Bypass -File .\desktop\build-desktop.ps1

# 3. 跨语言 + Windows Studio 协议集成测试（36/36 PASS）
python .\tests\test_sdk_integration.py

# 4. 鸿蒙原生 ArkTS App：用 DevEco Studio 打开 .\app-harmony\ 配置签名即可编译安装
```

详细文档：[docs/GUI_GUIDE.md](docs/GUI_GUIDE.md) · [QUICKSTART.md](QUICKSTART.md) · [docs/PROTOCOL.md](docs/PROTOCOL.md) · [FAQ.md](FAQ.md) · [CHANGELOG.md](CHANGELOG.md)

---

## 预编译包与说明

本仓库全部原创 C 源码、Web 界面、Windows 桌面源码、ArkTS 工程源码、三语言 SDK、协议规范与运维脚本均按 **MIT 协议免费开源**，欢迎自行编译与二开。  
如果你不想自行配置交叉编译与自签环境，也可以在爱发电主页获取已编译自签的 `v1.0.0` 预编译发行包（含 `OhosAiKitStudio.exe` 与 12 大高频报错排障手册，一次性买断，交付即闭环），或自愿赞助支持后续随缘维护：https://ifdian.net/a/jayohos （不提供 1v1 远程代配、不承诺固定更新排期，不含任何第三方闭源安装包、账号或额度）。

## 免责声明

本工具箱仅包含原创系统兼容、诊断、桥接代码与图形界面，不分发任何第三方闭源软件、模型权重、插件包或账号凭证。请遵循目标设备厂商与相关软件的官方服务条款。
