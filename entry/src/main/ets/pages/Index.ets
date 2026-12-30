import { common } from '@kit.AbilityKit';
import { fileIo as fs, fileUri, picker } from '@kit.CoreFileKit';
import { pasteboard, systemDateTime } from '@kit.BasicServicesKit';
import { KeyboardAvoidMode, LengthMetrics, promptAction, window } from '@kit.ArkUI';
import { displaySync } from '@kit.ArkGraphics2D';
import nt from 'libhondows.so';
import { DesktopClipboard, hasClipboardReadDeclaration, loadClipboardSync } from '../desktop/DesktopClipboard';
import { DesktopIme } from '../desktop/DesktopIme';
import { DesktopInput } from '../desktop/DesktopInput';
import { GraphicsMode, graphicsPreference, hasBundledOpenGL, hasWow64, installGraphicsDrivers, installSystemComponents,
  resolveGraphics, saveGraphicsSetting } from '../windows/GuestComponents';
import { ImageDownloadState, WINDOWS_ESD_BYTES, WINDOWS_ESD_LABEL, WindowsDownload } from '../windows/WindowsDownload';
import { appDownload, authorizedFolder, exchangeFiles, exportFile, importFile, setSharedFolder,
  sharedName, sharedUri, supportsSharedFolder } from '../windows/WindowsFiles';
import { editionLabel, WindowsEdition, windowsEditions } from '../windows/WindowsImages';

const DESKTOP_FOCUS: string = 'windows-desktop';
const TOOL_SIZE: number = 44;
const CURSOR_SIZE: number = 15;
const STARTUP_TIMEOUT_MS: number = 45_000;
const SHUTDOWN_RETRY_MS: number = 10_000;
const WINDOWS_ESD_GB: string = (WINDOWS_ESD_BYTES / 1e9).toFixed(2);
const TOOL_MARGIN: number = 8;
const TOOL_BACKGROUND: string = '#CC20242B';
const PANEL_BACKGROUND: string = '#EE20242B';
const TOOL_TEXT: string = '#F5F7FA';
const TOOL_SELECTED: string = '#C0F2E1';

enum DownloadAction {
  Restore, Refresh, Start, Pause, Discard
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
  @State private x86RepairAvailable: boolean = false;
  @State private mode: number = 0;
  @State private busy: boolean = false;
  @State private imageEditions: WindowsEdition[] = [];
  @State private editionSelection: number = 0;
  @State private installedEdition: string = '';
  @State private imageName: string = '';
  @State private opening: boolean = false;
  @State private inspecting: boolean = false;
  @State private addingX86: boolean = false;
  @State private graphicsRecovery: boolean = false;
  @State private showImageDownload: boolean = false;
  @State private imageDownloadBusy: boolean = false;
  @State private imageDownloadState: ImageDownloadState = ImageDownloadState.Idle;
  @State private imageDownloadBytes: number = 0;
  @State private imageDownloadStatus: string = '';
  private imageDownload?: WindowsDownload;
  private imageDownloadTimer: number = -1;
  private installingDownloadedImage: boolean = false;
  private installingReinstall: boolean = false;
  private imageUri: string = '';
  private startupDeadline: number = 0;
  @State private status: string = '';
  @State private installPercent: number = -1;
  @State private touchpadMode: boolean = false;
  @State private cursorVisible: boolean = false;
  @State private cursorX: number = 0;
  @State private cursorY: number = 0;
  @State private shutdownRecovery: boolean = false;
  private shutdownTimer: number = -1;
  private shutdownPrompt: boolean = false;
  @State private fullscreen: boolean = false;
  @State private desktopToolsOpen: boolean = false;
  private clipboardBusy: boolean = false;
  @State private clipboardSync: boolean = true;
  @State private clipboardReadAllowed: boolean = false;
  @State private clipboardPasteAvailable: boolean = false;
  @State private showFiles: boolean = false;
  @State private showOldSystems: boolean = false;
  @State private clipboardPermissionAvailable: boolean = false;
  @State private hardwareGraphics: boolean = false;
  @State private files: string[] = [];
  @State private oldSystems: string[] = [];
  @State private selection: string = '';
  @State private shareUri: string = '';
  @State private publicDownload: boolean = false;
  @State private downloadReady: boolean = false;
  @State private shareNeedsAuthorization: boolean = false;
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
  private installingX86: boolean = false;
  private installTotal: number = 0;
  private nextInstallUpdate: number = 0;
  private timer: number = -1;
  private desktopFrames?: displaySync.DisplaySync;
  private desktopFramesRunning: boolean = false;
  private desktopIdleFrames: number = 0;
  private windowChange: Promise<void> = Promise.resolve();
  private autoDesktop: boolean = false;
  private desktopInput: DesktopInput = new DesktopInput(() => {
    this.desktopToolsOpen = false;
    this.focusDesktop();
  }, () => void this.pasteAfterAuthorization(), (x: number, y: number, visible: boolean) => {
    this.cursorVisible = visible;
    if (visible) {
      this.cursorX = x;
      this.cursorY = y;
    }
  });
  private controller: DesktopSurface = new DesktopSurface();
  private ime: DesktopIme = new DesktopIme();
  private desktopFocused: boolean = false;
  private desktopFocusRequested: boolean = false;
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
      this.imageDownload = new WindowsDownload(this.context(), this.home);
      void this.updateImageDownload(DownloadAction.Restore);
      this.imageDownloadTimer = setInterval(() => {
        if (this.pageVisible && this.showImageDownload && this.downloadInProgress()) {
          void this.updateImageDownload(DownloadAction.Refresh);
        }
      }, 1500);
      this.updateX86Repair(this.importRoot);
      this.refreshOldSystems();
      void this.refreshInstalledEdition();
      this.hardwareGraphics = graphicsPreference(this.home) !== GraphicsMode.Off;
      this.zinkAvailable = hasBundledOpenGL(this.context());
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
      void this.downloadFolder.then(() => this.downloadReady = true);
      void sharedUri(this.context()).then((uri: string) => this.shareUri = uri).catch(() => {});
      void loadClipboardSync(this.context()).then((enabled: boolean) => this.clipboardSync = enabled).catch(() => {});
      void hasClipboardReadDeclaration().then((available: boolean) => this.clipboardPermissionAvailable = available)
        .catch(() => {});
      nt.onFrameAvailable(() => this.requestDesktopFrame());
      this.timer = setInterval(() => this.tick(), 33);
    } catch (error) {
      this.status = '应用目录不可用';
    }
  }

  aboutToDisappear(): void {
    clearInterval(this.timer);
    clearInterval(this.imageDownloadTimer);
    clearTimeout(this.resizeTimer);
    clearTimeout(this.shutdownTimer);
    nt.setDesktopVisible(false);
    this.stopDesktopFrames();
    this.desktopFrames?.off('frame');
    this.desktopFrames = undefined;
    nt.onFrameAvailable();
    this.ime.sync('', this.getUIContext());
    this.clipboard.setActive(false);
    this.desktopInput.release();
    this.desktopInput.gamepads.session(false);
    nt.stop();
  }

  onPageHide(): void {
    this.pageVisible = false;
    nt.setDesktopVisible(false);
    this.stopDesktopFrames();
    this.clipboardRequestEpoch++;
    this.clipboard.setActive(false);
    this.ime.sync('', this.getUIContext());
    this.desktopInput.release();
  }

  onPageShow(): void {
    this.pageVisible = true;
    void this.desktopInput.gamepads.refresh();
    if (this.opening && this.startupDeadline) this.startupDeadline = Date.now() + STARTUP_TIMEOUT_MS;
    nt.setDesktopVisible(this.fullscreen || this.opening);
    if (this.fullscreen) this.focusDesktop();
  }

  private requestDesktopFrame(): void {
    if ((!this.fullscreen && !this.opening) || !this.pageVisible || this.desktopFramesRunning) return;
    this.getUIContext().runScopedTask(() => {
      if (!this.desktopFrames) {
        const frames = displaySync.create();
        frames.setExpectedFrameRateRange({ min: 0, max: 60, expected: 60 });
        frames.on('frame', () => {
          if (!this.desktopFramesRunning) return;
          this.desktopIdleFrames = nt.presentFrame() ? 0 : this.desktopIdleFrames + 1;
          if (this.desktopIdleFrames >= 2) this.stopDesktopFrames();
        });
        this.desktopFrames = frames;
      }
      this.desktopIdleFrames = 0;
      this.desktopFrames.start();
      this.desktopFramesRunning = true;
    });
  }

  private stopDesktopFrames(): void {
    if (!this.desktopFramesRunning) return;
    this.desktopFramesRunning = false;
    this.desktopFrames?.stop();
  }

  onBackPress(): boolean {
    if (this.fullscreen) {
      this.setDesktopToolsOpen(!this.desktopToolsOpen);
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

  private updateX86Repair(root: string): void {
    this.x86RepairAvailable = !hasWow64(root) && this.exists(root + '/Windows/System32/xtajit.dll');
  }

  private tick(): void {
    const state = nt.poll();
    // Keep the same controller slots while reconnecting to a running session.
    if (state !== 1) this.desktopInput.gamepads.session(state === 2);
    if (state === 2 && this.desktopFocusRequested && this.fullscreen && this.pageVisible && !this.shutdownPrompt &&
      !this.desktopToolsOpen) {
      try {
        this.getUIContext().getFocusController().requestFocus(DESKTOP_FOCUS);
        this.desktopFocusRequested = false;
      } catch (error) {
        // The next layout pass can run after the window enters immersive mode.
      }
    }
    this.clipboard.setActive(this.clipboardSync && state === 2 && this.fullscreen && this.pageVisible);
    if (!this.clipboardBusy) this.clipboard.poll();
    if (state === 2 && this.fullscreen && this.pageVisible && this.desktopFocused && !this.desktopToolsOpen) {
      this.ime.sync(nt.textFocus(), this.getUIContext());
    } else {
      this.ime.sync('', this.getUIContext());
    }
    if (state === 3 && !this.inspecting && Date.now() >= this.nextInstallUpdate) {
      this.nextInstallUpdate = Date.now() + 750;
      void this.updateInstallProgress();
    }
    if (this.mode !== state) {
      const previous = this.mode;
      this.mode = state;
      if (state === 0 && previous === 3) {
        if (this.inspecting) {
          void this.finishImageInspection();
        } else {
          this.ready = this.hasWindows();
          const root = nt.root(this.home);
          this.updateX86Repair(root);
          this.refreshOldSystems();
          if (this.installingX86) {
            this.status = hasWow64(root) ? '32 位应用兼容性已修复' : '无法修复，请选择当前 Windows 的原安装镜像';
            this.installingX86 = false;
          } else if (this.ready && root !== this.importRoot) {
            this.status = this.installingReinstall && this.exists(this.importRoot) ?
              'Windows 已重装，原 C 盘清理未完成。可以在设置中删除旧 C 盘。' : '';
            void this.refreshInstalledEdition();
            if (this.installingDownloadedImage) void this.updateImageDownload(DownloadAction.Discard);
          } else {
            this.status = this.ready ? '安装失败，仍可打开原来的 Windows' : '安装失败，请检查设备存储空间后重试';
          }
          this.installingDownloadedImage = false;
          this.installingReinstall = false;
        }
      } else if (state === 0 && previous !== 0) {
        this.clipboardRequestEpoch++;
        this.clipboard.resetSession();
        if (this.opening) {
          this.finishStartupFailure('Windows 未能启动，请重试');
        } else if (this.fullscreen) {
          this.arrangeWindow(false);
        }
      }
    }
    if (!this.opening || !this.startupDeadline || !this.pageVisible) return;
    if (state === 2 && nt.desktopReady()) {
      this.opening = false;
      this.startupDeadline = 0;
      this.autoDesktop = false;
      this.status = '';
      this.arrangeWindow(true);
    } else if (state === 2 && this.autoDesktop) {
      this.autoDesktop = false;
      if (!nt.launch('pntshell.exe')) {
        this.finishStartupFailure('无法打开 Windows 桌面，请重试');
      }
    } else if (Date.now() >= this.startupDeadline) {
      this.finishStartupFailure('Windows 桌面未能就绪，请重试');
    }
  }

  private finishStartupFailure(message: string): void {
    this.opening = false;
    this.startupDeadline = 0;
    this.autoDesktop = false;
    this.graphicsRecovery = this.hardwareGraphics;
    this.status = message;
    nt.setDesktopVisible(false);
    this.stopDesktopFrames();
    if (this.mode !== 0) nt.stop();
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
          this.status = this.installingX86 ? '正在展开 32 位应用组件' : '正在展开 Windows 文件';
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

  private async selectImage(addX86: boolean = false): Promise<void> {
    if (this.busy || this.opening || this.mode !== 0) return;
    this.busy = true;
    try {
      const uri = await this.choose();
      if (!uri) return;
      await this.inspectImage(uri, new fileUri.FileUri(uri).name, addX86);
    } catch (error) {
      this.clearImageSelection();
      this.status = '无法读取所选镜像，请重新选择';
    } finally {
      this.busy = false;
    }
  }

  private async inspectImage(path: string, name: string, addX86: boolean = false): Promise<void> {
    this.showImageDownload = false;
    this.clearImageSelection();
    this.addingX86 = addX86;
    this.imageUri = path;
    this.imageName = name;
    this.status = '';
    const log = this.home + '/image-editions.log';
    if (this.exists(log)) await fs.unlink(log);
    const image = await fs.open(path, fs.OpenMode.READ_ONLY);
    try {
      const error = nt.inspectImage(image.fd, this.home);
      if (error) {
        this.clearImageSelection();
        this.status = error;
      } else {
        this.inspecting = true;
        this.mode = 3;
      }
    } finally {
      await fs.close(image);
    }
  }

  private downloadInProgress(): boolean {
    return this.imageDownloadState === ImageDownloadState.Waiting ||
      this.imageDownloadState === ImageDownloadState.Downloading;
  }

  private async updateImageDownload(action: DownloadAction): Promise<void> {
    const download = this.imageDownload;
    if (!download || this.imageDownloadBusy) return;
    this.imageDownloadBusy = true;
    this.imageDownloadStatus = '';
    try {
      if (action === DownloadAction.Restore) await download.restore();
      if (action === DownloadAction.Start && !await download.start()) {
        this.imageDownloadStatus = '存储空间不足，请释放空间后重试';
      }
      if (action === DownloadAction.Pause) await download.pause();
      if (action === DownloadAction.Discard) await download.discard();
      let progress = await download.progress();
      this.imageDownloadState = progress.state;
      this.imageDownloadBytes = progress.bytes;
      if (progress.state === ImageDownloadState.Checking && this.showImageDownload) {
        progress = await download.verify();
        this.imageDownloadState = progress.state;
        this.imageDownloadBytes = progress.bytes;
      }
    } catch (error) {
      this.imageDownloadStatus = '无法完成下载操作，请重试';
      this.imageDownloadState = ImageDownloadState.Interrupted;
    } finally {
      this.imageDownloadBusy = false;
    }
  }

  private openImageDownload(): void {
    if (!this.workspaceAvailable() || this.imageDownloadBusy) return;
    this.status = '';
    this.showImageDownload = true;
    const shouldStart = this.imageDownloadState === ImageDownloadState.Idle;
    void this.updateImageDownload(shouldStart ? DownloadAction.Start : DownloadAction.Refresh);
  }

  private async inspectDownloadedImage(): Promise<void> {
    const download = this.imageDownload;
    if (!download || !this.workspaceAvailable() || this.imageDownloadBusy ||
      this.imageDownloadState !== ImageDownloadState.Ready) return;
    this.busy = true;
    try {
      await this.inspectImage(download.image, WINDOWS_ESD_LABEL);
    } catch (error) {
      this.clearImageSelection();
      this.status = '无法读取下载的镜像，请重新下载';
    } finally {
      this.busy = false;
    }
  }

  private async discardImageDownload(): Promise<void> {
    const cached = this.imageDownloadState === ImageDownloadState.Ready;
    const answer = await this.getUIContext().getPromptAction().showDialog({
      title: cached ? '删除安装镜像？' : '取消下载？',
      message: cached ? '删除后可以重新下载 Windows 安装镜像。' : '已下载的部分将被删除。',
      buttons: [{ text: '返回', color: '#455E74' }, { text: '删除', color: '#9D302F' }]
    });
    if (answer.index !== 1) return;
    await this.updateImageDownload(DownloadAction.Discard);
    if (this.imageDownloadState === ImageDownloadState.Idle) this.showImageDownload = false;
  }

  private async finishImageInspection(): Promise<void> {
    this.busy = true;
    const log = await fs.readText(this.home + '/image-editions.log', { length: 128 * 1024 }).catch(() => '');
    const editions = windowsEditions(log);
    this.inspecting = false;
    this.busy = false;
    if (editions.length === 0) {
      this.clearImageSelection();
      this.status = '未找到适用版本，请选择 Windows 11 ARM64 安装镜像';
      return;
    }
    this.imageEditions = editions;
    this.editionSelection = Math.max(0, editions.findIndex((item: WindowsEdition) => item.id === 'Professional'));
  }

  private clearImageSelection(): void {
    this.imageUri = '';
    this.imageName = '';
    this.imageEditions = [];
    this.editionSelection = 0;
    this.addingX86 = false;
  }

  private async refreshInstalledEdition(): Promise<void> {
    const root = nt.root(this.home);
    const record = await fs.readText(root + '/.parallelwin-edition', { length: 4096 }).catch(() => '');
    if (root !== nt.root(this.home)) return;
    const editions = windowsEditions(record);
    this.installedEdition = editions.length ? editionLabel(editions[0]) : '';
  }

  private async installImage(): Promise<void> {
    const edition = this.imageEditions[this.editionSelection];
    if (!edition || !this.imageUri || this.busy || this.mode !== 0) return;
    this.busy = true;
    try {
      const reinstall = this.ready && !this.addingX86;
      if (reinstall) {
        const answer = await this.getUIContext().getPromptAction().showDialog({
          title: '确认重装 Windows？',
          message: '安装成功后会永久删除原 C 盘里的个人文件、应用和设置。请先把要保留的文件复制到 D 盘或共享文件夹。',
          buttons: [{ text: '取消', color: '#455E74' }, { text: '重装并清空原 C 盘', color: '#9D302F' }]
        }).catch(() => undefined);
        if (answer?.index !== 1) return;
      }
      const image = await fs.open(this.imageUri, fs.OpenMode.READ_ONLY);
      try {
        this.importRoot = nt.root(this.home);
        const error = nt.install(image.fd, this.home, edition.index, this.addingX86, reinstall);
        if (error) {
          this.status = '无法开始安装，请重试';
        } else {
          this.installingX86 = this.addingX86;
          this.installingReinstall = reinstall;
          this.installingDownloadedImage = this.imageUri === this.imageDownload?.image;
          this.clearImageSelection();
          this.installTotal = 0;
          this.installPercent = -1;
          this.nextInstallUpdate = Date.now() + 750;
          this.mode = 3;
          this.status = this.installingX86 ? '正在检查安装镜像' : '正在准备系统文件';
        }
      } finally {
        await fs.close(image);
      }
    } catch (error) {
      this.status = '无法打开所选镜像，请重新选择';
      this.clearImageSelection();
    } finally {
      this.busy = false;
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
      await saveGraphicsSetting(this.home, enabled);
      this.status = '';
      this.graphicsRecovery = false;
    } catch (error) {
      this.hardwareGraphics = previous;
      this.status = '无法保存图形设置';
    } finally {
      this.busy = false;
    }
  }

  private async start(): Promise<void> {
    if (this.busy || this.opening || this.mode !== 0 || !this.ready) return;
    this.busy = true;
    this.opening = true;
    this.status = '';
    this.graphicsRecovery = false;
    try {
      const context = this.context();
      const root = nt.root(this.home);
      const system32 = root + '/Windows/System32';
      const syswow64 = hasWow64(root) ? root + '/Windows/SysWOW64' : '';
      await installSystemComponents(context, system32, syswow64);
      const preference = graphicsPreference(this.home);
      const graphics = await resolveGraphics(this.home, preference, preference !== GraphicsMode.Off && await this.zinkAvailable);
      this.hardwareGraphics = graphics.mode !== GraphicsMode.Off;
      if (this.hardwareGraphics) {
        try {
          await installGraphicsDrivers(context, system32, syswow64, this.home, graphics.openGL);
        } catch (error) {
          if (preference !== GraphicsMode.Automatic) {
            this.finishStartupFailure('无法启动图形加速');
            return;
          }
          graphics.mode = GraphicsMode.Off;
          graphics.openGL = false;
          this.hardwareGraphics = false;
        }
      }
      const downloaded = await this.downloadFolder;
      const shared = await authorizedFolder(this.shareUri).catch(() => '');
      this.shareNeedsAuthorization = this.shareUri !== '' && shared === '';
      const dpi = Math.round(this.getUIContext().vp2px(96) / 24) * 24;
      const timezone = systemDateTime.getTimezoneSync();
      let error = nt.start(this.home, timezone, downloaded, shared, dpi, graphics.openGL, graphics.mode);
      if (error && preference === GraphicsMode.Automatic && this.hardwareGraphics) {
        // A failed launch has no session. Retry without passing a renderer socket.
        console.warn('Windows graphics startup: ' + error);
        this.hardwareGraphics = false;
        error = nt.start(this.home, timezone, downloaded, shared, dpi, false, GraphicsMode.Off);
      }
      if (error) {
        console.error('Windows start: ' + error);
        this.finishStartupFailure('Windows 未能启动，请重试');
      } else {
        this.mode = 1;
        this.autoDesktop = true;
        this.startupDeadline = Date.now() + STARTUP_TIMEOUT_MS;
        nt.setDesktopVisible(this.pageVisible);
      }
    } catch (error) {
      this.finishStartupFailure('无法准备 Windows 桌面，请重试');
    } finally {
      this.busy = false;
    }
  }

  private arrangeWindow(fullscreen: boolean): void {
    this.desktopInput.release();
    this.fullscreen = fullscreen;
    nt.setDesktopVisible(fullscreen && this.pageVisible);
    if (!fullscreen) {
      this.stopDesktopFrames();
      this.desktopFocusRequested = false;
      clearTimeout(this.shutdownTimer);
      this.shutdownRecovery = false;
      this.touchpadMode = false;
      this.desktopInput.setTouchpad(false);
    }
    this.desktopToolsOpen = false;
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
    this.desktopFocusRequested = !this.desktopFocused;
  }

  private setDesktopToolsOpen(open: boolean): void {
    this.desktopToolsOpen = open;
    if (open) {
      this.desktopInput.release();
    } else {
      this.focusDesktop();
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
    return Math.max(1, Math.min(244, this.drawWidth - TOOL_MARGIN * 2));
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
      !this.desktopToolsOpen && AppStorage.get<boolean>('hondowsForeground') === true &&
      this.clipboardRequestEpoch === epoch && nt.textFocus() === focus && nt.clipboardRevision() === revision;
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
    this.desktopInput.resize(width, height);
    clearTimeout(this.resizeTimer);
    const ui = this.getUIContext();
    this.resizeTimer = setTimeout(() => {
      nt.resizeDesktop(Math.round(ui.vp2px(width)), Math.round(ui.vp2px(height)));
    }, 120);
  }

  private acceptsGamepadInput(): boolean {
    return this.mode === 2 && this.fullscreen && this.pageVisible && this.desktopFocused &&
      !this.desktopToolsOpen && !this.shutdownPrompt;
  }

  private handleKey(event: KeyEvent): boolean {
    if (this.mode !== 2) return false;
    if (this.acceptsGamepadInput() && this.desktopInput.gamepads.key(event)) return true;
    if (event.keySource === KeySource.JOYSTICK) return false;
    const authorizePaste = this.clipboardSync && this.clipboardPermissionAvailable && this.clipboardPasteAvailable &&
      !this.clipboardReadAllowed && this.fullscreen && !this.desktopToolsOpen;
    return this.desktopInput.key(event, authorizePaste);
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
      this.shareNeedsAuthorization = this.shareUri !== '' &&
        (await authorizedFolder(this.shareUri).catch(() => '')) === '';
      this.status = '';
    } catch (error) {
      this.shareUri = await sharedUri(this.context()).catch(() => '');
      this.status = '共享文件夹授权操作失败';
    } finally {
      this.busy = false;
    }
  }

  private refreshOldSystems(): void {
    try {
      const active = nt.root(this.home);
      this.oldSystems = fs.listFileSync(this.home).filter((name: string) => {
        const path = this.home + '/' + name;
        return /^rootfs(-[0-9A-Za-z]{6})?$/.test(name) && path !== active && fs.lstatSync(path).isDirectory();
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
      return '删除旧 C 盘（' + date + '）';
    } catch (error) {
      return '删除旧 C 盘';
    }
  }

  private async deleteOldSystem(name: string): Promise<void> {
    if (this.busy || this.mode !== 0 || !this.oldSystems.includes(name)) return;
    const path = this.home + '/' + name;
    this.busy = true;
    try {
      const selected = await this.getUIContext().getPromptAction().showDialog({
        title: '删除旧 C 盘？',
        message: '此操作会永久删除这个旧 C 盘里的所有文件、应用和设置。',
        buttons: [{ text: '取消', color: '#455E74' }, { text: '删除', color: '#B13033' }]
      }).catch(() => undefined);
      if (selected?.index !== 1 || this.mode !== 0 || nt.root(this.home) === path ||
        !this.oldSystems.includes(name) || !fs.lstatSync(path).isDirectory()) return;
      await fs.rmdir(path);
      this.status = '旧 C 盘已删除';
    } catch (error) {
      this.status = '无法删除旧 C 盘，请重试';
    } finally {
      this.refreshOldSystems();
      this.busy = false;
    }
  }

  private workspaceAvailable(): boolean {
    return !this.busy && this.mode === 0 && !this.opening;
  }

  private async reinstallWindows(): Promise<void> {
    if (!this.workspaceAvailable()) return;
    const answer = await this.getUIContext().getPromptAction().showDialog({
      title: '重装 Windows',
      buttons: [{ text: '取消', color: '#455E74' }, { text: '选择本地镜像', color: '#0E5B49' },
        { text: this.downloadEntryLabel(), color: '#0E5B49' }]
    }).catch(() => undefined);
    if (answer?.index === 1) await this.selectImage();
    if (answer?.index === 2) this.openImageDownload();
  }

  private graphicsActionLabel(): string {
    return this.hardwareGraphics ? '关闭图形加速' : '开启图形加速';
  }

  private async changeRendering(): Promise<void> {
    if (!this.workspaceAvailable()) return;
    const graphics = this.hardwareGraphics;
    const label = this.graphicsActionLabel();
    const answer = await this.getUIContext().getPromptAction().showDialog({
      title: label + '？',
      message: graphics ? '下次打开 Windows 时将使用兼容渲染。' : '下次打开 Windows 时生效。',
      buttons: [{ text: '取消', color: '#455E74' }, { text: label, color: '#0E5B49' }]
    });
    if (answer.index === 1) await this.setHardwareGraphics(!graphics);
  }

  private async useCompatibleRendering(): Promise<void> {
    await this.setHardwareGraphics(false);
    if (!this.hardwareGraphics) await this.start();
  }

  private toggleTouchpad(): void {
    this.touchpadMode = !this.touchpadMode;
    this.setDesktopToolsOpen(false);
    this.desktopInput.setTouchpad(this.touchpadMode);
  }

  private async closeWindows(): Promise<void> {
    if (this.shutdownPrompt) return;
    this.shutdownPrompt = true;
    try {
      await this.confirmClosingWindows();
    } finally {
      this.shutdownPrompt = false;
      this.focusDesktop();
    }
  }

  private async confirmClosingWindows(): Promise<void> {
    this.setDesktopToolsOpen(false);
    const action = this.getUIContext().getPromptAction();
    const recovery = this.shutdownRecovery;
    const buttons: promptAction.Button[] = [{ text: '取消', color: '#455E74' }, { text: '关闭 Windows', color: '#9D302F' }];
    if (recovery) buttons.push({ text: '强制关闭…', color: '#9D302F' });
    const answer = await action.showDialog({
      title: '关闭 Windows？',
      message: recovery ? '请返回桌面处理 Windows 应用的保存提示。如果桌面无响应，可以强制关闭。' :
        '请保存正在编辑的文件。Windows 关闭后会回到平行窗首页。',
      buttons: buttons
    });
    if (this.mode !== 2 || !this.fullscreen) return;
    if (answer.index === 2 && recovery) {
      const force = await action.showDialog({
        title: '强制关闭 Windows？', message: '未保存的内容可能丢失。',
        buttons: [{ text: '取消', color: '#455E74' }, { text: '强制关闭', color: '#9D302F' }]
      });
      if (force.index === 1 && this.mode === 2 && this.fullscreen) nt.stop();
    } else if (answer.index === 1) {
      if (nt.launch('pntshell.exe', 'shutdown')) {
        action.showToast({ message: '已请求关闭 Windows' });
        clearTimeout(this.shutdownTimer);
        this.shutdownTimer = setTimeout(() => this.shutdownRecovery = true, SHUTDOWN_RETRY_MS);
      } else {
        this.shutdownRecovery = true;
        action.showToast({ message: '无法发送关闭请求' });
      }
    }
  }

  @Builder
  private WorkspaceMenu() {
    Menu() {
      MenuItem({ content: '重装 Windows' }).onClick(() => void this.reinstallWindows());
      MenuItem({ content: this.graphicsActionLabel() }).onClick(() => void this.changeRendering());
      if (this.x86RepairAvailable) {
        MenuItem({ content: '修复 32 位应用兼容性' }).onClick(() => void this.selectImage(true));
      }
      if (this.oldSystems.length > 0) {
        MenuItem({ content: '删除旧 C 盘' }).onClick(() => this.showOldSystems = !this.showOldSystems);
      }
    }
  }

  @Builder
  private SharedFolderMenu() {
    Menu() {
      MenuItem({ content: this.shareNeedsAuthorization ? '重新授权' : '更换共享文件夹' })
        .onClick(() => void this.updateShare(false));
      MenuItem({ content: '取消共享' }).onClick(() => void this.updateShare(true));
    }
  }

  @Builder
  private ActionButton(label: string, action: () => void, primary: boolean, enabled: boolean) {
    Button(label, { type: ButtonType.Normal })
      .constraintSize({ minHeight: 44 }).padding({ left: 16, right: 16, top: 8, bottom: 8 })
      .borderRadius(10).fontSize(15).fontWeight(FontWeight.Medium)
      .backgroundColor(primary ? $r('app.color.workspace_accent') : $r('app.color.workspace_control'))
      .fontColor(primary ? $r('app.color.workspace_on_accent') : $r('app.color.workspace_ink'))
      .enabled(enabled).onClick(action);
  }

  @Builder
  private DriveLabel(label: string) {
    Text(label).fontSize(15).fontWeight(FontWeight.Medium).textAlign(TextAlign.Center)
      .width(38).height(38).borderRadius(9)
      .fontColor($r('app.color.workspace_ink')).backgroundColor($r('app.color.workspace_control'));
  }

  @Builder
  private ExchangeActions() {
    Flex({ alignItems: ItemAlign.Center, wrap: FlexWrap.Wrap, space: { main: LengthMetrics.vp(8), cross: LengthMetrics.vp(8) } }) {
      this.ActionButton('导入文件', () => void this.transfer(false), false, this.workspaceAvailable());
      if (this.files.length > 0) {
        Select(this.files.map((name: string): SelectOption => ({ value: name })))
          .value(this.selection || '选择要导出的文件').constraintSize({ maxWidth: 280 })
          .enabled(this.workspaceAvailable()).onSelect((_index: number, name: string) => this.selection = name);
        this.ActionButton('导出文件', () => void this.transfer(true), false,
          this.workspaceAvailable() && this.selection !== '');
      }
    }.width('100%').padding({ bottom: 14 });
  }

  @Builder
  private SharedFiles() {
    Column() {
      Text('共享文件').fontSize(18).fontWeight(FontWeight.Medium).fontColor($r('app.color.workspace_ink'))
        .margin({ top: 16, bottom: 3 });
      if (supportsSharedFolder()) {
        Row({ space: 12 }) {
          this.DriveLabel('E:');
          Column({ space: 3 }) {
            Text(this.shareUri ? sharedName(this.shareUri) : '共享文件夹')
              .fontSize(15).fontWeight(FontWeight.Medium).fontColor($r('app.color.workspace_ink'));
            Text(this.shareNeedsAuthorization ? '需要重新授权' : this.shareUri ? '在 Windows 的 E 盘直接读写' : '选择鸿蒙文件夹，在 Windows 中直接读写')
              .fontSize(13).fontColor($r('app.color.workspace_secondary'));
          }.layoutWeight(1).alignItems(HorizontalAlign.Start);
          if (this.shareUri) {
            Button('管理', { type: ButtonType.Normal }).height(44).borderRadius(10).fontSize(14)
              .backgroundColor($r('app.color.workspace_control')).fontColor($r('app.color.workspace_ink'))
              .accessibilityText('管理共享文件夹').enabled(this.workspaceAvailable()).bindMenu(this.SharedFolderMenu);
          } else {
            this.ActionButton('选择文件夹', () => void this.updateShare(false), false, this.workspaceAvailable());
          }
        }.width('100%').padding({ top: 10, bottom: 10 });
        Divider().color($r('app.color.workspace_line'));
      }
      Row({ space: 12 }) {
        this.DriveLabel('D:');
        Column({ space: 3 }) {
          Text('下载').fontSize(15).fontWeight(FontWeight.Medium).fontColor($r('app.color.workspace_ink'));
          if (this.downloadReady) {
            Text(this.publicDownload ? '在鸿蒙「文件」的平行窗下载目录中取放文件' : '在鸿蒙与 Windows 的 D 盘之间传文件')
              .fontSize(13).fontColor($r('app.color.workspace_secondary'));
          }
        }.layoutWeight(1).alignItems(HorizontalAlign.Start);
        if (this.downloadReady && !this.publicDownload) {
          this.ActionButton(this.showFiles ? '收起' : '传输文件', () => {
            this.showFiles = !this.showFiles;
            if (this.showFiles) void this.refreshFiles();
          }, false, this.workspaceAvailable());
        }
      }.width('100%').padding({ top: 10, bottom: 10 });
      if (this.showFiles && !this.publicDownload) this.ExchangeActions();
    }.width('100%').alignItems(HorizontalAlign.Start).padding({ left: 18, right: 18, bottom: 4 })
      .backgroundColor($r('app.color.workspace_surface')).borderRadius(16);
  }

  @Builder
  private DesktopIllustration() {
    Stack({ alignContent: Alignment.Center }) {
      Column().width('55%').height('65%').borderRadius(12).opacity(0.42)
        .border({ width: 2, color: '#B6F1E1' }).translate({ x: 28, y: -17 }).rotate({ angle: -10 });
      Stack({ alignContent: Alignment.Center }) {
        Row({ space: 5 }) {
          Column({ space: 5 }) {
            Blank().width(15).height(15).borderRadius(3).backgroundColor('#D8F9EF');
            Blank().width(15).height(15).borderRadius(3).backgroundColor('#D8F9EF');
          }
          Column({ space: 5 }) {
            Blank().width(15).height(15).borderRadius(3).backgroundColor('#D8F9EF');
            Blank().width(15).height(15).borderRadius(3).backgroundColor('#D8F9EF');
          }
        }
      }.width('64%').height('65%').borderRadius(12).border({ width: 3, color: '#A8E6D6' })
        .backgroundColor('#1D5455').translate({ x: -12, y: 10 }).rotate({ angle: -10 });
    }.width(this.drawWidth >= 690 ? '42%' : '100%').height(this.drawWidth >= 690 ? 228 : 154)
      .linearGradient({ angle: 130, colors: [['#103C3F', 0], ['#287D6D', 1]] })
      .borderRadius(14).clip(true).accessibilityLevel('no-hide-descendants');
  }

  private workspaceTitle(): string {
    if (this.opening) return '正在启动 Windows';
    if (this.inspecting) return '正在读取安装镜像';
    if (this.mode === 3) {
      if (this.installingX86) return '正在修复应用兼容性';
      return this.installingReinstall ? '正在重装 Windows' : '正在安装 Windows';
    }
    if (this.imageEditions.length > 0) {
      if (this.addingX86) return '修复 32 位应用兼容性';
      return this.ready ? '重装 Windows' : '安装 Windows 11';
    }
    if (this.showImageDownload) return '下载 Windows 11';
    return this.ready ? 'Windows 11' : '安装 Windows 11';
  }

  private downloadEntryLabel(): string {
    if (this.imageDownloadState === ImageDownloadState.Ready) return '使用已下载镜像';
    if (this.imageDownloadState !== ImageDownloadState.Idle) return '查看下载';
    return '下载 Windows 11';
  }

  private imageDownloadMessage(): string {
    if (this.imageDownloadStatus) return this.imageDownloadStatus;
    switch (this.imageDownloadState) {
      case ImageDownloadState.Waiting:
        return '等待网络连接';
      case ImageDownloadState.Downloading:
        return '正在从微软下载';
      case ImageDownloadState.Paused:
        return '下载已暂停';
      case ImageDownloadState.Interrupted:
        return '下载中断，请重试';
      case ImageDownloadState.Checking:
        return '正在校验安装镜像';
      case ImageDownloadState.Ready:
        return '安装镜像已校验';
      case ImageDownloadState.Invalid:
        return '安装镜像校验失败，请重新下载';
      default:
        return this.imageDownloadBusy ? '正在准备下载' : '从微软下载安装镜像，约 ' + WINDOWS_ESD_GB + ' GB';
    }
  }

  @Builder
  private ImageDownloadControls() {
    Text(WINDOWS_ESD_LABEL).fontSize(15).fontColor($r('app.color.workspace_secondary'));
    Text(this.imageDownloadMessage()).fontSize(14).fontColor($r('app.color.workspace_secondary'));
    if (this.downloadInProgress() || this.imageDownloadState === ImageDownloadState.Paused ||
      this.imageDownloadState === ImageDownloadState.Interrupted) {
      Progress({ value: Math.min(100, Math.floor(100 * this.imageDownloadBytes / WINDOWS_ESD_BYTES)), total: 100,
        type: ProgressType.Linear }).width('100%').color($r('app.color.workspace_accent'));
      Text((this.imageDownloadBytes / 1e9).toFixed(2) + ' / ' + WINDOWS_ESD_GB + ' GB').fontSize(13)
        .fontColor($r('app.color.workspace_secondary'));
    }
    Flex({ alignItems: ItemAlign.Center, wrap: FlexWrap.Wrap,
      space: { main: LengthMetrics.vp(8), cross: LengthMetrics.vp(8) } }) {
      if (this.imageDownloadState === ImageDownloadState.Ready) {
        this.ActionButton('选择 Windows 版本', () => void this.inspectDownloadedImage(), true, true);
        this.ActionButton('删除镜像', () => void this.discardImageDownload(), false, true);
      } else if (this.imageDownloadState !== ImageDownloadState.Checking) {
        if (this.downloadInProgress()) {
          this.ActionButton('暂停', () => void this.updateImageDownload(DownloadAction.Pause), false, true);
        } else {
          this.ActionButton(this.imageDownloadState === ImageDownloadState.Paused ? '继续下载' :
            (this.imageDownloadState === ImageDownloadState.Idle ? '开始下载' : '重试下载'),
            () => void this.updateImageDownload(DownloadAction.Start), true, true);
        }
        if (this.downloadInProgress() || this.imageDownloadState === ImageDownloadState.Paused ||
          this.imageDownloadState === ImageDownloadState.Interrupted) {
          this.ActionButton('取消下载', () => void this.discardImageDownload(), false, true);
        }
      }
      this.ActionButton('返回', () => this.showImageDownload = false, false, true);
    }.width('100%');
  }

  @Builder
  private WorkspaceCard() {
    Flex({ direction: this.drawWidth >= 690 ? FlexDirection.Row : FlexDirection.Column,
      alignItems: ItemAlign.Center, justifyContent: FlexAlign.SpaceBetween, space: { cross: LengthMetrics.vp(20), main: LengthMetrics.vp(20) } }) {
      Column({ space: 12 }) {
        Text(this.workspaceTitle()).fontSize(this.drawWidth >= 690 ? 44 : 32).fontWeight(FontWeight.Bold)
          .fontColor($r('app.color.workspace_ink'));
        if (this.opening) {
          Text('桌面就绪后将自动进入全屏').fontSize(15).fontColor($r('app.color.workspace_secondary'));
        } else if (this.mode === 3) {
          if (!this.inspecting) {
            if (this.installPercent >= 0) {
              Progress({ value: this.installPercent, total: 100, type: ProgressType.Linear })
                .width('100%').color($r('app.color.workspace_accent'));
            }
            Text(this.status + (this.installPercent >= 0 ? '  ' + this.installPercent.toString() + '%' : ''))
              .fontSize(14).fontColor($r('app.color.workspace_secondary'));
          }
        } else if (this.imageEditions.length > 0) {
          Text(this.imageName).fontSize(14).fontColor($r('app.color.workspace_secondary')).maxLines(2);
          if (this.imageEditions.length > 1) {
            Select(this.imageEditions.map((edition: WindowsEdition): SelectOption => ({ value: editionLabel(edition) })))
              .selected(this.editionSelection).value(editionLabel(this.imageEditions[this.editionSelection]))
              .width('100%').accessibilityText('Windows 版本').enabled(this.workspaceAvailable())
              .onSelect((index: number) => this.editionSelection = index);
          } else {
            Text(editionLabel(this.imageEditions[0])).fontSize(15).fontColor($r('app.color.workspace_secondary'));
          }
          Flex({ alignItems: ItemAlign.Center, wrap: FlexWrap.Wrap, space: { main: LengthMetrics.vp(8), cross: LengthMetrics.vp(8) } }) {
            this.ActionButton(this.addingX86 ? '开始修复' : this.ready ? '重装 Windows' : '安装 Windows',
              () => void this.installImage(), true,
              this.workspaceAvailable());
            this.ActionButton('取消', () => { this.clearImageSelection(); this.status = ''; }, false,
              this.workspaceAvailable());
          }.width('100%');
        } else if (this.showImageDownload) {
          this.ImageDownloadControls();
        } else if (this.ready) {
          if (this.installedEdition) {
            Text(this.installedEdition).fontSize(15).fontColor($r('app.color.workspace_secondary'));
          }
          Flex({ alignItems: ItemAlign.Center, wrap: FlexWrap.Wrap, space: { main: LengthMetrics.vp(8), cross: LengthMetrics.vp(8) } }) {
            this.ActionButton('打开 Windows', () => void this.start(), true, this.workspaceAvailable());
            if (this.graphicsRecovery) {
              this.ActionButton('使用兼容渲染重试', () => void this.useCompatibleRendering(), false,
                this.workspaceAvailable());
            }
          }.width('100%');
        } else {
          Text('下载简体中文安装镜像（约 ' + WINDOWS_ESD_GB + ' GB），或选择本地 Windows 11 ARM64 ISO。').fontSize(15)
            .fontColor($r('app.color.workspace_secondary'));
          Flex({ alignItems: ItemAlign.Center, wrap: FlexWrap.Wrap,
            space: { main: LengthMetrics.vp(8), cross: LengthMetrics.vp(8) } }) {
            this.ActionButton(this.downloadEntryLabel(), () => this.openImageDownload(), true, this.workspaceAvailable());
            this.ActionButton('选择本地镜像', () => void this.selectImage(), false, this.workspaceAvailable());
          }.width('100%');
        }
        if (this.mode === 0 && this.status && !this.opening) {
          Text(this.status).fontSize(14).fontColor($r('app.color.workspace_secondary'));
        }
      }.width(this.drawWidth >= 690 ? '52%' : '100%').alignItems(HorizontalAlign.Start);
      this.DesktopIllustration();
    }.width('100%').padding(this.drawWidth >= 690 ? 32 : 20)
      .backgroundColor($r('app.color.workspace_hero')).borderRadius(18);
  }

  @Builder
  private WorkspacePage() {
    Scroll() {
      Column({ space: 18 }) {
        Row({ space: 10 }) {
          Image($r('app.media.icon')).width(34).height(34).accessibilityLevel('no');
          Text($r('app.string.app_name')).fontSize(22).fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.workspace_ink')).layoutWeight(1);
          if (this.ready) {
            Button('设置', { type: ButtonType.Normal }).height(44).borderRadius(10).fontSize(14)
              .backgroundColor($r('app.color.workspace_control')).fontColor($r('app.color.workspace_ink'))
              .accessibilityText('设置').enabled(this.workspaceAvailable() && !this.showImageDownload &&
                this.imageEditions.length === 0)
              .bindMenu(this.WorkspaceMenu);
          }
        }.width('100%');
        this.WorkspaceCard();
        if (this.ready && !this.opening && this.mode === 0 && !this.inspecting && !this.showImageDownload &&
          this.imageEditions.length === 0) {
          this.SharedFiles();
          if (this.showOldSystems && this.oldSystems.length > 0) {
            Column({ space: 8 }) {
              ForEach(this.oldSystems, (name: string) => {
                this.ActionButton(this.oldSystemLabel(name), () => void this.deleteOldSystem(name), false,
                  this.workspaceAvailable());
              }, (name: string) => name);
            }.width('100%').alignItems(HorizontalAlign.Start).padding(16).borderRadius(16)
              .backgroundColor($r('app.color.workspace_surface'));
          }
        }
      }.width('100%').constraintSize({ maxWidth: 1120 }).padding(this.drawWidth >= 690 ? 34 : 16);
    }.width('100%').height('100%').align(Alignment.Top).backgroundColor($r('app.color.workspace_background'));
  }

  @Builder
  private DesktopToolButton(label: string, selected: boolean, action: () => void) {
    Button(label, { type: ButtonType.Normal }).height(TOOL_SIZE).padding({ left: 10, right: 10 })
      .borderRadius(9).fontSize(14).fontColor(selected ? TOOL_SELECTED : TOOL_TEXT)
      .backgroundColor(selected ? '#344E55' : Color.Transparent).enabled(this.mode === 2).onClick(action);
  }

  @Builder
  private DesktopTools() {
    if (this.drawWidth > 1) {
      if (this.desktopToolsOpen) {
        Blank().width('100%').height('100%').onClick(() => this.setDesktopToolsOpen(false));
        Flex({ wrap: FlexWrap.Wrap, justifyContent: FlexAlign.Center }) {
          this.DesktopToolButton('触控板', this.touchpadMode, () => this.toggleTouchpad());
          this.DesktopToolButton('关闭', false, () => void this.closeWindows());
        }.width(this.toolbarWidth()).padding(4).backgroundColor(PANEL_BACKGROUND).borderRadius(12)
          .position({
            x: this.clampToolPosition(this.toolX() + (TOOL_SIZE - this.toolbarWidth()) / 2, this.drawWidth, this.toolbarWidth()),
            y: this.toolbarY()
          }).onAreaChange((_old: Area, area: Area) => this.toolsHeight = Number(area.height));
      }
      Button({ type: ButtonType.Circle }) {
        SymbolGlyph(this.desktopToolsOpen ? $r('sys.symbol.chevron_up') : $r('sys.symbol.chevron_down'))
          .fontSize(18).fontColor([TOOL_TEXT]);
      }.width(TOOL_SIZE).height(TOOL_SIZE).id('desktop-tools').backgroundColor(TOOL_BACKGROUND)
        .accessibilityGroup(true).accessibilityText('桌面工具').accessibilityDescription('桌面工具')
        .position({ x: this.toolX(), y: this.toolY() })
        .onClick(() => this.setDesktopToolsOpen(!this.desktopToolsOpen))
        .gesture(PanGesture({ distance: 5 }).onActionStart((event: GestureEvent) => {
          this.dragToolX = this.toolX();
          this.dragToolY = this.toolY();
          this.dragTool(event);
        }).onActionUpdate((event: GestureEvent) => this.dragTool(event)));
    }
  }

  @Builder
  private TouchpadCursor() {
    Circle().width(CURSOR_SIZE).height(CURSOR_SIZE).fill('#9BEBDD').stroke('#153D3E').strokeWidth(2)
      .position({
        x: Math.min(this.drawWidth - CURSOR_SIZE, Math.max(0, this.drawWidth * this.cursorX / 10000 - CURSOR_SIZE / 2)),
        y: Math.min(this.drawHeight - CURSOR_SIZE, Math.max(0, this.drawHeight * this.cursorY / 10000 - CURSOR_SIZE / 2))
      }).hitTestBehavior(HitTestMode.None).accessibilityLevel('no');
  }

  build() {
    Stack() {
      XComponent({ type: XComponentType.SURFACE, controller: this.controller })
        .id(DESKTOP_FOCUS)
        .focusable(this.fullscreen)
        .focusOnTouch(this.fullscreen)
        .width('100%').height('100%').backgroundColor('#071018')
        .onTouch((event: TouchEvent) => {
          if (this.mode === 2) this.desktopInput.touch(event);
        })
        .onMouse((event: MouseEvent) => {
          if (this.mode === 2) this.desktopInput.mouse(event);
        })
        .onAxisEvent((event: AxisEvent) => {
          if (this.mode === 2) this.desktopInput.wheel(event);
        })
        .onFocusAxisEvent((event: FocusAxisEvent) => {
          if (this.acceptsGamepadInput()) this.desktopInput.gamepads.axes(event);
        })
        .onKeyEvent((event: KeyEvent): boolean => this.handleKey(event))
        .onFocus(() => {
          this.desktopFocused = true;
          this.desktopFocusRequested = false;
        })
        .onBlur(() => {
          this.desktopFocused = false;
          this.ime.sync('', this.getUIContext());
          this.desktopInput.release();
        });
      if (this.fullscreen) {
        if (this.touchpadMode && this.cursorVisible) this.TouchpadCursor();
        this.DesktopTools();
      } else {
        this.WorkspacePage();
      }
    }.width('100%').height('100%').onAreaChange((_old: Area, area: Area) => this.resizeDesktop(area));
  }
}
