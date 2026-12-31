import { deviceInfo } from '@kit.BasicServicesKit';
import { inputDevice, KeyCode } from '@kit.InputKit';
import nt from 'libhondows.so';
import { GamepadAxes, GamepadButton, GamepadReport, GamepadSlots } from './GamepadSlots';

const buttons = new Map<number, GamepadButton>([
  [KeyCode.KEYCODE_BUTTON_A, GamepadButton.A], [KeyCode.KEYCODE_BUTTON_B, GamepadButton.B],
  [KeyCode.KEYCODE_BUTTON_X, GamepadButton.X], [KeyCode.KEYCODE_BUTTON_Y, GamepadButton.Y],
  [KeyCode.KEYCODE_BUTTON_L1, GamepadButton.LeftShoulder], [KeyCode.KEYCODE_BUTTON_R1, GamepadButton.RightShoulder],
  [KeyCode.KEYCODE_BUTTON_L2, GamepadButton.LeftTrigger], [KeyCode.KEYCODE_BUTTON_R2, GamepadButton.RightTrigger],
  [KeyCode.KEYCODE_BUTTON_THUMBL, GamepadButton.LeftStick], [KeyCode.KEYCODE_BUTTON_THUMBR, GamepadButton.RightStick],
  [KeyCode.KEYCODE_BUTTON_START, GamepadButton.Start], [KeyCode.KEYCODE_BUTTON_SELECT, GamepadButton.Back],
  [KeyCode.KEYCODE_BUTTON_MODE, GamepadButton.Guide]
]);

// Keyboards and system navigation share these codes with controllers.
const joystickKeys = new Map<number, GamepadButton>([
  [KeyCode.KEYCODE_DPAD_UP, GamepadButton.Up], [KeyCode.KEYCODE_DPAD_DOWN, GamepadButton.Down],
  [KeyCode.KEYCODE_DPAD_LEFT, GamepadButton.Left], [KeyCode.KEYCODE_DPAD_RIGHT, GamepadButton.Right],
  [KeyCode.KEYCODE_MENU, GamepadButton.Start], [KeyCode.KEYCODE_BACK, GamepadButton.Back]
]);

function send(slot: number, state?: GamepadReport): boolean {
  if (!state) return nt.gamepad(slot);
  return nt.gamepad(slot, state.buttons, state.lt, state.rt, state.lx, state.ly, state.rx, state.ry);
}

export class DesktopGamepads {
  private slots?: GamepadSlots;
  private generation: number = 0;
  private watching: boolean = false;
  private readonly changed = (event: inputDevice.DeviceListener): void => {
    if (event.type === 'remove') this.slots?.disconnect(event.deviceId);
    void this.refresh();
  };

  session(connected: boolean): void {
    if (!connected) {
      if (!this.slots) return;
      this.generation++;
      this.slots = undefined;
      if (this.watching) {
        try {
          inputDevice.off('change', this.changed);
        } catch (_) {
          // The input service can already be gone at shutdown.
        }
        this.watching = false;
      }
      return;
    }
    if (this.slots) {
      this.slots.retry();
      return;
    }
    this.slots = new GamepadSlots(send);
    try {
      inputDevice.on('change', this.changed);
      this.watching = true;
    } catch (_) {
      // Key and axis events can still identify the device.
    }
    void this.refresh();
  }

  async refresh(): Promise<void> {
    if (!this.slots) return;
    const generation = ++this.generation;
    try {
      const ids = await inputDevice.getDeviceList();
      const pads = await Promise.all(ids.map(async (id: number): Promise<boolean> => {
        try {
          const device = await inputDevice.getDeviceInfo(id);
          return device.sources.includes('joystick');
        } catch (_) {
          return false;
        }
      }));
      if (!this.slots || generation !== this.generation) return;
      this.slots.reconcile(ids);
      for (let i = 0; i < ids.length; ++i) {
        if (pads[i]) this.slots.connect(ids[i]);
      }
    } catch (_) {
      // An unavailable device list does not mean every pad was removed.
    }
  }

  key(event: KeyEvent): boolean {
    if (!this.slots) return false;
    const button = buttons.get(event.keyCode) ??
      (event.keySource === KeySource.JOYSTICK ? joystickKeys.get(event.keyCode) : undefined);
    if (button === undefined) return false;
    this.slots.button(event.deviceId, button, event.type === KeyType.Down);
    return true;
  }

  axes(event: FocusAxisEvent): void {
    if (!this.slots || (event.source !== SourceType.JOYSTICK && event.sourceTool !== SourceTool.JOYSTICK)) return;
    const axes = event.axisMap;
    const values: GamepadAxes = {
      x: axes.get(AxisModel.ABS_X), y: axes.get(AxisModel.ABS_Y),
      z: axes.get(AxisModel.ABS_Z), rz: axes.get(AxisModel.ABS_RZ),
      brake: axes.get(AxisModel.ABS_BRAKE), gas: axes.get(AxisModel.ABS_GAS),
      hatX: axes.get(AxisModel.ABS_HAT0X), hatY: axes.get(AxisModel.ABS_HAT0Y)
    };
    if (deviceInfo.sdkApiVersion >= 23) {
      values.rx = axes.get(AxisModel.ABS_RX);
      values.ry = axes.get(AxisModel.ABS_RY);
    }
    this.slots.axes(event.deviceId, values);
  }

  release(): void {
    this.slots?.release();
  }
}
