import { hilog } from '@kit.PerformanceAnalysisKit';
import { fileIo as fs } from '@kit.CoreFileKit';
import { common } from '@kit.AbilityKit';
import native, { CompositorStats } from 'libharmonydeck.so';

const DOMAIN = 0x0000;
const HD_IN_POINTER_MOVE = 1;
const HD_IN_POINTER_BUTTON = 2;
const HD_IN_POINTER_AXIS = 3;
const HD_IN_KEY = 4;
const BTN_LEFT = 0x110;
const BTN_RIGHT = 0x111;
const BTN_MIDDLE = 0x112;
const EVDEV_KEY_ENTER = 28;

function ohosKeyToLinuxEvdev(code: number): number {
  switch (code) {
    case 2000: return 11;  // 0
    case 2001: return 2;   // 1
    case 2002: return 3;   // 2
    case 2003: return 4;   // 3
    case 2004: return 5;   // 4
    case 2005: return 6;   // 5
    case 2006: return 7;   // 6
    case 2007: return 8;   // 7
    case 2008: return 9;   // 8
    case 2009: return 10;  // 9
    case 2012: return 103; // UP
    case 2013: return 108; // DOWN
    case 2014: return 105; // LEFT
    case 2015: return 106; // RIGHT
    case 2016: return 28;  // DPAD_CENTER -> ENTER
    case 2017: return 30;  // A
    case 2018: return 48;  // B
    case 2019: return 46;  // C
    case 2020: return 32;  // D
    case 2021: return 18;  // E
    case 2022: return 33;  // F
    case 2023: return 34;  // G
    case 2024: return 35;  // H
    case 2025: return 23;  // I
    case 2026: return 36;  // J
    case 2027: return 37;  // K
    case 2028: return 38;  // L
    case 2029: return 50;  // M
    case 2030: return 49;  // N
    case 2031: return 24;  // O
    case 2032: return 25;  // P
    case 2033: return 16;  // Q
    case 2034: return 19;  // R
    case 2035: return 31;  // S
    case 2036: return 20;  // T
    case 2037: return 22;  // U
    case 2038: return 47;  // V
    case 2039: return 17;  // W
    case 2040: return 45;  // X
    case 2041: return 21;  // Y
    case 2042: return 44;  // Z
    case 2043: return 51;  // COMMA
    case 2044: return 52;  // PERIOD
    case 2045: return 56;  // ALT_LEFT
    case 2046: return 100; // ALT_RIGHT
    case 2047: return 42;  // SHIFT_LEFT
    case 2048: return 54;  // SHIFT_RIGHT
    case 2049: return 15;  // TAB
    case 2050: return 57;  // SPACE
    case 2054: return 28;  // ENTER
    case 2055: return 14;  // DEL (Backspace)
    case 2056: return 41;  // GRAVE
    case 2057: return 12;  // MINUS
    case 2058: return 13;  // EQUALS
    case 2059: return 26;  // LEFT_BRACKET
    case 2060: return 27;  // RIGHT_BRACKET
    case 2061: return 43;  // BACKSLASH
    case 2062: return 39;  // SEMICOLON
    case 2063: return 40;  // APOSTROPHE
    case 2064: return 53;  // SLASH
    case 2068: return 104; // PAGE_UP
    case 2069: return 109; // PAGE_DOWN
    case 2070: return 1;   // ESCAPE
    case 2071: return 111; // FORWARD_DEL (Delete)
    case 2072: return 29;  // CTRL_LEFT
    case 2073: return 97;  // CTRL_RIGHT
    case 2074: return 58;  // CAPS_LOCK
    case 2076: return 125; // META_LEFT
    case 2077: return 126; // META_RIGHT
    case 2081: return 102; // MOVE_HOME
    case 2082: return 107; // MOVE_END
    case 2083: return 110; // INSERT
    case 2090: return 59;  // F1
    case 2091: return 60;  // F2
    case 2092: return 61;  // F3
    case 2093: return 62;  // F4
    case 2094: return 63;  // F5
    case 2095: return 64;  // F6
    case 2096: return 65;  // F7
    case 2097: return 66;  // F8
    case 2098: return 67;  // F9
    case 2099: return 68;  // F10
    case 2100: return 87;  // F11
    case 2101: return 88;  // F12
    case 2119: return 28;  // NUMPAD_ENTER
    default: return 0;
  }
}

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
  @State output: string = 'HarmonyDeck M4 Ready';
  @State showHud: boolean = false;
  @State stats: CompositorStats = {
    running: false,
    frameCount: 0,
    lastWidth: 1920,
    lastHeight: 1080,
    clientCount: 0,
    socketPath: '',
    abstractName: '',
  };
  controller: DeckXComponentController = new DeckXComponentController();
  private statsTimer: number = -1;
  private xcWidth: number = 1920;
  private xcHeight: number = 1080;
  private mouseLeftActive: boolean = false;
  private lastMoveTs: number = 0;
  private pressedKeys: Set<number> = new Set<number>();
  private lastEnterDownTs: number = 0;

  private sendNormPointerMove(x: number, y: number, force: boolean = false): void {
    const now = Date.now();
    if (!force && now - this.lastMoveTs < 16) {
      return;
    }
    this.lastMoveTs = now;
    const w = this.xcWidth > 0 ? this.xcWidth : 1920;
    const h = this.xcHeight > 0 ? this.xcHeight : 1080;
    const nx = Math.max(0, Math.min(10000, Math.round((x / w) * 10000)));
    const ny = Math.max(0, Math.min(10000, Math.round((y / h) * 10000)));
    native.sendInputEvent(HD_IN_POINTER_MOVE, nx, ny);
  }

  private handleKeyEvent(event: KeyEvent): void {
    const evdev = ohosKeyToLinuxEvdev(event.keyCode);
    if (evdev <= 0) return;
    event.stopPropagation();
    const pressed = event.type === KeyType.Down;
    if (pressed) {
      this.pressedKeys.add(evdev);
    } else {
      this.pressedKeys.delete(evdev);
    }
    if (evdev === EVDEV_KEY_ENTER) {
      if (pressed) {
        this.lastEnterDownTs = Date.now();
      } else if (Date.now() - this.lastEnterDownTs > 500) {
        native.sendInputEvent(HD_IN_KEY, EVDEV_KEY_ENTER, 1);
      }
    }
    native.sendInputEvent(HD_IN_KEY, evdev, pressed ? 1 : 0);
  }

  private releasePressedKeys(): void {
    if (this.pressedKeys.size === 0) return;
    this.pressedKeys.forEach((code: number) => {
      native.sendInputEvent(HD_IN_KEY, code, 0);
    });
    this.pressedKeys.clear();
  }

  private getAspect(): number {
    if (this.stats.lastWidth > 0 && this.stats.lastHeight > 0) {
      return this.stats.lastWidth / this.stats.lastHeight;
    }
    return 16 / 9;
  }

  aboutToAppear(): void {
    const ctx = getContext(this) as common.UIAbilityContext;
    const filesDir = AppStorage.get<string>('filesDir') ?? ctx.filesDir;
    const libDir = AppStorage.get<string>('libDir') ?? '';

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

    try {
      const ret = native.startCompositor(filesDir, 'wayland-0', 'harmonydeck-wayland');
      hilog.info(DOMAIN, 'HarmonyDeck', 'startCompositor returned %{public}d', ret);
    } catch (e) {
      hilog.error(DOMAIN, 'HarmonyDeck', 'startCompositor failed: %{public}s', JSON.stringify(e));
    }

    setTimeout(() => {
      try {
        this.output = native.runProbes(filesDir, libDir, 2);
      } catch (e) {
        hilog.error(DOMAIN, 'HarmonyDeck', 'runProbes failed: %{public}s', JSON.stringify(e));
      }
    }, 300);

    this.statsTimer = setInterval(() => {
      try {
        // @State writes re-render the whole page; with the HUD closed only geometry matters.
        const next = native.getCompositorStats();
        if (this.showHud || next.lastWidth !== this.stats.lastWidth || next.lastHeight !== this.stats.lastHeight) {
          this.stats = next;
        }
      } catch (e) {
        // ignore
      }
    }, 500);
  }

  onPageShow(): void {
    try {
      focusControl.requestFocus('hd_root');
    } catch (_e) {
      // ignore
    }
  }

  aboutToDisappear(): void {
    this.releasePressedKeys();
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
    Stack({ alignContent: Alignment.Center }) {
      XComponent({
        id: 'harmonydeck_xc',
        type: XComponentType.SURFACE,
        controller: this.controller,
      })
        .width('100%')
        .aspectRatio(this.getAspect())
        .constraintSize({ maxWidth: '100%', maxHeight: '100%' })
        .onAreaChange((_oldArea: Area, newArea: Area) => {
          const w = Number(newArea.width);
          const h = Number(newArea.height);
          if (w > 0) this.xcWidth = w;
          if (h > 0) this.xcHeight = h;
        })
        .onMouse((event: MouseEvent) => {
          const isMove = event.action === MouseAction.Move;
          this.sendNormPointerMove(event.x, event.y, !isMove);
          let btn = BTN_LEFT;
          if (event.button === MouseButton.Right) {
            btn = BTN_RIGHT;
          } else if (event.button === MouseButton.Middle) {
            btn = BTN_MIDDLE;
          }
          if (event.action === MouseAction.Press) {
            if (event.button === MouseButton.Left) {
              this.mouseLeftActive = true;
            }
            try {
              focusControl.requestFocus('hd_root');
            } catch (_e) {
              // ignore
            }
            native.sendInputEvent(HD_IN_POINTER_BUTTON, btn, 1);
          } else if (event.action === MouseAction.Release) {
            this.mouseLeftActive = false;
            native.sendInputEvent(HD_IN_POINTER_BUTTON, btn, 0);
          }
        })
        .onTouch((event: TouchEvent) => {
          if (this.mouseLeftActive || event.source === SourceType.Mouse) return;
          if (event.touches.length === 0) return;
          const t = event.touches[0];
          this.sendNormPointerMove(t.x, t.y, event.type !== TouchType.Move);
          if (event.type === TouchType.Down) {
            try {
              focusControl.requestFocus('hd_root');
            } catch (_e) {
              // ignore
            }
            native.sendInputEvent(HD_IN_POINTER_BUTTON, BTN_LEFT, 1);
          } else if (event.type === TouchType.Up || event.type === TouchType.Cancel) {
            native.sendInputEvent(HD_IN_POINTER_BUTTON, BTN_LEFT, 0);
          }
        })
        .onAxisEvent((event?: AxisEvent) => {
          if (!event) return;
          const vert = event.getVerticalAxisValue();
          const horiz = event.getHorizontalAxisValue();
          if (vert !== 0) {
            native.sendInputEvent(HD_IN_POINTER_AXIS, 0, Math.round(vert * 100));
          }
          if (horiz !== 0) {
            native.sendInputEvent(HD_IN_POINTER_AXIS, 1, Math.round(horiz * 100));
          }
        })
        .onKeyEvent((event: KeyEvent) => {
          this.handleKeyEvent(event);
        })

      Stack({ alignContent: Alignment.TopStart }) {
        if (this.showHud) {
          Column({ space: 8 }) {
            Row({ space: 12 }) {
              Text('HarmonyDeck M4')
                .fontSize(15)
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
                .focusable(false)
                .onClick(() => {
                  this.showHud = false;
                })
            }
            .width('100%')
            .padding({ left: 12, right: 12, top: 8, bottom: 8 })
            .backgroundColor('#CC1B2838')
            .borderRadius(6)

            Scroll() {
              Text(this.output)
                .fontFamily('monospace')
                .fontSize(10)
                .fontColor('#C0C0C0')
                .width('100%')
            }
            .height(120)
            .width('100%')
            .padding(8)
            .backgroundColor('#AA0D131B')
            .borderRadius(6)
          }
          .width('100%')
          .padding(10)
          .hitTestBehavior(HitTestMode.Transparent)
        } else {
          Button(`HUD ${this.stats.lastWidth}x${this.stats.lastHeight}`)
            .fontSize(10)
            .height(22)
            .margin({ top: 6, left: 6 })
            .backgroundColor('#661B2838')
            .fontColor('#CCCCCC')
            .focusable(false)
            .onClick(() => {
              this.showHud = true;
            })
        }
      }
      .width('100%')
      .height('100%')
      .hitTestBehavior(HitTestMode.Transparent)
    }
    .id('hd_root')
    .backgroundColor('#000000')
    .width('100%')
    .height('100%')
    .focusable(true)
    .defaultFocus(true)
    .onKeyEvent((event: KeyEvent) => {
      this.handleKeyEvent(event);
    })
    .onBlur(() => {
      this.releasePressedKeys();
    })
  }
}
