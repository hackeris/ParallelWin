import { common } from '@kit.AbilityKit';
import { fileIo as fs, picker } from '@kit.CoreFileKit';
import { pasteboard, systemDateTime } from '@kit.BasicServicesKit';
import { KeyboardAvoidMode, window } from '@kit.ArkUI';
import nt from 'libhondows.so';
import { DesktopClipboard, loadClipboardSync, saveClipboardSync } from './DesktopClipboard';
import { DesktopIme } from './DesktopIme';
import { mouseButton, windowsKey, windowsPasteShortcut } from './DesktopInput';
import { appDownload, authorizedFolder, exchangeFiles, exportFile, importApplicationFiles, importFile, setSharedFolder,
  sharedName, sharedUri, supportsSharedFolder } from './DesktopFiles';

const DESKTOP_FOCUS: string = 'windows-desktop';
const GRAPHICS_SETTINGS: string = '/gpu.experimental';
const TOOL_SIZE: number = 36;
const TOOL_MARGIN: number = 8;
const TOOL_BACKGROUND: string = '#CC20242B';
const PANEL_BACKGROUND: string = '#EE20242B';
const TOOL_TEXT: string = '#F5F7FA';
const TOOL_SELECTED: string = '#A9CAFF';

enum DesktopPanel {
  Closed, Menu, Keyboard, Clipboard, Programs, Files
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
  @State private status: string = '请选择 Windows 11 ARM64 安装镜像';
  @State private details: string = '';
  @State private fullscreen: boolean = false;
  @State private desktopPanel: DesktopPanel = DesktopPanel.Closed;
  @State private clipboardBusy: boolean = false;
  @State private clipboardStatus: string = '';
  @State private clipboardSync: boolean = false;
  @State private clipboardReadAllowed: boolean = false;
  @State private clipboardPasteAvailable: boolean = false;
  @State private showFiles: boolean = false;
  @State private showGraphics: boolean = false;
  @State private hardwareGraphics: boolean = false;
  @State private openGLAvailable: boolean = false;
  @State private files: string[] = [];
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
  private clipboardPanel: number = 0;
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
      if (this.ready) {
        this.status = 'Windows 已准备';
      }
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
    this.clipboardPanel++;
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
      this.clipboardPanel++;
      this.clipboard.resetSession();
      this.releaseInput();
      if (this.fullscreen) {
        this.arrangeWindow(false);
      }
      this.status = 'NT 会话已结束，可查看运行日志';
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
          const percent = Math.min(100, Math.floor(100 * extracted / this.installTotal));
          this.status = '正在展开 Windows 文件 ' + percent.toString() + '%';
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
      this.status = enabled ? '下次启动 Windows 时启用硬件图形加速' : '下次启动 Windows 时使用兼容渲染';
    } catch (error) {
      this.hardwareGraphics = previous;
      this.status = '无法保存图形设置';
    } finally {
      this.busy = false;
    }
  }

  private async installGuestComponent(directory: string, filename: string): Promise<void> {
    const bytes = await this.context().resourceManager.getRawFileContent(filename);
    await this.replaceFile(directory + '/' + filename, bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength));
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
        this.showGraphics = false;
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
    } else if (panel === DesktopPanel.Clipboard) {
      this.clipboardPanel++;
      this.clipboardStatus = '';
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
    const width = this.desktopPanel === DesktopPanel.Menu ? 342 : 560;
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

  private clipboardActive(panel: number): boolean {
    return this.pageVisible && this.fullscreen && this.mode === 2 &&
      AppStorage.get<boolean>('hondowsForeground') === true && this.clipboardPanel === panel &&
      this.desktopPanel === DesktopPanel.Clipboard;
  }

  private async changeClipboardSync(enabled: boolean): Promise<void> {
    this.clipboardSync = enabled;
    this.clipboard.setActive(enabled && this.mode === 2 && this.fullscreen && this.pageVisible);
    if (enabled) void this.clipboard.checkPermission(this.context());
    try {
      await saveClipboardSync(this.context(), enabled);
    } catch (error) {
      this.clipboardStatus = '无法保存剪贴板同步设置';
    }
  }

  private async transferClipboard(paste: boolean): Promise<void> {
    const panel = this.clipboardPanel;
    if (this.clipboardBusy || !this.clipboardActive(panel)) return;
    this.clipboardBusy = true;
    this.clipboardStatus = '';
    try {
      const board = pasteboard.getSystemPasteboard();
      const host = board.getChangeCount();
      let reply: string;
      if (paste) {
        const data = await board.getData();
        if (!this.clipboardActive(panel)) return;
        const text = data.getPrimaryText();
        reply = text ? await nt.requestClipboard(text) : 'no-text';
      } else {
        reply = await nt.requestClipboard();
      }
      if (!this.clipboardActive(panel)) return;
      if (reply.startsWith('pasted ')) {
        this.clipboard.pasted(Number(reply.substring(7)), host);
        this.selectDesktopPanel(DesktopPanel.Closed);
      } else if (reply.startsWith('text ') && reply.length > 5) {
        await this.clipboard.writeWindowsText(reply.substring(5));
        if (this.clipboardActive(panel)) this.clipboardStatus = '已复制到鸿蒙';
      } else if (reply === 'busy') {
        this.clipboardStatus = 'Windows 剪贴板正在使用，请重试';
      } else if (reply === 'no-target') {
        this.clipboardStatus = '请先在 Windows 中选中要粘贴的位置';
      } else if (reply === 'too-large') {
        this.clipboardStatus = '剪贴板文本过长';
      } else if (reply === 'no-text') {
        this.clipboardStatus = '剪贴板中没有可用的纯文本';
      } else {
        this.clipboardStatus = '无法连接 Windows 剪贴板，请重试';
      }
    } catch (error) {
      if (this.clipboardActive(panel)) this.clipboardStatus = '无法访问鸿蒙剪贴板';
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
    this.scrollX = 0;
    this.scrollY = 0;
  }

  private sendPointer(x: number, y: number): void {
    this.cursorX = Math.round(10000 * x / this.drawWidth);
    this.cursorY = Math.round(10000 * y / this.drawHeight);
    nt.pointer(this.cursorX, this.cursorY, this.buttons);
  }

  private handleTouch(event: TouchEvent): void {
    if (this.mode !== 2 || event.source === SourceType.Mouse) {
      return;
    }
    if (event.type === TouchType.Cancel) {
      this.releaseInput();
      return;
    }
    if (event.type === TouchType.Down && this.finger === -1 && event.changedTouches.length) {
      this.desktopPanel = DesktopPanel.Closed;
      this.focusDesktop();
      this.finger = event.changedTouches[0].id;
      this.buttons = 1;
    }
    const point = event.changedTouches.find((touch: TouchObject) => touch.id === this.finger);
    if (point === undefined) {
      return;
    }
    if (event.type === TouchType.Up) {
      this.finger = -1;
      this.buttons = 0;
    }
    this.sendPointer(point.x, point.y);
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
    if (this.mode !== 2) {
      return;
    }
    this.sendPointer(event.x, event.y);
    const step = Math.max(1, event.scrollStep ?? 1);
    this.scrollY -= event.getVerticalAxisValue() / step;
    this.scrollX += event.getHorizontalAxisValue() / step;
    const vertical = Math.trunc(this.scrollY);
    const horizontal = Math.trunc(this.scrollX);
    this.scrollY -= vertical;
    this.scrollX -= horizontal;
    nt.wheel(120 * vertical, 120 * horizontal);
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
    if (down && this.clipboardSync && this.clipboardPasteAvailable && !this.clipboardReadAllowed &&
      this.fullscreen && this.desktopPanel === DesktopPanel.Closed && windowsPasteShortcut(key, this.heldKeys)) {
      this.selectDesktopPanel(DesktopPanel.Clipboard);
      this.clipboardShortcutHeld = true;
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
  private GraphicsPanel() {
    Row({ space: 12 }) {
      Text(this.openGLAvailable ? 'Direct3D 和 OpenGL 硬件加速（实验）' : 'Direct3D 硬件加速（实验）').fontColor('#D8F2EC');
      Toggle({ type: ToggleType.Switch, isOn: this.hardwareGraphics })
        .accessibilityText('Direct3D 硬件加速')
        .enabled(!this.busy)
        .onChange((enabled: boolean) => void this.setHardwareGraphics(enabled));
    }.width('100%').padding(8).backgroundColor('#19242E').borderRadius(12);
  }

  @Builder
  private DiagnosticsMenu() {
    Menu() {
      MenuItem({ content: this.details ? '关闭日志' : '查看日志' }).onClick(() => void this.readLog());
      if (this.mode === 0) {
        MenuItem({ content: '检测图形' }).onClick(() => void this.detectGraphics());
      }
    }
  }

  @Builder
  private FilesPanel() {
    Column({ space: 8 }) {
      Row({ space: 8 }) {
        Text(this.publicDownload ? 'D: 鸿蒙应用下载目录' : 'D: Hondows 交换目录').fontColor('#D8F2EC');
        Blank();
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
            .fontColor('#D8F2EC')
            .layoutWeight(1)
            .onSelect((_index: number, name: string) => this.selection = name);
          Button('导出文件').enabled(this.selection !== '' && !this.busy).onClick(() => void this.transfer(true));
        }.width('100%');
      }
      if (supportsSharedFolder()) {
        Row({ space: 8 }) {
          Text(this.shareUri ? 'E: ' + sharedName(this.shareUri) : 'E: 未设置共享文件夹').fontColor('#D8F2EC');
          Blank();
          if (this.mode === 0) {
            Button(this.shareUri ? '更换共享文件夹' : '选择共享文件夹')
              .enabled(!this.busy).onClick(() => void this.updateShare(false));
            if (this.shareUri) {
              Button('取消共享').enabled(!this.busy).onClick(() => void this.updateShare(true));
            }
          }
        }.width('100%');
      }
    }.width('100%').padding(8).backgroundColor('#19242E').borderRadius(12);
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
  private SystemPasteButton() {
    PasteButton()
      .id('clipboard-system-paste')
      .onClick((_event: ClickEvent, result: PasteButtonOnClickResult) => {
        if (result === PasteButtonOnClickResult.SUCCESS) {
          void this.transferClipboard(true);
        } else {
          this.clipboardStatus = '未获得鸿蒙剪贴板访问权限';
        }
      });
  }

  @Builder
  private ClipboardPanel() {
    Column({ space: 8 }) {
      Row({ space: 8 }) {
        Text('自动同步纯文本').fontColor('#D8F2EC');
        Toggle({ type: ToggleType.Switch, isOn: this.clipboardSync }).id('clipboard-sync')
          .accessibilityText('自动同步纯文本').onChange((enabled: boolean) => void this.changeClipboardSync(enabled));
        if (this.clipboardPasteAvailable && !this.clipboardReadAllowed) {
          Text('点「粘贴」授权本次使用').fontColor('#A8C2D0').layoutWeight(1);
        }
      }.width('100%');
      Row({ space: 8 }) {
        this.SystemPasteButton();
        Button('复制到鸿蒙').enabled(!this.clipboardBusy).onClick(() => void this.transferClipboard(false));
        if (this.clipboardStatus) {
          Text(this.clipboardStatus).fontColor('#A8C2D0').layoutWeight(1);
        }
      }.width('100%');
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
      Flex({ wrap: FlexWrap.Wrap, justifyContent: FlexAlign.Center }) {
        this.DesktopTool('应用', DesktopPanel.Programs);
        this.DesktopTool('文件', DesktopPanel.Files);
        this.DesktopTool('剪贴板', DesktopPanel.Clipboard);
        this.DesktopTool('中文输入', DesktopPanel.Keyboard);
        Button('结束会话').height(TOOL_SIZE).padding({ left: 10, right: 10 }).fontSize(14)
          .fontColor('#FFB5B5').backgroundColor(Color.Transparent)
          .enabled(!this.busy).onClick(() => nt.stop());
      }
      .width(Math.min(342, this.toolbarWidth()))
      .padding({ left: 4, right: 4 })
      .backgroundColor(TOOL_BACKGROUND).borderRadius(12);
      if (this.desktopPanel !== DesktopPanel.Menu) {
        Column({ space: 8 }) {
          if (this.desktopPanel === DesktopPanel.Keyboard) {
            this.KeyboardBar();
          } else if (this.desktopPanel === DesktopPanel.Clipboard) {
            this.ClipboardPanel();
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
      .gesture(PanGesture({ distance: 5 })
        .onActionStart((event: GestureEvent) => {
          this.dragToolX = this.toolX();
          this.dragToolY = this.toolY();
          this.dragTool(event);
        })
        .onActionUpdate((event: GestureEvent) => this.dragTool(event)));
    }
  }

  build() {
    Column({ space: this.fullscreen ? 0 : 10 }) {
      if (!this.fullscreen) {
        Row({ space: 10 }) {
          Text('Hondows').fontSize(24).fontWeight(FontWeight.Bold).fontColor('#D8F2EC');
          Blank();
          if (this.mode === 0) {
            Button(this.showGraphics ? '收起图形' : '图形').enabled(!this.busy).onClick(() => {
              this.showGraphics = !this.showGraphics;
              this.hardwareGraphics = this.graphicsEnabled();
              if (this.showGraphics) {
                this.showFiles = false;
              }
            });
          }
          if (this.ready) {
            Button(this.showFiles ? '收起文件' : '文件').enabled(this.mode !== 3 && !this.busy).onClick(() => {
              this.showFiles = !this.showFiles;
              if (this.showFiles) {
                this.showGraphics = false;
                void this.refreshFiles();
              }
            });
            if (this.mode === 0) {
              Button(this.showImagePicker ? '取消更换' : '更换镜像')
                .enabled(!this.busy)
                .onClick(() => this.showImagePicker = !this.showImagePicker);
            }
            if (this.mode === 2) {
              Button('全屏').onClick(() => this.arrangeWindow(true));
            }
            Button(this.mode === 0 ? '打开 Windows' : '结束会话')
              .enabled(this.mode < 3 && !this.busy)
              .onClick(() => {
                if (this.mode === 0) {
                  void this.start();
                } else {
                  nt.stop();
                }
              });
          }
          Button('诊断').enabled(!this.busy).bindMenu(this.DiagnosticsMenu);
        }.width('100%');

        if (!this.ready || this.showImagePicker || this.mode === 3) {
          Row({ space: 8 }) {
            TextInput({ placeholder: '版本索引（留空自动选择）', text: this.windowsEdition })
              .type(InputType.Number)
              .fontColor('#D8F2EC').placeholderColor('#A8C2D0')
              .layoutWeight(1)
              .enabled(this.mode === 0 && !this.busy)
              .onChange((value: string) => this.windowsEdition = value);
            Button('选择 Windows 镜像')
              .enabled(this.mode === 0 && !this.busy)
              .onClick(() => void this.importWindows());
          }.width('100%');
        } else {
          this.ProgramPanel();
        }

        if (this.showGraphics && this.mode === 0) {
          this.GraphicsPanel();
        }
        if (this.showFiles) {
          this.FilesPanel();
        }
        Text(this.status).fontColor('#A8C2D0').width('100%');
        if (this.details) {
          Scroll() {
            Text(this.details).fontColor('#D8F2EC').fontSize(13).width('100%');
          }.width('100%').height(135);
        }
      }

      Stack() {
        XComponent({ type: XComponentType.SURFACE, controller: this.controller })
          .id(DESKTOP_FOCUS)
          .focusable(true)
          .focusOnTouch(true)
          .width('100%').height('100%')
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
        }
      }.width('100%').layoutWeight(1).backgroundColor('#071018')
        .onAreaChange((_old: Area, area: Area) => this.resizeDesktop(area));

      if (this.mode === 2 && !this.fullscreen) {
        this.KeyboardBar();
      }
    }.width('100%').height('100%').padding(this.fullscreen ? 0 : 12).backgroundColor('#101821');
  }
}
