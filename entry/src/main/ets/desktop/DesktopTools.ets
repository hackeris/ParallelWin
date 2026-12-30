// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from HonGuo's MacTools for the Windows desktop.
import { dockOffset, movedCenter } from './OverlayGeometry';

const TOOL_COUNT: number = 4;

interface DesktopAction {
  id: string;
  icon: Resource;
  label: string;
  active?: boolean;
  stop?: boolean;
  tap: () => void;
}

@Component
export struct DesktopTools {
  @Prop areaWidth: number = 1;
  @Prop areaHeight: number = 1;
  @Prop open: boolean = false;
  @Prop keyboard: boolean = false;
  @Prop touchpad: boolean = false;
  onOpen: (open: boolean) => void = () => {};
  onTouchpad: () => void = () => {};
  onKeyboard: () => void = () => {};
  onStop: () => void = () => {};
  @State private x: number = AppStorage.get<number>('desktop-tools-x') ?? 1;
  @State private y: number = AppStorage.get<number>('desktop-tools-y') ?? 0.43;
  private startX: number = 0;
  private startY: number = 0;

  private diameter(): number {
    return Math.max(24, Math.min(40, (this.areaWidth - 28) / TOOL_COUNT - 4));
  }

  private barWidth(): number {
    return this.open ? TOOL_COUNT * (this.diameter() + 4) + 8 : 44;
  }

  private barHeight(): number {
    return this.open ? this.diameter() + 12 : 44;
  }

  private left(): number {
    return dockOffset(this.x, this.areaWidth, this.barWidth());
  }

  private top(): number {
    return dockOffset(this.y, this.areaHeight, this.barHeight());
  }

  private rememberPosition(): void {
    AppStorage.setOrCreate('desktop-tools-x', this.x);
    AppStorage.setOrCreate('desktop-tools-y', this.y);
  }

  @Builder
  private Tool(action: DesktopAction) {
    Button({ type: ButtonType.Circle }) {
      SymbolGlyph(action.icon).fontSize(21)
        .fontColor([action.active ? '#15272A' : (action.stop ? '#FFB9AD' : Color.White)])
    }
    .width(this.diameter()).height(this.diameter()).id(action.id)
    .focusable(false).accessibilityText(action.label).accessibilityDescription(action.label)
    .backgroundColor(action.active ? '#8EE3CC' : Color.Transparent)
    .onClick(() => action.tap())
  }

  @Builder
  private Expanded() {
    Row({ space: 4 }) {
      this.Tool({ id: 'desktop-trackpad', icon: $r('sys.symbol.hand_draw'), label: '触控板',
        active: this.touchpad, tap: () => this.onTouchpad() })
      this.Tool({ id: 'desktop-keyboard-toggle', icon: $r('sys.symbol.keyboard'),
        label: this.keyboard ? '隐藏键盘' : '显示键盘', active: this.keyboard, tap: () => this.onKeyboard() })
      this.Tool({ id: 'desktop-stop', icon: $r('sys.symbol.power'), label: '关机',
        stop: true, tap: () => this.onStop() })
      this.Tool({ id: 'desktop-tools-hide', icon: $r('sys.symbol.chevron_right'), label: '收起桌面工具',
        tap: () => this.onOpen(false) })
    }.padding(6)
  }

  build() {
    Stack({ alignContent: Alignment.TopStart }) {
      Stack() {
        if (this.open) {
          this.Expanded()
        } else {
          Button({ type: ButtonType.Circle }) {
            SymbolGlyph($r('sys.symbol.chevron_left')).fontSize(23).fontColor([Color.White])
          }.id('desktop-tools').accessibilityText('展开桌面工具').accessibilityDescription('桌面工具')
          .focusable(false).width(44).height(44).backgroundColor(Color.Transparent)
          .onClick(() => this.onOpen(true))
        }
      }
      .width(this.barWidth()).height(this.barHeight()).borderRadius(this.barHeight() / 2)
      .backgroundColor(this.open ? '#B321292C' : '#73000000')
      .shadow({ radius: 8, color: '#40000000', offsetY: 2 })
      .position({ x: this.left(), y: this.top() })
      .hitTestBehavior(HitTestMode.BLOCK_HIERARCHY).focusable(false)
      .gesture(PanGesture({ distance: 5 })
        .onActionStart(() => {
          this.startX = this.left() + this.barWidth() / 2;
          this.startY = this.top() + this.barHeight() / 2;
        })
        .onActionUpdate((event: GestureEvent) => {
          this.x = movedCenter(this.startX, event.offsetX, this.areaWidth, this.barWidth());
          this.y = movedCenter(this.startY, event.offsetY, this.areaHeight, this.barHeight());
        })
        .onActionEnd(() => this.rememberPosition())
        .onActionCancel(() => this.rememberPosition()))
    }
    .width('100%').height('100%').hitTestBehavior(HitTestMode.Transparent)
  }
}
