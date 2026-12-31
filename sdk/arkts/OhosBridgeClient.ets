/**
 * OhosBridgeClient.ets — Zero-dependency HarmonyOS ArkTS client for ohos-cli-bridge (v1.0.0)
 */
import { socket } from '@kit.NetworkKit';
import { util } from '@kit.ArkTS';

export const FRAME_STDIN: number = 0x00;
export const FRAME_STDOUT: number = 0x01;
export const FRAME_STDERR: number = 0x02;
export const FRAME_EXIT: number = 0x03;
export const FRAME_STDIN_EOF: number = 0x04;
export const FRAME_SIGNAL: number = 0x05;
export const MAX_FRAME_LEN: number = 16 * 1024 * 1024;

export interface BridgeConfig {
  host?: string;
  port?: number;
  token: string;
  defaultCwd?: string;
  connectTimeoutMs?: number;
  timeoutMs?: number;
}

export interface BridgeExecOptions {
  cwd?: string;
  stdin?: string;
  closeStdin?: boolean;
  timeoutMs?: number;
  onStdout?: (chunk: string, raw: Uint8Array) => void;
  onStderr?: (chunk: string, raw: Uint8Array) => void;
  onSession?: (session: OhosBridgeSession) => void;
}

export interface BridgeExecResult {
  stdout: string;
  stderr: string;
  exitCode: number;
  signal: number;
  rttMs: number;
}

export interface BridgeInfo {
  name: string;
  version: string;
  protocol: number;
  host: string;
  port: number;
  allowlist: string;
  sigsys_enabled: boolean;
  home: string;
}

function encodeFrame(type: number, payload: Uint8Array): ArrayBuffer {
  const buf: ArrayBuffer = new ArrayBuffer(5 + payload.byteLength);
  const view: DataView = new DataView(buf);
  view.setUint8(0, type);
  view.setUint32(1, payload.byteLength, false);
  new Uint8Array(buf, 5).set(payload);
  return buf;
}

function concatBytes(a: Uint8Array, b: Uint8Array): Uint8Array {
  if (a.byteLength === 0) {
    return b;
  }
  if (b.byteLength === 0) {
    return a;
  }
  const out: Uint8Array = new Uint8Array(a.byteLength + b.byteLength);
  out.set(a, 0);
  out.set(b, a.byteLength);
  return out;
}

function hasCtrl(val: string, forbidTab: boolean): boolean {
  if (val.indexOf('\r') >= 0 || val.indexOf('\n') >= 0) {
    return true;
  }
  if (forbidTab && val.indexOf('\t') >= 0) {
    return true;
  }
  return false;
}

export class OhosBridgeSession {
  private tcp: socket.TCPSocket;
  private encoder: util.TextEncoder = new util.TextEncoder();
  private closed: boolean = false;

  constructor(tcp: socket.TCPSocket) {
    this.tcp = tcp;
  }

  async sendStdin(data: string | Uint8Array): Promise<void> {
    if (this.closed) {
      return;
    }
    try {
      const bytes: Uint8Array = typeof data === 'string' ? this.encoder.encodeInto(data) : data;
      await this.tcp.send({ data: encodeFrame(FRAME_STDIN, bytes) });
    } catch (e) {
      throw (e instanceof Error) ? e : new Error(String(e));
    }
  }

  async closeStdin(): Promise<void> {
    if (this.closed) {
      return;
    }
    try {
      await this.tcp.send({ data: encodeFrame(FRAME_STDIN_EOF, new Uint8Array(0)) });
    } catch (e) {
      throw (e instanceof Error) ? e : new Error(String(e));
    }
  }

  async sendSignal(signo: number): Promise<void> {
    if (this.closed) {
      return;
    }
    try {
      const p: Uint8Array = new Uint8Array(4);
      const dv: DataView = new DataView(p.buffer);
      dv.setUint32(0, signo, false);
      await this.tcp.send({ data: encodeFrame(FRAME_SIGNAL, p) });
    } catch (e) {
      throw (e instanceof Error) ? e : new Error(String(e));
    }
  }

  markClosed(): void {
    this.closed = true;
  }
}

export class OhosBridgeClient {
  private host: string;
  private port: number;
  private token: string;
  private defaultCwd: string;
  private connectTimeoutMs: number;
  private defaultTimeoutMs: number;
  private encoder: util.TextEncoder = new util.TextEncoder();

  constructor(config: BridgeConfig) {
    const rawHost: string = config.host ?? '127.0.0.1';
    this.host = rawHost.toLowerCase() === 'localhost' ? '127.0.0.1' : rawHost;
    this.port = config.port ?? 19380;
    this.token = config.token;
    this.defaultCwd = config.defaultCwd ?? '';
    this.connectTimeoutMs = config.connectTimeoutMs ?? 5000;
    this.defaultTimeoutMs = config.timeoutMs ?? 30000;
  }

  async ping(): Promise<BridgeExecResult> {
    return this.exec('__ping', [], { closeStdin: true });
  }

  async info(): Promise<BridgeInfo> {
    const res: BridgeExecResult = await this.exec('__info', [], { closeStdin: true });
    if (res.exitCode !== 0) {
      throw new Error(res.stderr.trim() || `info failed (exit=${res.exitCode})`);
    }
    try {
      return JSON.parse(res.stdout) as BridgeInfo;
    } catch (e) {
      throw new Error(`invalid __info JSON: ${(e instanceof Error) ? e.message : String(e)}`);
    }
  }

  async exec(cmd: string, args: string[] = [], options: BridgeExecOptions = {}): Promise<BridgeExecResult> {
    if (!Number.isInteger(this.port) || this.port < 1 || this.port > 65535) {
      throw new Error('Port must be 1..65535');
    }
    const cwd: string = options.cwd ?? this.defaultCwd;
    if (hasCtrl(this.token, true) || hasCtrl(cmd, true) || hasCtrl(cwd, true)) {
      throw new Error('token/cmd/cwd must not contain tab or newline characters');
    }
    for (let i = 0; i < args.length; i++) {
      if (hasCtrl(args[i], false)) {
        throw new Error(`arg[${i}] must not contain newline characters`);
      }
    }

    const t0: number = Date.now();
    const timeoutMs: number = options.timeoutMs !== undefined ? options.timeoutMs : this.defaultTimeoutMs;
    let tcp: socket.TCPSocket;
    let outDec: util.TextDecoder;
    let errDec: util.TextDecoder;
    try {
      tcp = socket.constructTCPSocketInstance();
      outDec = util.TextDecoder.create('utf-8', { ignoreBOM: true });
      errDec = util.TextDecoder.create('utf-8', { ignoreBOM: true });
    } catch (e) {
      throw (e instanceof Error) ? e : new Error(String(e));
    }

    const session: OhosBridgeSession = new OhosBridgeSession(tcp);
    let rxBuf: Uint8Array = new Uint8Array(0);
    let stdoutAll: string = '';
    let stderrAll: string = '';
    let settled: boolean = false;
    let timerId: number = -1;
    let finishErrRef: (msg: string) => void = (_msg: string): void => {};

    const resultPromise: Promise<BridgeExecResult> = new Promise<BridgeExecResult>((resolve, reject) => {
      const cleanup = (delayClose: boolean): void => {
        if (timerId >= 0) {
          clearTimeout(timerId);
          timerId = -1;
        }
        session.markClosed();
        try {
          tcp.off('message');
          tcp.off('error');
          tcp.off('close');
        } catch (_e) {
          // ignore listener cleanup error
        }
        if (delayClose) {
          setTimeout(() => {
            try {
              tcp.close();
            } catch (_ce) {
              // ignore delayed close error
            }
          }, 120);
        } else {
          try {
            tcp.close();
          } catch (_ce) {
            // ignore close error
          }
        }
      };

      const finishOk = (exitCode: number, sig: number): void => {
        if (settled) {
          return;
        }
        settled = true;
        cleanup(false);
        resolve({
          stdout: stdoutAll,
          stderr: stderrAll,
          exitCode: exitCode,
          signal: sig,
          rttMs: Date.now() - t0
        });
      };

      const finishErr = (msg: string, delayClose: boolean = false): void => {
        if (settled) {
          return;
        }
        settled = true;
        cleanup(delayClose);
        reject(new Error(msg));
      };
      finishErrRef = (msg: string): void => {
        finishErr(msg, false);
      };

      if (timeoutMs > 0) {
        timerId = setTimeout(() => {
          session.sendSignal(15).catch(() => {
            // ignore signal error on timeout
          });
          finishErr(`bridge timeout after ${timeoutMs}ms`, true);
        }, timeoutMs);
      }

      tcp.on('message', (value: socket.SocketMessageInfo) => {
        try {
          const chunk: Uint8Array = new Uint8Array(value.message);
          rxBuf = concatBytes(rxBuf, chunk);

          let offset: number = 0;
          while (rxBuf.byteLength - offset >= 5) {
            const dv: DataView = new DataView(rxBuf.buffer, rxBuf.byteOffset + offset, rxBuf.byteLength - offset);
            const ftype: number = dv.getUint8(0);
            const flen: number = dv.getUint32(1, false);
            if (flen > MAX_FRAME_LEN) {
              finishErr(`bridge frame exceeds max length (${flen})`);
              return;
            }
            if (rxBuf.byteLength - offset < 5 + flen) {
              break;
            }
            const payload: Uint8Array = rxBuf.slice(offset + 5, offset + 5 + flen);
            offset += 5 + flen;

            if (ftype === FRAME_STDOUT) {
              const text: string = outDec.decodeToString(payload, { stream: true });
              if (text.length > 0) {
                stdoutAll += text;
                if (options.onStdout !== undefined) {
                  options.onStdout(text, payload);
                }
              }
            } else if (ftype === FRAME_STDERR) {
              const text: string = errDec.decodeToString(payload, { stream: true });
              if (text.length > 0) {
                stderrAll += text;
                if (options.onStderr !== undefined) {
                  options.onStderr(text, payload);
                }
              }
            } else if (ftype === FRAME_EXIT && flen === 8) {
              const tailOut: string = outDec.decodeToString(new Uint8Array(0), { stream: false });
              const tailErr: string = errDec.decodeToString(new Uint8Array(0), { stream: false });
              if (tailOut.length > 0) {
                stdoutAll += tailOut;
                if (options.onStdout !== undefined) {
                  options.onStdout(tailOut, new Uint8Array(0));
                }
              }
              if (tailErr.length > 0) {
                stderrAll += tailErr;
                if (options.onStderr !== undefined) {
                  options.onStderr(tailErr, new Uint8Array(0));
                }
              }
              const ev: DataView = new DataView(payload.buffer, payload.byteOffset, 8);
              const code: number = ev.getInt32(0, false);
              const sig: number = ev.getInt32(4, false);
              finishOk(code, sig);
              return;
            }
          }
          if (offset > 0) {
            rxBuf = offset >= rxBuf.byteLength ? new Uint8Array(0) : rxBuf.slice(offset);
          }
        } catch (e) {
          finishErr(`bridge decode error: ${(e instanceof Error) ? e.message : String(e)}`);
        }
      });

      tcp.on('error', (err) => {
        finishErr(`bridge socket error: ${JSON.stringify(err)}`);
      });

      tcp.on('close', () => {
        if (!settled) {
          finishErr('bridge connection closed before EXIT frame');
        }
      });
    });

    try {
      await tcp.connect({
        address: { address: this.host, port: this.port, family: 1 },
        timeout: this.connectTimeoutMs
      });

      const lines: string[] = [`${this.token}\t${cmd}\t${cwd}\t${args.length}`];
      for (let i = 0; i < args.length; i++) {
        lines.push(args[i]);
      }
      const headerStr: string = lines.join('\n') + '\n';
      const headerBytes: Uint8Array = this.encoder.encodeInto(headerStr);
      const headerBuf: ArrayBuffer = headerBytes.buffer.slice(
        headerBytes.byteOffset,
        headerBytes.byteOffset + headerBytes.byteLength
      ) as ArrayBuffer;
      await tcp.send({ data: headerBuf });

      if (options.stdin !== undefined && options.stdin.length > 0) {
        await session.sendStdin(options.stdin);
      }
      if (options.closeStdin !== false) {
        await session.closeStdin();
      }
      if (options.onSession !== undefined && !settled) {
        options.onSession(session);
      }
    } catch (e) {
      finishErrRef((e instanceof Error) ? e.message : String(e));
    }

    return resultPromise;
  }
}
