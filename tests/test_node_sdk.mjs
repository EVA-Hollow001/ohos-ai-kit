import assert from 'node:assert/strict';
import { OhosBridgeClient } from '../sdk/node/ohos-bridge.mjs';

const port = Number(process.argv[2]);
const token = process.argv[3];
const tokenFile = process.argv[4];

const client = new OhosBridgeClient({ port, token });

// 1. ping
const pong = await client.ping();
assert.ok(pong.startsWith('PONG ohos-cli-bridge/1.0.0'), pong);
console.log('  [PASS] node ping');

// 2. info
const info = await client.info();
assert.equal(info.version, '1.0.0');
assert.equal(info.protocol, 1);
assert.equal(info.port, port);
console.log('  [PASS] node info');

// 3. echo + stdin + stderr + streaming
let streamed = '';
const res = await client.exec('echo-demo', ['--node', '中文参数'], {
  cwd: '/var/tmp',
  stdin: 'node-stdin-ok',
  onStdout: (s) => { streamed += s; },
});
assert.equal(res.exitCode, 0);
assert.ok(res.stdout.includes('cwd=/var/tmp'));
assert.ok(res.stdout.includes('中文参数'));
assert.ok(res.stdout.includes('node-stdin-ok'));
assert.ok(res.stderr.includes('sample-stderr'));
assert.equal(streamed, res.stdout);
console.log('  [PASS] node echo + utf8 args + stdin + stderr + fragmented reassembly');

// 4. non-zero exit
const fail = await client.exec('fail-demo');
assert.equal(fail.exitCode, 42);
assert.ok(fail.stderr.includes('boom'));
console.log('  [PASS] node non-zero exit code');

// 5. signal frame forwarding
const sigRes = await client.exec('sig-demo', [], {
  closeStdin: false,
  onSession: (session) => {
    setTimeout(() => session.sendSignal(15), 20);
  },
});
assert.equal(sigRes.signal, 15);
console.log('  [PASS] node signal frame (SIGTERM=15)');

// 6. bad token
const bad = new OhosBridgeClient({ port, token: 'wrong-token' });
await assert.rejects(() => bad.ping(), /unauthorized token/);
console.log('  [PASS] node unauthorized token rejected');

// 7. allowlist rejection
const deny = await client.exec('cat');
assert.equal(deny.exitCode, 126);
assert.ok(deny.stderr.includes('command not allowed'));
console.log('  [PASS] node allowlist rejection');

// 8. explicit tokenFile overrides env OHOS_CLI_BRIDGE_TOKEN
const tfClient = new OhosBridgeClient({ port, tokenFile });
const tfPong = await tfClient.ping();
assert.ok(tfPong.startsWith('PONG ohos-cli-bridge/1.0.0'), tfPong);
console.log('  [PASS] node explicit tokenFile overrides env');

// 9. multibyte UTF-8 (CJK + emoji) across 3-byte frames via StringDecoder
let uStreamed = '';
const uRes = await client.exec('utf8-demo', [], {
  onStdout: (s) => { uStreamed += s; },
});
assert.ok(!uRes.stdout.includes('\ufffd'), 'stdout had U+FFFD');
assert.ok(!uStreamed.includes('\ufffd'), 'onStdout stream had U+FFFD');
assert.ok(uRes.stdout.includes('中文🚀端到端校验'));
assert.equal(uStreamed, uRes.stdout);
console.log('  [PASS] node utf8 multibyte 3-byte streaming');

// 10. control-char protocol smuggling rejected
await assert.rejects(() => client.exec('echo-demo', ['bad\narg']), /newline/);
await assert.rejects(() => client.exec('echo\tbad'), /tab|newline/);
console.log('  [PASS] node control-char smuggling rejected');

// 11. oversized frame rejected (> 16 MiB)
await assert.rejects(() => client.exec('huge-frame-demo'), /max length/);
console.log('  [PASS] node oversized frame rejected');

// 12. port validation & localhost connect
for (const badPort of [0, 70000, Number.NaN]) {
  assert.throws(() => new OhosBridgeClient({ port: badPort, token }), RangeError);
}
const localClient = new OhosBridgeClient({ host: 'localhost', port, token });
assert.ok((await localClient.ping()).startsWith('PONG ohos-cli-bridge/1.0.0'));
console.log('  [PASS] node port validation & localhost connect');
