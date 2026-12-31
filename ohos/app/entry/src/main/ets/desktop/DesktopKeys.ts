// SPDX-License-Identifier: GPL-3.0-or-later
// Windows virtual-key codes. Key translation, lock state and layout belong to the guest.
export enum Modifier {
  Ctrl = 0xA2,
  Shift = 0xA0,
  Alt = 0xA4,
  Win = 0x5B
}

const modifiers: number[] = [Modifier.Ctrl, Modifier.Shift, Modifier.Alt, Modifier.Win];

export function modifierMask(key: number): number {
  const index = modifiers.indexOf(key);
  return index < 0 ? 0 : 1 << index;
}

// Send a modifier only if neither side is already down on the physical keyboard.
export function strokeModifiers(mask: number, held: Set<number>): number[] {
  const extra: number[] = [];
  for (const key of modifiers) {
    if ((mask & modifierMask(key)) !== 0 && !held.has(key) && !held.has(key + 1)) {
      extra.push(key);
    }
  }
  return extra;
}

export interface KeyCap {
  label: string;
  code: number;
  shifted?: string;
  weight?: number;
  description?: string;
}

function characters(labels: string, shifted: string, codes: number[]): KeyCap[] {
  const result: KeyCap[] = [];
  for (let i = 0; i < codes.length; ++i) {
    result.push({ label: labels.charAt(i), shifted: shifted.charAt(i), code: codes[i] });
  }
  return result;
}

function letters(row: string): KeyCap[] {
  const result: KeyCap[] = [];
  for (let i = 0; i < row.length; ++i) {
    const letter = row.charAt(i);
    const upper = letter.toUpperCase();
    result.push({ label: letter, shifted: upper, code: upper.charCodeAt(0) });
  }
  return result;
}

export const keyRows: KeyCap[][] = [
  new Array<KeyCap>({ label: 'Esc', code: 0x1B, weight: 1.25 }).concat(
    characters('1234567890-=', '!@#$%^&*()_+', [0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x30, 0xBD, 0xBB]),
    [{ label: '⌫', description: '退格', code: 0x08, weight: 1.5 }]),
  new Array<KeyCap>({ label: 'Tab', code: 0x09, weight: 1.5 }).concat(letters('qwertyuiop'),
    characters('[]\\', '{}|', [0xDB, 0xDD, 0xDC])),
  new Array<KeyCap>({ label: '⇪', description: '大写锁定', code: 0x14, weight: 1.75 }).concat(letters('asdfghjkl'),
    characters(";'", ':"', [0xBA, 0xDE]), [{ label: 'Enter', code: 0x0D, weight: 2 }]),
  new Array<KeyCap>({ label: '⇧', description: 'Shift', code: Modifier.Shift, weight: 2.25 }).concat(
    letters('zxcvbnm'), characters(',./', '<>?', [0xBC, 0xBE, 0xBF]), [
      { label: '↑', description: '向上', code: 0x26 },
      { label: '⇧', description: 'Shift', code: Modifier.Shift, weight: 1.5 }
    ]),
  [{ label: '`', shifted: '~', code: 0xC0 }, { label: 'Ctrl', code: Modifier.Ctrl },
    { label: 'Win', code: Modifier.Win }, { label: 'Alt', code: Modifier.Alt, weight: 1.5 },
    { label: 'Space', description: '空格', code: 0x20, weight: 5.5 }, { label: 'Del', code: 0x2E, weight: 1.5 },
    { label: '←', description: '向左', code: 0x25 }, { label: '↓', description: '向下', code: 0x28 },
    { label: '→', description: '向右', code: 0x27 }]
];
