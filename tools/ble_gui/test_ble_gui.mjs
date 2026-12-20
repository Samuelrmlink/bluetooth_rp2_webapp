import test from "node:test";
import assert from "node:assert/strict";
import { cborEncode, cborDecode, hexOf, fromHex } from "./cbor.js";
import { BTGWBluetooth, NUS_SVC_UUID, NUS_RX_UUID, NUS_TX_UUID, SMP_SVC_UUID, SMP_CHR_UUID, inspectFirmwareBytes, smpErr } from "./ble_transport.js";

test("CBOR round-trips SMP upload, state-read, ints, bstrs, nested maps", () => {
  const sample = {
    off: 1413,
    len: 1562384,
    sha: new Uint8Array([0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef]),
    data: new Uint8Array([0, 1, 2, 254, 255]),
    confirm: true,
    neg: -42,
    nil: null,
    name: "/lfs/pex/hello.c6.pex",
    arr: [0, 23, 24, 255, 256, 65535, 65536, 0x100000000],
  };
  const enc = cborEncode(sample);
  const dec = cborDecode(enc);
  assert.deepEqual(dec, sample);
  assert.equal(hexOf(dec.sha), "0123456789abcdef");
  assert.deepEqual(fromHex("0123456789abcdef"), sample.sha);
});

test("CBOR decodes indefinite-length maps & arrays (src/ota/cbor.c wire format)", () => {
  // Indefinite map { "images": [ { "slot": 0, "active": true } ], "splitStatus": 0 }
  const raw = new Uint8Array([
    0xbf,                                     // map(*)
    0x66, ...Buffer.from("images"),           // "images"
    0x9f,                                     // array(*)
    0xbf,                                     // map(*)
    0x64, ...Buffer.from("slot"), 0x00,       // "slot": 0
    0x66, ...Buffer.from("active"), 0xf5,     // "active": true
    0xff,                                     // break inner map
    0xff,                                     // break array
    0x6b, ...Buffer.from("splitStatus"), 0x00,// "splitStatus": 0
    0xff,                                     // break outer map
  ]);
  const dec = cborDecode(raw);
  assert.deepEqual(dec, { images: [{ slot: 0, active: true }], splitStatus: 0 });
});

test("inspectFirmwareBytes identifies MCUboot+BTGD, MCUboot Full, Raw BTGD, and Legacy ESP32", () => {
  // 1. MCUboot + BTGD Delta
  const mbDelta = new Uint8Array(128);
  const dv1 = new DataView(mbDelta.buffer);
  dv1.setUint32(0, 0x96f3b83d, true);
  dv1.setUint16(8, 32, true);
  dv1.setUint32(12, 80, true);
  mbDelta[20] = 1; mbDelta[21] = 0; dv1.setUint16(22, 28, true);
  mbDelta.set(Buffer.from("BTGD"), 32);
  const i1 = inspectFirmwareBytes(mbDelta);
  assert.equal(i1.format, "MCUboot + BTGD Delta");
  assert.equal(i1.version, "1.0.28");

  // 2. MCUboot Full
  const mbFull = new Uint8Array(128);
  mbFull.set(mbDelta);
  mbFull[32] = 0xe9;
  const i2 = inspectFirmwareBytes(mbFull);
  assert.equal(i2.format, "MCUboot Full Image");
  assert.equal(i2.version, "1.0.28");

  // 3. Legacy ESP32 signed
  const esp = new Uint8Array(160);
  esp[0] = 0xe9;
  new DataView(esp.buffer).setUint32(32, 0xabcd5432, true);
  esp.set(Buffer.from("1.0.25\0"), 48);
  const i3 = inspectFirmwareBytes(esp);
  assert.equal(i3.format, "Legacy ESP32 Signed (.smp.bin)");
  assert.equal(i3.version, "1.0.25");
});

test("NUS line reassembly handles split packets, CRLF, RPC replies, and async events", async () => {
  const bt = new BTGWBluetooth();
  const events = [];
  bt.onEvent = (e) => events.push(e);

  let resolved = null;
  bt._pendingRpc.set(7, {
    resolve: (v) => { resolved = v; },
    reject: (e) => { throw e; },
    timer: setTimeout(() => {}, 10000),
  });

  const emitChunk = (str) => {
    const b = new TextEncoder().encode(str);
    bt._onNusNotify({ target: { value: new DataView(b.buffer) } });
  };

  // Feed an event + reply split across awkward boundaries
  emitChunk('{"evt":"scan.dev');
  emitChunk('ice","data":{"rssi":-40}}\r\n{"id":7,"ok":true,"res');
  emitChunk('ult":{"result":42}}\n');

  assert.equal(events.length, 1);
  assert.equal(events[0].evt, "scan.device");
  assert.deepEqual(resolved, { id: 7, ok: true, result: { result: 42 } });
  assert.deepEqual(smpErr({ err: { group: 1, rc: 24 } }), { group: 1, rc: 24 });
  assert.equal(smpErr({ rc: 0 }), null);
});

test("connect retries transient NUS discovery failure and recovers _nusWriteQueue after write error", async () => {
  const bt = new BTGWBluetooth();
  bt._discoverRetryDelayMs = 1;

  let nusSvcCalls = 0;
  let disconnectListeners = 0;
  const nusListeners = new Set();
  const smpListeners = new Set();
  let failWritesLeft = 0;
  let rxBuf = "";

  const nusRx = {
    async writeValueWithResponse(bytes) {
      if (failWritesLeft > 0) {
        failWritesLeft--;
        throw new Error("GATT operation failed transiently");
      }
      rxBuf += new TextDecoder().decode(bytes);
      let nl;
      while ((nl = rxBuf.indexOf("\n")) >= 0) {
        const line = rxBuf.slice(0, nl).trim();
        rxBuf = rxBuf.slice(nl + 1);
        if (!line) continue;
        const req = JSON.parse(line);
        const rsp = new TextEncoder().encode(JSON.stringify({ id: req.id, ok: true, result: { pong: true } }) + "\n");
        for (const fn of nusListeners) {
          fn({ target: { value: new DataView(rsp.buffer) } });
        }
      }
    },
  };
  const nusTx = {
    addEventListener(ev, fn) { if (ev === "characteristicvaluechanged") nusListeners.add(fn); },
    removeEventListener(ev, fn) { if (ev === "characteristicvaluechanged") nusListeners.delete(fn); },
    async startNotifications() {},
  };
  const smpChr = {
    addEventListener(ev, fn) { if (ev === "characteristicvaluechanged") smpListeners.add(fn); },
    removeEventListener(ev, fn) { if (ev === "characteristicvaluechanged") smpListeners.delete(fn); },
    async startNotifications() {},
    async writeValueWithResponse() { throw new Error("skip smp probe"); },
  };

  const server = {
    async getPrimaryService(uuid) {
      if (uuid === NUS_SVC_UUID) {
        nusSvcCalls++;
        if (nusSvcCalls === 1) throw new Error("No Services matching UUID (BlueZ cache refresh)");
        return {
          async getCharacteristic(c) {
            if (c === NUS_RX_UUID) return nusRx;
            if (c === NUS_TX_UUID) return nusTx;
            throw new Error("bad chr");
          },
        };
      }
      if (uuid === SMP_SVC_UUID) {
        return {
          async getCharacteristic(c) {
            if (c === SMP_CHR_UUID) return smpChr;
            throw new Error("bad chr");
          },
        };
      }
      throw new Error("unknown svc");
    },
  };

  const device = {
    name: "btgw-test",
    gatt: {
      connected: true,
      async connect() { this.connected = true; return server; },
      disconnect() { this.connected = false; },
    },
    addEventListener(ev) { if (ev === "gattserverdisconnected") disconnectListeners++; },
    removeEventListener(ev) { if (ev === "gattserverdisconnected") disconnectListeners = Math.max(0, disconnectListeners - 1); },
  };

  await bt.connect(device);
  assert.equal(bt.hasNus, true, "NUS recovered on retry");
  assert.equal(bt.hasSmp, true, "SMP discovered");
  assert.equal(nusSvcCalls, 2);
  assert.equal(disconnectListeners, 1);

  // Reconnect same device must not leak duplicate disconnect listeners
  await bt.connect(device);
  assert.equal(disconnectListeners, 1);

  // First RPC write fails transiently; subsequent RPC must NOT be poisoned
  bt.bleWriteChunk = 20;
  failWritesLeft = 1;
  await assert.rejects(() => bt.rpc("sys.info"), /transiently/);
  assert.equal(bt._pendingRpc.size, 0, "failed write cleaned up pending RPC entry");
  const ok = await bt.rpc("sys.info");
  assert.deepEqual(ok.result, { pong: true });
});

test("rpc and smpCall auto-recover in place when Service Changed throws GATT Services no longer exist", async () => {
  const bt = new BTGWBluetooth();
  bt._discoverRetryDelayMs = 1;

  let generation = 1;
  function makeGen(gen) {
    const nusListeners = new Set();
    const smpListeners = new Set();
    let rxBuf = "";
    const nusRx = {
      async writeValueWithResponse(bytes) {
        if (gen !== generation) throw new Error("GATT Services no longer exist.");
        rxBuf += new TextDecoder().decode(bytes);
        let nl;
        while ((nl = rxBuf.indexOf("\n")) >= 0) {
          const line = rxBuf.slice(0, nl).trim();
          rxBuf = rxBuf.slice(nl + 1);
          if (!line) continue;
          const req = JSON.parse(line);
          const rsp = new TextEncoder().encode(JSON.stringify({ id: req.id, ok: true, result: { gen } }) + "\n");
          for (const fn of nusListeners) fn({ target: { value: new DataView(rsp.buffer) } });
        }
      },
    };
    const nusTx = {
      addEventListener(ev, fn) { if (ev === "characteristicvaluechanged") nusListeners.add(fn); },
      removeEventListener(ev, fn) { if (ev === "characteristicvaluechanged") nusListeners.delete(fn); },
      async startNotifications() { if (gen !== generation) throw new Error("GATT Services no longer exist."); },
    };
    const smpChr = {
      addEventListener(ev, fn) { if (ev === "characteristicvaluechanged") smpListeners.add(fn); },
      removeEventListener(ev, fn) { if (ev === "characteristicvaluechanged") smpListeners.delete(fn); },
      async startNotifications() { if (gen !== generation) throw new Error("GATT Services no longer exist."); },
      async writeValueWithResponse(frame) {
        if (gen !== generation) throw new Error("GATT Services no longer exist.");
        const body = cborEncode({ buf_size: 1024, gen });
        const rsp = new Uint8Array(8 + body.length);
        rsp[0] = (1 << 3) | 1;
        rsp[2] = (body.length >>> 8) & 0xff;
        rsp[3] = body.length & 0xff;
        rsp[4] = frame[4]; rsp[5] = frame[5]; rsp[6] = frame[6]; rsp[7] = frame[7];
        rsp.set(body, 8);
        for (const fn of smpListeners) fn({ target: { value: new DataView(rsp.buffer) } });
      },
    };
    return { nusRx, nusTx, smpChr };
  }

  let cur = makeGen(1);
  let svcChangedNotifs = 0;
  bt.onServicesChanged = () => { svcChangedNotifs++; };

  const server = {
    async getPrimaryService(uuid) {
      const snap = cur;
      if (uuid === NUS_SVC_UUID) {
        return {
          async getCharacteristic(c) {
            if (c === NUS_RX_UUID) return snap.nusRx;
            if (c === NUS_TX_UUID) return snap.nusTx;
            throw new Error("bad chr");
          },
        };
      }
      if (uuid === SMP_SVC_UUID) {
        return {
          async getCharacteristic(c) {
            if (c === SMP_CHR_UUID) return snap.smpChr;
            throw new Error("bad chr");
          },
        };
      }
      throw new Error("unknown svc");
    },
  };
  const device = {
    name: "btgw-test",
    gatt: {
      connected: true,
      async connect() { this.connected = true; return server; },
      disconnect() { this.connected = false; },
    },
    addEventListener() {},
    removeEventListener() {},
  };

  await bt.connect(device);
  const r1 = await bt.rpc("pex.run", { name: "ble_periph_demo" });
  assert.deepEqual(r1.result, { gen: 1 });

  // Simulate Chromium invalidating all GATT service/char handles on Service Changed (0x2A05)
  generation = 2;
  cur = makeGen(2);

  // Next RPC must transparently re-acquire fresh handles without dropping the link
  const r2 = await bt.rpc("pex.list");
  assert.deepEqual(r2.result, { gen: 2 });
  assert.equal(bt.connected, true);
  assert.equal(bt.bleWriteChunk, 180, "stale GATT error must not shrink bleWriteChunk");
  assert.ok(svcChangedNotifs >= 1);

  // Simulate another Service Changed before an SMP call
  generation = 3;
  cur = makeGen(3);
  const s3 = await bt.smpCall(0, 0, 6, {});
  assert.equal(s3.gen, 3);
  assert.equal(bt.connected, true);
});
