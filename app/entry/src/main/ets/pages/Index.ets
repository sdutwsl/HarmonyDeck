import { hilog } from '@kit.PerformanceAnalysisKit';
import { fileIo as fs } from '@kit.CoreFileKit';
import { common } from '@kit.AbilityKit';
import native, { CompositorStats } from 'libharmonydeck.so';

const DOMAIN = 0x0000;

class DeckXComponentController extends XComponentController {
  onSurfaceCreated(surfaceId: string): void {
    hilog.info(DOMAIN, 'HarmonyDeck', '[XC] onSurfaceCreated surfaceId=%{public}s', surfaceId);
    try {
      native.createRenderer(surfaceId);
    } catch (e) {
      hilog.error(DOMAIN, 'HarmonyDeck', 'createRenderer failed: %{public}s', JSON.stringify(e));
    }
  }

  onSurfaceChanged(surfaceId: string, rect: SurfaceRect): void {
    hilog.info(DOMAIN, 'HarmonyDeck', '[XC] onSurfaceChanged w=%{public}d h=%{public}d',
      rect.surfaceWidth, rect.surfaceHeight);
  }

  onSurfaceDestroyed(surfaceId: string): void {
    hilog.info(DOMAIN, 'HarmonyDeck', '[XC] onSurfaceDestroyed surfaceId=%{public}s', surfaceId);
    try {
      native.destroyRenderer();
    } catch (e) {
      hilog.error(DOMAIN, 'HarmonyDeck', 'destroyRenderer failed: %{public}s', JSON.stringify(e));
    }
  }
}

@Entry
@Component
struct Index {
  @State output: string = 'HarmonyDeck M3 Initializing...';
  @State showHud: boolean = true;
  @State stats: CompositorStats = {
    running: false,
    frameCount: 0,
    lastWidth: 0,
    lastHeight: 0,
    clientCount: 0,
    socketPath: '',
    abstractName: '',
  };
  controller: DeckXComponentController = new DeckXComponentController();
  private statsTimer: number = -1;

  aboutToAppear(): void {
    const ctx = getContext(this) as common.UIAbilityContext;
    const filesDir = AppStorage.get<string>('filesDir') ?? ctx.filesDir;
    const libDir = AppStorage.get<string>('libDir') ?? '';

    // Stage probe binaries into filesDir
    for (const name of ['hd_caps', 'hd_vkinfo', 'hd_libtest.so']) {
      try {
        const data = ctx.resourceManager.getRawFileContentSync(name);
        const f = fs.openSync(filesDir + '/' + name, fs.OpenMode.CREATE | fs.OpenMode.TRUNC | fs.OpenMode.WRITE_ONLY);
        fs.writeSync(f.fd, data.buffer);
        fs.closeSync(f);
      } catch (e) {
        hilog.error(DOMAIN, 'HarmonyDeck', 'stage %{public}s failed: %{public}s', name, JSON.stringify(e));
      }
    }

    // Start in-app Wayland compositor
    try {
      const ret = native.startCompositor(filesDir, 'wayland-0', 'harmonydeck-wayland');
      hilog.info(DOMAIN, 'HarmonyDeck', 'startCompositor returned %{public}d', ret);
    } catch (e) {
      hilog.error(DOMAIN, 'HarmonyDeck', 'startCompositor failed: %{public}s', JSON.stringify(e));
    }

    // Run probes in background after 300ms
    setTimeout(() => {
      try {
        this.output = native.runProbes(filesDir, libDir, 2);
        for (const line of this.output.split('\n')) {
          hilog.info(DOMAIN, 'HDPROBE', '%{public}s', line);
        }
      } catch (e) {
        hilog.error(DOMAIN, 'HarmonyDeck', 'runProbes failed: %{public}s', JSON.stringify(e));
      }
    }, 300);

    // Periodically update compositor stats
    this.statsTimer = setInterval(() => {
      try {
        this.stats = native.getCompositorStats();
      } catch (e) {
        // ignore
      }
    }, 500);
  }

  aboutToDisappear(): void {
    if (this.statsTimer >= 0) {
      clearInterval(this.statsTimer);
      this.statsTimer = -1;
    }
    try {
      native.stopCompositor();
    } catch (e) {
      // ignore
    }
  }

  build() {
    Stack({ alignContent: Alignment.TopStart }) {
      // Fullscreen XComponent Surface for Wine/Proton/Wayland rendering
      XComponent({
        id: 'harmonydeck_xc',
        type: XComponentType.SURFACE,
        controller: this.controller,
      })
        .width('100%')
        .height('100%')

      // Overlay HUD (Semi-transparent overlay with status & probe results)
      if (this.showHud) {
        Column({ space: 8 }) {
          Row({ space: 12 }) {
            Text('🎮 HarmonyDeck M3')
              .fontSize(16)
              .fontWeight(FontWeight.Bold)
              .fontColor('#FFFFFF')

            Text(`Compositor: ${this.stats.running ? 'RUNNING' : 'STOPPED'}`)
              .fontSize(12)
              .fontColor(this.stats.running ? '#00FF66' : '#FF4444')

            Text(`Clients: ${this.stats.clientCount}`)
              .fontSize(12)
              .fontColor('#00D0FF')

            Text(`Frames: ${this.stats.frameCount}`)
              .fontSize(12)
              .fontColor('#FFD700')

            if (this.stats.lastWidth > 0) {
              Text(`Res: ${this.stats.lastWidth}x${this.stats.lastHeight}`)
                .fontSize(12)
                .fontColor('#E0E0E0')
            }

            Blank()

            Button('Hide HUD')
              .fontSize(11)
              .height(26)
              .backgroundColor('#334466')
              .onClick(() => {
                this.showHud = false;
              })
          }
          .width('100%')
          .padding({ left: 12, right: 12, top: 8, bottom: 8 })
          .backgroundColor('#CC1B2838')
          .borderRadius(6)

          // Probe log excerpt
          Scroll() {
            Text(this.output)
              .fontFamily('monospace')
              .fontSize(10)
              .fontColor('#C0C0C0')
              .width('100%')
          }
          .height(140)
          .width('100%')
          .padding(8)
          .backgroundColor('#AA0D131B')
          .borderRadius(6)
        }
        .width('100%')
        .padding(10)
        .hitTestBehavior(HitTestMode.Transparent)
      } else {
        // Floating button to restore HUD
        Button('Show HUD')
          .fontSize(11)
          .height(26)
          .margin({ top: 10, left: 10 })
          .backgroundColor('#CC334466')
          .onClick(() => {
            this.showHud = true;
          })
      }
    }
    .backgroundColor('#0D1117')
    .width('100%')
    .height('100%')
  }
}
