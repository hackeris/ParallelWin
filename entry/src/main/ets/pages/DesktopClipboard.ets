import { abilityAccessCtrl, bundleManager, common, Permissions } from '@kit.AbilityKit';
import { preferences } from '@kit.ArkData';
import { BusinessError, pasteboard } from '@kit.BasicServicesKit';
import nt from 'libhondows.so';

const READ_PERMISSION: Permissions = 'ohos.permission.READ_PASTEBOARD';
const WINDOWS_TEXT: string = 'hondows.windows.text';
const SYNC_KEY: string = 'clipboardSync';

export async function loadClipboardSync(context: common.Context): Promise<boolean> {
  const settings = await preferences.getPreferences(context, 'desktop');
  return (await settings.get(SYNC_KEY, false)) as boolean;
}

export async function saveClipboardSync(context: common.Context, enabled: boolean): Promise<void> {
  const settings = await preferences.getPreferences(context, 'desktop');
  await settings.put(SYNC_KEY, enabled);
  await settings.flush();
}

export async function writeWindowsText(text: string): Promise<void> {
  const data = pasteboard.createData(pasteboard.MIMETYPE_TEXT_PLAIN, text);
  const property = data.getProperty();
  property.tag = WINDOWS_TEXT;
  data.setProperty(property);
  await pasteboard.getSystemPasteboard().setData(data);
}

export class DesktopClipboard {
  private board: pasteboard.SystemPasteboard = pasteboard.getSystemPasteboard();
  private active: boolean = false;
  private generation: number = 0;
  private enteredForeground: number = 0;
  private temporary: boolean = false;
  private authorized: boolean = false;
  private hostChanged: boolean = false;
  private hostSeen: number = -1;
  private windowsSeen: number = 0;
  private updating: boolean = false;
  private retryAt: number = 0;
  private onUpdate: () => void = () => { this.hostChanged = true; };
  private onReadAccess: (allowed: boolean) => void;

  constructor(onReadAccess: (allowed: boolean) => void) {
    this.onReadAccess = onReadAccess;
  }

  private foreground(): boolean {
    return AppStorage.get<boolean>('hondowsForeground') === true;
  }

  private stillActive(generation: number): boolean {
    return this.active && this.foreground() && this.generation === generation &&
      AppStorage.get<number>('hondowsForegroundEpoch') === this.enteredForeground;
  }

  private readAllowed(): boolean {
    return this.active && (this.temporary || this.authorized);
  }

  async checkPermission(prompt?: common.UIAbilityContext): Promise<void> {
    const generation = this.generation;
    try {
      const bundle = await bundleManager.getBundleInfoForSelf(bundleManager.BundleFlag.GET_BUNDLE_INFO_WITH_REQUESTED_PERMISSION);
      const index = bundle.reqPermissionDetails.findIndex((item) => item.name === READ_PERMISSION);
      if (index < 0 || !this.stillActive(generation)) return;
      let allowed = bundle.permissionGrantStates[index] === bundleManager.PermissionGrantState.PERMISSION_GRANTED;
      if (!allowed && prompt) {
        const result = await abilityAccessCtrl.createAtManager().requestPermissionsFromUser(prompt, [READ_PERMISSION]);
        allowed = result.authResults[0] === abilityAccessCtrl.GrantStatus.PERMISSION_GRANTED;
      }
      if (this.stillActive(generation)) {
        this.authorized = allowed;
        this.onReadAccess(this.readAllowed());
        if (allowed) this.hostChanged = true;
      }
    } catch (error) {
      if (this.stillActive(generation)) {
        this.authorized = false;
        this.onReadAccess(this.readAllowed());
      }
    }
  }

  temporaryAccess(): void {
    if (!this.active || !this.foreground()) return;
    this.temporary = true;
    this.hostChanged = true;
    this.onReadAccess(true);
  }

  windowsWritten(revision: number): void {
    if (this.active && this.foreground()) this.windowsSeen = revision;
  }

  setActive(active: boolean): void {
    active = active && this.foreground();
    const foreground = AppStorage.get<number>('hondowsForegroundEpoch') ?? 0;
    if (active && this.active && foreground !== this.enteredForeground) this.setActive(false);
    if (active === this.active) return;
    this.active = active;
    ++this.generation;
    this.temporary = false;
    this.authorized = false;
    this.onReadAccess(false);
    if (active) {
      this.enteredForeground = foreground;
      this.hostChanged = true;
      this.hostSeen = -1;
      this.windowsSeen = nt.clipboardRevision();
      this.retryAt = 0;
      this.board.on('update', this.onUpdate);
      void this.checkPermission();
    } else {
      this.board.off('update', this.onUpdate);
    }
  }

  poll(): void {
    if (!this.active || this.updating || !this.foreground() || Date.now() < this.retryAt) return;
    const revision = nt.clipboardRevision();
    if (revision !== this.windowsSeen || (this.hostChanged && this.readAllowed())) {
      void this.update(this.generation, revision);
    }
  }

  private async update(generation: number, revision: number): Promise<void> {
    this.updating = true;
    try {
      if (revision !== this.windowsSeen) {
        await this.copyFromWindows(generation, revision);
      } else {
        await this.copyToWindows(generation, revision);
      }
    } catch (error) {
      if (this.stillActive(generation)) {
        this.hostChanged = true;
        this.retryAt = Date.now() + 200;
      }
    } finally {
      this.updating = false;
    }
  }

  private async copyFromWindows(generation: number, revision: number): Promise<void> {
    const hostBefore = this.board.getChangeCount();
    const reply = await nt.requestClipboard();
    if (!this.stillActive(generation) || nt.clipboardRevision() !== revision) return;
    if (reply === 'busy' || reply === 'unavailable') {
      this.retryAt = Date.now() + 200;
      return;
    }
    if (reply.startsWith('text ') && reply.length > 5 && this.board.getChangeCount() === hostBefore) {
      await writeWindowsText(reply.substring(5));
    }
    if (this.stillActive(generation)) this.windowsSeen = revision;
  }

  private async copyToWindows(generation: number, revision: number): Promise<void> {
    const host = this.board.getChangeCount();
    this.hostChanged = false;
    if (host === this.hostSeen) return;
    let data: pasteboard.PasteData;
    try {
      if (!await this.board.hasDataType(pasteboard.MIMETYPE_TEXT_PLAIN)) {
        if (this.stillActive(generation)) this.hostSeen = host;
        return;
      }
      if (!this.stillActive(generation)) return;
      data = await this.board.getData();
    } catch (error) {
      if (this.stillActive(generation) && (error as BusinessError).code === 201) {
        this.temporary = false;
        this.authorized = false;
        this.onReadAccess(false);
      } else if (this.stillActive(generation)) {
        this.hostChanged = true;
        this.retryAt = Date.now() + 200;
      }
      return;
    }
    if (!this.stillActive(generation)) return;
    if (nt.clipboardRevision() !== revision || this.board.getChangeCount() !== host) {
      this.hostChanged = true;
      return;
    }
    const text = data.getPrimaryText();
    if (!text || (revision !== 0 && data.getProperty().tag === WINDOWS_TEXT)) {
      this.hostSeen = host;
      return;
    }
    const reply = await nt.requestClipboard(text, revision);
    if (!this.stillActive(generation)) return;
    if (reply.startsWith('set ')) {
      this.windowsWritten(Number(reply.substring(4)));
    } else if (reply === 'busy' || reply === 'unavailable' || reply === 'changed') {
      this.hostChanged = true;
      this.retryAt = Date.now() + 200;
      return;
    }
    this.hostSeen = host;
  }
}
