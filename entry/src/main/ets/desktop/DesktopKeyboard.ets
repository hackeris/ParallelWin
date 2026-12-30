// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from HonGuo's floating keyboard. Only completed strokes reach Windows.
import { KeyCap, keyRows, Modifier, modifierMask } from './DesktopKeys';
import { dockOffset, movedCenter } from './OverlayGeometry';

@Component
export struct DesktopKeyboard {
  onStroke: (code: number, modifiers: number) => void = () => {};
  @Prop areaWidth: number = 1;
  @Prop areaHeight: number = 1;
  onClose: () => void = () => {};
  @State private modifiers: number = 0;
  @State private x: number = 0.5;
  @State private y: number = 1;
  private startX: number = 0;
  private startY: number = 0;

  private panelWidth(): number {
    return Math.max(1, Math.min(820, this.areaWidth - 20));
  }

  private keyHeight(): number {
    return Math.max(22, Math.min(42, (this.areaHeight - 82) / 5, this.panelWidth() / 15));
  }

  private panelHeight(): number {
    return 62 + 5 * this.keyHeight();
  }

  private left(): number {
    return dockOffset(this.x, this.areaWidth, this.panelWidth());
  }

  private top(): number {
    return dockOffset(this.y, this.areaHeight, this.panelHeight());
  }

  private selected(code: number): boolean {
    return (this.modifiers & modifierMask(code)) !== 0;
  }

  private tap(code: number): void {
    const mask = modifierMask(code);
    if (mask !== 0) {
      this.modifiers ^= mask;
    } else {
      this.onStroke(code, this.modifiers);
      this.modifiers = 0;
    }
  }

  private legend(cap: KeyCap): string {
    return this.selected(Modifier.Shift) && cap.shifted ? cap.shifted : cap.label;
  }

  @Builder
  private Key(cap: KeyCap, index: number) {
    Button({ type: ButtonType.Normal }) {
      Text(this.legend(cap))
        .fontSize(cap.label.length > 1 ? 14 : 18).minFontSize(9).maxFontSize(18).maxLines(1)
        .fontColor(this.selected(cap.code) ? '#13292B' : Color.White)
    }.borderRadius(7).layoutWeight(cap.weight ?? 1).height(this.keyHeight())
    .padding(1).focusable(false)
    .accessibilityText(cap.description ?? this.legend(cap))
    .accessibilityDescription(cap.description ?? this.legend(cap))
    .id('desktop-key-' + cap.code.toString() + '-' + index.toString())
    .backgroundColor(this.selected(cap.code) ? '#8EE3CC' : cap.label.length > 1 || modifierMask(cap.code) !== 0 ?
      '#465054' : '#626B70')
    .onClick(() => this.tap(cap.code))
  }

  build() {
    Stack({ alignContent: Alignment.TopStart }) {
      Column({ space: 4 }) {
        Row() {
          Blank().width(32)
          Blank()
          Row().width(44).height(4).borderRadius(2).backgroundColor('#95ACB1')
          Blank()
          Button({ type: ButtonType.Circle }) {
            SymbolGlyph($r('sys.symbol.xmark')).fontSize(16).fontColor([Color.White])
          }.width(30).height(30).backgroundColor(Color.Transparent).focusable(false)
          .id('desktop-keyboard-hide').accessibilityText('隐藏键盘').accessibilityDescription('隐藏键盘')
          .onClick(() => this.onClose())
        }.width('100%').height(30)
        .gesture(PanGesture({ distance: 5 }).onActionStart(() => {
          this.startX = this.left() + this.panelWidth() / 2;
          this.startY = this.top() + this.panelHeight() / 2;
        }).onActionUpdate((ev: GestureEvent) => {
          this.x = movedCenter(this.startX, ev.offsetX, this.areaWidth, this.panelWidth());
          this.y = movedCenter(this.startY, ev.offsetY, this.areaHeight, this.panelHeight());
        }))
        ForEach(keyRows, (row: KeyCap[], line: number) => {
          Row({ space: 4 }) {
            ForEach(row, (key: KeyCap, index: number) => {
              this.Key(key, index)
            }, (_key: KeyCap, index: number) => line.toString() + '-' + index.toString())
          }.width('100%')
        }, (_row: KeyCap[], index: number) => index.toString())
      }.padding({ left: 8, right: 8, top: 4, bottom: 8 }).borderRadius(16)
      .id('desktop-keyboard').focusable(false).backgroundColor('#EF20292E')
      .width(this.panelWidth()).height(this.panelHeight())
      .position({ x: this.left(), y: this.top() })
      .hitTestBehavior(HitTestMode.BLOCK_HIERARCHY)
    }.width('100%').height('100%').hitTestBehavior(HitTestMode.Transparent)
  }
}
