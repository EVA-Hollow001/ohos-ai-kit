import { AbilityConstant, Configuration, ConfigurationConstant, UIAbility, Want } from '@kit.AbilityKit';
import { window } from '@kit.ArkUI';
import { hilog } from '@kit.PerformanceAnalysisKit';

const TAG: string = 'OhosAiKit';

export default class EntryAbility extends UIAbility {
  private mainWindow: window.Window | null = null;
  private avoidAreaHandler: ((opt: window.AvoidAreaOptions) => void) | null = null;

  private updateSafeAreas(win: window.Window): void {
    try {
      const uiCtx = win.getUIContext();
      const sysArea = win.getWindowAvoidArea(window.AvoidAreaType.TYPE_SYSTEM);
      const navArea = win.getWindowAvoidArea(window.AvoidAreaType.TYPE_NAVIGATION_INDICATOR);
      const topVp: number = Math.round(uiCtx.px2vp(sysArea.topRect.height));
      const botVp: number = Math.round(uiCtx.px2vp(navArea.bottomRect.height));
      AppStorage.setOrCreate('topSafeVp', topVp >= 0 ? topVp : 0);
      AppStorage.setOrCreate('bottomSafeVp', botVp >= 0 ? botVp : 0);
    } catch (_e) {
      // ignore if window context not ready yet
    }
  }

  private applyWindowBg(isDark: boolean): void {
    const win = this.mainWindow;
    if (win === null) {
      return;
    }
    try {
      win.setWindowBackgroundColor(isDark ? '#0F0F11' : '#F1F1F3');
    } catch (_e) {
      // ignore
    }
  }

  onCreate(_want: Want, _launchParam: AbilityConstant.LaunchParam): void {
    const isDark: boolean = this.context.config.colorMode !== ConfigurationConstant.ColorMode.COLOR_MODE_LIGHT;
    AppStorage.setOrCreate('systemIsDark', isDark);
    AppStorage.setOrCreate('topSafeVp', 0);
    AppStorage.setOrCreate('bottomSafeVp', 0);
    AppStorage.setOrCreate('themeModeOverride', 'system');
    hilog.info(0x0000, TAG, 'OHOS AI Kit v1.0.0 starting (systemIsDark=%{public}s)', String(isDark));
  }

  onConfigurationUpdate(newConfig: Configuration): void {
    if (newConfig.colorMode !== undefined) {
      const override: string = (AppStorage.get('themeModeOverride') as string) ?? 'system';
      if (override === 'system') {
        const isDark: boolean = newConfig.colorMode !== ConfigurationConstant.ColorMode.COLOR_MODE_LIGHT;
        AppStorage.setOrCreate('systemIsDark', isDark);
        this.applyWindowBg(isDark);
      }
    }
  }

  onWindowStageCreate(windowStage: window.WindowStage): void {
    windowStage.loadContent('pages/Index', (err) => {
      if (err.code) {
        hilog.error(0x0000, TAG, 'Failed to load Index: %{public}s', JSON.stringify(err));
        return;
      }
      windowStage.getMainWindow().then((win: window.Window) => {
        this.mainWindow = win;
        try {
          win.setWindowLayoutFullScreen(true).catch(() => {
            // ignore fullscreen error
          });
        } catch (_e) {
          // ignore
        }
        const sysDark: boolean = (AppStorage.get('systemIsDark') as boolean) ?? true;
        this.applyWindowBg(sysDark);
        this.updateSafeAreas(win);

        const handler = (_opt: window.AvoidAreaOptions): void => {
          this.updateSafeAreas(win);
        };
        this.avoidAreaHandler = handler;
        try {
          win.on('avoidAreaChange', handler);
        } catch (_e) {
          // ignore
        }
      }).catch(() => {
        // ignore getMainWindow error
      });
    });
  }

  onWindowStageDestroy(): void {
    if (this.mainWindow !== null) {
      try {
        if (this.avoidAreaHandler !== null) {
          this.mainWindow.off('avoidAreaChange', this.avoidAreaHandler);
        } else {
          this.mainWindow.off('avoidAreaChange');
        }
      } catch (_e) {
        // ignore
      }
      this.avoidAreaHandler = null;
      this.mainWindow = null;
    }
  }
}
