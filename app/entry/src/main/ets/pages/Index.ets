import { hilog } from '@kit.PerformanceAnalysisKit';
import { fileIo as fs } from '@kit.CoreFileKit';
import { common } from '@kit.AbilityKit';
import native, { CompositorStats } from 'libharmonydeck.so';

const DOMAIN = 0x0000;
const HD_IN_POINTER_BUTTON = 2;
const HD_IN_POINTER_AXIS = 3;
const HD_IN_KEY = 4;
const HD_IN_POINTER_LEAVE = 5;
const BTN_LEFT = 0x110;
const BTN_RIGHT = 0x111;
const BTN_MIDDLE = 0x112;

enum PointerMoveMode {
  Throttled,
  Immediate,
  IfChanged,
}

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
    case 2102: return 69;  // NUM_LOCK
    case 2103: return 82;  // NUMPAD_0
    case 2104: return 79;  // NUMPAD_1
    case 2105: return 80;  // NUMPAD_2
    case 2106: return 81;  // NUMPAD_3
    case 2107: return 75;  // NUMPAD_4
    case 2108: return 76;  // NUMPAD_5
    case 2109: return 77;  // NUMPAD_6
    case 2110: return 71;  // NUMPAD_7
    case 2111: return 72;  // NUMPAD_8
    case 2112: return 73;  // NUMPAD_9
    case 2113: return 98;  // NUMPAD_DIVIDE
    case 2114: return 55;  // NUMPAD_MULTIPLY
    case 2115: return 74;  // NUMPAD_SUBTRACT
    case 2116: return 78;  // NUMPAD_ADD
    case 2117: return 83;  // NUMPAD_DOT
    case 2119: return 96;  // NUMPAD_ENTER
    default: return 0;
  }
}

class DeckXComponentController extends XComponentController {
  private onSurfaceResize: (w: number, h: number, ox: number, oy: number) => void;

  constructor(onSurfaceResize: (w: number, h: number, ox: number, oy: number) => void) {
    super();
    this.onSurfaceResize = onSurfaceResize;
  }

  onSurfaceCreated(surfaceId: string): void {
    hilog.info(DOMAIN, 'HarmonyDeck', '[XC] onSurfaceCreated surfaceId=%{public}s', surfaceId);
    try {
      native.createRenderer(surfaceId);
    } catch (e) {
      hilog.error(DOMAIN, 'HarmonyDeck', 'createRenderer failed: %{public}s', JSON.stringify(e));
    }
    try {
      const rect = this.getXComponentSurfaceRect();
      if (rect && rect.surfaceWidth > 0 && rect.surfaceHeight > 0) {
        hilog.info(DOMAIN, 'HarmonyDeck', '[XC] initial surfaceRect w=%{public}d h=%{public}d ox=%{public}d oy=%{public}d',
          rect.surfaceWidth, rect.surfaceHeight, rect.offsetX ?? 0, rect.offsetY ?? 0);
        this.onSurfaceResize(rect.surfaceWidth, rect.surfaceHeight, rect.offsetX ?? 0, rect.offsetY ?? 0);
      }
    } catch (_e) {
      // onSurfaceChanged will follow with exact dimensions
    }
  }

  onSurfaceChanged(surfaceId: string, rect: SurfaceRect): void {
    const ox = rect.offsetX ?? 0;
    const oy = rect.offsetY ?? 0;
    hilog.info(DOMAIN, 'HarmonyDeck', '[XC] onSurfaceChanged w=%{public}d h=%{public}d ox=%{public}d oy=%{public}d',
      rect.surfaceWidth, rect.surfaceHeight, ox, oy);
    if (rect.surfaceWidth > 0 && rect.surfaceHeight > 0) {
      this.onSurfaceResize(rect.surfaceWidth, rect.surfaceHeight, ox, oy);
    }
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
  @State output: string = 'HarmonyDeck Ready';
  @State showHud: boolean = false;
  @StorageLink('inputDebug') inputDebug: boolean = false;
  @State stats: CompositorStats = {
    running: false,
    frameCount: 0,
    lastWidth: 0,
    lastHeight: 0,
    viewportWidth: 0,
    viewportHeight: 0,
    targetWidth: 0,
    targetHeight: 0,
    clientCount: 0,
    socketPath: '',
    abstractName: '',
  };
  private xcAreaVpW: number = 0;
  private xcAreaVpH: number = 0;
  private surfacePxW: number = 0;
  private surfacePxH: number = 0;
  private surfaceOffsetX: number = 0;
  private surfaceOffsetY: number = 0;
  private statsTimer: number = -1;
  private touchId: number = -1;
  private pressedButtons: Set<number> = new Set<number>();
  private lastMoveTs: number = 0;
  private lastMovePxX: number = Number.NaN;
  private lastMovePxY: number = Number.NaN;
  private pressedKeys: Set<number> = new Set<number>();
  controller: DeckXComponentController = new DeckXComponentController(
    (w: number, h: number, ox: number, oy: number) => {
      this.surfacePxW = w;
      this.surfacePxH = h;
      this.surfaceOffsetX = ox;
      this.surfaceOffsetY = oy;
      native.setViewportSize(Math.round(w), Math.round(h));
    }
  );

  private sendPointerMove(xVp: number, yVp: number, mode: PointerMoveMode): void {
    const now = Date.now();
    if (mode === PointerMoveMode.Throttled && now - this.lastMoveTs < 8) {
      return;
    }
    let pxX: number;
    let pxY: number;
    if (this.xcAreaVpW > 0 && this.xcAreaVpH > 0 && this.surfacePxW > 0 && this.surfacePxH > 0) {
      pxX = (xVp / this.xcAreaVpW) * this.surfacePxW - this.surfaceOffsetX;
      pxY = (yVp / this.xcAreaVpH) * this.surfacePxH - this.surfaceOffsetY;
    } else {
      pxX = vp2px(xVp) - this.surfaceOffsetX;
      pxY = vp2px(yVp) - this.surfaceOffsetY;
    }
    if (mode === PointerMoveMode.IfChanged && Math.hypot(pxX - this.lastMovePxX, pxY - this.lastMovePxY) <= 1) {
      return;
    }
    this.lastMoveTs = now;
    this.lastMovePxX = pxX;
    this.lastMovePxY = pxY;
    native.sendPointerMove(pxX, pxY, xVp, yVp, this.xcAreaVpW, this.xcAreaVpH);
  }

  private leavePointer(): void {
    this.lastMovePxX = Number.NaN;
    this.lastMovePxY = Number.NaN;
    native.sendInputEvent(HD_IN_POINTER_LEAVE, 0, 0);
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
    native.sendInputEvent(HD_IN_KEY, evdev, pressed ? 1 : 0);
  }

  private releaseInput(): void {
    this.pressedKeys.forEach((code: number) => {
      native.sendInputEvent(HD_IN_KEY, code, 0);
    });
    this.pressedKeys.clear();
    this.pressedButtons.forEach((button: number) => {
      native.sendInputEvent(HD_IN_POINTER_BUTTON, button, 0);
    });
    this.pressedButtons.clear();
    if (this.touchId !== -1) {
      native.sendInputEvent(HD_IN_POINTER_BUTTON, BTN_LEFT, 0);
      this.touchId = -1;
    }
    this.leavePointer();
  }

  private runDiagnostics(): void {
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
      this.output = native.runProbes(filesDir, libDir, 3);
    } catch (e) {
      hilog.error(DOMAIN, 'HarmonyDeck', 'runProbes failed: %{public}s', JSON.stringify(e));
    }
  }

  aboutToAppear(): void {
    this.statsTimer = setInterval(() => {
      try {
        // @State writes re-render the whole page; with the HUD closed only geometry changes matter.
        const next = native.getCompositorStats();
        if (this.showHud || next.lastWidth !== this.stats.lastWidth || next.lastHeight !== this.stats.lastHeight ||
          next.viewportWidth !== this.stats.viewportWidth || next.viewportHeight !== this.stats.viewportHeight) {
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
    this.releaseInput();
    if (this.statsTimer >= 0) {
      clearInterval(this.statsTimer);
      this.statsTimer = -1;
    }
  }

  onPageHide(): void {
    this.releaseInput();
  }

  build() {
    Stack({ alignContent: Alignment.Center }) {
      XComponent({
        id: 'harmonydeck_xc',
        type: XComponentType.SURFACE,
        controller: this.controller,
      })
        .width('100%')
        .height('100%')
        .onAreaChange((_oldArea: Area, newArea: Area) => {
          const w = Number(newArea.width);
          const h = Number(newArea.height);
          if (w > 0 && h > 0) {
            this.xcAreaVpW = w;
            this.xcAreaVpH = h;
            hilog.info(DOMAIN, 'HarmonyDeck', '[XC] onAreaChange vp=%{public}.1fx%{public}.1f surfPx=%{public}dx%{public}d',
              w, h, this.surfacePxW, this.surfacePxH);
            if (this.surfacePxW <= 0 || this.surfacePxH <= 0) {
              const pxW = Math.round(vp2px(w));
              const pxH = Math.round(vp2px(h));
              if (pxW > 0 && pxH > 0) {
                this.surfacePxW = pxW;
                this.surfacePxH = pxH;
                native.setViewportSize(pxW, pxH);
              }
            }
          }
        })
        .onMouse((event: MouseEvent) => {
          if (this.inputDebug) {
            const axV = event.axisVertical ?? 0;
            const axH = event.axisHorizontal ?? 0;
            const nonStdAction = event.action !== MouseAction.Press &&
              event.action !== MouseAction.Release &&
              event.action !== MouseAction.Move &&
              event.action !== MouseAction.Hover;
            const nonStdButton = event.button !== MouseButton.None &&
              event.button !== MouseButton.Left &&
              event.button !== MouseButton.Right &&
              event.button !== MouseButton.Middle;
            if (nonStdAction || nonStdButton || axV !== 0 || axH !== 0) {
              hilog.info(
                DOMAIN,
                'HarmonyDeck',
                '%{public}s',
                `[AXIS_DBG] onMouse action=${Number(event.action)} button=${Number(event.button)} ` +
                  `axV=${Number(axV).toFixed(3)} axH=${Number(axH).toFixed(3)} ` +
                  `source=${Number(event.source)} tool=${Number(event.sourceTool)} ` +
                  `xy=(${Number(event.x).toFixed(1)},${Number(event.y).toFixed(1)}) ts=${event.timestamp}`
              );
            }
          }
          if (this.touchId !== -1) return;
          const isMove = event.action === MouseAction.Move;
          this.sendPointerMove(event.x, event.y, isMove ? PointerMoveMode.Throttled : PointerMoveMode.Immediate);
          let btn = BTN_LEFT;
          if (event.button === MouseButton.Right) {
            btn = BTN_RIGHT;
          } else if (event.button === MouseButton.Middle) {
            btn = BTN_MIDDLE;
          }
          if (event.action === MouseAction.Press) {
            this.pressedButtons.add(btn);
            try {
              focusControl.requestFocus('hd_root');
            } catch (_e) {
              // ignore
            }
            native.sendInputEvent(HD_IN_POINTER_BUTTON, btn, 1);
          } else if (event.action === MouseAction.Release) {
            this.pressedButtons.delete(btn);
            native.sendInputEvent(HD_IN_POINTER_BUTTON, btn, 0);
          }
        })
        .onHover((hover: boolean) => {
          if (!hover && this.pressedButtons.size === 0 && this.touchId === -1) {
            this.leavePointer();
          }
        })
        .onTouch((event: TouchEvent) => {
          if (event.source === SourceType.Mouse || this.pressedButtons.size > 0) return;
          if (event.type === TouchType.Cancel) {
            if (this.touchId !== -1) native.sendInputEvent(HD_IN_POINTER_BUTTON, BTN_LEFT, 0);
            this.touchId = -1;
            return;
          }
          if (event.type === TouchType.Down && this.touchId === -1 && event.changedTouches.length > 0) {
            const touch = event.changedTouches[0];
            this.touchId = touch.id;
            this.sendPointerMove(touch.x, touch.y, PointerMoveMode.Immediate);
            try {
              focusControl.requestFocus('hd_root');
            } catch (_e) {
              // ignore
            }
            native.sendInputEvent(HD_IN_POINTER_BUTTON, BTN_LEFT, 1);
            return;
          }
          const touch = event.changedTouches.find((point: TouchObject) => point.id === this.touchId);
          if (!touch) return;
          this.sendPointerMove(touch.x, touch.y,
            event.type === TouchType.Move ? PointerMoveMode.Throttled : PointerMoveMode.Immediate);
          if (event.type === TouchType.Up) {
            native.sendInputEvent(HD_IN_POINTER_BUTTON, BTN_LEFT, 0);
            this.touchId = -1;
          }
        })
        .onAxisEvent((event?: AxisEvent) => {
          if (!event) {
            if (this.inputDebug) {
              hilog.info(DOMAIN, 'HarmonyDeck', '[AXIS_DBG] onAxisEvent event=undefined');
            }
            return;
          }
          const vert = event.getVerticalAxisValue();
          const horiz = event.getHorizontalAxisValue();
          if (this.inputDebug) {
            hilog.info(
              DOMAIN,
              'HarmonyDeck',
              '%{public}s',
              `[AXIS_DBG] onAxisEvent action=${Number(event.action)} ` +
                `vert=${Number(vert).toFixed(3)} horiz=${Number(horiz).toFixed(3)} ` +
                `step=${event.scrollStep ?? -1} source=${Number(event.source)} tool=${Number(event.sourceTool)} ` +
                `xy=(${Number(event.x).toFixed(1)},${Number(event.y).toFixed(1)}) ts=${event.timestamp}`
            );
          }
          if (vert === 0 && horiz === 0) return;
          this.sendPointerMove(event.x, event.y, PointerMoveMode.IfChanged);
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
              Text('HarmonyDeck')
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
                Text(`Surf: ${this.stats.lastWidth}x${this.stats.lastHeight} Win: ${this.stats.viewportWidth}x${this.stats.viewportHeight}`)
                  .fontSize(12)
                  .fontColor('#E0E0E0')
              }

              Blank()

              Button(`InputDbg: ${this.inputDebug ? 'ON' : 'OFF'}`)
                .fontSize(11)
                .height(26)
                .backgroundColor(this.inputDebug ? '#226644' : '#334466')
                .focusable(false)
                .onClick(() => {
                  this.inputDebug = !this.inputDebug;
                  native.setInputDebug(this.inputDebug);
                })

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
              this.runDiagnostics();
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
      this.releaseInput();
    })
  }
}
