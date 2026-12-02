export interface CompositorStats {
  running: boolean;
  frameCount: number;
  lastWidth: number;
  lastHeight: number;
  viewportWidth: number;
  viewportHeight: number;
  targetWidth: number;
  targetHeight: number;
  clientCount: number;
  socketPath: string;
  abstractName: string;
}

export const runProbes: (filesDir: string, libDir: string, which?: number) => string;
/** Starts the guest from a launch spec. Returns the PID or a negative NCP error code. */
export const runGlibc: (specPath: string) => number;
/** Starts the in-HAP Venus vtest server NCP child. Returns the PID or a negative NCP error code. */
export const startVirgl: (filesDir: string) => number;
export const virglReady: (filesDir: string) => boolean;
/** Starts the in-process OHAudio playback server listening on <filesDir>/hd-steam/tmp/ohaudio.sock. */
export const startAudio: (filesDir: string) => number;
export const stopAudio: () => void;
export const audioReady: (filesDir: string) => boolean;
export const startExecBroker: (filesDir: string) => number;
export const stopExecBroker: () => void;
export const glibcRunning: (pid: number) => boolean;
export const captureSteamPpm: (filesDir: string) => number;
export const steamDisplayReady: (filesDir: string) => boolean;
export const prepareSteamDisplay: (filesDir: string) => number;
export const runGlibcProbe: (filesDir: string) => number;
export const runFexProbe: (filesDir: string, exePath: string) => number;
export const createRenderer: (surfaceId: string | bigint | number) => void;
export const destroyRenderer: () => void;
export const startCompositor: (filesDir: string, socketName: string, abstractName: string,
  externalFrames?: boolean) => number;
export const stopCompositor: () => void;
export const getCompositorStats: () => CompositorStats;
export const setViewportSize: (pixelW: number, pixelH: number) => void;
export const sendPointerMove: (pxX: number, pxY: number, rawVpX?: number, rawVpY?: number,
  areaVpW?: number, areaVpH?: number) => void;
export const setInputDebug: (enabled: boolean) => void;
export const sendInputEvent: (type: number, a: number, b: number) => void;
