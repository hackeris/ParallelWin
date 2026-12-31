// Compile with tsc --strict --target es2020 --module commonjs --outDir build/tests tests/gamepad.ts
// and run node build/tests/tests/gamepad.js.
import { GamepadButton as Button, GamepadReport, GamepadSlots } from '../ohos/app/entry/src/main/ets/desktop/GamepadSlots';

let writable = true;
const packets: string[] = [];
const pads = new GamepadSlots((slot: number, r?: GamepadReport): boolean => {
  if (!writable) return false;
  packets.push(r ? [slot, r.buttons, r.lt, r.rt, r.lx, r.ly, r.rx, r.ry].join(' ') : String(slot));
  return true;
});

function expect(...lines: string[]): void {
  if (packets.join('\n') !== lines.join('\n')) {
    throw new Error('Expected ' + JSON.stringify(lines) + ', got ' + JSON.stringify(packets));
  }
  packets.length = 0;
}

const neutral = ' 0 0 0 0 0 0 0';
pads.connect(17);
pads.connect(17);
pads.connect(-1);
pads.button(17, Button.A, true);
pads.button(17, Button.A, true);
pads.axes(17, {x: -2, y: -1, rx: 0, ry: 0, z: 0.5, rz: 0.5, brake: 0.5, gas: 0});
expect('0' + neutral, '0 4096 0 0 0 0 0 0', '0 4096 128 0 -32768 32767 16384 -16384');

// An analog trigger wins over its duplicate button. A digital-only trigger
// still works even if the other axes report a zero for it.
pads.button(17, Button.LeftTrigger, true);
pads.button(17, Button.RightTrigger, true);
pads.axes(17, {x: NaN, brake: 0, gas: 0, rx: -1, ry: 1, z: 1, rz: 1});
pads.axes(17, {rx: 0, ry: 0, z: 1, rz: 1});
expect('0 4096 128 255 -32768 32767 16384 -16384', '0 4096 0 255 -32768 32767 -32768 -32768',
  '0 4096 0 255 -32768 32767 0 0');
pads.release();
pads.release();
expect('0' + neutral);

// Hat directions and d-pad key events can arrive together.
pads.axes(undefined, {hatX: -1, hatY: -1});
pads.button(17, Button.Up, true);
pads.axes(17, {hatY: 0});
pads.axes(17, {hatX: 0});
pads.button(17, Button.Up, false);
expect('0 5 0 0 0 0 0 0', '0 1 0 0 0 0 0 0', '0' + neutral);

pads.connect(63);
pads.connect(30);
pads.connect(40);
pads.connect(50);
pads.axes(undefined, {x: 1});
pads.disconnect(17);
pads.button(17, Button.B, false);
pads.button(63, Button.Start, true);
pads.connect(50);
expect('1' + neutral, '2' + neutral, '3' + neutral, '0', '1 16 0 0 0 0 0 0', '0' + neutral);

// Recovery after a failed send must not leave a held key or reuse a slot
// without notifying Windows that the previous controller disappeared.
writable = false;
pads.release();
pads.disconnect(50);
pads.connect(60);
pads.retry();
expect();
writable = true;
pads.retry();
pads.retry();
expect('0', '0' + neutral, '1' + neutral);
pads.reconcile([63, 60]);
expect('2', '3');
console.log('Gamepad input OK');
