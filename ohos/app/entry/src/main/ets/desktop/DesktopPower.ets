import { batteryInfo, commonEventManager, power } from '@kit.BasicServicesKit';
import nt from 'libhondows.so';

// PocketNT's B message uses the low byte for the remaining percentage.
// Absence of a battery describes a desktop on external power.
enum PowerFlag {
  Battery = 0x100,
  Online = 0x200,
  Charging = 0x400,
  Discharging = 0x800,
  Saver = 0x1000,
  ScreenOff = 0x2000,
  Standby = 0x4000
}

function batteryState(previous: number): number {
  try {
    if (!batteryInfo.isBatteryPresent) return 0;
    const level = batteryInfo.batterySOC;
    if (Number.isInteger(level) && level >= 0 && level <= 100) {
      const charging = batteryInfo.chargingStatus === batteryInfo.BatteryChargeState.ENABLE;
      const online = charging || batteryInfo.pluggedType !== batteryInfo.BatteryPluggedType.NONE;
      return level | PowerFlag.Battery | (online ? PowerFlag.Online : PowerFlag.Discharging) |
        (charging ? PowerFlag.Charging : 0);
    }
  } catch (_) {
    // A temporary read failure should not simulate unplugging a battery.
  }
  return previous & 0xfff;
}

function powerState(previous: number): number {
  let state = batteryState(previous);
  try {
    const mode = power.getPowerMode();
    if (mode === power.DevicePowerMode.MODE_POWER_SAVE || mode === power.DevicePowerMode.MODE_EXTREME_POWER_SAVE ||
      mode === power.DevicePowerMode.MODE_CUSTOM_POWER_SAVE) state |= PowerFlag.Saver;
  } catch (_) {
    state |= previous & PowerFlag.Saver;
  }
  try {
    if (!power.isActive()) state |= PowerFlag.ScreenOff;
  } catch (_) {
    state |= previous & PowerFlag.ScreenOff;
  }
  try {
    if (power.isStandby()) state |= PowerFlag.Standby;
  } catch (_) {
    state |= previous & PowerFlag.Standby;
  }
  return state;
}

export class DesktopPower {
  private active: boolean = false;
  private subscriber?: commonEventManager.CommonEventSubscriber;
  private state: number = 0;
  private sent: number = -1;

  session(active: boolean): void {
    if (active === this.active) {
      if (active) this.flush();
      return;
    }
    this.active = active;
    this.sent = -1;
    if (!active) {
      const old = this.subscriber;
      this.subscriber = undefined;
      if (old) {
        try {
          commonEventManager.unsubscribe(old);
        } catch (_) {
          // The common event service may have stopped during shutdown.
        }
      }
      return;
    }
    try {
      const subscriber = commonEventManager.createSubscriberSync({
        events: [commonEventManager.Support.COMMON_EVENT_BATTERY_CHANGED,
          commonEventManager.Support.COMMON_EVENT_POWER_CONNECTED,
          commonEventManager.Support.COMMON_EVENT_POWER_DISCONNECTED,
          commonEventManager.Support.COMMON_EVENT_CHARGING,
          commonEventManager.Support.COMMON_EVENT_DISCHARGING,
          commonEventManager.Support.COMMON_EVENT_POWER_SAVE_MODE_CHANGED,
          commonEventManager.Support.COMMON_EVENT_DEVICE_IDLE_MODE_CHANGED,
          commonEventManager.Support.COMMON_EVENT_SCREEN_ON,
          commonEventManager.Support.COMMON_EVENT_SCREEN_OFF]
      });
      this.subscriber = subscriber;
      commonEventManager.subscribe(subscriber, (err) => {
        if (!err && this.subscriber === subscriber) this.refresh();
      });
    } catch (_) {
      // Initial connection and foreground entry also refresh the snapshot.
    }
    this.refresh();
  }

  refresh(): void {
    if (!this.active) return;
    this.state = powerState(this.state);
    this.flush();
  }

  private flush(): void {
    // Retry only an unsent value on the normal session tick. No sensor
    // queries or native calls are needed while the state is unchanged.
    if (this.sent !== this.state && nt.setPowerState(this.state)) this.sent = this.state;
  }
}
