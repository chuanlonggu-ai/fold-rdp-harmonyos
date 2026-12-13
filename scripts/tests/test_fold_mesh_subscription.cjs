// Run the production ArkTS service with controlled HarmonyOS events and a native dial recorder.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const { test } = require('node:test');
const ts = require(path.join(process.env.DEVECO_ROOT || '/Applications/DevEco-Studio.app/Contents',
  'tools/ohpm/node_modules/typescript'));
const source = fs.readFileSync(path.join(__dirname,
  '../../entry/src/main/ets/services/FoldMeshDialService.ets'), 'utf8');
const { outputText } = ts.transpileModule(source, {
  compilerOptions: { target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.CommonJS }
});
const nextTurn = () => new Promise(resolve => setImmediate(resolve));

test('cold dials wait for one subscription, and a failed registration can be retried', async () => {
  let register, receive, dial;
  const registrations = [], sent = [], completed = [], timers = new Map();
  let timerId = 0;
  const provider = 'local.linkmesh.client';
  const resultEvent = provider + '.MESH_DIAL_RESULT_V1';
  const manager = {
    createSubscriberSync(info) {
      assert.equal(info.publisherBundleName, provider);
      assert.deepEqual([...info.events], [resultEvent]);
      const sub = {};
      registrations.push(sub);
      return sub;
    },
    subscribeToEvent(sub, handler) {
      receive = handler;
      return new Promise((resolve, reject) => { register = { resolve, reject }; });
    },
    // Prior callback API. Registration and event delivery are both asynchronous.
    subscribe(sub, handler) {
      register = { reject: err => handler(err), resolve() {} };
      receive = data => handler(undefined, data);
    },
    publish(event, options) {
      assert.equal(options.bundleName, provider);
      assert.equal(event, 'local.foldrdp.client.MESH_DIAL_V1');
      sent.push(options.parameters.requestId);
    }
  };
  const native = {
    installMeshDialPublisher(fn) { dial = fn; return true; },
    completeMeshDial(...args) { completed.push(args); }
  };
  const modules = { '@ohos.commonEventManager': { default: manager }, 'librdpnapi.so': { default: native } };
  const exports = {};
  vm.runInNewContext(outputText, { exports, require: id => modules[id],
    setTimeout: fn => { timers.set(++timerId, fn); return timerId; }, clearTimeout: id => timers.delete(id) });
  exports.FoldMeshDialService.install();
  const [first, second, allowed, denied, late] = ['a','b','c','d','e'].map(char => char.repeat(64));
  dial(first, 'one.test', 5900, 5000);
  dial(second, 'two.test', 5900, 5000);
  assert.equal(registrations.length, 1);
  assert.deepEqual(sent, []);
  register.reject(Object.assign(new Error('service unavailable'), { code: 1500008 }));
  await nextTurn();
  assert.deepEqual(completed, [first, second].map(id => [id, 0, '', '', 'service']));
  assert.equal(timers.size, 0);

  dial(late, 'expired.test', 5900, 5000);
  for (const expire of [...timers.values()]) expire();
  dial(allowed, 'one.test', 5900, 5000);
  dial(denied, 'two.test', 5900, 5000);
  assert.equal(registrations.length, 2);
  register.resolve();
  await nextTurn();
  assert.deepEqual(sent, [allowed, denied]);
  const reply = (parameters, bundleName) => receive({ event: resultEvent, parameters, bundleName });
  reply({ requestId: denied, port: 0, reason: 'grant' }, 'wrong.publisher');
  assert.equal(completed.length, 3);
  reply({ requestId: allowed, pending: true });
  reply({ requestId: denied, port: 0, reason: 'grant' }, provider);
  const offer = { requestId: allowed, port: 12345, clientProof: '1'.repeat(64), serverProof: '2'.repeat(64) };
  reply(offer);
  assert.deepEqual(completed.slice(2), [[late, 0, '', '', 'service'], [denied, 0, '', '', 'grant'],
    [allowed, offer.port, offer.clientProof, offer.serverProof]]);
});

test('system VPN port checks run without a BackToPC publisher', async () => {
  const calls = [];
  const native = { probeMeshVnc(host, port, systemVpn) {
    calls.push([host, port, systemVpn]);
    return Promise.resolve('rfb');
  }, installMeshDialPublisher() { calls.push('unexpected broker setup'); } };
  const exports = {};
  vm.runInNewContext(outputText, { exports, require: id =>
    id === 'librdpnapi.so' ? { default: native } : {} });
  assert.equal(await exports.FoldMeshDialService.probeVnc('mac.example', 5900, true), 'rfb');
  assert.deepEqual(calls, [['mac.example', 5900, true]]);
});

test('ordinary VNC never installs the optional provider for a default port probe', async () => {
  const calls = [];
  const native = {
    probeMeshVnc(host, port, systemVpn) {
      calls.push([host, port, systemVpn]);
      return Promise.resolve('rfb');
    },
    installMeshDialPublisher() { throw Error('unexpected provider installation'); }
  };
  const exports = {};
  vm.runInNewContext(outputText, { exports, require: id =>
    id === 'librdpnapi.so' ? { default: native } : {} });
  assert.equal(await exports.FoldMeshDialService.probeVnc('desk.test', 5900), 'rfb');
  assert.deepEqual(calls, [['desk.test', 5900, true]]);
});

test('plaintext confirmation follows the actual carrier while TLS pins remain stable', () => {
  // The desktop Hypium preview supplies an empty digest. Execute the real
  // endpoint policy here with the same SHA-256 operation supplied by Node.
  const crypto = require('node:crypto');
  const dir = path.join(__dirname, '../../entry/src/main/ets/services');
  const cache = new Map();
  function loadFile(file) {
    if (cache.has(file)) return cache.get(file);
    const result = {};
    cache.set(file, result);
    const compiled = ts.transpileModule(fs.readFileSync(file, 'utf8'), {
      compilerOptions: { target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.CommonJS }
    });
    function resolve(id) {
      if (id === '@kit.ArkTS') return { util: { TextEncoder } };
      if (id === '@kit.CryptoArchitectureKit') return { cryptoFramework: {
        createMd(algorithm) {
          assert.equal(algorithm, 'SHA256');
          const hash = crypto.createHash('sha256');
          return { updateSync(blob) { hash.update(blob.data); }, digestSync() { return { data: hash.digest() }; } };
        }
      } };
      if (!id.startsWith('.')) throw Error('unexpected dependency: ' + id);
      return loadFile(path.resolve(path.dirname(file), id + '.ets'));
    }
    vm.runInNewContext(compiled.outputText, { exports: result, require: resolve, TextEncoder, Uint8Array });
    return result;
  }
  const { resolveVncTlsEndpoint } = loadFile(path.join(dir, 'VncTlsEndpointPolicy.ets'));
  const base = { id:'local', userId:'test', storeIdentityFingerprint:'e'.repeat(64), host:'desk.test',
    port:5900, label:'Test', username:'', gatewayId:'', transport:'direct_tcp', repeaterMode:'mode12', targetId:'' };
  function fingerprint(policy,tls) {
    const ep=resolveVncTlsEndpoint({...base, securityPolicy:policy, tls},null);
    assert.equal(ep.ok,true);
    assert.match(ep.endpointBindingFingerprint,/^[a-f0-9]{64}$/);
    return ep.endpointBindingFingerprint;
  }
  assert.notEqual(fingerprint('system_vpn',false),fingerprint('backtopc',false));
  assert.equal(fingerprint('trusted_network',false),fingerprint('system_vpn',false));
  assert.equal(fingerprint('system_vpn',true),fingerprint('backtopc',true));
});
