import { KeyCode } from '@kit.InputKit';

const virtualKeys = new Map<number, number>([
  [KeyCode.KEYCODE_DEL, 0x08], [KeyCode.KEYCODE_TAB, 0x09], [KeyCode.KEYCODE_ENTER, 0x0D],
  [KeyCode.KEYCODE_NUMPAD_ENTER, 0x0D], [KeyCode.KEYCODE_BREAK, 0x13], [KeyCode.KEYCODE_CAPS_LOCK, 0x14],
  [KeyCode.KEYCODE_ESCAPE, 0x1B], [KeyCode.KEYCODE_SPACE, 0x20], [KeyCode.KEYCODE_PAGE_UP, 0x21],
  [KeyCode.KEYCODE_PAGE_DOWN, 0x22], [KeyCode.KEYCODE_MOVE_END, 0x23], [KeyCode.KEYCODE_MOVE_HOME, 0x24],
  [KeyCode.KEYCODE_DPAD_LEFT, 0x25], [KeyCode.KEYCODE_DPAD_UP, 0x26],
  [KeyCode.KEYCODE_DPAD_RIGHT, 0x27], [KeyCode.KEYCODE_DPAD_DOWN, 0x28],
  [KeyCode.KEYCODE_SYSRQ, 0x2C], [KeyCode.KEYCODE_INSERT, 0x2D], [KeyCode.KEYCODE_FORWARD_DEL, 0x2E],
  [KeyCode.KEYCODE_META_LEFT, 0x5B], [KeyCode.KEYCODE_META_RIGHT, 0x5C], [KeyCode.KEYCODE_MENU, 0x5D],
  [KeyCode.KEYCODE_NUMPAD_MULTIPLY, 0x6A], [KeyCode.KEYCODE_NUMPAD_ADD, 0x6B],
  [KeyCode.KEYCODE_NUMPAD_COMMA, 0x6C], [KeyCode.KEYCODE_NUMPAD_SUBTRACT, 0x6D],
  [KeyCode.KEYCODE_NUMPAD_DOT, 0x6E], [KeyCode.KEYCODE_NUMPAD_DIVIDE, 0x6F],
  [KeyCode.KEYCODE_NUM_LOCK, 0x90], [KeyCode.KEYCODE_SCROLL_LOCK, 0x91],
  [KeyCode.KEYCODE_SHIFT_LEFT, 0xA0], [KeyCode.KEYCODE_SHIFT_RIGHT, 0xA1],
  [KeyCode.KEYCODE_CTRL_LEFT, 0xA2], [KeyCode.KEYCODE_CTRL_RIGHT, 0xA3],
  [KeyCode.KEYCODE_ALT_LEFT, 0xA4], [KeyCode.KEYCODE_ALT_RIGHT, 0xA5],
  [KeyCode.KEYCODE_SEMICOLON, 0xBA], [KeyCode.KEYCODE_EQUALS, 0xBB], [KeyCode.KEYCODE_COMMA, 0xBC],
  [KeyCode.KEYCODE_MINUS, 0xBD], [KeyCode.KEYCODE_PERIOD, 0xBE], [KeyCode.KEYCODE_SLASH, 0xBF],
  [KeyCode.KEYCODE_GRAVE, 0xC0], [KeyCode.KEYCODE_LEFT_BRACKET, 0xDB], [KeyCode.KEYCODE_BACKSLASH, 0xDC],
  [KeyCode.KEYCODE_RIGHT_BRACKET, 0xDD], [KeyCode.KEYCODE_APOSTROPHE, 0xDE],
]);

export function windowsKey(code: number): number {
  if (code >= KeyCode.KEYCODE_A && code <= KeyCode.KEYCODE_Z) {
    return code - KeyCode.KEYCODE_A + 0x41;
  }
  if (code >= KeyCode.KEYCODE_0 && code <= KeyCode.KEYCODE_9) {
    return code - KeyCode.KEYCODE_0 + 0x30;
  }
  if (code >= KeyCode.KEYCODE_F1 && code <= KeyCode.KEYCODE_F12) {
    return code - KeyCode.KEYCODE_F1 + 0x70;
  }
  if (code >= KeyCode.KEYCODE_NUMPAD_0 && code <= KeyCode.KEYCODE_NUMPAD_9) {
    return code - KeyCode.KEYCODE_NUMPAD_0 + 0x60;
  }
  return virtualKeys.get(code) ?? 0;
}

export function windowsPasteShortcut(key: number, heldKeys: Set<number>): boolean {
  return key === 0x56 && (heldKeys.has(0xA2) || heldKeys.has(0xA3)) &&
    !heldKeys.has(0xA0) && !heldKeys.has(0xA1) && !heldKeys.has(0xA4) && !heldKeys.has(0xA5) &&
    !heldKeys.has(0x5B) && !heldKeys.has(0x5C);
}

export function mouseButton(button: MouseButton): number {
  switch (button) {
    case MouseButton.Left: return 1;
    case MouseButton.Right: return 2;
    case MouseButton.Middle: return 4;
    case MouseButton.Back: return 8;
    case MouseButton.Forward: return 16;
    default: return 0;
  }
}
