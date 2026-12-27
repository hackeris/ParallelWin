import { abilityAccessCtrl, bundleManager, common, Permissions } from '@kit.AbilityKit';
import { preferences } from '@kit.ArkData';
import { BusinessError, pasteboard } from '@kit.BasicServicesKit';
import nt from 'libhondows.so';

const READ_PERMISSION: Permissions = 'ohos.permission.READ_PASTEBOARD';
const WINDOWS_TEXT: string = 'hondows.windows.text';
const SYNC_KEY: string = 'clipboardSync';

export async function hasClipboardReadDeclaration(): Promise<boolean> {
  const bundle = await bundleManager.getBundleInfoForSelf(bundleManager.BundleFlag.GET_BUNDLE_INFO_WITH_REQUESTED_PERMISSION);
  return bundle.reqPermissionDetails.some((item) => item.name === READ_PERMISSION);
}

export async function loadClipboardSync(context: common.Context): Promise<boolean> {
  const settings = await preferences.getPreferences(context, 'desktop');
  return (await settings.get(SYNC_KEY, true)) as boolean;
}

export async function saveClipboardSync(context: common.Context, enabled: boolean): Promise<void> {
  const settings = await preferences.getPreferences(context, 'desktop');
  await settings.put(SYNC_KEY, enabled);
  await settings.flush();
}

export class DesktopClipboard {
  private board: pasteboard.SystemPasteboard = pasteboard.getSystemPasteboard();
  private active: boolean = false;
  private generation: number = 0;
  private enteredForeground: number = 0;
  private authorized: boolean = false;
  private hostChanged: boolean = false;
  private hostSeen: number = -1;
  private windowsSeen: number = 0;
  private updating: boolean = false;
  private retryAt: number = 0;
  private onUpdate: () => void = () => { this.hostChanged = true; };
  private onReadAccess: (allowed: boolean) => void;
  private onPasteAvailable: (available: boolean) => void;

  constructor(onReadAccess: (allowed: boolean) => void, onPasteAvailable: (available: boolean) => void) {
    this.onReadAccess = onReadAccess;
    this.onPasteAvailable = onPasteAvailable;
  }

  private foreground(): boolean {
    return AppStorage.get<boolean>('hondowsForeground') === true;
  }

  private stillActive(generation: number): boolean {
    return this.active && this.foreground() && this.generation === generation &&
      AppStorage.get<number>('hondowsForegroundEpoch') === this.enteredForeground;
  }

  async checkPermission(prompt?: common.UIAbilityContext): Promise<boolean> {
    const generation = this.generation;
    try {
      const bundle = await bundleManager.getBundleInfoForSelf(bundleManager.BundleFlag.GET_BUNDLE_INFO_WITH_REQUESTED_PERMISSION);
      const index = bundle.reqPermissionDetails.findIndex((item) => item.name === READ_PERMISSION);
      if (index < 0 || (prompt ? !this.foreground() : !this.stillActive(generation))) return false;
      let allowed = bundle.permissionGrantStates[index] === bundleManager.PermissionGrantState.PERMISSION_GRANTED;
      if (!allowed && prompt) {
        const result = await abilityAccessCtrl.createAtManager().requestPermissionsFromUser(prompt, [READ_PERMISSION]);
        allowed = result.authResults[0] === abilityAccessCtrl.GrantStatus.PERMISSION_GRANTED;
      }
      if (this.stillActive(generation)) {
        this.authorized = allowed;
        this.onReadAccess(allowed);
        if (allowed) this.hostChanged = true;
      }
      return allowed;
    } catch (error) {
      if (this.stillActive(generation)) {
        this.authorized = false;
        this.onReadAccess(false);
      }
      return false;
    }
  }

  pasted(revision: number, host: number): void {
    if (!this.active || !this.foreground()) return;
    this.windowsSeen = revision;
    this.hostSeen = host;
    this.hostChanged = true;
    this.onPasteAvailable(false);
  }

  private async writeWindowsText(text: string): Promise<void> {
    const generation = this.generation;
    const data = pasteboard.createData(pasteboard.MIMETYPE_TEXT_PLAIN, text);
    const property = data.getProperty();
    property.tag = WINDOWS_TEXT;
    data.setProperty(property);
    const previous = this.board.getChangeCount();
    await this.board.setData(data);
    if (this.stillActive(generation)) {
      const current = this.board.getChangeCount();
      if (current === previous + 1) {
        this.hostSeen = current;
        this.onPasteAvailable(false);
      } else {
        this.hostChanged = true;
      }
    }
  }

  resetSession(): void {
    this.setActive(false);
    this.hostSeen = -1;
  }

  setActive(active: boolean): void {
    active = active && this.foreground();
    const foreground = AppStorage.get<number>('hondowsForegroundEpoch') ?? 0;
    if (active && this.active && foreground !== this.enteredForeground) this.setActive(false);
    if (active === this.active) return;
    this.active = active;
    ++this.generation;
    this.authorized = false;
    this.onReadAccess(false);
    this.onPasteAvailable(false);
    if (active) {
      this.enteredForeground = foreground;
      this.hostChanged = true;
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
    if (revision !== this.windowsSeen || this.hostChanged) {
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
      await this.writeWindowsText(reply.substring(5));
    }
    if (this.stillActive(generation)) this.windowsSeen = revision;
  }

  private async copyToWindows(generation: number, revision: number): Promise<void> {
    const host = this.board.getChangeCount();
    this.hostChanged = false;
    if (host === this.hostSeen) {
      this.onPasteAvailable(false);
      return;
    }
    let data: pasteboard.PasteData;
    try {
      const hasText = await this.board.hasDataType(pasteboard.MIMETYPE_TEXT_PLAIN);
      if (!this.stillActive(generation)) return;
      if (this.board.getChangeCount() !== host) {
        this.hostChanged = true;
        return;
      }
      if (!hasText || !this.authorized) {
        if (!hasText) this.hostSeen = host;
        this.onPasteAvailable(hasText);
        return;
      }
      this.onPasteAvailable(false);
      data = await this.board.getData();
    } catch (error) {
      if (!this.stillActive(generation)) return;
      const code = (error as BusinessError).code;
      if (code === 201 && this.authorized) {
        this.authorized = false;
        this.onReadAccess(false);
        this.hostChanged = true;
      } else if (code !== 201) {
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
      this.windowsSeen = Number(reply.substring(4));
    } else if (reply === 'busy' || reply === 'unavailable' || reply === 'changed') {
      this.hostChanged = true;
      this.retryAt = Date.now() + 200;
      return;
    }
    this.hostSeen = host;
  }
}
