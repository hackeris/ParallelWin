// Exercise the actual ArkTS lifecycle and sender with a simulated battery.
// Use the TypeScript compiler shipped with the HarmonyOS SDK or a local one.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire } from 'node:module';
import { resolve } from 'node:path';
import { runInNewContext } from 'node:vm';

const require = createRequire(import.meta.url);
const sdk = process.env.OHOS_NATIVE_SDK;
const paths = sdk ? [resolve(sdk, '../ets/build-tools/ets-loader')] : [process.cwd()];
const ts = require(require.resolve('typescript', { paths }));
const source = new URL('../ohos/app/entry/src/main/ets/desktop/DesktopPower.ets', import.meta.url);
const { outputText } = ts.transpileModule(readFileSync(source, 'utf8'), {
  compilerOptions: { target: ts.ScriptTarget.ES2020, module: ts.ModuleKind.CommonJS }
});

let ready = false, reads = 0, attempts = 0, removed = 0, listener;
const sent = [];
const nt = {
  setPowerState(state) {
    attempts++;
    if (ready) sent.push(state);
    return ready;
  }
};
const battery = {
  BatteryChargeState: { ENABLE: 1 }, BatteryPluggedType: { NONE: 0 },
  isBatteryPresent: true, batterySOC: 57, chargingStatus: 0, pluggedType: 0
};
const batteryInfo = new Proxy(battery, {
  get(target, key) {
    reads++;
    if (key === 'batterySOC' && target.unavailable) throw Error('Battery service not available');
    return target[key];
  }
});
const power = {
  DevicePowerMode: { MODE_POWER_SAVE: 601, MODE_EXTREME_POWER_SAVE: 603, MODE_CUSTOM_POWER_SAVE: 650 },
  active: true, standby: false, mode: 600,
  getPowerMode() { reads++; return this.mode; },
  isStandby() { reads++; return this.standby; },
  isActive() { reads++; return this.active; }
};
const commonEventManager = {
  Support: new Proxy({}, { get: (_, key) => key }),
  createSubscriberSync(info) { return info; },
  subscribe(subscriber, callback) { listener = { subscriber, callback }; },
  unsubscribe(subscriber) {
    assert.equal(subscriber, listener.subscriber);
    removed++;
  }
};
const exports = {};
runInNewContext(outputText, {
  exports,
  require(id) {
    if (id === 'libhondows.so') return { default: nt };
    if (id === '@kit.BasicServicesKit') return { batteryInfo, power, commonEventManager };
    throw Error(id);
  }
});
const desktop = new exports.DesktopPower();
function signal(event) {
  assert.ok(listener.subscriber.events.includes(event));
  listener.callback(null, { event });
}

desktop.refresh();
assert.equal(reads, 0);
desktop.session(true);
assert.equal(attempts, 1);
ready = true;
desktop.session(true);
assert.deepEqual(sent, [0x939]); // 57%, on battery
const before = reads;
for (let i = 0; i < 10000; ++i) desktop.session(true);
assert.equal(reads, before);
assert.equal(attempts, 2);

battery.chargingStatus = 1;
signal('COMMON_EVENT_CHARGING');
battery.pluggedType = 1;
signal('COMMON_EVENT_POWER_CONNECTED'); // duplicate snapshot
battery.batterySOC = 100;
battery.chargingStatus = 3;
signal('COMMON_EVENT_BATTERY_CHANGED');
battery.unavailable = true;
signal('COMMON_EVENT_BATTERY_CHANGED');
battery.unavailable = false;
for (const invalid of [-1, 101, NaN]) {
  battery.batterySOC = invalid;
  signal('COMMON_EVENT_BATTERY_CHANGED');
}
assert.deepEqual(sent, [0x939, 0x739, 0x364]);
battery.batterySOC = 99;
battery.pluggedType = 0;
battery.chargingStatus = 0;
signal('COMMON_EVENT_POWER_DISCONNECTED');
signal('COMMON_EVENT_DISCHARGING');
battery.isBatteryPresent = false;
signal('COMMON_EVENT_BATTERY_CHANGED');
assert.deepEqual(sent.slice(-2), [0x963, 0]);

power.active = false;
signal('COMMON_EVENT_SCREEN_OFF');
power.mode = power.DevicePowerMode.MODE_POWER_SAVE;
signal('COMMON_EVENT_POWER_SAVE_MODE_CHANGED');
power.standby = true;
signal('COMMON_EVENT_DEVICE_IDLE_MODE_CHANGED');
assert.deepEqual(sent.slice(-3), [0x2000, 0x3000, 0x7000]);
ready = false;
power.mode = 600;
signal('COMMON_EVENT_POWER_SAVE_MODE_CHANGED');
power.active = true;
signal('COMMON_EVENT_SCREEN_ON');
ready = true;
desktop.session(true);
assert.deepEqual(sent.slice(-2), [0x7000, 0x4000]); // only the latest unsent value

const old = listener.callback;
desktop.session(false);
desktop.session(false);
desktop.session(true);
assert.deepEqual(sent.slice(-2), [0x4000, 0x4000]); // each new desktop gets the initial state
const saved = reads;
old(null, {});
listener.callback(Error('Event not available'), {});
assert.equal(reads, saved);
desktop.session(false);
assert.equal(removed, 2);
console.log('DESKTOP_POWER_OK');
