import { common } from '@kit.AbilityKit';
import { fileIo as fs } from '@kit.CoreFileKit';

const GRAPHICS_SETTINGS: string = '/gpu.experimental';

export function hasBundledOpenGL(context: common.Context): Promise<boolean> {
  return context.resourceManager.getRawFileContent('zink-licenses/Mesa.rst').then(() => true).catch(() => false);
}

export function graphicsEnabled(home: string): boolean {
  try {
    const setting = fs.readTextSync(home + GRAPHICS_SETTINGS, { length: 1 });
    return setting === '1' || setting === '2';
  } catch (error) {
    return false;
  }
}

async function replaceFile(path: string, content: ArrayBuffer | string): Promise<void> {
  const temporary = path + '.new';
  try {
    const file = await fs.open(temporary, fs.OpenMode.WRITE_ONLY | fs.OpenMode.CREATE | fs.OpenMode.TRUNC);
    try {
      const length = typeof content === 'string' ? content.length : content.byteLength;
      if (await fs.write(file.fd, content) !== length) {
        throw new Error('Incomplete file write');
      }
    } finally {
      await fs.close(file);
    }
    await fs.rename(temporary, path);
  } finally {
    await fs.unlink(temporary).catch(() => {});
  }
}

export async function saveGraphicsSetting(home: string, enabled: boolean): Promise<void> {
  await replaceFile(home + GRAPHICS_SETTINGS, enabled ? '1\n' : '0\n');
}

async function guestComponentMatches(path: string, bytes: Uint8Array): Promise<boolean> {
  try {
    const file = await fs.open(path, fs.OpenMode.READ_ONLY | fs.OpenMode.NOFOLLOW | fs.OpenMode.NONBLOCK);
    try {
      const info = await fs.stat(file.fd);
      if (!info.isFile() || info.size !== bytes.byteLength) return false;
      const current = new Uint8Array(bytes.byteLength);
      if (await fs.read(file.fd, current.buffer) !== current.byteLength) return false;
      for (let i = 0; i < current.byteLength; i++) {
        if (current[i] !== bytes[i]) return false;
      }
      return true;
    } finally {
      await fs.close(file);
    }
  } catch (error) {
    return false;
  }
}

export function hasWow64(root: string): boolean {
  try {
    return fs.lstatSync(root + '/Windows/SysWOW64/ntdll.dll').isFile() &&
      fs.lstatSync(root + '/Windows/System32/xtajit.dll').isFile();
  } catch (error) {
    return false;
  }
}

export async function installGuestComponent(context: common.Context, directory: string, filename: string,
  destination: string = filename): Promise<void> {
  const bytes = await context.resourceManager.getRawFileContent(filename);
  const path = directory + '/' + destination;
  if (await guestComponentMatches(path, bytes)) return;
  await replaceFile(path, bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength));
}

export async function installGraphicsDrivers(context: common.Context, system32: string, syswow64: string, home: string,
  openGL: boolean): Promise<void> {
  await installGuestComponent(context, system32, 'pntd3d.dll');
  await installGuestComponent(context, system32, 'pntd3d64.dll');
  if (syswow64) await installGuestComponent(context, syswow64, 'pntd3d32.dll', 'pntd3d.dll');
  if (openGL) {
    await installGuestComponent(context, home, 'opengl-arm64.dll');
    await installGuestComponent(context, home, 'opengl-x64.dll');
    if (syswow64) await installGuestComponent(context, home, 'opengl-x86.dll');
  }
}
