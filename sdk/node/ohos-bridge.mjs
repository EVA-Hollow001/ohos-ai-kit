/**
 * ohos-bridge.mjs — Zero-dependency Node.js ESM SDK & CLI for ohos-cli-bridge (v1.0.0)
 *
 * Usage as module:
 *   import { OhosBridgeClient } from './ohos-bridge.mjs';
 *   const client = new OhosBridgeClient({ port: 19380 });
 *   console.log(await client.ping());
 *
 * Usage as CLI:
 *   node ohos-bridge.mjs --ping
 *   node ohos-bridge.mjs --info
 *   node ohos-bridge.mjs -- agy --version
 */
import net from 'node:net';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { pathToFileURL } from 'node:url';
import { StringDecoder } from 'node:string_decoder';

export const FRAME_STDIN = 0x00;
export const FRAME_STDOUT = 0x01;
export const FRAME_STDERR = 0x02;
export const FRAME_EXIT = 0x03;
export const FRAME_STDIN_EOF = 0x04;
export const FRAME_SIGNAL = 0x05;
export const MAX_FRAME_LEN = 16 * 1024 * 1024;

function validateRequest(token, cmd, cwd, args) {
  for (const [k, v] of [['token', token], ['cmd', cmd], ['cwd', cwd]]) {
    if (/[\t\r\n]/.test(String(v))) {
      throw new Error(`${k} must not contain tab or newline characters`);
    }
  }
  for (let i = 0; i < args.length; i++) {
    if (/[\r\n]/.test(String(args[i]))) {
      throw new Error(`arg[${i}] must not contain newline characters`);
    }
  }
}

export function encodeFrame(type, payload = Buffer.alloc(0)) {
  const data = Buffer.isBuffer(payload) ? payload : Buffer.from(payload);
  const hdr = Buffer.allocUnsafe(5);
  hdr.writeUInt8(type, 0);
  hdr.writeUInt32BE(data.length, 1);
  return Buffer.concat([hdr, data]);
}

export function resolveToken({ token, tokenFile } = {}) {
  if (token) return String(token).trim();
  if (tokenFile) {
    const content = fs.readFileSync(tokenFile, 'utf8').trim();
    if (content) return content;
    throw new Error(`Explicit tokenFile is empty: ${tokenFile}`);
  }
  if (process.env.OHOS_CLI_BRIDGE_TOKEN) {
    return process.env.OHOS_CLI_BRIDGE_TOKEN.trim();
  }
  const candidates = [];
  if (process.env.OHOS_CLI_BRIDGE_TOKEN_FILE) {
    candidates.push(process.env.OHOS_CLI_BRIDGE_TOKEN_FILE);
  }
  candidates.push(path.join(os.homedir(), '.local', 'share', 'ohos-cli-bridge.token'));
  for (const p of candidates) {
    try {
      const content = fs.readFileSync(p, 'utf8').trim();
      if (content) return content;
    } catch {
      // try next candidate
    }
  }
  throw new Error('No bridge token found (pass token/tokenFile, set OHOS_CLI_BRIDGE_TOKEN, or start bridge first)');
}

export class OhosBridgeClient {
  constructor(options = {}) {
    this.host = options.host ?? '127.0.0.1';
    this.port = Number(options.port ?? 19380);
    if (!Number.isInteger(this.port) || this.port < 1 || this.port > 65535) {
      throw new RangeError(`port must be 1..65535 (got ${options.port})`);
    }
    this.token = options.token ?? null;
    this.tokenFile = options.tokenFile ?? null;
    this.defaultCwd = options.defaultCwd ?? '';
    this.timeoutMs = Number(options.timeoutMs ?? 0);
  }

  _getToken() {
    return resolveToken({ token: this.token, tokenFile: this.tokenFile });
  }

  async ping() {
    const res = await this.exec('__ping', [], { closeStdin: true });
    if (res.exitCode !== 0) {
      throw new Error(res.stderr.trim() || `ping failed (exit=${res.exitCode})`);
    }
    return res.stdout.trim();
  }

  async info() {
    const res = await this.exec('__info', [], { closeStdin: true });
    if (res.exitCode !== 0) {
      throw new Error(res.stderr.trim() || `info failed (exit=${res.exitCode})`);
    }
    return JSON.parse(res.stdout);
  }

  exec(cmd, args = [], options = {}) {
    let token;
    const cwd = options.cwd ?? this.defaultCwd;
    try {
      token = this._getToken();
      validateRequest(token, cmd, cwd, args);
    } catch (err) {
      return Promise.reject(err);
    }
    const closeStdin = options.closeStdin !== false;
    const onStdout = options.onStdout ?? null;
    const onStderr = options.onStderr ?? null;
    const signal = options.signal ?? null;

    return new Promise((resolve, reject) => {
      const connOpts = { host: this.host, port: this.port };
      if (String(this.host).toLowerCase() === 'localhost') connOpts.family = 4;
      const sock = net.createConnection(connOpts);
      let rx = Buffer.alloc(0);
      const outChunks = [];
      const errChunks = [];
      const outDec = new StringDecoder('utf8');
      const errDec = new StringDecoder('utf8');
      let settled = false;

      const finish = (fn, val) => {
        if (settled) return;
        settled = true;
        if (timer) clearTimeout(timer);
        if (signal && onAbort) signal.removeEventListener('abort', onAbort);
        sock.destroy();
        fn(val);
      };

      const timeoutMs = options.timeoutMs ?? this.timeoutMs;
      const timer = timeoutMs > 0
        ? setTimeout(() => finish(reject, new Error(`bridge timeout after ${timeoutMs}ms`)), timeoutMs)
        : null;

      const onAbort = signal
        ? () => {
            const p = Buffer.allocUnsafe(4);
            p.writeUInt32BE(15, 0); // SIGTERM
            sock.write(encodeFrame(FRAME_SIGNAL, p));
          }
        : null;
      if (signal && onAbort) {
        if (signal.aborted) return finish(reject, new Error('aborted before connect'));
        signal.addEventListener('abort', onAbort, { once: true });
      }

      sock.on('connect', () => {
        const lines = [`${token}\t${cmd}\t${cwd}\t${args.length}`, ...args].join('\n') + '\n';
        sock.write(lines, 'utf8');
        if (options.stdin !== undefined && options.stdin !== null) {
          sock.write(encodeFrame(FRAME_STDIN, options.stdin));
        }
        if (closeStdin) {
          sock.write(encodeFrame(FRAME_STDIN_EOF));
        }
        if (options.onSession) {
          options.onSession({
            sendStdin: (data) => sock.write(encodeFrame(FRAME_STDIN, data)),
            closeStdin: () => sock.write(encodeFrame(FRAME_STDIN_EOF)),
            sendSignal: (signo) => {
              const p = Buffer.allocUnsafe(4);
              p.writeUInt32BE(signo >>> 0, 0);
              sock.write(encodeFrame(FRAME_SIGNAL, p));
            },
          });
        }
      });

      sock.on('data', (chunk) => {
        rx = Buffer.concat([rx, chunk]);
        while (rx.length >= 5) {
          const ftype = rx.readUInt8(0);
          const flen = rx.readUInt32BE(1);
          if (flen > MAX_FRAME_LEN) {
            return finish(reject, new Error(`bridge frame exceeds max length (${flen})`));
          }
          if (rx.length < 5 + flen) break;
          const payload = rx.subarray(5, 5 + flen);
          rx = rx.subarray(5 + flen);

          if (ftype === FRAME_STDOUT) {
            outChunks.push(payload);
            if (onStdout) {
              const txt = outDec.write(payload);
              if (txt) onStdout(txt, payload);
            }
          } else if (ftype === FRAME_STDERR) {
            errChunks.push(payload);
            if (onStderr) {
              const txt = errDec.write(payload);
              if (txt) onStderr(txt, payload);
            }
          } else if (ftype === FRAME_EXIT && flen === 8) {
            const tailOut = outDec.end();
            const tailErr = errDec.end();
            if (onStdout && tailOut) onStdout(tailOut, Buffer.alloc(0));
            if (onStderr && tailErr) onStderr(tailErr, Buffer.alloc(0));
            const exitCode = payload.readInt32BE(0);
            const sig = payload.readInt32BE(4);
            return finish(resolve, {
              stdout: Buffer.concat(outChunks).toString('utf8'),
              stderr: Buffer.concat(errChunks).toString('utf8'),
              exitCode,
              signal: sig,
            });
          }
        }
      });

      sock.on('error', (err) => finish(reject, err));
      sock.on('close', () => {
        if (!settled) {
          finish(reject, new Error('bridge connection closed before EXIT frame'));
        }
      });
    });
  }
}

async function runCli(argv) {
  const opts = { host: '127.0.0.1', port: 19380 };
  let modePing = false;
  let modeInfo = false;
  let cmdIdx = argv.length;

  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === '--') { cmdIdx = i + 1; break; }
    if (a === '--ping') { modePing = true; continue; }
    if (a === '--info') { modeInfo = true; continue; }
    if (a === '--host') {
      if (i + 1 >= argv.length) { console.error('error: --host requires a value'); return 2; }
      opts.host = argv[++i]; continue;
    }
    if (a === '--port') {
      if (i + 1 >= argv.length) { console.error('error: --port requires a value'); return 2; }
      opts.port = Number(argv[++i]); continue;
    }
    if (a === '--token') {
      if (i + 1 >= argv.length) { console.error('error: --token requires a value'); return 2; }
      opts.token = argv[++i]; continue;
    }
    if (a === '--token-file') {
      if (i + 1 >= argv.length) { console.error('error: --token-file requires a value'); return 2; }
      opts.tokenFile = argv[++i]; continue;
    }
    if (a === '--cwd') {
      if (i + 1 >= argv.length) { console.error('error: --cwd requires a value'); return 2; }
      opts.defaultCwd = argv[++i]; continue;
    }
    if (a === '-h' || a === '--help') {
      console.log('Usage: node ohos-bridge.mjs [--host ip] [--port p] [--token t|--token-file f] (--ping|--info|-- <cmd> [args...])');
      return 0;
    }
    cmdIdx = i;
    break;
  }

  const client = new OhosBridgeClient(opts);
  if (modePing) {
    console.log(await client.ping());
    return 0;
  }
  if (modeInfo) {
    console.log(JSON.stringify(await client.info(), null, 2));
    return 0;
  }
  if (cmdIdx >= argv.length) {
    console.error('error: specify --ping, --info, or -- <cmd> [args...]');
    return 2;
  }
  const cmd = argv[cmdIdx];
  const args = argv.slice(cmdIdx + 1);
  const res = await client.exec(cmd, args, {
    onStdout: (s) => process.stdout.write(s),
    onStderr: (s) => process.stderr.write(s),
  });
  return res.signal > 0 ? 128 + res.signal : res.exitCode;
}

if (process.argv[1] && import.meta.url === pathToFileURL(path.resolve(process.argv[1])).href) {
  runCli(process.argv.slice(2)).then(
    (code) => process.exit(code),
    (err) => { console.error(err.message || err); process.exit(1); }
  );
}
