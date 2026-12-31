import { KeyCode } from '@kit.InputKit';
import nt from 'libhondows.so';
import { DesktopGamepads } from './DesktopGamepads';
import { strokeModifiers } from './DesktopKeys';
import { DesktopTouchpad } from './DesktopTouchpad';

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

function windowsKey(code: number): number {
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

function windowsPasteShortcut(key: number, heldKeys: Set<number>): boolean {
  return key === 0x56 && (heldKeys.has(0xA2) || heldKeys.has(0xA3)) &&
    !heldKeys.has(0xA0) && !heldKeys.has(0xA1) && !heldKeys.has(0xA4) && !heldKeys.has(0xA5) &&
    !heldKeys.has(0x5B) && !heldKeys.has(0x5C);
}

function mouseButton(button: MouseButton): number {
  switch (button) {
    case MouseButton.Left: return 1;
    case MouseButton.Right: return 2;
    case MouseButton.Middle: return 4;
    case MouseButton.Back: return 8;
    case MouseButton.Forward: return 16;
    default: return 0;
  }
}

const TOUCH_LONG_PRESS_NS: number = 520_000_000;
const TOUCH_DRAG_VP: number = 6;
const TOUCH_SCROLL_STEP_VP: number = 30;

interface TouchScroll {
  peer: number;
  x: number;
  y: number;
  ended: boolean;
}

export class DesktopInput {
  readonly gamepads: DesktopGamepads = new DesktopGamepads();
  private width: number = 1;
  private height: number = 1;
  private buttons: number = 0;
  private cursorX: number = 5000;
  private cursorY: number = 5000;
  private touchpadEnabled: boolean = false;
  private readonly touchpad: DesktopTouchpad;
  private readonly cursorChanged: (x: number, y: number, visible: boolean) => void;
  private finger: number = -1;
  private touchOriginX: number = 0;
  private touchOriginY: number = 0;
  private touchDownTime: number = 0;
  private touchLeftHeld: boolean = false;
  private touchScroll: TouchScroll | undefined = undefined;
  private heldKeys: Set<number> = new Set<number>();
  private clipboardShortcutHeld: boolean = false;
  private scrollX: number = 0;
  private scrollY: number = 0;
  private readonly activate: () => void;
  private readonly requestPasteAuthorization: () => void;

  constructor(activate: () => void, requestPasteAuthorization: () => void,
    cursorChanged: (x: number, y: number, visible: boolean) => void) {
    this.activate = activate;
    this.requestPasteAuthorization = requestPasteAuthorization;
    this.cursorChanged = cursorChanged;
    this.touchpad = new DesktopTouchpad((dx: number, dy: number) => {
      this.cursorX = Math.min(10000, Math.max(0, this.cursorX + 10000 * dx / this.width));
      this.cursorY = Math.min(10000, Math.max(0, this.cursorY + 10000 * dy / this.height));
      this.sendCursor();
      this.cursorChanged(this.cursorX, this.cursorY, true);
    }, (mask: number) => {
      this.buttons = mask;
      this.sendCursor();
      this.cursorChanged(this.cursorX, this.cursorY, true);
    }, (vertical: number, horizontal: number) => this.sendScroll(vertical, horizontal), () => {
      this.scrollX = 0;
      this.scrollY = 0;
    });
  }

  resize(width: number, height: number): void {
    this.width = width;
    this.height = height;
  }

  setTouchpad(enabled: boolean): void {
    this.release();
    this.touchpadEnabled = enabled;
    this.cursorChanged(this.cursorX, this.cursorY, enabled);
  }

  release(): void {
    this.gamepads.release();
    this.touchpad.cancel();
    for (const key of this.heldKeys) {
      nt.key(key, false);
    }
    this.heldKeys.clear();
    this.clipboardShortcutHeld = false;
    if (this.buttons) {
      this.buttons = 0;
      this.sendCursor();
    }
    this.buttons = 0;
    this.finger = -1;
    this.touchLeftHeld = false;
    this.touchScroll = undefined;
    this.scrollX = 0;
    this.scrollY = 0;
  }

  private sendPointer(x: number, y: number): void {
    this.cursorX = Math.round(10000 * x / this.width);
    this.cursorY = Math.round(10000 * y / this.height);
    this.sendCursor();
    if (this.touchpadEnabled) this.cursorChanged(this.cursorX, this.cursorY, false);
  }

  private sendCursor(): void {
    nt.pointer(Math.round(this.cursorX), Math.round(this.cursorY), this.buttons);
  }

  private sendScroll(verticalDelta: number, horizontalDelta: number): void {
    this.scrollY += verticalDelta;
    this.scrollX += horizontalDelta;
    const vertical = Math.trunc(this.scrollY);
    const horizontal = Math.trunc(this.scrollX);
    this.scrollY -= vertical;
    this.scrollX -= horizontal;
    if (vertical || horizontal) {
      nt.wheel(120 * vertical, 120 * horizontal);
    }
  }

  private beginTouchScroll(first: TouchObject, contacts: TouchObject[]): void {
    const second = contacts.find((touch: TouchObject) => touch.id !== first.id);
    if (second === undefined) {
      return;
    }
    const x = (first.x + second.x) / 2;
    const y = (first.y + second.y) / 2;
    this.touchScroll = { peer: second.id, x: x, y: y, ended: false };
    this.scrollX = 0;
    this.scrollY = 0;
    this.sendPointer(x, y);
  }

  private updateTouchScroll(event: TouchEvent, scroll: TouchScroll): void {
    if (event.type === TouchType.Up) {
      if (event.changedTouches.some((touch: TouchObject) => touch.id === this.finger || touch.id === scroll.peer)) {
        scroll.ended = true;
      }
      if (!event.touches.some((touch: TouchObject) =>
        !event.changedTouches.some((lifted: TouchObject) => lifted.id === touch.id))) {
        this.finger = -1;
        this.touchScroll = undefined;
        this.scrollX = 0;
        this.scrollY = 0;
      }
      return;
    }
    if (event.type !== TouchType.Move || scroll.ended) {
      return;
    }
    const first = event.touches.find((touch: TouchObject) => touch.id === this.finger);
    const second = event.touches.find((touch: TouchObject) => touch.id === scroll.peer);
    if (first === undefined || second === undefined) {
      scroll.ended = true;
      return;
    }
    const x = (first.x + second.x) / 2;
    const y = (first.y + second.y) / 2;
    // Keep the pointer at the start so the gesture keeps scrolling the same window.
    this.sendScroll((y - scroll.y) / TOUCH_SCROLL_STEP_VP, (scroll.x - x) / TOUCH_SCROLL_STEP_VP);
    scroll.x = x;
    scroll.y = y;
  }

  touch(event: TouchEvent): void {
    if (event.source === SourceType.Mouse) {
      return;
    }
    if (event.type === TouchType.Cancel) {
      this.release();
      return;
    }
    if (this.touchpadEnabled && event.sourceTool !== SourceTool.Pen && this.finger === -1) {
      if (event.type === TouchType.Down && !this.touchpad.inUse() && !this.buttons) {
        this.activate();
        this.sendCursor();
        this.cursorChanged(this.cursorX, this.cursorY, true);
      }
      this.touchpad.touch(event, this.buttons !== 0 && !this.touchpad.inUse());
      return;
    }
    const scroll = this.touchScroll;
    if (scroll !== undefined) {
      if (event.type !== TouchType.Down ||
        event.touches.some((touch: TouchObject) => touch.id === this.finger || touch.id === scroll.peer)) {
        this.updateTouchScroll(event, scroll);
        return;
      }
      this.release();
    }
    if (event.type === TouchType.Down) {
      const point = event.changedTouches[0];
      if (!point) {
        return;
      }
      const first = event.touches.find((touch: TouchObject) => touch.id === this.finger);
      if (first !== undefined) {
        if (!this.touchLeftHeld && event.sourceTool !== SourceTool.Pen) {
          this.beginTouchScroll(first, event.touches);
        }
        return;
      }
      if (this.finger !== -1) {
        this.release();
      }
      if (this.buttons) {
        return;
      }
      this.activate();
      this.finger = point.id;
      this.touchOriginX = point.x;
      this.touchOriginY = point.y;
      this.touchDownTime = event.timestamp;
      if (event.sourceTool === SourceTool.Pen) {
        this.touchpad.cancel(true);
        this.touchLeftHeld = true;
        this.buttons = 1;
        this.sendPointer(point.x, point.y);
      } else {
        this.beginTouchScroll(point, event.touches);
      }
      return;
    }
    const point = event.changedTouches.find((touch: TouchObject) => touch.id === this.finger);
    if (point === undefined) {
      return;
    }
    const up = event.type === TouchType.Up;
    const dx = point.x - this.touchOriginX;
    const dy = point.y - this.touchOriginY;
    if (!this.touchLeftHeld && dx * dx + dy * dy >= TOUCH_DRAG_VP * TOUCH_DRAG_VP) {
      this.touchLeftHeld = true;
      this.buttons = 1;
      this.sendPointer(this.touchOriginX, this.touchOriginY);
    }
    if (this.touchLeftHeld) {
      this.buttons = up ? 0 : 1;
      this.sendPointer(point.x, point.y);
    } else if (up) {
      this.buttons = event.timestamp - this.touchDownTime >= TOUCH_LONG_PRESS_NS ? 2 : 1;
      this.sendPointer(this.touchOriginX, this.touchOriginY);
      this.buttons = 0;
      this.sendPointer(this.touchOriginX, this.touchOriginY);
    }
    if (up) {
      this.finger = -1;
      this.touchLeftHeld = false;
    }
  }

  mouse(event: MouseEvent): void {
    if (this.finger !== -1) {
      return;
    }
    if (event.action === MouseAction.Press) {
      if (this.touchpadEnabled) this.touchpad.cancel(true);
      this.activate();
      this.buttons |= mouseButton(event.button);
    } else if (this.touchpad.inUse()) {
      return;
    } else if (event.action === MouseAction.Release) {
      this.buttons &= ~mouseButton(event.button);
    }
    this.sendPointer(event.x, event.y);
  }

  wheel(event: AxisEvent): void {
    if (event.source === SourceType.JOYSTICK || event.sourceTool === SourceTool.JOYSTICK) return;
    if (this.finger !== -1 || this.touchpad.inUse()) {
      return;
    }
    if (event.action === AxisAction.CANCEL) {
      this.scrollX = 0;
      this.scrollY = 0;
    }
    // ArkUI can retain the previous delta on the final event of a gesture.
    if (event.action !== AxisAction.UPDATE) {
      return;
    }
    this.sendPointer(event.x, event.y);
    const step = Math.max(1, event.scrollStep ?? 1);
    this.sendScroll(-event.getVerticalAxisValue() / step, event.getHorizontalAxisValue() / step);
  }

  stroke(code: number, modifiers: number, authorizePaste: boolean): void {
    const extra = strokeModifiers(modifiers, this.heldKeys);
    if (authorizePaste && code === 0x56) {
      const held = new Set<number>(this.heldKeys);
      for (const key of extra) held.add(key);
      if (windowsPasteShortcut(code, held)) {
        this.requestPasteAuthorization();
        return;
      }
    }
    for (const key of extra) nt.key(key, true);
    try {
      if (this.heldKeys.has(code)) {
        nt.key(code, true);
      } else {
        nt.key(code);
      }
    } finally {
      for (let i = extra.length - 1; i >= 0; --i) nt.key(extra[i], false);
    }
  }

  key(event: KeyEvent, authorizePaste: boolean): boolean {
    const key = windowsKey(event.keyCode);
    if (!key) {
      return false;
    }
    const down = event.type === KeyType.Down;
    if (this.clipboardShortcutHeld && key === 0x56) {
      this.clipboardShortcutHeld = down;
      return true;
    }
    if (down && authorizePaste && windowsPasteShortcut(key, this.heldKeys)) {
      this.release();
      this.clipboardShortcutHeld = true;
      this.requestPasteAuthorization();
      return true;
    }
    if (down) {
      this.heldKeys.add(key);
    } else if (!this.heldKeys.delete(key)) {
      return true;
    }
    nt.key(key, down);
    return true;
  }
}
