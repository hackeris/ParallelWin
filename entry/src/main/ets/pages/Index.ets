import { common } from '@kit.AbilityKit';
import { fileIo as fs, picker } from '@kit.CoreFileKit';
import { systemDateTime } from '@kit.BasicServicesKit';
import nt from 'libhondows.so';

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
  @State private windowsEdition: string = '';
  @State private program: string = 'winver.exe';
  @State private input: string = '';
  @State private status: string = '请选择 Windows 11 ARM64 安装镜像';
  @State private details: string = '';
  private home: string = '';
  private timer: number = -1;
  private surfaceWidth: number = 1;
  private surfaceHeight: number = 1;
  private pressed: boolean = false;
  private controller: DesktopSurface = new DesktopSurface();

  private context(): common.UIAbilityContext {
    return this.getUIContext().getHostContext() as common.UIAbilityContext;
  }

  aboutToAppear(): void {
    this.home = this.context().filesDir + '/hondows';
    try {
      if (!this.exists(this.home)) {
        fs.mkdirSync(this.home, true);
      }
      this.ready = this.hasWindows();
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
    nt.stop();
  }

  private exists(path: string): boolean {
    try {
      return fs.accessSync(path);
    } catch (error) {
      return false;
    }
  }

  private hasWindows(): boolean {
    return this.exists(this.home + '/rootfs/Windows/System32/ntdll.dll');
  }

  private tick(): void {
    const state = nt.poll();
    if (this.mode === state) {
      return;
    }
    const previous = this.mode;
    this.mode = state;
    if (state === 2) {
      this.status = 'NT 会话已连接';
    } else if (state === 0 && previous === 3) {
      this.ready = this.hasWindows();
      this.status = this.ready ? 'Windows 已准备' : '导入失败，可查看安装日志';
    } else if (state === 0 && previous !== 0) {
      this.status = 'NT 会话已结束，可查看运行日志';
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
        const error = nt.install(image.fd, this.home, this.windowsEdition);
        if (error) {
          this.status = error;
        } else {
          this.mode = 3;
          this.status = '正在展开 Windows 文件';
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

  private async start(): Promise<void> {
    this.busy = true;
    try {
      const shell = this.home + '/rootfs/Windows/System32/pntshell.exe';
      const bytes = await this.context().resourceManager.getRawFileContent('pntshell.exe');
      const temporary = shell + '.new';
      const file = await fs.open(temporary, fs.OpenMode.WRITE_ONLY | fs.OpenMode.CREATE | fs.OpenMode.TRUNC);
      try {
        const content = bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength);
        if (await fs.write(file.fd, content) !== bytes.byteLength) {
          this.status = 'Windows 桌面组件写入不完整';
          return;
        }
      } finally {
        await fs.close(file);
      }
      await fs.rename(temporary, shell);
      const error = nt.start(this.home, systemDateTime.getTimezoneSync());
      this.status = error || '正在启动 NT 会话';
      if (!error) {
        this.details = '';
        this.mode = 1;
      }
    } catch (error) {
      this.status = '无法准备 Windows 桌面组件或启动会话';
    } finally {
      this.busy = false;
    }
  }

  private async importExecutable(): Promise<void> {
    this.busy = true;
    try {
      const uri = await this.choose();
      if (!uri) {
        return;
      }
      const folder = 'Hondows-' + Date.now().toString();
      const destination = this.home + '/rootfs/Users/user/' + folder;
      fs.mkdirSync(destination, true);
      const file = await fs.open(uri, fs.OpenMode.READ_ONLY);
      try {
        await fs.copyFile(file.fd, destination + '/Application.exe');
      } finally {
        await fs.close(file);
      }
      this.program = 'C:\\Users\\user\\' + folder + '\\Application.exe';
      this.status = '已导入应用';
    } catch (error) {
      this.status = '无法导入应用';
    } finally {
      this.busy = false;
    }
  }

  private launch(): void {
    if (!nt.launch(this.program.trim())) {
      this.status = '启动请求未发送，请检查程序路径和会话状态';
    }
  }

  private handleTouch(event: TouchEvent): void {
    if (this.mode !== 2 || event.changedTouches.length === 0) {
      return;
    }
    const point = event.changedTouches[0];
    if (event.type === TouchType.Down) {
      this.pressed = true;
    }
    if (event.type === TouchType.Up || event.type === TouchType.Cancel) {
      this.pressed = false;
    }
    nt.pointer(Math.round(10000 * point.x / this.surfaceWidth), Math.round(10000 * point.y / this.surfaceHeight), this.pressed);
  }

  private async readLog(): Promise<void> {
    if (this.details) {
      this.details = '';
      return;
    }
    const session = this.home + '/session.log';
    const path = this.exists(session) ? session : this.home + '/install.log';
    try {
      const stats = await fs.stat(path);
      this.details = await fs.readText(path, { offset: Math.max(0, stats.size - 4096), length: 4096 });
    } catch (error) {
      this.details = '暂无日志';
    }
  }

  build() {
    Column({ space: 10 }) {
      Row({ space: 10 }) {
        Text('Hondows').fontSize(24).fontWeight(FontWeight.Bold).fontColor('#D8F2EC');
        Blank();
        if (this.ready) {
          Button(this.mode === 0 ? '启动 NT' : '结束会话')
            .enabled(this.mode !== 3 && !this.busy)
            .onClick(() => {
              if (this.mode === 0) {
                void this.start();
              } else {
                nt.stop();
              }
            });
        }
        Button(this.details ? '关闭日志' : '查看日志').onClick(() => void this.readLog());
      }.width('100%');

      if (!this.ready) {
        Row({ space: 8 }) {
          TextInput({ placeholder: '版本索引（留空自动选择）', text: this.windowsEdition })
            .type(InputType.Number)
            .layoutWeight(1)
            .onChange((value: string) => this.windowsEdition = value);
          Button('选择 Windows 镜像')
            .enabled(this.mode === 0 && !this.busy)
            .onClick(() => void this.importWindows());
        }.width('100%');
      } else {
        Row({ space: 8 }) {
          TextInput({ placeholder: 'System32 程序名或 C 盘路径', text: this.program })
            .layoutWeight(1)
            .onChange((value: string) => this.program = value)
            .onSubmit(() => this.launch());
          Button('导入 EXE').enabled(!this.busy).onClick(() => void this.importExecutable());
          Button('运行').enabled(this.mode === 2).onClick(() => this.launch());
          Button('Windows 桌面').enabled(this.mode === 2).onClick(() => {
            if (!nt.launch('pntshell.exe')) {
              this.status = '桌面启动请求未发送';
            }
          });
        }.width('100%');
      }

      Text(this.status).fontColor('#A8C2D0').width('100%');
      if (this.details) {
        Scroll() {
          Text(this.details).fontColor('#D8F2EC').fontSize(13).width('100%');
        }.width('100%').height(135);
      }

      XComponent({ type: XComponentType.SURFACE, controller: this.controller })
        .backgroundColor('#071018')
        .width('100%')
        .layoutWeight(1)
        .onAreaChange((_old: Area, area: Area) => {
          this.surfaceWidth = Math.max(1, Number(area.width));
          this.surfaceHeight = Math.max(1, Number(area.height));
        })
        .onTouch((event: TouchEvent) => this.handleTouch(event));

      if (this.mode === 2) {
        Row({ space: 8 }) {
          TextInput({ placeholder: '向 Windows 输入文字', text: this.input })
            .layoutWeight(1)
            .onChange((value: string) => this.input = value);
          Button('发送').onClick(() => {
            nt.text(this.input);
            this.input = '';
          });
          Button('回车').onClick(() => nt.key(13));
          Button('退格').onClick(() => nt.key(8));
        }.width('100%');
      }
    }.width('100%').height('100%').padding(12).backgroundColor('#101821');
  }
}
