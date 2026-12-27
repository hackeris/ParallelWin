import { UIAbility } from '@kit.AbilityKit';
import { window } from '@kit.ArkUI';
import { hilog } from '@kit.PerformanceAnalysisKit';

export default class EntryAbility extends UIAbility {
  onForeground(): void {
    AppStorage.setOrCreate('hondowsForeground', true);
    AppStorage.setOrCreate('hondowsForegroundEpoch', (AppStorage.get<number>('hondowsForegroundEpoch') ?? 0) + 1);
  }

  onBackground(): void {
    AppStorage.setOrCreate('hondowsForeground', false);
  }

  onWindowStageCreate(stage: window.WindowStage): void {
    void stage.loadContent('pages/Index').catch(() => {
      hilog.error(0, 'Hondows', '无法加载主界面');
    });
  }
}
