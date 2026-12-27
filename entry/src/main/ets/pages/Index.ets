import { common } from '@kit.AbilityKit';
import { fileIo as fs, picker } from '@kit.CoreFileKit';
import { pasteboard, systemDateTime } from '@kit.BasicServicesKit';
import { KeyboardAvoidMode, window } from '@kit.ArkUI';
import nt from 'libhondows.so';
import { DesktopClipboard, hasClipboardReadDeclaration, loadClipboardSync, saveClipboardSync } from './DesktopClipboard';
import { DesktopIme } from './DesktopIme';
import { mouseButton, windowsKey, windowsPasteShortcut } from './DesktopInput';
import { appDownload, authorizedFolder, exchangeFiles, exportFile, importApplicationFiles, importFile, setSharedFolder,
  sharedName, sharedUri, supportsSharedFolder } from './DesktopFiles';

const DESKTOP_FOCUS: string = 'windows-desktop';
const GRAPHICS_SETTINGS: string = '/gpu.experimental';
const TOUCH_LONG_PRESS_NS: number = 520_000_000;
const TOUCH_DRAG_VP: number = 6;
const TOUCH_SCROLL_STEP_VP: number = 30;
const TOOL_SIZE: number = 36;
const TOOL_MARGIN: number = 8;
const TOOL_BACKGROUND: string = '#CC20242B';
const PANEL_BACKGROUND: string = '#EE20242B';
const TOOL_TEXT: string = '#F5F7FA';
const TOOL_SELECTED: string = '#A9CAFF';

enum DesktopPanel {
  Closed, Menu, Keyboard, Programs, Files
}

interface TouchScroll {
  peer: number;
  x: number;
  y: number;
  ended: boolean;
}

class DesktopSurface extends XComponentController {
  onSurfaceCreated(id: string): void {
    nt.setSurface(id);
  }

  onSurfaceDestroyed(_id: string): void {
    nt.setSurface('');
  }
}

@Entry
@Component
struct Index {
  @State private ready: boolean = false;
  @State private mode: number = 0;
  @State private busy: boolean = false;
  @State private showImagePicker: boolean = false;
  @State private windowsEdition: string = '';
  @State private program: string = '';
  @State private programArgument: string = '';
  @State private input: string = '';
  @State private status: string = '';
  @State private installPercent: number = -1;
  @State private details: string = '';
  @State private fullscreen: boolean = false;
  @State private desktopPanel: DesktopPanel = DesktopPanel.Closed;
  private clipboardBusy: boolean = false;
  @State private clipboardSync: boolean = true;
  @State private clipboardReadAllowed: boolean = false;
  @State private clipboardPasteAvailable: boolean = false;
  @State private showFiles: boolean = false;
  @State private showClipboardSettings: boolean = false;
  @State private clipboardPermissionAvailable: boolean = false;
  @State private hardwareGraphics: boolean = false;
  @State private openGLAvailable: boolean = false;
  @State private files: string[] = [];
  @State private oldSystems: string[] = [];
  @State private selection: string = '';
  @State private shareUri: string = '';
  @State private publicDownload: boolean = false;
  @State private drawWidth: number = 1;
  @State private drawHeight: number = 1;
  @State private toolOffsetX: number = 0;
  @State private toolOffsetY: number = 0;
  @State private toolsHeight: number = TOOL_SIZE;
  private dragToolX: number = 0;
  private dragToolY: number = 0;
  private resizeTimer: number = -1;
  private restoreWindow: boolean = false;
  private home: string = '';
  private exchange: string = '';
  private downloadFolder: Promise<string> = Promise.resolve('');
  private zinkAvailable: Promise<boolean> = Promise.resolve(false);
  private importRoot: string = '';
  private installTotal: number = 0;
  private nextInstallUpdate: number = 0;
  private lastLog: string = '';
  private timer: number = -1;
  private buttons: number = 0;
  private cursorX: number = 0;
  private cursorY: number = 0;
  private finger: number = -1;
  private touchOriginX: number = 0;
  private touchOriginY: number = 0;
  private touchDownTime: number = 0;
  private touchLeftHeld: boolean = false;
  private touchScroll: TouchScroll | undefined = undefined;
  private heldKeys: Set<number> = new Set<number>();
  private clipboardShortcutHeld: boolean = false;
  private windowChange: Promise<void> = Promise.resolve();
  private autoDesktop: boolean = false;
  private scrollX: number = 0;
  private scrollY: number = 0;
  private controller: DesktopSurface = new DesktopSurface();
  private ime: DesktopIme = new DesktopIme();
  private desktopFocused: boolean = false;
  private pageVisible: boolean = true;
  private clipboardRequestEpoch: number = 0;
  private clipboard: DesktopClipboard = new DesktopClipboard((allowed: boolean) => this.clipboardReadAllowed = allowed,
    (available: boolean) => this.clipboardPasteAvailable = available);

  private context(): common.UIAbilityContext {
    return this.getUIContext().getHostContext() as common.UIAbilityContext;
  }

  aboutToAppear(): void {
    this.home = this.context().filesDir + '/hondows';
    try {
      if (!this.exists(this.home)) {
        fs.mkdirSync(this.home, true);
      }
      this.importRoot = nt.root(this.home);
      this.ready = this.hasWindows();
      this.refreshOldSystems();
      this.hardwareGraphics = this.graphicsEnabled();
      this.zinkAvailable = this.context().resourceManager.getRawFileContent('zink-licenses/Mesa.rst')
        .then(() => true).catch(() => false);
      void this.zinkAvailable.then((available: boolean) => this.openGLAvailable = available);
      this.exchange = this.home + '/exchange';
      if (!this.exists(this.exchange)) {
        fs.mkdirSync(this.exchange, true);
      }
      this.downloadFolder = appDownload(this.context()).then((folder: string) => {
        if (folder) {
          this.exchange = folder;
          this.publicDownload = true;
        }
        return folder;
      }).catch(() => '');
      void sharedUri(this.context()).then((uri: string) => this.shareUri = uri).catch(() => {});
      void loadClipboardSync(this.context()).then((enabled: boolean) => this.clipboardSync = enabled).catch(() => {});
      void hasClipboardReadDeclaration().then((available: boolean) => this.clipboardPermissionAvailable = available)
        .catch(() => {});
      this.timer = setInterval(() => this.tick(), 33);
    } catch (error) {
      this.status = '应用目录不可用';
    }
  }

  aboutToDisappear(): void {
    clearInterval(this.timer);
    clearTimeout(this.resizeTimer);
    this.ime.sync('', this.getUIContext());
    this.clipboard.setActive(false);
    this.releaseInput();
    nt.stop();
  }

  onPageHide(): void {
    this.pageVisible = false;
    this.clipboardRequestEpoch++;
    this.clipboard.setActive(false);
    this.ime.sync('', this.getUIContext());
    this.releaseInput();
  }

  onPageShow(): void {
    this.pageVisible = true;
  }

  onBackPress(): boolean {
    if (this.fullscreen) {
      this.selectDesktopPanel(this.desktopPanel === DesktopPanel.Closed ? DesktopPanel.Menu : DesktopPanel.Closed);
      return true;
    }
    return false;
  }

  private exists(path: string): boolean {
    try {
      return fs.accessSync(path);
    } catch (error) {
      return false;
    }
  }

  private hasWindows(): boolean {
    return this.exists(nt.root(this.home) + '/Windows/System32/ntdll.dll');
  }

  private tick(): void {
    const state = nt.poll();
    this.clipboard.setActive(this.clipboardSync && state === 2 && this.fullscreen && this.pageVisible);
    if (!this.clipboardBusy) this.clipboard.poll();
    if (state === 2 && this.fullscreen && this.pageVisible && this.desktopFocused &&
        this.desktopPanel === DesktopPanel.Closed) {
      this.ime.sync(nt.textFocus(), this.getUIContext());
    } else {
      this.ime.sync('', this.getUIContext());
    }
    if (state === 3 && Date.now() >= this.nextInstallUpdate) {
      this.nextInstallUpdate = Date.now() + 750;
      void this.updateInstallProgress();
    }
    if (this.mode === state) {
      return;
    }
    const previous = this.mode;
    this.mode = state;
    if (state === 2) {
      this.status = 'NT 会话已连接';
      if (this.autoDesktop) {
        this.autoDesktop = false;
        if (!nt.launch('pntshell.exe')) {
          this.status = '桌面启动请求未发送';
        }
      }
    } else if (state === 0 && previous === 3) {
      this.ready = this.hasWindows();
      this.refreshOldSystems();
      if (this.ready && nt.root(this.home) !== this.importRoot) {
        this.status = 'Windows 镜像已启用';
        this.showImagePicker = false;
      } else {
        this.status = this.ready ? '导入失败，仍可使用原环境' : '导入失败，可查看安装日志';
      }
    } else if (state === 0 && previous === 4) {
      this.status = '图形检测已结束';
      void this.readLog();
    } else if (state === 0 && previous !== 0) {
      this.clipboardRequestEpoch++;
      this.clipboard.resetSession();
      this.releaseInput();
      if (this.fullscreen) {
        this.arrangeWindow(false);
      }
      this.status = '';
    }
  }

  private async updateInstallProgress(): Promise<void> {
    const path = this.home + '/install.log';
    try {
      if (this.installTotal === 0) {
        const head = await fs.readText(path, { offset: 0, length: 128 });
        const total = head.match(/^total (\d+)\n/m);
        if (total) {
          this.installTotal = Number(total[1]);
        }
      }
      if (this.installTotal > 0) {
        const stats = await fs.stat(path);
        const tail = await fs.readText(path, { offset: Math.max(0, stats.size - 512), length: 512 });
        const lines = tail.match(/^done \d+$/gm);
        if (lines && this.mode === 3) {
          const extracted = Number(lines[lines.length - 1].slice(5));
          this.installPercent = Math.min(100, Math.floor(100 * extracted / this.installTotal));
          this.status = '正在展开 Windows 文件';
        }
      }
    } catch (error) {
      // The installer may still be opening or writing the progress log.
    }
  }

  private async choose(): Promise<string> {
    const options = new picker.DocumentSelectOptions();
    options.maxSelectNumber = 1;
    const files = await new picker.DocumentViewPicker(this.context()).select(options);
    return files.length ? files[0] : '';
  }

  private async importWindows(): Promise<void> {
    this.busy = true;
    try {
      const uri = await this.choose();
      if (!uri) {
        return;
      }
      const image = await fs.open(uri, fs.OpenMode.READ_ONLY);
      try {
        this.importRoot = nt.root(this.home);
        const error = nt.install(image.fd, this.home, this.windowsEdition);
        if (error) {
          this.status = error;
        } else {
          this.installTotal = 0;
          this.installPercent = -1;
          this.nextInstallUpdate = Date.now() + 750;
          this.lastLog = '/install.log';
          this.details = '';
          this.mode = 3;
          this.status = '正在读取 Windows 镜像';
        }
      } finally {
        await fs.close(image);
      }
    } catch (error) {
      this.status = '无法读取选中的镜像';
    } finally {
      this.busy = false;
    }
  }

  private graphicsEnabled(): boolean {
    try {
      const setting = fs.readTextSync(this.home + GRAPHICS_SETTINGS, { length: 1 });
      return setting === '1' || setting === '2';
    } catch (error) {
      return false;
    }
  }

  private async replaceFile(path: string, content: ArrayBuffer | string): Promise<void> {
    const temporary = path + '.new';
    try {
      const file = await fs.open(temporary, fs.OpenMode.WRITE_ONLY | fs.OpenMode.CREATE | fs.OpenMode.TRUNC);
      try {
        const length = typeof content === 'string' ? content.length : content.byteLength;
        if (await fs.write(file.fd, content) !== length) {
          throw new Error('Incomplete file write');
        }
      } finally {
        await fs.close(file);
      }
      await fs.rename(temporary, path);
    } finally {
      await fs.unlink(temporary).catch(() => {});
    }
  }

  private async setHardwareGraphics(enabled: boolean): Promise<void> {
    if (this.busy || this.mode !== 0 || this.hardwareGraphics === enabled) {
      return;
    }
    this.busy = true;
    const previous = this.hardwareGraphics;
    this.hardwareGraphics = enabled;
    try {
      await this.replaceFile(this.home + GRAPHICS_SETTINGS, enabled ? '1\n' : '0\n');
      this.status = '';
    } catch (error) {
      this.hardwareGraphics = previous;
      this.status = '无法保存图形设置';
    } finally {
      this.busy = false;
    }
  }

  private async guestComponentMatches(path: string, bytes: Uint8Array): Promise<boolean> {
    try {
      const file = await fs.open(path, fs.OpenMode.READ_ONLY | fs.OpenMode.NOFOLLOW | fs.OpenMode.NONBLOCK);
      try {
        const info = await fs.stat(file.fd);
        if (!info.isFile() || info.size !== bytes.byteLength) return false;
        const current = new Uint8Array(bytes.byteLength);
        if (await fs.read(file.fd, current.buffer) !== current.byteLength) return false;
        for (let i = 0; i < current.byteLength; i++) {
          if (current[i] !== bytes[i]) return false;
        }
        return true;
      } finally {
        await fs.close(file);
      }
    } catch (error) {
      return false;
    }
  }

  private async installGuestComponent(directory: string, filename: string): Promise<void> {
    const bytes = await this.context().resourceManager.getRawFileContent(filename);
    const path = directory + '/' + filename;
    if (await this.guestComponentMatches(path, bytes)) return;
    await this.replaceFile(path, bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength));
  }

  private async start(): Promise<void> {
    this.busy = true;
    try {
      const system32 = nt.root(this.home) + '/Windows/System32';
      await this.installGuestComponent(system32, 'pntshell.exe');
      const hardware = this.graphicsEnabled();
      const openGL = hardware && await this.zinkAvailable;
      if (hardware) {
        try {
          await this.installGuestComponent(system32, 'pntd3d.dll');
          await this.installGuestComponent(system32, 'pntd3d64.dll');
          if (openGL) {
            await this.installGuestComponent(this.home, 'opengl-arm64.dll');
            await this.installGuestComponent(this.home, 'opengl-x64.dll');
          }
        } catch (error) {
          this.status = '无法准备图形驱动，可在图形设置中关闭硬件加速后重试';
          return;
        }
      }
      const downloaded = await this.downloadFolder;
      const shared = await authorizedFolder(this.shareUri).catch(() => '');
      const dpi = Math.round(this.getUIContext().vp2px(96) / 24) * 24;
      const error = nt.start(this.home, systemDateTime.getTimezoneSync(), downloaded, shared, dpi, openGL);
      this.status = error || (this.shareUri && !shared ? '正在启动 Windows，E: 需要重新授权' : '正在启动 Windows');
      if (!error) {
        this.lastLog = '/session.log';
        this.details = '';
        this.mode = 1;
        this.autoDesktop = true;
        this.arrangeWindow(true);
      }
    } catch (error) {
      this.status = '无法准备 Windows 桌面组件或启动会话';
    } finally {
      this.busy = false;
    }
  }

  private async importExecutable(preferOpenGL: boolean = false): Promise<void> {
    this.busy = true;
    try {
      const files = await new picker.DocumentViewPicker(this.context()).select(new picker.DocumentSelectOptions());
      if (!files.length) {
        return;
      }
      const imported = await importApplicationFiles(files, nt.root(this.home), preferOpenGL);
      if (!imported) {
        this.status = '请选择 EXE 和配套文件，文件名不能重复';
        return;
      }
      this.program = imported.path;
      this.programArgument = '';
      if (imported.openGL) {
        this.status = this.graphicsEnabled() ? '已为应用启用 OpenGL 加速' : '已配置 OpenGL，请开启硬件加速后启动 Windows';
      } else {
        this.status = preferOpenGL ? '已导入应用，保留应用自带的 OpenGL 配置' : '已导入应用';
      }
    } catch (error) {
      this.status = '无法导入应用';
    } finally {
      this.busy = false;
    }
  }

  private launch(): void {
    if (this.mode !== 2 || this.busy) return;
    if (!nt.launch(this.program.trim(), this.programArgument.trim())) {
      this.status = '启动请求未发送，请检查程序路径和会话状态';
    } else if (this.fullscreen) {
      this.selectDesktopPanel(DesktopPanel.Closed);
    }
  }

  private arrangeWindow(fullscreen: boolean): void {
    this.releaseInput();
    this.fullscreen = fullscreen;
    this.showFiles = false;
    this.desktopPanel = DesktopPanel.Closed;
    this.toolOffsetX = 0;
    this.toolOffsetY = 0;
    this.toolsHeight = TOOL_SIZE;
    this.getUIContext().setKeyboardAvoidMode(fullscreen ? KeyboardAvoidMode.NONE : KeyboardAvoidMode.OFFSET);
    const context = this.context();
    this.windowChange = this.windowChange.then(async () => {
      const current = await window.getLastWindow(context);
      if (fullscreen) {
        try {
          if (current.getWindowStatus() !== window.WindowStatusType.FULL_SCREEN) {
            await current.maximize(window.MaximizePresentation.ENTER_IMMERSIVE_DISABLE_TITLE_AND_DOCK_HOVER);
            this.restoreWindow = true;
          }
        } catch (error) {
          this.restoreWindow = false;
        }
      }
      await current.setWindowLayoutFullScreen(fullscreen).catch(() => {});
      await current.setSpecificSystemBarEnabled('status', !fullscreen).catch(() => {});
      await current.setSpecificSystemBarEnabled('navigation', !fullscreen).catch(() => {});
      await current.setSpecificSystemBarEnabled('navigationIndicator', !fullscreen).catch(() => {});
      if (!fullscreen && this.restoreWindow) {
        this.restoreWindow = false;
        if (current.getWindowStatus() === window.WindowStatusType.FULL_SCREEN) {
          await current.recover();
        }
      }
    }).catch(() => {});
    if (fullscreen) {
      this.focusDesktop();
    }
  }

  private focusDesktop(): void {
    this.getUIContext().getFocusController().requestFocus(DESKTOP_FOCUS);
  }

  private selectDesktopPanel(panel: DesktopPanel): void {
    this.desktopPanel = panel;
    if (panel === DesktopPanel.Closed) {
      this.focusDesktop();
      return;
    }
    this.releaseInput();
    if (panel === DesktopPanel.Files || panel === DesktopPanel.Programs) this.status = '';
    if (panel === DesktopPanel.Files) {
      void this.refreshFiles();
    }
  }

  private clampToolPosition(position: number, viewport: number, size: number): number {
    return Math.min(Math.max(TOOL_MARGIN, position), Math.max(TOOL_MARGIN, viewport - size - TOOL_MARGIN));
  }

  private toolX(): number {
    return this.clampToolPosition((this.drawWidth - TOOL_SIZE) / 2 + this.toolOffsetX, this.drawWidth, TOOL_SIZE);
  }

  private toolY(): number {
    return this.clampToolPosition(TOOL_MARGIN + this.toolOffsetY, this.drawHeight, TOOL_SIZE);
  }

  private toolbarWidth(): number {
    const width = this.desktopPanel === DesktopPanel.Menu ? 238 : 560;
    return Math.max(1, Math.min(width, this.drawWidth - TOOL_MARGIN * 2));
  }

  private toolbarY(): number {
    const below = this.toolY() + TOOL_SIZE + TOOL_MARGIN;
    const above = this.toolY() - this.toolsHeight - TOOL_MARGIN;
    const y = below + this.toolsHeight <= this.drawHeight - TOOL_MARGIN || above < TOOL_MARGIN ? below : above;
    return this.clampToolPosition(y, this.drawHeight, this.toolsHeight);
  }

  private dragTool(event: GestureEvent): void {
    const x = this.clampToolPosition(this.dragToolX + event.offsetX, this.drawWidth, TOOL_SIZE);
    const y = this.clampToolPosition(this.dragToolY + event.offsetY, this.drawHeight, TOOL_SIZE);
    this.toolOffsetX = x - (this.drawWidth - TOOL_SIZE) / 2;
    this.toolOffsetY = y - TOOL_MARGIN;
  }

  private canFinishPaste(epoch: number, focus: string, revision: number): boolean {
    return this.pageVisible && this.fullscreen && this.mode === 2 && this.clipboardSync &&
      this.desktopPanel === DesktopPanel.Closed && AppStorage.get<boolean>('hondowsForeground') === true &&
      this.clipboardRequestEpoch === epoch && nt.textFocus() === focus && nt.clipboardRevision() === revision;
  }

  private async changeClipboardSync(enabled: boolean): Promise<void> {
    this.clipboardSync = enabled;
    this.clipboard.setActive(enabled && this.mode === 2 && this.fullscreen && this.pageVisible);
    try {
      await saveClipboardSync(this.context(), enabled);
    } catch (error) {
      this.status = '无法保存剪贴板同步设置';
    }
  }

  private async pasteAfterAuthorization(): Promise<void> {
    if (this.clipboardBusy) return;
    const epoch = this.clipboardRequestEpoch;
    const focus = nt.textFocus();
    const revision = nt.clipboardRevision();
    this.clipboardBusy = true;
    try {
      const board = pasteboard.getSystemPasteboard();
      const host = board.getChangeCount();
      if (!await this.clipboard.checkPermission(this.context()) || !this.canFinishPaste(epoch, focus, revision)) return;
      const data = await board.getData();
      if (!this.canFinishPaste(epoch, focus, revision) || board.getChangeCount() !== host) return;
      const text = data.getPrimaryText();
      if (!text) return;
      const reply = await nt.requestClipboard(text);
      if (this.clipboardRequestEpoch !== epoch) return;
      if (reply.startsWith('pasted ')) {
        this.clipboard.pasted(Number(reply.substring(7)), host);
      } else if (reply === 'too-large') {
        this.getUIContext().getPromptAction().showToast({ message: '剪贴板文本过长' });
      } else {
        this.getUIContext().getPromptAction().showToast({ message: '无法粘贴，请重试' });
      }
    } catch (error) {
      if (this.canFinishPaste(epoch, focus, revision)) {
        this.getUIContext().getPromptAction().showToast({ message: '无法读取鸿蒙剪贴板' });
      }
    } finally {
      this.clipboardBusy = false;
    }
  }

  private resizeDesktop(area: Area): void {
    const width = Number(area.width);
    const height = Number(area.height);
    if (width <= 0 || height <= 0 || (width === this.drawWidth && height === this.drawHeight)) {
      return;
    }
    this.drawWidth = width;
    this.drawHeight = height;
    clearTimeout(this.resizeTimer);
    const ui = this.getUIContext();
    this.resizeTimer = setTimeout(() => {
      nt.resizeDesktop(Math.round(ui.vp2px(width)), Math.round(ui.vp2px(height)));
    }, 120);
  }

  private releaseInput(): void {
    for (const key of this.heldKeys) {
      nt.key(key, false);
    }
    this.heldKeys.clear();
    this.clipboardShortcutHeld = false;
    if (this.buttons) {
      nt.pointer(this.cursorX, this.cursorY, 0);
    }
    this.buttons = 0;
    this.finger = -1;
    this.touchLeftHeld = false;
    this.touchScroll = undefined;
    this.scrollX = 0;
    this.scrollY = 0;
  }

  private sendPointer(x: number, y: number): void {
    this.cursorX = Math.round(10000 * x / this.drawWidth);
    this.cursorY = Math.round(10000 * y / this.drawHeight);
    nt.pointer(this.cursorX, this.cursorY, this.buttons);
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

  private handleTouch(event: TouchEvent): void {
    if (this.mode !== 2 || event.source === SourceType.Mouse) {
      return;
    }
    if (event.type === TouchType.Cancel) {
      this.releaseInput();
      return;
    }
    const scroll = this.touchScroll;
    if (scroll !== undefined) {
      if (event.type !== TouchType.Down ||
        event.touches.some((touch: TouchObject) => touch.id === this.finger || touch.id === scroll.peer)) {
        this.updateTouchScroll(event, scroll);
        return;
      }
      this.releaseInput();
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
        this.releaseInput();
      }
      if (this.buttons) {
        return;
      }
      this.desktopPanel = DesktopPanel.Closed;
      this.focusDesktop();
      this.finger = point.id;
      this.touchOriginX = point.x;
      this.touchOriginY = point.y;
      this.touchDownTime = event.timestamp;
      if (event.sourceTool === SourceTool.Pen) {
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

  private handleMouse(event: MouseEvent): void {
    if (this.mode !== 2 || this.finger !== -1) {
      return;
    }
    if (event.action === MouseAction.Press) {
      this.desktopPanel = DesktopPanel.Closed;
      this.focusDesktop();
      this.buttons |= mouseButton(event.button);
    } else if (event.action === MouseAction.Release) {
      this.buttons &= ~mouseButton(event.button);
    }
    this.sendPointer(event.x, event.y);
  }

  private handleWheel(event: AxisEvent): void {
    if (this.mode !== 2 || this.finger !== -1) {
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

  private handleKey(event: KeyEvent): boolean {
    const key = windowsKey(event.keyCode);
    if (this.mode !== 2 || !key) {
      return false;
    }
    const down = event.type === KeyType.Down;
    if (this.clipboardShortcutHeld && key === 0x56) {
      this.clipboardShortcutHeld = down;
      return true;
    }
    if (down && this.clipboardSync && this.clipboardPermissionAvailable && this.clipboardPasteAvailable &&
      !this.clipboardReadAllowed &&
      this.fullscreen && this.desktopPanel === DesktopPanel.Closed && windowsPasteShortcut(key, this.heldKeys)) {
      this.releaseInput();
      this.clipboardShortcutHeld = true;
      void this.pasteAfterAuthorization();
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

  private async refreshFiles(): Promise<void> {
    await this.downloadFolder;
    this.files = await exchangeFiles(this.exchange).catch(() => []);
    if (!this.files.includes(this.selection)) {
      this.selection = '';
    }
  }

  private async transfer(exporting: boolean): Promise<void> {
    this.busy = true;
    try {
      await this.downloadFolder;
      if (exporting) {
        if (await exportFile(this.context(), this.exchange, this.selection)) {
          this.status = '已导出 ' + this.selection;
        }
      } else {
        const uri = await this.choose();
        if (uri) {
          this.selection = await importFile(uri, this.exchange);
          this.status = '已导入 D:\\' + this.selection;
          await this.refreshFiles();
        }
      }
    } catch (error) {
      this.status = exporting ? '导出文件失败' : '导入文件失败';
    } finally {
      this.busy = false;
    }
  }

  private async updateShare(remove: boolean): Promise<void> {
    this.busy = true;
    try {
      this.shareUri = await setSharedFolder(this.context(), remove);
      this.status = this.shareUri ? '下次启动时映射到 E: ' + sharedName(this.shareUri) : '已取消 E: 共享';
    } catch (error) {
      this.shareUri = await sharedUri(this.context()).catch(() => '');
      this.status = '共享文件夹授权操作失败';
    } finally {
      this.busy = false;
    }
  }

  private async readLog(): Promise<void> {
    if (this.details) {
      this.details = '';
      return;
    }
    await this.loadLog();
  }

  private refreshOldSystems(): void {
    try {
      const active = nt.root(this.home);
      this.oldSystems = fs.listFileSync(this.home).filter((name: string) => {
        const path = this.home + '/' + name;
        return /^rootfs(-[0-9A-Za-z]{6})?$/.test(name) && path !== active &&
          fs.lstatSync(path).isDirectory() &&
          (this.exists(path + '/Windows/System32/ntdll.dll') || this.exists(path + '/.retired-system'));
      });
    } catch (error) {
      this.oldSystems = [];
    }
  }

  private oldSystemLabel(name: string): string {
    const path = this.home + '/' + name;
    try {
      const modified = new Date(fs.lstatSync(path).mtime * 1000);
      const date = modified.getMonth() + 1 + '月' + modified.getDate() + '日';
      return '清理旧 Windows（' + date + '）';
    } catch (error) {
      return '清理旧 Windows';
    }
  }

  private async cleanOldSystem(name: string): Promise<void> {
    if (this.busy || this.mode !== 0 || !this.oldSystems.includes(name)) return;
    const path = this.home + '/' + name;
    this.busy = true;
    try {
      const selected = await this.getUIContext().getPromptAction().showDialog({
        title: '清理旧 Windows 系统',
        message: '删除旧环境中的 Windows 系统目录，保留其个人文件和应用目录。',
        buttons: [{ text: '取消', color: '#455E74' }, { text: '清理', color: '#B13033' }]
      });
      if (selected.index !== 1 || this.mode !== 0 || nt.root(this.home) === path ||
        !this.oldSystems.includes(name) || !fs.lstatSync(path).isDirectory()) return;
      const retired = path + '/.retired-system';
      if (!this.exists(retired)) {
        if (!fs.lstatSync(path + '/Windows').isDirectory()) return;
        await fs.rename(path + '/Windows', retired);
      }
      if (!fs.lstatSync(retired).isDirectory()) return;
      await fs.rmdir(retired);
      this.status = '旧 Windows 系统文件已清理';
    } catch (error) {
      this.status = '无法清理旧 Windows 系统文件';
    } finally {
      this.refreshOldSystems();
      this.busy = false;
    }
  }

  private async loadLog(): Promise<void> {
    const path = this.home + (this.lastLog || (this.exists(this.home + '/session.log') ? '/session.log' : '/install.log'));
    try {
      const stats = await fs.stat(path);
      this.details = await fs.readText(path, { offset: Math.max(0, stats.size - 4096), length: 4096 });
    } catch (error) {
      this.details = '暂无日志';
    }
  }

  private async detectGraphics(): Promise<void> {
    this.busy = true;
    try {
      await fs.unlink(this.home + '/graphics.log').catch(() => {});
      const error = nt.probeGraphics(this.home);
      this.status = error || '正在检测宿主 Vulkan';
      if (!error) {
        this.mode = 4;
        this.details = '';
        this.lastLog = '/graphics.log';
      }
    } finally {
      this.busy = false;
    }
  }

  @Builder
  private WorkspaceMenu() {
    Menu() {
      if (!this.ready && this.mode === 0) {
        MenuItem({ content: '安装选项' }).onClick(() => this.showImagePicker = !this.showImagePicker);
      }
      MenuItem({ content: '剪贴板同步设置' }).onClick(() => this.showClipboardSettings = !this.showClipboardSettings);
      MenuItem({ content: this.details ? '关闭诊断日志' : '查看诊断日志' }).onClick(() => void this.readLog());
      if (this.mode === 0) {
        MenuItem({ content: '检测图形' }).onClick(() => void this.detectGraphics());
        ForEach(this.oldSystems, (name: string) => {
          MenuItem({ content: this.oldSystemLabel(name) }).id('retire-' + name)
            .onClick(() => void this.cleanOldSystem(name));
        }, (name: string) => name);
      }
    }
  }

  @Builder
  private FilesPanel() {
    Column({ space: 8 }) {
      Flex({ wrap: FlexWrap.Wrap, alignItems: ItemAlign.Center, justifyContent: FlexAlign.SpaceBetween }) {
        Text(this.publicDownload ? 'D: 鸿蒙应用下载目录' : 'D: 平行窗交换目录')
          .fontColor(this.fullscreen ? '#D8F2EC' : $r('app.color.workspace_ink')).margin({ right: 8 });
        Button('导入文件').enabled(!this.busy).onClick(() => void this.transfer(false));
        Button('刷新文件').enabled(!this.busy).onClick(() => void this.refreshFiles());
        if (this.mode === 2) {
          Button('打开 D 盘').onClick(() => {
            if (nt.launch('explorer.exe', 'D:\\') && this.fullscreen) {
              this.selectDesktopPanel(DesktopPanel.Closed);
            }
          });
        }
      }.width('100%');
      if (this.files.length) {
        Row({ space: 8 }) {
          Select(this.files.map((name: string): SelectOption => ({ value: name })))
            .value(this.selection || '选择 D: 中的文件')
            .fontColor(this.fullscreen ? '#D8F2EC' : $r('app.color.workspace_ink'))
            .layoutWeight(1)
            .onSelect((_index: number, name: string) => this.selection = name);
          Button('导出文件').enabled(this.selection !== '' && !this.busy).onClick(() => void this.transfer(true));
        }.width('100%');
      }
      if (supportsSharedFolder()) {
        Flex({ wrap: FlexWrap.Wrap, alignItems: ItemAlign.Center, justifyContent: FlexAlign.SpaceBetween }) {
          Text(this.shareUri ? 'E: ' + sharedName(this.shareUri) : 'E: 未设置共享文件夹')
            .fontColor(this.fullscreen ? '#D8F2EC' : $r('app.color.workspace_ink')).margin({ right: 8 });
          if (this.mode === 0) {
            Button(this.shareUri ? '更换共享文件夹' : '选择共享文件夹')
              .enabled(!this.busy).onClick(() => void this.updateShare(false));
            if (this.shareUri) {
              Button('取消共享').enabled(!this.busy).onClick(() => void this.updateShare(true));
            }
          }
        }.width('100%');
      }
    }.width('100%').padding(8).backgroundColor(this.fullscreen ? '#19242E' : Color.Transparent).borderRadius(12);
  }

  @Builder
  private KeyboardBar() {
    Row({ space: 8 }) {
      TextInput({ placeholder: '向 Windows 输入文字（支持鸿蒙输入法）', text: this.input })
        .fontColor('#D8F2EC').placeholderColor('#A8C2D0')
        .maxLength(1024)
        .layoutWeight(1)
        .onChange((value: string) => this.input = value);
      Button('发送').onClick(() => {
        nt.text(this.input);
        this.input = '';
        this.selectDesktopPanel(DesktopPanel.Closed);
      });
      Button('回车').onClick(() => nt.key(13));
      Button('退格').onClick(() => nt.key(8));
    }.width('100%');
  }

  @Builder
  private ProgramPanel() {
    Column({ space: 8 }) {
      Row({ space: 8 }) {
        TextInput({ placeholder: 'Windows 程序名或路径', text: this.program })
          .fontColor('#D8F2EC').placeholderColor('#A8C2D0')
          .layoutWeight(2)
          .onChange((value: string) => this.program = value)
          .onSubmit(() => this.launch());
        TextInput({ placeholder: '文件路径或参数', text: this.programArgument })
          .fontColor('#D8F2EC').placeholderColor('#A8C2D0')
          .layoutWeight(1)
          .onChange((value: string) => this.programArgument = value)
          .onSubmit(() => this.launch());
      }.width('100%');
      Row({ space: 8 }) {
        if (this.openGLAvailable) {
          Button('导入应用').enabled(!this.busy).bindMenu([
            { value: '普通导入', action: () => void this.importExecutable() },
            { value: '导入并启用 OpenGL 加速', action: () => void this.importExecutable(true) },
          ]);
        } else {
          Button('导入应用').enabled(!this.busy).onClick(() => void this.importExecutable());
        }
        Button('运行').enabled(this.mode === 2 && this.program.trim() !== '' && !this.busy).onClick(() => this.launch());
      }.width('100%').justifyContent(FlexAlign.End);
    }.width('100%');
  }

  @Builder
  private DesktopTool(label: string, panel: DesktopPanel) {
    Button(label).height(TOOL_SIZE).padding({ left: 10, right: 10 }).fontSize(14)
      .fontColor(this.desktopPanel === panel ? TOOL_SELECTED : TOOL_TEXT)
      .backgroundColor(this.desktopPanel === panel ? '#26FFFFFF' : Color.Transparent)
      .enabled(this.mode === 2)
      .onClick(() => this.selectDesktopPanel(this.desktopPanel === panel ? DesktopPanel.Menu : panel));
  }

  @Builder
  private DesktopToolPanel() {
    Column({ space: 6 }) {
      if (this.desktopPanel !== DesktopPanel.Keyboard) {
        Flex({ wrap: FlexWrap.Wrap, justifyContent: FlexAlign.Center }) {
          this.DesktopTool('应用', DesktopPanel.Programs);
          this.DesktopTool('文件', DesktopPanel.Files);
          Button('结束会话').height(TOOL_SIZE).padding({ left: 10, right: 10 }).fontSize(14)
            .fontColor('#FFB5B5').backgroundColor(Color.Transparent)
            .enabled(!this.busy).onClick(() => nt.stop());
        }
        .width(Math.min(238, this.toolbarWidth()))
        .padding({ left: 4, right: 4 })
        .backgroundColor(TOOL_BACKGROUND).borderRadius(12);
      }
      if (this.desktopPanel !== DesktopPanel.Menu) {
        Column({ space: 8 }) {
          if (this.desktopPanel === DesktopPanel.Keyboard) {
            this.KeyboardBar();
          } else if (this.desktopPanel === DesktopPanel.Programs) {
            this.ProgramPanel();
          } else if (this.desktopPanel === DesktopPanel.Files) {
            this.FilesPanel();
          }
          if (this.status && (this.desktopPanel === DesktopPanel.Programs || this.desktopPanel === DesktopPanel.Files)) {
            Text(this.status).fontSize(14).fontColor('#B9C4D0').width('100%');
          }
        }
        .width('100%').padding(10).backgroundColor(PANEL_BACKGROUND).borderRadius(12);
      }
    }
    .width(this.toolbarWidth())
    .position({
      x: this.clampToolPosition(this.toolX() + (TOOL_SIZE - this.toolbarWidth()) / 2, this.drawWidth, this.toolbarWidth()),
      y: this.toolbarY()
    })
    .onAreaChange((_old: Area, area: Area) => this.toolsHeight = Number(area.height));
  }

  @Builder
  private DesktopTools() {
    if (this.drawWidth > 1) {
      if (this.desktopPanel !== DesktopPanel.Closed) {
        this.DesktopToolPanel();
      }
      Button({ type: ButtonType.Circle }) {
        SymbolGlyph(this.desktopPanel === DesktopPanel.Closed ? $r('sys.symbol.chevron_down') : $r('sys.symbol.chevron_up'))
          .fontSize(18).fontColor([TOOL_TEXT]);
      }
      .width(TOOL_SIZE).height(TOOL_SIZE)
      .id('desktop-tools').backgroundColor(TOOL_BACKGROUND)
      .accessibilityGroup(true).accessibilityText('桌面工具').accessibilityDescription('桌面工具')
      .position({ x: this.toolX(), y: this.toolY() })
      .onClick(() => this.selectDesktopPanel(this.desktopPanel === DesktopPanel.Closed ? DesktopPanel.Menu : DesktopPanel.Closed))
      .gesture(GestureGroup(GestureMode.Exclusive,
        PanGesture({ distance: 5 })
          .onActionStart((event: GestureEvent) => {
            this.dragToolX = this.toolX();
            this.dragToolY = this.toolY();
            this.dragTool(event);
          })
          .onActionUpdate((event: GestureEvent) => this.dragTool(event)),
        LongPressGesture({ duration: 550 }).onAction(() => {
          if (this.mode === 2) this.selectDesktopPanel(DesktopPanel.Keyboard);
        })));
    }
  }

  @Builder
  private WorkspaceCard() {
    Column({ space: 18 }) {
      Column({ space: 8 }) {
        Text(this.mode === 3 || this.showImagePicker ? '安装 Windows 11' : 'Windows 11')
          .fontSize(36).fontWeight(FontWeight.Bold).fontColor('#F6FAFF');
        Text(this.ready && !this.showImagePicker && this.mode !== 3 ? '在全屏桌面运行你的 Windows 应用' :
          '使用本地 Windows 11 ARM64 镜像，支持 ISO、WIM 和 ESD')
          .fontSize(16).fontColor('#BED3E6');
      }.alignItems(HorizontalAlign.Start);
      if (this.mode === 3) {
        if (this.installPercent >= 0) {
          Progress({ value: this.installPercent, total: 100, type: ProgressType.Linear })
            .width('100%').color('#82E5D5').backgroundColor('#3B596D');
        }
        Text(this.status + (this.installPercent >= 0 ? '  ' + this.installPercent.toString() + '%' : ''))
          .fontSize(15).fontColor('#F6FAFF');
      } else {
        if (this.showImagePicker) {
          TextInput({ placeholder: '版本索引（留空自动选择）', text: this.windowsEdition })
            .type(InputType.Number).width('100%').constraintSize({ maxWidth: 280 })
            .backgroundColor('#2A4258').fontColor('#F6FAFF').placeholderColor('#AAC3D7')
            .enabled(this.mode === 0 && !this.busy).onChange((value: string) => this.windowsEdition = value);
        }
        Flex({ wrap: FlexWrap.Wrap, alignItems: ItemAlign.Center }) {
          Button(this.ready && !this.showImagePicker ? '打开 Windows' : '选择 Windows 镜像')
            .height(44).padding({ left: 20, right: 20 }).margin({ right: 12, bottom: 4 })
            .backgroundColor('#82E5D5').fontColor('#102B3C').fontSize(16).fontWeight(FontWeight.Medium)
            .enabled((this.mode === 0 || this.mode === 2) && !this.busy)
            .onClick(() => {
              if (this.mode === 2) {
                this.arrangeWindow(true);
              } else if (this.ready && !this.showImagePicker) {
                void this.start();
              } else {
                void this.importWindows();
              }
            });
          if (this.mode === 0 && (this.ready || this.showImagePicker)) {
            Button(this.showImagePicker ? '取消' : '更换镜像').height(44).padding({ left: 14, right: 14 })
              .margin({ bottom: 4 }).backgroundColor('#203E57').fontColor('#F4F9FF').enabled(!this.busy)
              .onClick(() => this.showImagePicker = !this.showImagePicker);
          }
        }.width('100%');
        if (this.status) {
          Text(this.status).fontSize(14).fontColor('#BED3E6');
        }
      }
    }.width('100%').alignItems(HorizontalAlign.Start).padding(28).backgroundColor('#142B42').borderRadius(24);
  }

  @Builder
  private WorkspaceSettings() {
    Column() {
      Row({ space: 16 }) {
        Column({ space: 5 }) {
          Text('共享文件').fontSize(18).fontWeight(FontWeight.Medium).fontColor($r('app.color.workspace_ink'));
          Text(this.shareUri ? 'E: ' + sharedName(this.shareUri) : '通过 Windows 的 D: 盘交换文件')
            .fontSize(14).fontColor($r('app.color.workspace_secondary')).maxLines(2);
        }.alignItems(HorizontalAlign.Start).layoutWeight(1);
        Button(this.showFiles ? '收起' : '管理文件').fontColor($r('app.color.workspace_ink'))
          .backgroundColor($r('app.color.workspace_control')).enabled(this.mode !== 3 && !this.busy).onClick(() => {
            this.showFiles = !this.showFiles;
            if (this.showFiles) void this.refreshFiles();
          });
      }.width('100%').padding({ top: 15, bottom: 15 });
      if (this.showFiles) {
        this.FilesPanel();
      }
      Divider().color($r('app.color.workspace_line'));
      Row({ space: 16 }) {
        Column({ space: 5 }) {
          Text('图形加速').fontSize(18).fontWeight(FontWeight.Medium).fontColor($r('app.color.workspace_ink'));
          Text(this.hardwareGraphics ? (this.openGLAvailable ? 'Direct3D 和 OpenGL 硬件加速' : 'Direct3D 硬件加速') :
            '使用兼容渲染，可在启动前开启硬件加速')
            .fontSize(14).fontColor($r('app.color.workspace_secondary')).maxLines(2);
        }.alignItems(HorizontalAlign.Start).layoutWeight(1);
        Toggle({ type: ToggleType.Switch, isOn: this.hardwareGraphics })
          .accessibilityText('硬件图形加速').id('workspace-graphics').enabled(this.mode === 0 && !this.busy)
          .onChange((enabled: boolean) => void this.setHardwareGraphics(enabled));
      }.width('100%').padding({ top: 15, bottom: 15 });
    }.width('100%').padding({ left: 20, right: 20 }).backgroundColor($r('app.color.workspace_surface')).borderRadius(20);
  }

  @Builder
  private WorkspacePage() {
    Scroll() {
      Column({ space: 20 }) {
        Row({ space: 12 }) {
          Image($r('app.media.icon')).width(40).height(40).accessibilityLevel('no');
          Text($r('app.string.app_name')).fontSize(24).fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.workspace_ink')).layoutWeight(1);
          Button({ type: ButtonType.Circle }) {
            SymbolGlyph($r('sys.symbol.dot_grid_1x2')).fontSize(20).fontColor([$r('app.color.workspace_ink')]);
          }.width(40).height(40).backgroundColor($r('app.color.workspace_surface'))
            .enabled(!this.busy)
            .accessibilityText('更多设置').accessibilityDescription('更多设置').bindMenu(this.WorkspaceMenu);
        }.width('100%');
        this.WorkspaceCard();
        if (this.ready) {
          this.WorkspaceSettings();
        }
        if (this.showClipboardSettings) {
          Column({ space: 10 }) {
            Row({ space: 12 }) {
              Text('自动同步纯文本').fontSize(18).fontColor($r('app.color.workspace_ink')).layoutWeight(1);
              Toggle({ type: ToggleType.Switch, isOn: this.clipboardSync }).id('clipboard-sync')
                .accessibilityText('自动同步纯文本').onChange((enabled: boolean) => void this.changeClipboardSync(enabled));
            }.width('100%');
          }.width('100%').alignItems(HorizontalAlign.Start).padding(20)
            .backgroundColor($r('app.color.workspace_surface')).borderRadius(20);
        }
        if (this.details) {
          Column({ space: 8 }) {
            Row() {
              Text('诊断日志').fontSize(18).fontColor($r('app.color.workspace_ink')).layoutWeight(1);
              Button('关闭').backgroundColor($r('app.color.workspace_control')).fontColor($r('app.color.workspace_ink'))
                .onClick(() => this.details = '');
            }.width('100%');
            Scroll() {
              Text(this.details).fontFamily('monospace').fontColor($r('app.color.workspace_secondary'))
                .fontSize(13).width('100%');
            }.width('100%').height(168);
          }.width('100%').padding(20).backgroundColor($r('app.color.workspace_surface')).borderRadius(20);
        }
      }.width('100%').constraintSize({ maxWidth: 848 }).padding({ left: 24, right: 24, top: 28, bottom: 28 });
    }.width('100%').height('100%').align(Alignment.Top).backgroundColor($r('app.color.workspace_background'));
  }

  build() {
    Stack() {
      XComponent({ type: XComponentType.SURFACE, controller: this.controller })
        .id(DESKTOP_FOCUS)
        .focusable(this.fullscreen)
        .focusOnTouch(this.fullscreen)
        .width('100%').height('100%').backgroundColor('#071018')
        .onTouch((event: TouchEvent) => this.handleTouch(event))
        .onMouse((event: MouseEvent) => this.handleMouse(event))
        .onAxisEvent((event: AxisEvent) => this.handleWheel(event))
        .onKeyEvent((event: KeyEvent): boolean => this.handleKey(event))
        .onFocus(() => this.desktopFocused = true)
        .onBlur(() => {
          this.desktopFocused = false;
          this.ime.sync('', this.getUIContext());
          this.releaseInput();
        });
      if (this.fullscreen) {
        this.DesktopTools();
      } else {
        this.WorkspacePage();
      }
    }.width('100%').height('100%').onAreaChange((_old: Area, area: Area) => this.resizeDesktop(area));
  }
}
