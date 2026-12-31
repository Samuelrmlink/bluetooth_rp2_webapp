import test from 'node:test';
import assert from 'node:assert/strict';

import { encodeTar, parseTar, isUstarTar } from '../js/tar.js';
import { cborEncode, cborDecode } from '../js/cbor.js';
import {
  SMP_OP_READ_RSP,
  SMP_OP_WRITE_RSP,
  SMP_GROUP_OS,
  SMP_GROUP_IMAGE,
  MCUBOOT_MAGIC,
  isMcubootEnvelope,
  wrapMcubootEnvelope,
  unwrapMcubootEnvelope,
  RpcSmpAdapter,
  SmpClient,
  bytesToBase64,
  base64ToBytes,
} from '../js/smp.js';
import {
  OTA_SCHEMA,
  inspectOtaPackage,
  composeOtaTar,
  splitStagesIfNeeded,
  OtaRunner,
} from '../js/ota.js';
import { LineRpcClient, HttpWsTransport } from '../js/transports.js';
import { buildConfigFiles, buildTbybPolicy } from '../js/config.js';
import { BOARDS, getBoardById } from '../js/boards.js';
import { matchBoardAssets } from '../js/releases.js';

const WG_PRIV = 'AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=';
const WG_PUB  = 'ICAgICAgICAgICAgICAgICAgICAgICAgICAgICAgICA=';

function makeSmpResponseFrame(reqFrame, rspObj) {
  const op = reqFrame[0] & 0x07;
  const rspOp = op === 0 ? SMP_OP_READ_RSP : SMP_OP_WRITE_RSP;
  const body = cborEncode(rspObj);
  const out = new Uint8Array(8 + body.length);
  out[0] = (1 << 3) | rspOp;
  out[1] = 0;
  out[2] = (body.length >>> 8) & 0xff;
  out[3] = body.length & 0xff;
  out[4] = reqFrame[4];
  out[5] = reqFrame[5];
  out[6] = reqFrame[6];
  out[7] = reqFrame[7];
  out.set(body, 8);
  return out;
}

test('isUstarTar & parseTar configurable maxFileBytes', () => {
  const big = new Uint8Array(2 * 1024 * 1024);
  big[0] = 0x55;
  big[big.length - 1] = 0xaa;
  const tar = encodeTar([{ name: 'fw/btgw.bin', data: big }]);
  assert.equal(isUstarTar(tar), true);
  assert.equal(isUstarTar(new Uint8Array(512)), false);

  // Default 16 MiB limit accepts 2 MiB firmware
  const ok = parseTar(tar);
  assert.equal(ok.files.length, 1);
  assert.equal(ok.files[0].data.length, big.length);

  // Custom tight limit skips 2 MiB entry cleanly
  const tight = parseTar(tar, { maxFileBytes: 1024 * 1024 });
  assert.equal(tight.files.length, 0);
  assert.equal(tight.skipped.length, 1);
});

test('composeOtaTar + inspectOtaPackage round-trip, canonical order check, and corrupt SHA-256 rejection', async () => {
  const tbyb = buildTbybPolicy({
    wifi: { enabled: true, config: { mode: 'sta' } },
    wireguard: { enabled: true, config: { address: '10.255.255.30', netmask: '255.255.255.0', probe_ip: '10.255.255.1' } },
    tbyb: { mode: 'auto', timeout_s: 120 },
  });

  const composed = await composeOtaTar({
    target: { board: 'fruit-jam-riscv', arch: 'rp2350-riscv', pex_arch: 'h3' },
    version: '2.0.4920',
    cfgFiles: [{ path: 'cfg/hostname.json', bytes: '{"name":"fj-riscv"}' }],
    assets: [{ path: 'web/index.html.gz', bytes: new Uint8Array([0x1f, 0x8b, 0x08, 0x00, 0x42]) }],
    pex: [{ name: 'pebble_ui', file: 'pebble_ui.h3.pex', bytes: new Uint8Array(128).fill(0x33) }],
    fw: { file: 'btgw-2.0.4920.bin', bytes: new Uint8Array(256).fill(0x77) },
    tbyb,
    allowUnsigned: true,
  });

  assert.equal(composed.manifest.schema, OTA_SCHEMA);
  assert.ok(composed.minLfsFreeBytes > 0);
  assert.equal(isUstarTar(composed.tarBytes), true);

  const inspected = await inspectOtaPackage(composed.tarBytes);
  assert.equal(inspected.ok, true, inspected.errors.join('; '));
  assert.equal(inspected.format, 'tar');
  assert.equal(inspected.shaOk, true);
  assert.equal(inspected.manifest.target.arch, 'rp2350-riscv');
  assert.deepEqual(
    inspected.members.map((m) => m.path),
    ['manifest.json', 'cfg/hostname.json', 'assets/web/index.html.gz', 'pex/pebble_ui.h3.pex', 'fw/btgw-2.0.4920.bin'],
  );

  // Corrupt 1 byte of the firmware member payload -> SHA-256 verification MUST fail
  const tampered = new Uint8Array(composed.tarBytes);
  // Locate the 0x77 firmware block near the end (before the 1024-byte EOF zero blocks)
  const fwStart = tampered.length - 1024 - 512;
  tampered[fwStart] ^= 0xff;
  const badSha = await inspectOtaPackage(tampered);
  assert.equal(badSha.ok, false);
  assert.equal(badSha.shaOk, false);
  assert.ok(badSha.errors.some((e) => /SHA-256 mismatch/i.test(e)));

  // Non-canonical member ordering (fw/* placed before cfg/*) MUST be flagged
  const badOrderTar = encodeTar([
    { name: 'manifest.json', data: JSON.stringify(composed.manifest) },
    { name: 'fw/btgw-2.0.4920.bin', data: new Uint8Array(256).fill(0x77) },
    { name: 'cfg/hostname.json', data: '{"name":"fj-riscv"}' },
    { name: 'assets/web/index.html.gz', data: new Uint8Array([0x1f, 0x8b, 0x08, 0x00, 0x42]) },
    { name: 'pex/pebble_ui.h3.pex', data: new Uint8Array(128).fill(0x33) },
  ]);
  const badOrder = await inspectOtaPackage(badOrderTar);
  assert.equal(badOrder.ok, false);
  assert.ok(badOrder.errors.some((e) => /Non-canonical/i.test(e)));
});

test('MCUboot envelope wrap/unwrap round-trip and inspectOtaPackage auto-unwrap', async () => {
  const composed = await composeOtaTar({
    target: { board: 'pico2w-riscv', arch: 'rp2350-riscv', pex_arch: 'h3' },
    version: '2.1.4950',
    cfgFiles: [{ path: 'cfg/hostname.json', bytes: '{"name":"p2w-h3"}' }],
  });

  const wrapped = await wrapMcubootEnvelope(composed.tarBytes, '2.1.4950');
  assert.equal(isMcubootEnvelope(wrapped), true);
  assert.equal(new DataView(wrapped.buffer).getUint32(0, true), MCUBOOT_MAGIC);
  assert.equal(wrapped.length, 32 + composed.tarBytes.length + 40);

  const unwrapped = await unwrapMcubootEnvelope(wrapped);
  assert.equal(unwrapped.version, '2.1.4950');
  assert.equal(unwrapped.sha256.length, 32);
  assert.deepEqual(unwrapped.payload, composed.tarBytes);

  // inspectOtaPackage auto-detects MCUboot envelope and verifies inner .ota.tar
  const inspected = await inspectOtaPackage(wrapped);
  assert.equal(inspected.ok, true);
  assert.equal(inspected.format, 'mcuboot');
  assert.equal(inspected.mcuboot.version, '2.1.4950');
  assert.equal(inspected.manifest.version, '2.1.4950');

  // Corrupt payload byte -> unwrapMcubootEnvelope rejects SHA-256 mismatch
  const bad = new Uint8Array(wrapped);
  bad[40] ^= 0x01;
  await assert.rejects(() => unwrapMcubootEnvelope(bad), /SHA-?256 mismatch/i);
  const badInsp = await inspectOtaPackage(bad);
  assert.equal(badInsp.ok, false);
});

test('Mode C splitStagesIfNeeded chains sub-packages under LittleFS budget', async () => {
  const spec = {
    target: { board: 'picow', arch: 'rp2040-arm', pex_arch: 'm0' },
    version: '2.0.5000',
    cfgFiles: [{ path: 'cfg/hostname.json', bytes: '{"name":"picow-c"}' }],
    deletes: ['web/old.js.gz'],
    assets: [
      { path: 'web/a.js.gz', bytes: new Uint8Array(6000).fill(0x11) },
      { path: 'web/b.js.gz', bytes: new Uint8Array(6000).fill(0x22) },
      { path: 'web/c.js.gz', bytes: new Uint8Array(6000).fill(0x33) },
    ],
    fw: { file: 'btgw-2.0.5000.bin', bytes: new Uint8Array(1024).fill(0x44) },
    tbyb: { mode: 'auto', timeout_s: 120, gates: [] },
  };

  // Large budget -> single stage
  const single = await splitStagesIfNeeded(spec, 512 * 1024);
  assert.equal(single.length, 1);
  assert.equal(single[0].stageTotal, 1);

  // Tight budget (32 KB) -> splits into Stage 1 (delete + cfg + fw + tbyb) + Stages 2..N (assets)
  const stages = await splitStagesIfNeeded(spec, 32768);
  assert.ok(stages.length >= 3, `Expected >= 3 stages, got ${stages.length}`);
  assert.equal(stages[0].manifest.stage_chain.index, 1);
  assert.equal(stages[0].manifest.stage_chain.total, stages.length);
  assert.equal(stages[0].manifest.stage_chain.requires_pkg_id, '');
  assert.ok(stages[0].manifest.steps.some((s) => s.op === 'fw_flash'));
  assert.ok(stages[0].manifest.tbyb);

  for (let i = 1; i < stages.length; i++) {
    assert.equal(stages[i].manifest.stage_chain.index, i + 1);
    assert.equal(stages[i].manifest.stage_chain.requires_pkg_id, stages[i - 1].pkgId);
    assert.equal(stages[i].manifest.steps.some((s) => s.op === 'fw_flash'), false);
    assert.ok(stages[i].minLfsFreeBytes <= 32768);
    const check = await inspectOtaPackage(stages[i].tarBytes);
    assert.equal(check.ok, true, check.errors.join('; '));
  }
});

test('OtaRunner HTTP POST /api/ota streams progress, verifying events, TBYB state, and 409 base_mismatch', async () => {
  const pkg = await composeOtaTar({
    target: { board: 'fruit-jam-riscv', arch: 'rp2350-riscv' },
    version: '2.0.4920',
    cfgFiles: [{ path: 'cfg/hostname.json', bytes: '{"name":"fj"}' }],
    allowUnsigned: true,
  });

  // 1. Test 409 Conflict with base_mismatch / step_id / dst
  const conflictFetch = async (url) => {
    assert.match(url, /\/api\/ota\?.*stage=auto.*arm=1.*reboot=1.*allow_unsigned=1/);
    return {
      ok: false,
      status: 409,
      async json() {
        return { ok: false, error: 'base_mismatch', step_id: 'web-app-js', dst: 'web/js/app.js.gz' };
      },
    };
  };
  const http409 = new HttpWsTransport({ host: '192.168.8.1', fetchImpl: conflictFetch, WebSocketImpl: null });
  const runner409 = new OtaRunner({ transport: http409 });
  await assert.rejects(
    () => runner409.run(pkg.tarBytes, { allowUnsigned: true, waitForCompletion: false }),
    (err) => err.status === 409 && err.code === 'base_mismatch' && err.stepId === 'web-app-js' && err.dst === 'web/js/app.js.gz',
  );

  // 2. Test full HTTP upload + live Pipe events (verifying, trial_boot, confirm, done)
  let postedUrl = '';
  const listeners = new Set();
  const rpcCalls = [];
  const mockHttp = {
    kind: 'http',
    connected: true,
    onEvent(fn) { listeners.add(fn); return () => listeners.delete(fn); },
    async subscribe(topics) { rpcCalls.push({ op: 'sys.sub', topics }); },
    async postOtaRaw(_bytes, qs) {
      postedUrl = new URLSearchParams(qs).toString();
      // Emit verifying + trial_boot events right after upload
      setTimeout(() => {
        for (const fn of listeners) {
          fn({
            ev: 'ota.progress',
            pkg_id: pkg.pkgId,
            phase: 'verifying',
            step: 1,
            step_count: 3,
            step_id: 'web-app-js',
            step_op: 'verify_base',
            dst: 'web/js/app.js.gz',
            pct: 33,
          });
          fn({
            ev: 'ota.state',
            pkg_id: pkg.pkgId,
            phase: 'awaiting_confirm',
            tbyb_mode: 'manual',
            tbyb_remaining_s: 145,
            gates: [{ type: 'uplink', interface: 'wifi', state: 'pass' }],
          });
        }
      }, 5);
      return { ok: true, pkg_id: pkg.pkgId, mode: 'sd', phase: 'verifying' };
    },
    async call(op, params) {
      rpcCalls.push({ op, params });
      if (op === 'ota.confirm') {
        setTimeout(() => {
          for (const fn of listeners) {
            fn({ ev: 'ota.done', ok: true, pkg_id: pkg.pkgId, phase: 'complete', version: '2.0.4920', steps_done: 3 });
          }
        }, 5);
        return { confirmed: true };
      }
      if (op === 'ota.status') return { pkg: { pkg_id: pkg.pkgId, phase: 'awaiting_confirm' } };
      return {};
    },
  };

  const progressEvents = [];
  const stateEvents = [];
  let doneEvent = null;
  const runner = new OtaRunner({
    transport: mockHttp,
    reconnectPollMs: 50,
    onProgress: (p) => progressEvents.push(p),
    onState: (s) => {
      stateEvents.push(s);
      if (s.phase === 'awaiting_confirm') {
        runner.confirm();
      }
    },
    onDone: (d) => { doneEvent = d; },
  });

  const res = await runner.run(pkg.tarBytes, { allowUnsigned: true, waitForCompletion: true });
  assert.equal(res.ok, true);
  assert.match(postedUrl, /stage=auto/);
  const verifyEv = progressEvents.find((e) => e.phase === 'verifying');
  assert.ok(verifyEv, 'verifying event should be surfaced');
  assert.equal(verifyEv.file, 'web/js/app.js.gz');
  assert.equal(verifyEv.index, 1);
  assert.equal(verifyEv.total, 3);
  assert.ok(stateEvents.some((s) => s.phase === 'awaiting_confirm' && s.uiPhase === 'trial_boot'));
  assert.equal(doneEvent?.ok, true);
  assert.ok(rpcCalls.some((c) => c.op === 'ota.confirm'));
});

test('OtaRunner SD staging (PUT /api/sd + ota.apply) and abort()', async () => {
  const pkg = await composeOtaTar({
    target: { board: 'fruit-jam' },
    version: '2.0.4925',
    cfgFiles: [{ path: 'cfg/hostname.json', bytes: '{"name":"sd-test"}' }],
  });

  const ops = [];
  const mockSdHttp = {
    kind: 'http',
    connected: true,
    onEvent() { return () => {}; },
    async subscribe() {},
    async putSdFile(relPath, bytes) {
      ops.push({ kind: 'putSd', relPath, len: bytes.length });
      return { ok: true };
    },
    async call(op, params) {
      ops.push({ kind: 'rpc', op, params });
      if (op === 'ota.abort') return { aborted: true };
      return { ok: true, phase: 'staging' };
    },
  };

  const runner = new OtaRunner({ transport: mockSdHttp, reconnectPollMs: 40 });
  const r = await runner.run(pkg.tarBytes, { mode: 'sd-put', waitForCompletion: false });
  assert.equal(r.ok, true);
  assert.equal(ops[0].kind, 'putSd');
  assert.match(ops[0].relPath, /^ota\/.*\.ota\.tar$/);
  assert.equal(ops[1].op, 'ota.apply');
  assert.match(ops[1].params.path, /^sd:\/ota\/.*\.ota\.tar$/);

  await runner.abort();
  assert.ok(ops.some((o) => o.op === 'ota.abort'));
});

test('RpcSmpAdapter + LineRpcClient uploads MCUboot-wrapped .ota.tar via smp.call and resets', async () => {
  const pkg = await composeOtaTar({
    target: { board: 'pico2w', arch: 'rp2350-arm' },
    version: '2.0.4930',
    cfgFiles: [{ path: 'cfg/hostname.json', bytes: '{"name":"smp-node"}' }],
  });

  const receivedChunks = [];
  let armedHash = null;
  let didReset = false;
  const subscribed = [];
  let rpc;

  // Wire a LineRpcClient to an in-memory mock MCUmgr responder
  rpc = new LineRpcClient({
    sendLine(line) {
      const msg = JSON.parse(line);
      if (msg.op === 'sys.sub') {
        subscribed.push(...msg.params.events);
        rpc.handleLine(JSON.stringify({ id: msg.id, ok: true, result: { events: msg.params.events } }));
        return Promise.resolve();
      }
      if (msg.op === 'smp.call') {
        const reqBytes = base64ToBytes(msg.params.frame);
        const group = (reqBytes[4] << 8) | reqBytes[5];
        const cmdId = reqBytes[7];
        const body = cborDecode(reqBytes.subarray(8));
        let rspObj = { rc: 0 };

        if (group === SMP_GROUP_OS && cmdId === 6) {
          rspObj = { buf_size: 512, buf_count: 1 };
        } else if (group === SMP_GROUP_IMAGE && cmdId === 1) {
          receivedChunks.push({ off: body.off, data: body.data });
          rspObj = { rc: 0, off: body.off + body.data.length };
        } else if (group === SMP_GROUP_IMAGE && cmdId === 0) {
          armedHash = body.hash;
          rspObj = { rc: 0 };
        } else if (group === SMP_GROUP_OS && cmdId === 5) {
          didReset = true;
          rspObj = { rc: 0 };
        }

        const rspFrame = makeSmpResponseFrame(reqBytes, rspObj);
        rpc.handleLine(JSON.stringify({ id: msg.id, ok: true, result: { frame: bytesToBase64(rspFrame) } }));
        return Promise.resolve();
      }
      return Promise.resolve();
    },
  });

  // Verify LineRpcClient dispatches Pipe events cleanly
  const gotEvents = [];
  rpc.onEvent((ev) => gotEvents.push(ev));
  rpc.handleLine(JSON.stringify({ ev: 'ota.progress', phase: 'verifying', step: 1, step_count: 2 }));
  assert.equal(gotEvents.length, 1);
  assert.equal(gotEvents[0].phase, 'verifying');

  const runner = new OtaRunner({ transport: rpc });
  const runRes = await runner.run(pkg.tarBytes, { mode: 'smp', waitForCompletion: false });
  assert.equal(runRes.ok, true);
  assert.deepEqual(subscribed, ['ota.progress', 'ota.state', 'ota.done']);
  assert.equal(didReset, true);
  assert.ok(armedHash instanceof Uint8Array && armedHash.length === 32);

  // Reassemble uploaded MCUboot bytes and verify they unwrap back to the exact .ota.tar!
  const totalLen = receivedChunks.reduce((n, c) => n + c.data.length, 0);
  const uploaded = new Uint8Array(totalLen);
  for (const c of receivedChunks) uploaded.set(c.data, c.off);
  const unwrapped = await unwrapMcubootEnvelope(uploaded);
  assert.deepEqual(unwrapped.payload, pkg.tarBytes);
  assert.deepEqual(unwrapped.sha256, armedHash);
});

test('buildConfigFiles & buildTbybPolicy auto-seed icmp_ping from wireguard.probe_ip', () => {
  const state = {
    hostname: { enabled: true, name: 'btgw-wg' },
    wifi: {
      enabled: true,
      config: { mode: 'auto', coex: 'window', ap_ssid: 'BTGW-Setup', ap_psk: 'btgw-setup', nets: [{ ssid: 'Lab', psk: 'password123' }] },
    },
    wireguard: {
      enabled: true,
      config: {
        private_key: WG_PRIV,
        peer_public_key: WG_PUB,
        address: '10.255.255.30',
        netmask: '255.255.255.0',
        allowed_ip: '0.0.0.0',
        allowed_mask: '0.0.0.0',
        endpoint: '203.0.113.7',
        endpoint_port: 51820,
        listen_port: 51820,
        keepalive: 25,
        probe_ip: '10.255.255.1',
      },
    },
    tbyb: { mode: 'hybrid', timeout_s: 240, require_gates_for_manual: true },
  };

  const cfg = buildConfigFiles(state);
  assert.equal(cfg.ok, true);
  assert.deepEqual(cfg.files.map((f) => f.path), ['cfg/hostname.json', 'cfg/wifi.json', 'cfg/wireguard.json']);
  assert.ok(cfg.files.every((f) => f.bytes instanceof Uint8Array && f.bytes.length > 0));

  const policy = buildTbybPolicy(state);
  assert.equal(policy.mode, 'hybrid');
  assert.equal(policy.timeout_s, 240);
  assert.equal(policy.require_gates_for_manual, true);
  assert.equal(policy.revert_configs_on_fail, true);
  assert.ok(policy.gates.some((g) => g.type === 'uplink' && g.interface === 'wifi'));
  const ping = policy.gates.find((g) => g.type === 'icmp_ping');
  assert.ok(ping, 'Expected icmp_ping gate auto-seeded from wireguard.probe_ip');
  assert.equal(ping.host, '10.255.255.1');
});

test('rp2350-riscv board catalog metadata and matchBoardAssets (.ota.tar, .ota.mcuboot.bin, factory)', () => {
  const fjRiscv = getBoardById('fruit-jam-riscv');
  const p2wRiscv = getBoardById('pico2w-riscv');
  assert.equal(fjRiscv.arch, 'rp2350-riscv');
  assert.equal(fjRiscv.pexArch, 'h3');
  assert.equal(fjRiscv.lfsOffset, 0x310000);
  assert.equal(fjRiscv.lfsSize, 12208 * 1024);
  assert.equal(p2wRiscv.arch, 'rp2350-riscv');
  assert.equal(p2wRiscv.pexArch, 'h3');
  assert.equal(p2wRiscv.lfsOffset, 0x250000);
  assert.equal(p2wRiscv.lfsSize, 1200 * 1024);

  // Every board in BOARDS has arch, pexArch, and numeric flash geometry fields
  for (const b of BOARDS) {
    assert.ok(b.arch, `${b.id} missing arch`);
    assert.ok(b.pexArch, `${b.id} missing pexArch`);
    assert.equal(typeof b.lfsOffset, 'number', `${b.id} missing lfsOffset`);
    assert.equal(typeof b.lfsSize, 'number', `${b.id} missing lfsSize`);
    assert.equal(typeof b.pexOffset, 'number', `${b.id} missing pexOffset`);
    assert.equal(typeof b.pexSize, 'number', `${b.id} missing pexSize`);
  }

  const rel = {
    tag_name: 'v2.0.4920',
    assets: [
      { name: 'btgw-fruit-jam-riscv-v2.0.4920-factory.uf2', size: 2200000, browser_download_url: 'https://x/fj-h3-factory.uf2' },
      { name: 'btgw-fruit-jam-riscv-v2.0.4920.ota.tar', size: 1400000, browser_download_url: 'https://x/fj-h3.ota.tar' },
      { name: 'btgw-fruit-jam-riscv-v2.0.4920.ota.mcuboot.bin', size: 1400072, browser_download_url: 'https://x/fj-h3.ota.mcuboot.bin' },
      { name: 'btgw-xiao-esp32c5-psram-v2.0.4920-factory.bin', size: 1900000, browser_download_url: 'https://x/c5-factory.bin' },
      { name: 'btgw-xiao-esp32c5-psram-v2.0.4920.ota.tar', size: 1100000, browser_download_url: 'https://x/c5.ota.tar' },
      { name: 'btgw-xiao-esp32c5-psram-v2.0.4920.ota.mcuboot.bin', size: 1100072, browser_download_url: 'https://x/c5.ota.mcuboot.bin' },
    ],
  };

  const mFj = matchBoardAssets('fruit-jam-riscv', rel);
  assert.equal(mFj.factoryImage?.name, 'btgw-fruit-jam-riscv-v2.0.4920-factory.uf2');
  assert.equal(mFj.otaTar?.name, 'btgw-fruit-jam-riscv-v2.0.4920.ota.tar');
  assert.equal(mFj.otaMcuboot?.name, 'btgw-fruit-jam-riscv-v2.0.4920.ota.mcuboot.bin');

  const mC5 = matchBoardAssets('xiao-esp32c5-psram', rel);
  assert.equal(mC5.factoryImage?.name, 'btgw-xiao-esp32c5-psram-v2.0.4920-factory.bin');
  assert.equal(mC5.firmware?.name, 'btgw-xiao-esp32c5-psram-v2.0.4920-factory.bin');
  assert.equal(mC5.otaTar?.name, 'btgw-xiao-esp32c5-psram-v2.0.4920.ota.tar');
  assert.equal(mC5.otaMcuboot?.name, 'btgw-xiao-esp32c5-psram-v2.0.4920.ota.mcuboot.bin');
});
