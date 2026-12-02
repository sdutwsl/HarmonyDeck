import { AbilityConstant, UIAbility, Want } from '@kit.AbilityKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { fileIo as fs } from '@kit.CoreFileKit';
import { window } from '@kit.ArkUI';
import native from 'libharmonydeck.so';

const DOMAIN: number = 0x4844;
const TAG: string = 'HarmonyDeck';

export default class EntryAbility extends UIAbility {
  private virglPid: number = -1;
  private xwaylandPid: number = -1;
  private wmPid: number = -1;
  private wmStarted: boolean = false;
  private steamPid: number = -1;
  private displayTimer: number = -1;
  private mainWin: window.Window | null = null;
  private savedWinStatus: window.WindowStatusType = window.WindowStatusType.UNDEFINED;
  private savedWinRect: window.Rect | null = null;
  private pendingTestResize: string = '';

  onCreate(want: Want, launchParam: AbilityConstant.LaunchParam): void {
    hilog.info(DOMAIN, TAG, 'onCreate');
    AppStorage.setOrCreate('filesDir', this.context.filesDir);
    AppStorage.setOrCreate('libDir', this.context.bundleCodeDir + '/libs/arm64');
    AppStorage.setOrCreate('inputDebug', false);
    this.runRequestedGuest(want);
  }

  onNewWant(want: Want, launchParam: AbilityConstant.LaunchParam): void {
    this.runRequestedGuest(want);
  }

  private runRequestedGuest(want: Want): void {
    const filesDir = this.context.filesDir;
    const capture = want.parameters?.['hdCaptureSteamFrame'] === true;
    const glibcProbe = want.parameters?.['hdRunGlibcProbe'] === true;
    const brokerProbe = want.parameters?.['hdRunBrokerProbe'] === true;
    const audioProbe = want.parameters?.['hdRunAudioProbe'] === true;
    const fexProbeParam = want.parameters?.['hdRunFexProbe'];
    const hasFexProbe = fexProbeParam === true || (typeof fexProbeParam === 'string' && fexProbeParam.length > 0);
    const xwaylandOnly = want.parameters?.['hdRunXwayland'] === true;
    const explicitSteam = want.parameters?.['hdRunSteam'] === true;
    const inputDebugParam = want.parameters?.['hdInputDebug'];
    const testResizeParam = want.parameters?.['hdTestResize'];
    const hasTestResize = typeof testResizeParam === 'string' && testResizeParam.length > 0;

    if (typeof inputDebugParam === 'boolean') {
      native.setInputDebug(inputDebugParam);
      AppStorage.setOrCreate('inputDebug', inputDebugParam);
    }
    if (hasTestResize) {
      const resizeSpec = testResizeParam as string;
      if (this.mainWin) {
        this.applyTestResize(resizeSpec);
      } else {
        this.pendingTestResize = resizeSpec;
      }
    }
    if (capture) {
      native.captureSteamPpm(filesDir);
    }
    if (glibcProbe) {
      native.runGlibcProbe(filesDir);
    }
    if (brokerProbe && native.startExecBroker(filesDir) === 0) {
      native.runGlibc(filesDir + '/hd-steam/broker-probe.spec');
    }
    if (audioProbe) {
      const audioRc = native.startAudio(filesDir);
      hilog.info(DOMAIN, TAG, 'hdRunAudioProbe startAudio rc=%{public}d', audioRc);
      if (audioRc === 0) {
        const pid = native.runGlibc(filesDir + '/hd-steam/audio-probe.spec');
        hilog.info(DOMAIN, TAG, 'hdRunAudioProbe launched pid=%{public}d', pid);
      }
    }
    if (hasFexProbe) {
      const exeName = typeof fexProbeParam === 'string' ? fexProbeParam : 'pehello.exe';
      const exePath = exeName.startsWith('/') ? exeName : (filesDir + '/hd-steam/fex/' + exeName);
      native.startExecBroker(filesDir);
      native.startCompositor(filesDir, 'wayland-0', '', false);
      native.startAudio(filesDir);
      if (!native.glibcRunning(this.virglPid)) {
        this.virglPid = native.startVirgl(filesDir);
      }
      setTimeout(() => {
        const pid = native.runFexProbe(filesDir, exePath);
        hilog.info(DOMAIN, TAG, 'hdRunFexProbe exe=%{public}s pid=%{public}d', exePath, pid);
      }, 600);
    }
    const hasControlAction = capture || glibcProbe || brokerProbe || audioProbe || hasFexProbe || xwaylandOnly ||
      hasTestResize || typeof inputDebugParam === 'boolean';
    if (explicitSteam || !hasControlAction) {
      this.startSession(true);
    } else if (xwaylandOnly) {
      this.startSession(false);
    }
  }

  private async applyTestResize(spec: string): Promise<void> {
    const win = this.mainWin;
    if (!win) {
      hilog.warn(DOMAIN, TAG, 'hdTestResize skipped: mainWin not ready');
      return;
    }
    try {
      const curStatus = win.getWindowStatus();
      const curRect = win.getWindowProperties().windowRect;
      hilog.info(DOMAIN, TAG, 'hdTestResize spec=%{public}s curStatus=%{public}d curRect=%{public}dx%{public}d',
        spec, curStatus, curRect.width, curRect.height);

      if (spec === 'restore') {
        if (this.savedWinStatus === window.WindowStatusType.MAXIMIZE) {
          await win.maximize();
        } else if (this.savedWinStatus === window.WindowStatusType.FULL_SCREEN) {
          await win.maximize(window.MaximizePresentation.ENTER_IMMERSIVE);
        } else if (this.savedWinRect && this.savedWinRect.width > 0 && this.savedWinRect.height > 0) {
          if (curStatus !== window.WindowStatusType.FLOATING) {
            await win.recover();
            await new Promise<void>((resolve) => setTimeout(resolve, 250));
          }
          await win.resize(this.savedWinRect.width, this.savedWinRect.height);
        }
        const after = win.getWindowProperties().windowRect;
        hilog.info(DOMAIN, TAG, 'hdTestResize restored status=%{public}d rect=%{public}dx%{public}d',
          win.getWindowStatus(), after.width, after.height);
        this.savedWinRect = null;
        this.savedWinStatus = window.WindowStatusType.UNDEFINED;
        return;
      }

      const parts = spec.split(',');
      if (parts.length !== 2) {
        hilog.error(DOMAIN, TAG, 'hdTestResize invalid spec: %{public}s', spec);
        return;
      }
      const targetW = Math.floor(Number(parts[0]));
      const targetH = Math.floor(Number(parts[1]));
      if (!Number.isFinite(targetW) || !Number.isFinite(targetH) || targetW < 320 || targetH < 240) {
        hilog.error(DOMAIN, TAG, 'hdTestResize invalid dimensions: %{public}s', spec);
        return;
      }

      if (this.savedWinRect === null) {
        this.savedWinStatus = curStatus;
        this.savedWinRect = {
          left: curRect.left,
          top: curRect.top,
          width: curRect.width,
          height: curRect.height,
        };
        hilog.info(DOMAIN, TAG, 'hdTestResize saved original status=%{public}d rect=%{public}dx%{public}d',
          this.savedWinStatus, this.savedWinRect.width, this.savedWinRect.height);
      }

      if (curStatus !== window.WindowStatusType.FLOATING) {
        hilog.info(DOMAIN, TAG, 'hdTestResize recovering from status=%{public}d to FLOATING', curStatus);
        await win.recover();
        await new Promise<void>((resolve) => setTimeout(resolve, 250));
      }
      await win.resize(targetW, targetH);
      await new Promise<void>((resolve) => setTimeout(resolve, 100));
      const after = win.getWindowProperties().windowRect;
      hilog.info(DOMAIN, TAG, 'hdTestResize done requested=%{public}dx%{public}d actualRect=%{public}dx%{public}d',
        targetW, targetH, after.width, after.height);
    } catch (err) {
      hilog.error(DOMAIN, TAG, 'hdTestResize(%{public}s) failed: %{public}s', spec, JSON.stringify(err));
    }
  }

  private startSession(startSteam: boolean): void {
    if (this.displayTimer !== -1 || native.glibcRunning(this.steamPid)) return;
    const filesDir = this.context.filesDir;
    const base = filesDir + '/hd-steam/';
    try {
      if (!fs.accessSync(base + 'xwayland.spec') || (startSteam && !fs.accessSync(base + 'steam.spec'))) {
        hilog.error(DOMAIN, TAG, 'Steam runtime launch specs are missing');
        return;
      }
    } catch (error) {
      hilog.error(DOMAIN, TAG, 'Cannot access Steam runtime launch specs %{public}s', JSON.stringify(error));
      return;
    }
    const broker = native.startExecBroker(filesDir);
    if (broker !== 0) {
      hilog.error(DOMAIN, TAG, 'exec broker start failed %{public}d', broker);
      return;
    }
    const compositor = native.startCompositor(filesDir, 'wayland-0', '', false);
    if (compositor !== 0) {
      hilog.error(DOMAIN, TAG, 'compositor start failed %{public}d', compositor);
      return;
    }
    const audioRc = native.startAudio(filesDir);
    if (audioRc !== 0) {
      hilog.error(DOMAIN, TAG, 'OHAudio server start failed %{public}d', audioRc);
    }
    if (!native.glibcRunning(this.virglPid)) {
      this.virglPid = native.startVirgl(filesDir);
      if (this.virglPid <= 0) {
        hilog.error(DOMAIN, TAG, 'virgl server start failed %{public}d', this.virglPid);
      }
    }
    if (!native.glibcRunning(this.xwaylandPid)) {
      const cleanup = native.prepareSteamDisplay(filesDir);
      if (cleanup !== 0) {
        hilog.error(DOMAIN, TAG, 'Xwayland socket preparation failed %{public}d', cleanup);
        return;
      }
      this.wmStarted = false;
      this.xwaylandPid = native.runGlibc(base + 'xwayland.spec');
      if (this.xwaylandPid <= 0) {
        hilog.error(DOMAIN, TAG, 'Xwayland launch failed %{public}d', this.xwaylandPid);
      }
    }
    if (startSteam && this.xwaylandPid > 0) {
      this.startSteamWhenReady(filesDir, base + 'steam.spec', 60);
    }
  }

  private fileExists(path: string): boolean {
    try {
      return fs.accessSync(path);
    } catch (_e) {
      return false;
    }
  }

  private startSteamWhenReady(filesDir: string, spec: string, retries: number): void {
    this.displayTimer = -1;
    const base = filesDir + '/hd-steam/';
    const virglAlive = this.virglPid > 0 && native.glibcRunning(this.virglPid);
    const virglOk = !virglAlive || native.virglReady(filesDir);
    if (!native.glibcRunning(this.xwaylandPid)) {
      hilog.error(DOMAIN, TAG, 'Xwayland exited before Steam startup');
      return;
    }

    const displayReady = native.steamDisplayReady(filesDir);
    const wmSpec = base + 'wm.spec';
    const hasWm = this.fileExists(wmSpec);
    if (displayReady && hasWm && !this.wmStarted) {
      try {
        fs.unlinkSync(base + 'tmp/wm.ready');
      } catch (_e) {
        // ignore if absent
      }
      this.wmPid = native.runGlibc(wmSpec);
      this.wmStarted = true;
      hilog.info(DOMAIN, TAG, 'HD_WM launched pid=%{public}d', this.wmPid);
      if (retries > 0) {
        this.displayTimer = setTimeout(() => this.startSteamWhenReady(filesDir, spec, retries - 1), 100);
        return;
      }
    }

    const wmAlive = this.wmPid > 0 && native.glibcRunning(this.wmPid);
    const wmReady = !hasWm || !wmAlive || this.fileExists(base + 'tmp/wm.ready');

    if (displayReady && virglOk && wmReady) {
      if (this.virglPid > 0 && !virglAlive) {
        hilog.warn(DOMAIN, TAG, 'virgl server exited before Steam startup, continuing');
      }
      if (hasWm && this.wmPid > 0 && !wmAlive) {
        hilog.warn(DOMAIN, TAG, 'HD_WM exited before Steam startup, continuing');
      }
      this.steamPid = native.runGlibc(spec);
    } else if (retries > 0) {
      this.displayTimer = setTimeout(() => this.startSteamWhenReady(filesDir, spec, retries - 1), 150);
    } else {
      hilog.error(DOMAIN, TAG, 'Xwayland, WM, or virgl stayed unavailable');
    }
  }

  onDestroy(): void {
    if (this.displayTimer !== -1) {
      clearTimeout(this.displayTimer);
      this.displayTimer = -1;
    }
    this.mainWin = null;
    native.stopExecBroker();
    native.stopAudio();
    native.stopCompositor();
  }

  onWindowStageCreate(windowStage: window.WindowStage): void {
    try {
      const mainWin = windowStage.getMainWindowSync();
      this.mainWin = mainWin;
      const rect = mainWin.getWindowProperties().windowRect;
      if (rect && rect.width > 0 && rect.height > 0) {
        hilog.info(DOMAIN, TAG, 'Initial mainWindow rect %{public}dx%{public}d', rect.width, rect.height);
        native.setViewportSize(rect.width, rect.height);
      }
    } catch (err) {
      hilog.warn(DOMAIN, TAG, 'Initial windowRect query skipped: %{public}s', JSON.stringify(err));
    }
    windowStage.loadContent('pages/Index', (err) => {
      if (err.code) {
        hilog.error(DOMAIN, TAG, 'loadContent failed %{public}s', JSON.stringify(err));
      } else if (this.pendingTestResize.length > 0) {
        const pending = this.pendingTestResize;
        this.pendingTestResize = '';
        this.applyTestResize(pending);
      }
    });
  }
}
