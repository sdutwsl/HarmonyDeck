export interface CompositorStats {
  running: boolean;
  frameCount: number;
  lastWidth: number;
  lastHeight: number;
  clientCount: number;
  socketPath: string;
  abstractName: string;
}

export const runProbes: (filesDir: string, libDir: string, which?: number) => string;
export const createRenderer: (surfaceId: string | bigint | number) => void;
export const destroyRenderer: () => void;
export const startCompositor: (filesDir: string, socketName: string, abstractName: string) => number;
export const stopCompositor: () => void;
export const getCompositorStats: () => CompositorStats;
export const sendInputEvent: (type: number, a: number, b: number) => void;
