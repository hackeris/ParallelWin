import { UIAbility } from '@kit.AbilityKit';
import { window } from '@kit.ArkUI';
import { hilog } from '@kit.PerformanceAnalysisKit';

export default class EntryAbility extends UIAbility {
  onWindowStageCreate(stage: window.WindowStage): void {
    void stage.loadContent('pages/Index').catch(() => {
      hilog.error(0, 'Hondows', '无法加载主界面');
    });
  }
}
