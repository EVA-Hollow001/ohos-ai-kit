# ohos-ai-kit 快速开始指南（v1.0.0）

> 感谢使用！本工具箱仅包含 **100% 原创** 的 HarmonyOS 7 底层兼容层、跨沙箱桥接套件、三语言 SDK 与辅助脚本，不含任何第三方闭源安装包、账号凭证或额度。

---

## 一、HiShell 4 步开箱即用

解压后进入 `ohos-ai-kit-v1.0.0` 目录，依次执行：

```sh
# 1. 一键安装 5 个二进制、libohos_sigsys.so（共 6 个产物）与全部脚本/短命令软链
sh ./scripts/install-hishell.sh

# 2. 将以下两行写入 ~/.profile 或 ~/.shrc（让短命令与可写 TMPDIR 永久生效）
export PATH="$HOME/.local/bin:$PATH"
export TMPDIR="$HOME/.cache/cli-tmp"

# 3. 启动桥接守护进程（自动生成 chmod 600 随机 Token，并自动执行一次 PING 验活）
ohos-bridge-start          # 如需自动为子进程注入 SIGSYS 防护，改用：ohos-bridge-start --sigsys

# 4. 全链路环境体检（含真实 TMPDIR 写入、回环 PING 握手与可选 SIGSYS 自检）
ohos-check --sigsys-test

# 5. 启动平板本地 Web GUI（浏览器打开打印的 http://127.0.0.1:19381/?token=...）
ohos-ui start
```

*(提示：如果你下载的是 GitHub 开源源码包，不含 `dist/` 预编译产物，请先按第四节在 Windows 上运行 `scripts/build-ohos-tools.ps1` 编译。)*

---

## 二、常用工具速查

### 1. `ohos-cli-client`（一行测桥接）
```sh
ohos-cli-client --ping                # 输出 PONG + 毫秒级 RTT
ohos-cli-client --info                # 输出守护进程 JSON 状态
ohos-cli-client -- agy --version      # 通过白名单远程执行命令
```

### 2. `ohos-elf-audit`（通用 ARM64 ELF64 兼容性体检）
```sh
ohos-elf-audit /path/to/binary        # 静态解析 + 真机动态 mmap/mprotect 探测
ohos-elf-audit --dir /path/to/dir     # 递归批量扫描目录下全部 ELF（跳过软链并汇总）
ohos-elf-audit --static /path/to.so   # 仅静态解析段信息与风险项
ohos-elf-audit --json /path/to/*.so   # 输出 JSONL 方便脚本批处理
```

### 3. `ohos-run`（防 `SIGSYS` 秒杀启动器）
```sh
ohos-run --selftest                   # 验证 libohos_sigsys.so 拦截 syscall 425/293
ohos-run --jitless node -v            # 自动追加 NODE_OPTIONS=--jitless 避开 RW->RX
ohos-run --dry-run --jitless node -v  # 预览将注入的环境变量与命令，不实际执行
ohos-run --debug your-cli --help      # 打印拦截到的系统调用号到 stderr
ohos-run --no-sigsys your-cli         # 仅启用可写 TMPDIR + xdg-open 垫片
```

### 4. 三语言 SDK 一行调用
```sh
# Node.js (零依赖 ESM)
node ./sdk/node/ohos-bridge.mjs --ping
node ./sdk/node/ohos-bridge.mjs --info

# Python 3.8+ (零依赖标准库)
python3 ./sdk/python/ohos_bridge.py --ping
python3 ./sdk/python/ohos_bridge.py --info
```
HarmonyOS ArkTS 工程直接复制 `sdk/arkts/OhosBridgeClient.ets` 即可使用（完整协议见 `docs/PROTOCOL.md`）。

---

## 三、自定义端口与命令白名单

- **指定端口**（避免与 Web GUI 默认 `19381` 冲突）：`ohos-bridge-start --port 19388`（客户端、Web GUI 与 `ohos-check` 会自动读取 `~/.local/share/ohos-cli-bridge.port`）
- **扩展白名单**（默认 `agy,traecli`，仅限 `~/.local/bin/` 下安全字符命名文件）：
  ```sh
  ohos-bridge-stop
  export OHOS_CLI_BRIDGE_ALLOWLIST="agy,traecli,your-cli"
  ohos-bridge-start
  ```
- **生成脱敏诊断报告（提 GitHub Issue 用）**：`ohos-check --report`
- **干净卸载**：`sh ./scripts/uninstall-hishell.sh`（加 `--purge` 连同日志与 Token 一并清理）

---

## 四、从源码自行编译与运行测试

在安装了 DevEco Studio 的 Windows 电脑上执行：

```powershell
# 一键编译并自签全部 6 个产物（ohos-cli-bridge/client/elf-audit/probe_mmap/ohos-ui-server/libohos_sigsys.so）
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\build-ohos-tools.ps1

# 运行 Python + Node.js + Windows Studio 跨语言协议集成测试（36/36）
python .\tests\test_sdk_integration.py
```

---

## 五、包完整性校验

```powershell
Get-FileHash .\ohos-ai-kit-v1.0.0.zip -Algorithm SHA256
```
