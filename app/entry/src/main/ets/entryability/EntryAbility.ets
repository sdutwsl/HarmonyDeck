import { AbilityConstant, UIAbility, Want } from '@kit.AbilityKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { window } from '@kit.ArkUI';

export default class EntryAbility extends UIAbility {
  onCreate(want: Want, launchParam: AbilityConstant.LaunchParam): void {
    hilog.info(0x4844, 'HarmonyDeck', 'onCreate');
    AppStorage.setOrCreate('filesDir', this.context.filesDir);
    AppStorage.setOrCreate('libDir', this.context.bundleCodeDir + '/libs/arm64');
  }

  onWindowStageCreate(windowStage: window.WindowStage): void {
    windowStage.loadContent('pages/Index', (err) => {
      if (err.code) {
        hilog.error(0x4844, 'HarmonyDeck', 'loadContent failed: %{public}s', JSON.stringify(err));
      }
    });
  }
}
