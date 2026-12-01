// Device windows: a driver's telemetry makes a device appear, and its plugin
// (one feature per driver family: dev-anker, dev-pinecil, ...) is fetched
// only when one of its windows opens (host.js).
import { DeviceHost } from './host.js';

export function install(app) {
  app.deviceHost = new DeviceHost(app);
}
