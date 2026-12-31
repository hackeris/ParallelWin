export const install: (fd: number, home: string, edition: string, addX86?: boolean, reinstall?: boolean) => string;
export const inspectImage: (fd: number, home: string) => string;
export const root: (home: string) => string;
// The first call starts a native child. Results are pending (-1), software (0),
// Direct3D (1), or Direct3D with a verified Zink context (2).
export const probeGraphics: (home: string) => number;
export const start: (home: string, timezone: string, downloads: string, shared: string, dpi: number, useZink: boolean,
  graphicsMode: number) => string;
export const stop: () => void;
export const poll: () => number;
export const desktopReady: () => boolean;
export const presentFrame: () => boolean;
export const onFrameAvailable: (callback?: () => void) => void;
export const setDesktopVisible: (visible: boolean) => void;
export const setPowerState: (state: number) => boolean;
export const setSurface: (id: string) => void;
export const resizeDesktop: (width: number, height: number) => void;
export const launch: (program: string, argument?: string) => boolean;
export const pointer: (x: number, y: number, buttons: number) => void;
export const text: (value: string) => void;
export const textFocus: () => string;
export const imeEdit: (focus: string, action: string, value: string) => void;
export const requestClipboard: (text?: string, revision?: number) => Promise<string>;
export const clipboardRevision: () => number;
export const key: (value: number, down?: boolean) => void;
export function gamepad(slot: number): boolean;
export function gamepad(slot: number, buttons: number, leftTrigger: number, rightTrigger: number,
  leftX: number, leftY: number, rightX: number, rightY: number): boolean;
export const wheel: (vertical: number, horizontal: number) => void;
