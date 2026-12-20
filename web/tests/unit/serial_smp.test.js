import { test } from 'node:test';
import assert from 'node:assert/strict';

globalThis.location = new URL('https://host.tail.ts.net/');

const { cborEncode, cborDecode } = await import('../../js/cbor.js');
const {
  SmpClient,
  WsSmpAdapter,
  SMP_OP_READ,
  SMP_OP_READ_RSP,
  SMP_OP_WRITE,
  SMP_OP_WRITE_RSP,
  SMP_GROUP_OS,
  SMP_GROUP_IMAGE,
  SMP_GROUP_FS,
  bytesToBase64,
  base64ToBytes,
} = await import('../../js/smp.js');
const {
  BTGWSerial,
  SerialSmpAdapter,
  crc16Xmodem,
  encodeSmpSerialLines,
  SMP_SERIAL_START_0,
  SMP_SERIAL_START_1,
  SMP_SERIAL_CONT_0,
  SMP_SERIAL_CONT_1,
} = await import('../../js/serial_link.js');
const { WsApi } = await import('../../js/wsapi.js');
const fs = await import('../../js/fs.js');
const { gzipText, isGzipBytes } = await import('../../js/gz.js');

function makeSmpFrame(op, group, id, seq, obj) {
  const body = cborEncode(obj);
  const frame = new Uint8Array(8 + body.length);
  frame[0] = (1 << 3) | (op & 0x07);
  frame[1] = 0;
  frame[2] = (body.length >>> 8) & 0xff;
  frame[3] = body.length & 0xff;
  frame[4] = (group >>> 8) & 0xff;
  frame[5] = group & 0xff;
  frame[6] = seq & 0xff;
  frame[7] = id & 0xff;
  frame.set(body, 8);
  return frame;
}

test('crc16Xmodem matches standard ITU-T XMODEM check vector "123456789" -> 0x31C3', () => {
  assert.equal(crc16Xmodem('123456789'), 0x31c3);
  assert.equal(crc16Xmodem(new TextEncoder().encode('123456789')), 0x31c3);
  assert.equal(crc16Xmodem(new Uint8Array(0)), 0x0000);
  // Deterministic check on a 256-byte ramp
  const ramp = new Uint8Array(256);
  for (let i = 0; i < 256; i++) ramp[i] = i;
  const c1 = crc16Xmodem(ramp);
  ramp[100] ^= 0x01;
  const c2 = crc16Xmodem(ramp);
  assert.notEqual(c1, c2);
});

test('SerialSmpAdapter single-line and 1600-byte multi-line round-trips stay <= 127 B/line', () => {
  const adapter = new SerialSmpAdapter(() => {});

  // 1. Small single-line frame (12 bytes)
  const small = new Uint8Array([0x08, 0x00, 0x00, 0x04, 0x00, 0x00, 0x01, 0x00, 0xa1, 0x61, 0x64, 0x00]);
  const sLines = encodeSmpSerialLines(small);
  assert.equal(sLines.length, 1);
  assert.equal(sLines[0][0], SMP_SERIAL_START_0);
  assert.equal(sLines[0][1], SMP_SERIAL_START_1);
  assert.ok(sLines[0].length <= 127);
  const sRes = adapter.feedLine(sLines[0]);
  assert.equal(sRes.status, 'done');
  assert.deepEqual(sRes.frame, small);

  // 2. Max 1600-byte SMP frame -> 18 lines (first 0x06 0x09, rest 0x04 0x14)
  const big = new Uint8Array(1600);
  for (let i = 0; i < big.length; i++) big[i] = (i * 37 + 11) & 0xff;
  big[0] = 0x0a;
  big[1] = 0x00;
  big[2] = ((1600 - 8) >>> 8) & 0xff;
  big[3] = (1600 - 8) & 0xff;

  const bLines = encodeSmpSerialLines(big);
  assert.equal(bLines.length, Math.ceil((2 + 1600 + 2) / 90));
  assert.equal(bLines.length, 18);
  let finalRes = null;
  for (let i = 0; i < bLines.length; i++) {
    const ln = bLines[i];
    assert.ok(ln.length <= 123, `line ${i} length ${ln.length} <= 123 <= 127`);
    assert.equal(ln[ln.length - 1], 0x0a);
    assert.equal(ln[0], i === 0 ? SMP_SERIAL_START_0 : SMP_SERIAL_CONT_0);
    assert.equal(ln[1], i === 0 ? SMP_SERIAL_START_1 : SMP_SERIAL_CONT_1);
    const r = adapter.feedLine(ln);
    if (i < bLines.length - 1) assert.equal(r.status, 'more');
    else finalRes = r;
  }
  assert.equal(finalRes.status, 'done');
  assert.deepEqual(finalRes.frame, big);
});

test('SerialSmpAdapter rejects corrupt CRC, stray continuation, malformed base64, and oversize packets then recovers', () => {
  const adapter = new SerialSmpAdapter(() => {});
  const errors = [];
  adapter.onRxError = (m) => errors.push(m);

  const small = makeSmpFrame(SMP_OP_READ_RSP, SMP_GROUP_OS, 6, 7, { buf_size: 1600 });
  const lines = encodeSmpSerialLines(small);

  // Corrupt one base64 char -> CRC mismatch
  const bad = lines[0].slice();
  bad[8] = bad[8] === 65 ? 66 : 65; // 'A' <-> 'B'
  const rBad = adapter.feedLine(bad);
  assert.equal(rBad.status, 'err');
  assert.equal(rBad.reason, 'crc mismatch');
  assert.equal(errors.length, 1);

  // Stray continuation without start
  const stray = new Uint8Array([SMP_SERIAL_CONT_0, SMP_SERIAL_CONT_1, 65, 65, 65, 65]);
  assert.equal(adapter.feedLine(stray).status, 'err');

  // Invalid base64 chars
  const badB64 = new Uint8Array([SMP_SERIAL_START_0, SMP_SERIAL_START_1, 33, 33, 33, 33]);
  assert.equal(adapter.feedLine(badB64).status, 'err');

  // Oversize declared total length (0xFFFF)
  const ovfRaw = new Uint8Array([0xff, 0xff, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]);
  const ovfStr = bytesToBase64(ovfRaw);
  const ovfLine = new Uint8Array(2 + ovfStr.length);
  ovfLine[0] = SMP_SERIAL_START_0;
  ovfLine[1] = SMP_SERIAL_START_1;
  for (let i = 0; i < ovfStr.length; i++) ovfLine[2 + i] = ovfStr.charCodeAt(i);
  assert.equal(adapter.feedLine(ovfLine).status, 'err');

  // Clean recovery on next valid packet
  const rOk = adapter.feedLine(lines[0]);
  assert.equal(rOk.status, 'done');
  assert.deepEqual(rOk.frame, small);
});

test('BTGWSerial demultiplexes interleaved JSON-RPC, raw logs, and multi-line SMP frames and sets DTR=true RTS=false', async () => {
  let signalsSet = null;
  let readResolve = null;
  const rxQueue = [];
  const txChunks = [];

  const mockPort = {
    getInfo() { return { usbVendorId: 0x303a, usbProductId: 0x1001 }; },
    async open({ baudRate }) { this.openedBaud = baudRate; },
    async setSignals(sig) { signalsSet = sig; },
    async close() { this.closed = true; },
    addEventListener() {},
    removeEventListener() {},
    readable: {
      getReader() {
        let cancelled = false;
        return {
          async read() {
            if (cancelled) return { value: undefined, done: true };
            if (rxQueue.length) return { value: rxQueue.shift(), done: false };
            return new Promise((resolve) => { readResolve = resolve; });
          },
          async cancel() {
            cancelled = true;
            if (readResolve) { const r = readResolve; readResolve = null; r({ value: undefined, done: true }); }
          },
          releaseLock() {},
        };
      },
    },
    writable: {
      getWriter() {
        return {
          async write(u8) { txChunks.push(new Uint8Array(u8)); },
          releaseLock() {},
        };
      },
    },
  };

  const pushRx = (u8) => {
    if (readResolve) { const r = readResolve; readResolve = null; r({ value: u8, done: false }); }
    else rxQueue.push(u8);
  };

  const ser = new BTGWSerial();
  const jsonLines = [];
  const rawLogs = [];
  ser.onLine = (l) => jsonLines.push(l);
  ser.onRawLog = (l) => rawLogs.push(l);

  await ser.connect({ baudRate: 460800, port: mockPort });
  assert.equal(mockPort.openedBaud, 460800);
  assert.deepEqual(signalsSet, { dataTerminalReady: true, requestToSend: false });
  assert.equal(ser.name, 'USB Serial (303A:1001)');

  // Attach to WsApi and verify JSON-RPC + async log events + raw logs + interleaved SMP
  const api = new WsApi('');
  const logEvents = [];
  api.on('log', (d) => logEvents.push(d));
  api.attachSerial(ser);
  assert.equal(api.connected, true);
  assert.equal(api.transport, 'serial');

  // Start an SMP call that expects a multi-line response (>90 raw bytes)
  const smpPromise = ser.smp.smpCall(SMP_OP_READ, SMP_GROUP_OS, 6, {});
  await new Promise((r) => setTimeout(r, 10));
  assert.equal(txChunks.length, 1);
  // Decode the TX SMP frame to read its seq number
  const txDec = new SerialSmpAdapter(() => {});
  const txText = txChunks[0];
  const txDecoded = txDec.feedLine(txText);
  assert.equal(txDecoded.status, 'done');
  const seq = txDecoded.frame[6];

  // Build a multi-line SMP response (>120 bytes payload)
  const rspFrame = makeSmpFrame(SMP_OP_READ_RSP, SMP_GROUP_OS, 6, seq, {
    buf_size: 1600,
    buf_count: 1,
    pad: 'X'.repeat(160),
  });
  const rspLines = encodeSmpSerialLines(rspFrame);
  assert.ok(rspLines.length >= 2);

  // Interleave raw log, SMP chunk 0, ESP32 JSON log event, indented JSON RPC reply, SMP remaining chunks!
  const enc = new TextEncoder();
  pushRx(enc.encode('I (120) boot: ESP32-C6 ready\r\n'));
  pushRx(rspLines[0].subarray(0, 15)); // partial line across reads
  pushRx(rspLines[0].subarray(15));
  pushRx(enc.encode('{"evt":"log","data":{"src":"wifi","message":"connected"}}\n'));
  pushRx(enc.encode('  {"evt":"log","data":{"src":"sys","message":"ok"}}\r\n'));
  pushRx(enc.encode('wifi: ip=192.168.1.50\n'));
  for (let i = 1; i < rspLines.length; i++) pushRx(rspLines[i]);

  const smpRsp = await smpPromise;
  assert.equal(smpRsp.buf_size, 1600);
  assert.equal(smpRsp.pad.length, 160);
  assert.deepEqual(rawLogs, ['I (120) boot: ESP32-C6 ready', 'wifi: ip=192.168.1.50']);
  assert.equal(logEvents.length, 2);
  assert.equal(logEvents[0].src, 'wifi');
  assert.equal(logEvents[1].src, 'sys');

  api.detachSerial();
  assert.equal(api.connected, false);
  await ser.disconnect();
  assert.equal(ser.connected, false);
});

test('WsSmpAdapter tunnels raw SMP via smp.call base64 and clamps upload frames to smp_max (700 RP2 / 1600 ESP32)', async () => {
  for (const smpMax of [700, 1600]) {
    const sentFrames = [];
    const mockWs = {
      connected: true,
      async call(op, params, node) {
        assert.equal(op, 'smp.call');
        assert.equal(node, smpMax === 700 ? 'rp2-peer' : undefined);
        const raw = base64ToBytes(params.frame);
        assert.ok(raw.length <= smpMax, `raw SMP frame ${raw.length} B must be <= smp_max ${smpMax}`);
        sentFrames.push(raw);

        const group = (raw[4] << 8) | raw[5];
        const seq = raw[6];
        const id = raw[7];
        const plen = (raw[2] << 8) | raw[3];
        const req = cborDecode(raw.subarray(8, 8 + plen));

        if (group === SMP_GROUP_FS && id === 0) {
          const nextOff = req.off + req.data.length;
          const rsp = makeSmpFrame(SMP_OP_WRITE_RSP, SMP_GROUP_FS, 0, seq, { off: nextOff });
          return { frame: bytesToBase64(rsp) };
        }
        if (group === SMP_GROUP_IMAGE && id === 1) {
          const nextOff = req.off + req.data.length;
          const rsp = makeSmpFrame(SMP_OP_WRITE_RSP, SMP_GROUP_IMAGE, 1, seq, { off: nextOff });
          return { frame: bytesToBase64(rsp) };
        }
        throw new Error(`unexpected smp (${group}, ${id})`);
      },
    };

    const adapter = new WsSmpAdapter(mockWs, {
      maxFrameSize: smpMax,
      node: smpMax === 700 ? 'rp2-peer' : '',
    });
    const client = new SmpClient(adapter);
    assert.equal(client.smpBufSize, smpMax);

    // 3000-byte file upload must split cleanly with every raw SMP frame <= smpMax
    const fileBytes = new Uint8Array(3000);
    for (let i = 0; i < fileBytes.length; i++) fileBytes[i] = i & 0xff;
    await client.fsUpload('js/pexui/demo/bundle.js', fileBytes);
    assert.ok(sentFrames.length >= Math.ceil(3000 / smpMax));

    // 2500-byte OTA upload must also clamp every raw SMP frame <= smpMax
    const before = sentFrames.length;
    const fwBytes = new Uint8Array(2500);
    fwBytes.fill(0x5a);
    await client.otaUpload(fwBytes);
    assert.ok(sentFrames.length - before >= Math.ceil(2500 / smpMax));
  }
});

test('SmpClient gzip download and createSmpFsBackend work identically over Serial and WS transports', async () => {
  const plain = 'console.log("hello unified smp transport");\n'.repeat(12);
  const gzBytes = new Uint8Array(await (await gzipText(plain)).arrayBuffer());
  assert.equal(isGzipBytes(gzBytes), true);

  // Build a mock SMP server handler for Group 8 ID 0 (file download with enc: 'gzip')
  function handleSmpFrame(raw) {
    const seq = raw[6];
    const plen = (raw[2] << 8) | raw[3];
    const req = cborDecode(raw.subarray(8, 8 + plen));
    assert.equal(req.name, '/lfs/js/app.js.gz');
    const slice = gzBytes.subarray(req.off, Math.min(gzBytes.length, req.off + 40));
    const body = { off: req.off, data: slice };
    if (req.off === 0) {
      body.len = gzBytes.length;
      body.enc = 'gzip';
    }
    return makeSmpFrame(SMP_OP_READ_RSP, SMP_GROUP_FS, 0, seq, body);
  }

  // 1. Over SerialSmpAdapter (loopback through encode/decode)
  const serialAdapter = new SerialSmpAdapter(async (wireBlob) => {
    const rx = new SerialSmpAdapter(() => {});
    const lines = [];
    let start = 0;
    for (let i = 0; i < wireBlob.length; i++) {
      if (wireBlob[i] === 0x0a) {
        lines.push(wireBlob.subarray(start, i));
        start = i + 1;
      }
    }
    let reqFrame = null;
    for (const ln of lines) {
      const r = rx.feedLine(ln);
      if (r.status === 'done') reqFrame = r.frame;
    }
    const rspFrame = handleSmpFrame(reqFrame);
    const rspLines = encodeSmpSerialLines(rspFrame);
    setTimeout(() => {
      for (const ln of rspLines) serialAdapter.feedLine(ln);
    }, 0);
  });
  const serialClient = new SmpClient(serialAdapter, { bufSize: 1600 });

  // 2. Over WsSmpAdapter (smp.call JSON-RPC)
  const wsClient = new SmpClient(new WsSmpAdapter({
    connected: true,
    async call(op, params) {
      assert.equal(op, 'smp.call');
      const rsp = handleSmpFrame(base64ToBytes(params.frame));
      return { frame: bytesToBase64(rsp) };
    },
  }, { maxFrameSize: 1600 }));

  for (const [transport, client] of [['serial', serialClient], ['ws', wsClient]]) {
    assert.equal(fs.fsTransport(), 'http');
    fs.setFsBackend(fs.createSmpFsBackend(client, { transport }));
    try {
      assert.equal(fs.isBleFs(), true);
      assert.equal(fs.fsTransport(), transport);

      const unpacked = await fs.readFileStream('js/app.js.gz');
      assert.equal(unpacked.ok, true);
      assert.equal(unpacked.encoding, 'gzip');
      assert.equal(unpacked.decompressed, true);
      assert.equal(new TextDecoder().decode(unpacked.bytes), plain);

      const txt = await fs.readText('js/app.js.gz');
      assert.equal(txt.ok, true);
      assert.equal(txt.text, plain);

      const raw = await fs.readFileStream('js/app.js.gz', { raw: true });
      assert.equal(raw.ok, true);
      assert.equal(raw.encoding, 'gzip');
      assert.equal(raw.decompressed, false);
      assert.deepEqual(raw.bytes, gzBytes);
    } finally {
      fs.setFsBackend(null);
    }
    assert.equal(fs.fsTransport(), 'http');
  }
});
