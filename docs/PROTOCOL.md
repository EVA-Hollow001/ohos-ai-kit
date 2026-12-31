# ohos-cli-bridge 协议规范（v1.0）

`ohos-cli-bridge` 是一个仅监听 `127.0.0.1` 回环地址的轻量级 TCP 二进制帧桥接守护进程，用于在 HarmonyOS 7 应用沙箱与 HiShell 终端之间安全、透明地转发 `stdin / stdout / stderr / exit / signal`。

---

## 1. 连接与传输层

- **协议**：TCP（IPv4 `INADDR_LOOPBACK`）
- **默认地址**：`127.0.0.1:19380`
- **每次调用**：一条独立 TCP 连接，结束后由服务端发送 `0x03` 退出帧并关闭连接。
- **字节序**：帧长度与整形负载均为 **网络字节序（Big-Endian）**。

---

## 2. 请求头（Client → Server）

连接建立后，客户端首先发送一行 UTF-8 文本（以 `\n` 结尾，字段之间使用 `\t` 分隔）：

```text
<TOKEN>\t<CMD>\t<CWD>\t<ARGC>\n
```

| 字段 | 说明 |
| :--- | :--- |
| `TOKEN` | 鉴权口令（禁止含 `\t`/`\r`/`\n`），服务端使用常量时间比对（`consttime_eq`）校验 |
| `CMD` | 目标命令名（仅允许 `[A-Za-z0-9._-]`、长度 ≤ 64 且位于白名单内，禁止控制符），或内置控制指令 `__ping` / `__info` |
| `CWD` | 子进程工作目录（禁止含 `\t`/`\r`/`\n`），留空则沿用服务端当前目录（若 `chdir` 失败回退至 `$HOME`） |
| `ARGC` | 参数个数（严格整数解析，`0 <= ARGC <= 128`） |

紧接着逐行发送 `ARGC` 个参数（每行一个，以 `\n` 结尾，单个参数长度 `< 8192` 字节且禁止包含 `\r`/`\n`）。

> 交互式客户端（`ohos-cli-client`）在标准输入为 TTY 且未指定 `--stdin` 时，会在发送完参数后立即发送 `0x04` (`STDIN_EOF`) 帧，防止远端命令一直等待键盘输入导致挂起；在管道/重定向或显式 `--stdin` 模式下则透传标准输入直至 EOF。

---

## 3. 二进制帧格式（双向）

请求头与参数发送完成后，双方通信均采用 **5 字节定长帧头 + 变长负载**：

```text
+---------------+-------------------------------+---------------------+
| type (1 byte) | length (4 bytes, uint32 BE)   | payload (len bytes) |
+---------------+-------------------------------+---------------------+
```

单帧最大允许负载：**16 MiB**（`16,777,216` 字节）。超限帧将被服务端与各语言客户端一致拒绝并终止会话。

| `type` | 方向 | 名称 | 负载说明 |
| :--- | :--- | :--- | :--- |
| `0x00` | C → S | `STDIN` | 写入子进程标准输入的原始字节 |
| `0x01` | S → C | `STDOUT` | 子进程标准输出字节（流式分块） |
| `0x02` | S → C | `STDERR` | 子进程标准错误字节（或协议错误文本） |
| `0x03` | S → C | `EXIT` | 固定 **8 字节**：`int32_be exit_code` + `int32_be signal`（未因信号终止时 `signal=0`） |
| `0x04` | C → S | `STDIN_EOF` | 空负载（`len=0`），关闭子进程标准输入管道 |
| `0x05` | C → S | `SIGNAL` | 固定 **4 字节**：`uint32_be signo`（仅放行白名单信号：`SIGHUP`/`SIGINT`/`SIGQUIT`/`SIGKILL`/`SIGTERM`/`SIGUSR1`/`SIGUSR2`） |

---

## 4. 内置控制指令

在 `TOKEN` 校验通过后直接由守护进程处理，**不触发 `fork`/`execv`**，也不受命令白名单限制：

| 指令 | 响应内容（`0x01` stdout） | 退出帧（`0x03`） |
| :--- | :--- | :--- |
| `__ping` | `PONG ohos-cli-bridge/1.0.0 allowlist=<list> sigsys=<0\|1>\n` | `code=0, sig=0` |
| `__info` | 单行 JSON：`{"name":"ohos-cli-bridge","version":"1.0.0","protocol":1,"host":"127.0.0.1","port":19380,"allowlist":"...","sigsys_enabled":false,"home":"..."}\n` | `code=0, sig=0` |

---

## 5. 错误响应与退出码

当请求被服务端拒绝时，服务端会先发送一条 `0x02` 错误文本帧，再发送 `0x03` 退出帧并关闭连接：

| 错误信息（`stderr`） | `exit_code` | 含义 |
| :--- | :--- | :--- |
| `invalid argc\n` | `2` | `ARGC` 越界 |
| `unauthorized token\n` | `13` | `TOKEN` 校验失败 |
| `command not allowed\n` | `126` | 命令不在白名单或含非法字符 |
| `command not found or not executable: ...\n` | `127` | `$HOME/.local/bin/<cmd>` 不存在或无执行权限 |
| `pipe failed\n` / `fork failed\n` | `1` | 服务端创建进程资源失败 |

---

## 6. 安全设计边界

- 严格绑定 `127.0.0.1`，禁止局域网与公网直接访问。
- 默认通过 `--token-file ~/.local/share/ohos-cli-bridge.token`（`chmod 600`）读取随机口令，避免口令出现在进程环境变量或屏幕录制中。
- 白名单校验 + 安全字符集校验，彻底杜绝 `../` 路径穿越与任意命令注入。
- 启用 `--sigsys` / `OHOS_CLI_BRIDGE_SIGSYS=1` 时，子进程自动挂载 `$HOME/.local/lib/libohos_sigsys.so` 至 `LD_PRELOAD` 并确保可写 `TMPDIR`。
