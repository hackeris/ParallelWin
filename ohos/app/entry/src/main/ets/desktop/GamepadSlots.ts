// The bits and axis ranges in PocketNT's controller reports follow XInput.
export enum GamepadButton {
  Up = 0x0001, Down = 0x0002, Left = 0x0004, Right = 0x0008,
  Start = 0x0010, Back = 0x0020, LeftStick = 0x0040, RightStick = 0x0080,
  LeftShoulder = 0x0100, RightShoulder = 0x0200, Guide = 0x0400,
  A = 0x1000, B = 0x2000, X = 0x4000, Y = 0x8000,
  // Digital triggers are converted to bytes before sending the report.
  LeftTrigger = 0x10000, RightTrigger = 0x20000
}

export interface GamepadAxes {
  x?: number;
  y?: number;
  rx?: number;
  ry?: number;
  z?: number;
  rz?: number;
  hatX?: number;
  hatY?: number;
  brake?: number;
  gas?: number;
}

export interface GamepadReport {
  buttons: number;
  lt: number;
  rt: number;
  lx: number;
  ly: number;
  rx: number;
  ry: number;
}

function stick(value: number | undefined, previous: number, invert: boolean): number {
  if (value === undefined || !Number.isFinite(value)) return previous;
  const v = Math.max(-1, Math.min(1, invert ? -value : value));
  return Math.round(v * (v < 0 ? 32768 : 32767)) || 0;
}

function trigger(value: number | undefined, previous: number | undefined): number | undefined {
  if (value === undefined || !Number.isFinite(value)) return previous;
  // ArkUI can include a zero for an axis that the device lacks. Keep the
  // button fallback until this trigger has actually supplied analog data.
  if (previous === undefined && value <= 0) return undefined;
  return Math.round(Math.max(0, Math.min(1, value)) * 255);
}

function same(a: GamepadReport | undefined, b: GamepadReport | undefined): boolean {
  if (!a || !b) return a === b;
  return a.buttons === b.buttons && a.lt === b.lt && a.rt === b.rt &&
    a.lx === b.lx && a.ly === b.ly && a.rx === b.rx && a.ry === b.ry;
}

class Pad {
  readonly device: number;
  keys: number = 0;
  private hatX: number = 0;
  private hatY: number = 0;
  private lx: number = 0;
  private ly: number = 0;
  private rx: number = 0;
  private ry: number = 0;
  private lt?: number;
  private rt?: number;
  private usesRxRy: boolean = false;

  constructor(device: number) {
    this.device = device;
  }

  axes(a: GamepadAxes): void {
    this.lx = stick(a.x, this.lx, false);
    this.ly = stick(a.y, this.ly, true);
    // Some pads use Z/RZ for the right stick and report RX/RY as zeros.
    if ((a.rx && Number.isFinite(a.rx)) || (a.ry && Number.isFinite(a.ry))) this.usesRxRy = true;
    this.rx = stick(this.usesRxRy ? a.rx : a.z ?? a.rx, this.rx, false);
    this.ry = stick(this.usesRxRy ? a.ry : a.rz ?? a.ry, this.ry, true);
    this.lt = trigger(a.brake, this.lt);
    this.rt = trigger(a.gas, this.rt);
    if (a.hatX !== undefined && Number.isFinite(a.hatX)) {
      this.hatX = a.hatX < -0.5 ? GamepadButton.Left : a.hatX > 0.5 ? GamepadButton.Right : 0;
    }
    if (a.hatY !== undefined && Number.isFinite(a.hatY)) {
      this.hatY = a.hatY < -0.5 ? GamepadButton.Up : a.hatY > 0.5 ? GamepadButton.Down : 0;
    }
  }

  report(): GamepadReport {
    return {
      buttons: (this.keys & 0xffff) | this.hatX | this.hatY,
      lt: this.lt ?? (this.keys & GamepadButton.LeftTrigger ? 255 : 0),
      rt: this.rt ?? (this.keys & GamepadButton.RightTrigger ? 255 : 0),
      lx: this.lx, ly: this.ly, rx: this.rx, ry: this.ry
    };
  }
}

// Keep slot numbers stable when an earlier player unplugs. XInput allows four.
export class GamepadSlots {
  private readonly pads: (Pad | undefined)[] = [undefined, undefined, undefined, undefined];
  private readonly sent: (GamepadReport | undefined)[] = [undefined, undefined, undefined, undefined];
  private readonly removing = new Set<number>();
  private readonly send: (slot: number, state?: GamepadReport) => boolean;
  private pending: boolean = false;

  constructor(send: (slot: number, state?: GamepadReport) => boolean) {
    this.send = send;
  }

  private publish(slot: number): void {
    // If the channel was busy when a pad left, finish that removal before
    // advertising another device in its slot, even if both are neutral.
    if (this.removing.has(slot)) {
      if (!this.send(slot)) {
        this.pending = true;
        return;
      }
      this.sent[slot] = undefined;
      this.removing.delete(slot);
    }
    const report = this.pads[slot]?.report();
    if (same(this.sent[slot], report)) return;
    if (this.send(slot, report)) this.sent[slot] = report;
    else this.pending = true;
  }

  retry(): void {
    if (!this.pending) return;
    this.pending = false;
    for (let i = 0; i < this.pads.length; ++i) this.publish(i);
  }

  private find(device: number): number {
    return this.pads.findIndex((pad: Pad | undefined) => pad?.device === device);
  }

  private acquire(device: number): number {
    if (device < 0 || !Number.isInteger(device)) return -1;
    const known = this.find(device);
    if (known >= 0) return known;
    const slot = this.pads.indexOf(undefined);
    if (slot >= 0) this.pads[slot] = new Pad(device);
    return slot;
  }

  connect(device: number): void {
    const slot = this.acquire(device);
    if (slot >= 0) this.publish(slot);
  }

  disconnect(device: number): void {
    const slot = this.find(device);
    if (slot < 0) return;
    this.pads[slot] = undefined;
    if (this.sent[slot]) this.removing.add(slot);
    this.publish(slot);
  }

  reconcile(connected: number[]): void {
    for (const pad of this.pads) {
      if (pad && !connected.includes(pad.device)) this.disconnect(pad.device);
    }
  }

  button(device: number, mask: GamepadButton, down: boolean): void {
    const slot = down ? this.acquire(device) : this.find(device);
    const pad = this.pads[slot];
    if (!pad) return;
    pad.keys = down ? pad.keys | mask : pad.keys & ~mask;
    this.publish(slot);
  }

  axes(device: number | undefined, values: GamepadAxes): void {
    if (device === undefined) {
      // A focus event without a device ID is ambiguous in multiplayer.
      for (const pad of this.pads) {
        if (!pad) continue;
        if (device !== undefined) return;
        device = pad.device;
      }
      if (device === undefined) return;
    }
    const slot = this.acquire(device);
    const pad = this.pads[slot];
    if (!pad) return;
    pad.axes(values);
    this.publish(slot);
  }

  release(): void {
    for (let i = 0; i < this.pads.length; ++i) {
      const pad = this.pads[i];
      if (!pad) continue;
      this.pads[i] = new Pad(pad.device);
      this.publish(i);
    }
  }
}
