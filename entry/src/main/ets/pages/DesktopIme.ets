import { UIContext } from '@kit.ArkUI';
import { BusinessError, deviceInfo } from '@kit.BasicServicesKit';
import { inputMethod } from '@kit.IMEKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import nt from 'libhondows.so';

export class DesktopIme {
  private controller: inputMethod.InputMethodController = inputMethod.getController();
  private wanted: string = '';
  private attached: string = '';
  private updating: boolean = false;

  sync(focus: string, ui: UIContext): void {
    const next = focus.startsWith('0 ') ? '' : focus;
    if (next === this.wanted) return;
    this.wanted = next;
    void this.update(ui);
  }

  private async detach(): Promise<void> {
    this.attached = '';
    this.controller.off('insertText');
    this.controller.off('deleteLeft');
    this.controller.off('deleteRight');
    this.controller.off('sendFunctionKey');
    await this.controller.detach().catch(() => {});
  }

  private async attach(focus: string, ui: UIContext): Promise<void> {
    const fields = focus.split(' ');
    const password = fields[1] === '1';
    const config: inputMethod.TextConfig = {
      inputAttribute: {
        textInputType: password ? inputMethod.TextInputType.VISIBLE_PASSWORD : inputMethod.TextInputType.TEXT,
        enterKeyType: password ? inputMethod.EnterKeyType.DONE : inputMethod.EnterKeyType.NEWLINE,
      },
      newEditBox: true,
    };
    const showKeyboard = deviceInfo.deviceType !== deviceInfo.DeviceTypes.TYPE_2IN1;
    if (deviceInfo.sdkApiVersion >= 23) {
      await this.controller.attachWithUIContext(ui, config, { showKeyboard });
    } else {
      await this.controller.attach(showKeyboard, config);
    }
    this.attached = focus;
    if (this.wanted !== focus) return;
    const edit = (action: string, data: string): void => {
      if (this.attached === focus && this.wanted === focus) {
        nt.imeEdit(fields[0], action, data);
      }
    };
    this.controller.on('insertText', (text: string) => edit('t', text));
    this.controller.on('deleteLeft', (length: number) => edit('b', Math.min(length, 32).toString()));
    this.controller.on('deleteRight', (length: number) => edit('d', Math.min(length, 32).toString()));
    this.controller.on('sendFunctionKey', () => edit('e', '1'));
  }

  private async update(ui: UIContext): Promise<void> {
    if (this.updating) return;
    this.updating = true;
    try {
      while (this.attached !== this.wanted) {
        if (this.attached) await this.detach();
        if (this.wanted) await this.attach(this.wanted, ui);
      }
    } catch (error) {
      if (this.attached) await this.detach();
      hilog.warn(0, 'HondowsIme', 'Desktop IME request failed, code %{public}d', (error as BusinessError).code);
    } finally {
      this.updating = false;
    }
  }
}
