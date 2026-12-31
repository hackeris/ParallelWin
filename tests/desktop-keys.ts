// Compile with tsc --strict --target es2020 --module commonjs --outDir build/tests tests/desktop-keys.ts
// and run node build/tests/tests/desktop-keys.js.
import { keyRows, Modifier, modifierMask, strokeModifiers } from '../ohos/app/entry/src/main/ets/desktop/DesktopKeys';
import { dockOffset, movedCenter } from '../ohos/app/entry/src/main/ets/desktop/OverlayGeometry';

function expect(ok: boolean, message: string): void {
  if (!ok) throw new Error(message);
}

const keys = keyRows.flat();
expect(keyRows.map(row => row.length).join(',') === '14,14,13,13,9', 'layout');
const ascii = keys.filter(key => key.shifted).map(key => key.label + key.shifted).join('');
for (let c = 33; c <= 126; ++c) {
  const letter = String.fromCharCode(c);
  expect(ascii.split(letter).length === 2, 'missing or duplicated character ' + letter);
}
for (const label of '1234567890abcdefghijklmnopqrstuvwxyz') {
  expect(keys.find(key => key.label === label)?.code === label.toUpperCase().charCodeAt(0), 'VK for ' + label);
}
for (const code of [8, 9, 13, 20, 27, 32, 37, 38, 39, 40, 46, 91, 160, 162, 164]) {
  expect(keys.some(key => key.code === code), 'missing control ' + code);
}
const mods = [Modifier.Ctrl, Modifier.Shift, Modifier.Alt, Modifier.Win];
const all = mods.reduce((mask, code) => mask | modifierMask(code), 0);
expect(all === 15 && modifierMask(0x52) === 0, 'modifier mask');
for (let mask = 0; mask <= all; ++mask) {
  const selected = mods.filter((code, i) => (mask & (1 << i)) !== 0);
  expect(strokeModifiers(mask, new Set()).join() === selected.join(), 'chord ' + mask);
  for (const offset of [0, 1]) {
    for (const down of mods) {
      const physical = new Set([down + offset, 0x41]);
      const extra = strokeModifiers(mask, physical);
      expect(extra.join() === selected.filter(code => code !== down).join(), 'already down ' + down);
      expect(physical.size === 2 && physical.has(down + offset), 'physical state');
    }
  }
}

for (const extent of [18, 44, 360, 640, 820, 1024, 1536]) {
  for (const size of [44, 184, 272, 820]) {
    for (const delta of [-3000, -17, 0, 42, 3000]) {
      const center = movedCenter(extent / 2, delta, extent, size);
      const x = dockOffset(center, extent, size);
      expect(center >= 0 && center <= 1 && Number.isFinite(x), 'invalid drag');
      expect(x >= 0 && x <= Math.max(0, extent - size), 'panel outside area');
      expect(Math.abs(movedCenter(x + size / 2, 0, extent, size) - center) < 1e-9, 'drag moved at rest');
    }
  }
}
expect(dockOffset(1, 1024, 44) === 970 && dockOffset(1, 1024, 184) === 830, 'right edge');
console.log('Desktop keyboard and overlay geometry passed');
