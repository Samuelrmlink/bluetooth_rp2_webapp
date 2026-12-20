// The ble feature's shared state, set up once before its windows are built:
// one mirror of the devices the gateway knows (so the Scanner and GATT can
// never disagree), the GATT log every GATT window shows, and the pairing
// prompt. The windows find these on ctx.app.
import { DeviceStore } from '../gattdb.js';
import { GattLog } from '../gattlog.js';
import { PairingPrompt } from '../pairing.js';

export function install(app) {
  app.devices = new DeviceStore().bind(app.ws);
  app.gattLog = new GattLog(500);
  const gl = app.bus.owner();
  gl.on('char.value', (d) => app.gattLog.add({ addr: d.addr, id: d.id, uuid: d.uuid, src: d.source || 'notify', hex: d.value || '' }), { passive: true });
  gl.on('gatt.op_failed', (d) => app.gattLog.add({ addr: d.addr, src: 'error', note: `${d.op} failed, ATT error 0x${Number(d.att_error).toString(16).padStart(2, '0')} (characteristic #${d.chr})` }), { passive: true });
  // Passkey / comparison prompts whenever pairing needs a person (pairing.js).
  app.pairing = new PairingPrompt(app);
}
