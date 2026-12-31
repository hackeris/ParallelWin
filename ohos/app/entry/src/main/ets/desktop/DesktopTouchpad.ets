const DRAG_VP: number = 12;
const DOUBLE_TAP_DISTANCE_VP: number = 28;
const DOUBLE_TAP_NS: number = 360_000_000;
const LONG_PRESS_NS: number = 520_000_000;
const SCROLL_STEP_VP: number = 36;

interface Finger {
  id: number;
  x: number;
  y: number;
  time: number;
}

interface ScrollGesture {
  first: number;
  second: number;
  x: number;
  y: number;
}

export class DesktopTouchpad {
  private finger?: Finger;
  private previousTap?: Finger;
  private previousX: number = 0;
  private previousY: number = 0;
  private moved: boolean = false;
  private dragArmed: boolean = false;
  private dragging: boolean = false;
  private scrolling?: ScrollGesture;
  private blocked: boolean = false;
  private contacts: number = 0;
  private readonly move: (dx: number, dy: number) => void;
  private readonly button: (mask: number) => void;
  private readonly scroll: (vertical: number, horizontal: number) => void;
  private readonly resetScroll: () => void;

  constructor(move: (dx: number, dy: number) => void, button: (mask: number) => void,
    scroll: (vertical: number, horizontal: number) => void, resetScroll: () => void) {
    this.move = move;
    this.button = button;
    this.scroll = scroll;
    this.resetScroll = resetScroll;
  }

  inUse(): boolean {
    return this.contacts > 0 && !this.blocked;
  }

  cancel(waitForLift: boolean = false): void {
    if (this.dragging) this.button(0);
    this.dragging = false;
    this.finger = undefined;
    this.previousTap = undefined;
    this.scrolling = undefined;
    this.blocked = waitForLift && this.contacts > 0;
    if (!waitForLift) this.contacts = 0;
    this.resetScroll();
  }

  touch(event: TouchEvent, mouseHeld: boolean): void {
    if (event.type === TouchType.Cancel) {
      this.cancel();
      return;
    }
    const points = event.type === TouchType.Up ? event.touches.filter((point: TouchObject) =>
      !event.changedTouches.some((lifted: TouchObject) => lifted.id === point.id)) : event.touches;
    this.contacts = points.length;
    if (mouseHeld && points.length > 0) {
      this.cancel(true);
      return;
    }
    if (this.blocked) {
      this.blocked = points.length > 0;
      return;
    }
    if (points.length > 2) {
      this.cancel(true);
      return;
    }
    if (this.scrolling) {
      this.updateScroll(this.scrolling, points);
      return;
    }
    if (points.length === 2) {
      this.cancel(true);
      this.blocked = false;
      const first = points[0];
      const second = points[1];
      this.scrolling = { first: first.id, second: second.id,
        x: (first.x + second.x) / 2, y: (first.y + second.y) / 2 };
      return;
    }
    if (event.type === TouchType.Down && !this.finger && points.length === 1) {
      this.begin(points[0], event.timestamp);
      return;
    }
    const finger = this.finger;
    if (!finger) return;
    if (event.type === TouchType.Move) {
      const point = points.find((touch: TouchObject) => touch.id === finger.id);
      if (point) this.updateMove(finger, point);
    } else if (event.type === TouchType.Up) {
      const point = event.changedTouches.find((touch: TouchObject) => touch.id === finger.id);
      if (point) {
        this.updateMove(finger, point);
        this.finish(finger, event.timestamp);
      }
    }
  }

  private updateScroll(gesture: ScrollGesture, points: TouchObject[]): void {
    const first = points.find((point: TouchObject) => point.id === gesture.first);
    const second = points.find((point: TouchObject) => point.id === gesture.second);
    if (!first || !second) {
      this.cancel(true);
      return;
    }
    const x = (first.x + second.x) / 2;
    const y = (first.y + second.y) / 2;
    this.scroll((y - gesture.y) / SCROLL_STEP_VP, (gesture.x - x) / SCROLL_STEP_VP);
    gesture.x = x;
    gesture.y = y;
  }

  private begin(point: TouchObject, time: number): void {
    this.finger = { id: point.id, x: point.x, y: point.y, time: time };
    this.previousX = point.x;
    this.previousY = point.y;
    this.moved = false;
    const tap = this.previousTap;
    this.dragArmed = tap !== undefined && time - tap.time <= DOUBLE_TAP_NS &&
      Math.abs(tap.x - point.x) + Math.abs(tap.y - point.y) <= DOUBLE_TAP_DISTANCE_VP;
  }

  private updateMove(finger: Finger, point: TouchObject): void {
    const dx = point.x - this.previousX;
    const dy = point.y - this.previousY;
    this.previousX = point.x;
    this.previousY = point.y;
    if (!dx && !dy) return;
    if (!this.moved && Math.abs(point.x - finger.x) + Math.abs(point.y - finger.y) >= DRAG_VP) {
      this.moved = true;
      if (this.dragArmed) {
        this.dragging = true;
        this.button(1);
      }
    }
    // While deciding if the second tap is a drag, keep its target under the cursor.
    if (!this.dragArmed || this.dragging) this.move(dx, dy);
  }

  private finish(finger: Finger, time: number): void {
    if (this.dragging) {
      this.button(0);
      this.previousTap = undefined;
    } else if (this.moved) {
      this.previousTap = undefined;
    } else {
      const left = time - finger.time < LONG_PRESS_NS;
      this.button(left ? 1 : 2);
      this.button(0);
      this.previousTap = left && !this.dragArmed ? { id: finger.id, x: finger.x, y: finger.y, time: time } : undefined;
    }
    this.dragging = false;
    this.finger = undefined;
  }
}
