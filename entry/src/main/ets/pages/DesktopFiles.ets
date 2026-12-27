import { common } from '@kit.AbilityKit';
import { preferences } from '@kit.ArkData';
import { fileIo as fs, fileShare, fileUri, picker } from '@kit.CoreFileKit';
import { util } from '@kit.ArkTS';

const SETTINGS: string = 'desktop';
const SHARE_KEY: string = 'sharedFolder';
const OPENGL_MARKER: string = '.hondows-opengl';

export interface ImportedApplication {
  path: string;
  openGL: boolean;
}

export function supportsSharedFolder(): boolean {
  return canIUse('SystemCapability.FileManagement.UserFileService.FolderSelection') &&
    canIUse('SystemCapability.FileManagement.AppFileService.FolderAuthorization');
}

function policy(uri: string): fileShare.PolicyInfo[] {
  return [{ uri: uri, operationMode: fileShare.OperationMode.READ_MODE | fileShare.OperationMode.WRITE_MODE }];
}

export async function sharedUri(context: common.Context): Promise<string> {
  const settings = await preferences.getPreferences(context, SETTINGS);
  return (await settings.get(SHARE_KEY, '')) as string;
}

export async function setSharedFolder(context: common.UIAbilityContext, remove: boolean): Promise<string> {
  let next = '';
  if (!remove) {
    const options = new picker.DocumentSelectOptions();
    options.selectMode = picker.DocumentSelectMode.FOLDER;
    options.maxSelectNumber = 1;
    const picked = await new picker.DocumentViewPicker(context).select(options);
    if (picked.length === 0) {
      return await sharedUri(context);
    }
    const selected = new fileUri.FileUri(picked[0]);
    if (selected.isRemoteUri() || !drivePath(selected.path)) {
      throw new Error('Select a local directory');
    }
    next = picked[0];
  }

  const settings = await preferences.getPreferences(context, SETTINGS);
  const previous = (await settings.get(SHARE_KEY, '')) as string;
  const newGrant = next !== '' && !(await fileShare.checkPersistentPermission(policy(next)))[0];
  if (newGrant) {
    await fileShare.persistPermission(policy(next));
  }
  try {
    await settings.put(SHARE_KEY, next);
    await settings.flush();
  } catch (error) {
    await settings.put(SHARE_KEY, previous).catch(() => {});
    if (newGrant) {
      await fileShare.revokePermission(policy(next)).catch(() => {});
    }
    throw new Error('Unable to save folder permissions');
  }
  if (previous !== '' && previous !== next) {
    await fileShare.revokePermission(policy(previous));
  }
  return next;
}

function drivePath(path: string): string {
  return path.startsWith('/') && path !== '/' && !/[=\r\n\x00]/.test(path) ? path.replace(/\/+$/, '') : '';
}

export function sharedName(uri: string): string {
  return uri ? new fileUri.FileUri(uri).name : '';
}

export async function authorizedFolder(uri: string): Promise<string> {
  if (!uri || !supportsSharedFolder()) {
    return '';
  }
  await fileShare.activatePermission(policy(uri));
  const path = drivePath(new fileUri.FileUri(uri).path);
  return path && (await fs.lstat(path)).isDirectory() ? path : '';
}

export async function appDownload(context: common.UIAbilityContext): Promise<string> {
  const picked = await new picker.DocumentViewPicker(context).save({ pickerMode: picker.DocumentPickerMode.DOWNLOAD });
  if (!picked.length) {
    return '';
  }
  const path = drivePath(new fileUri.FileUri(picked[0]).path);
  return path && (await fs.lstat(path)).isDirectory() ? path : '';
}

function regularName(name: string): boolean {
  return name.length > 0 && !/[<>:"/\\|?*\x00-\x1f]/.test(name) && !/[. ]$/.test(name) &&
    !/^(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(\.|$)/i.test(name);
}

export async function importApplicationFiles(uris: string[], root: string,
  preferOpenGL: boolean): Promise<ImportedApplication | null> {
  const names = uris.map((uri: string) => new fileUri.FileUri(uri).name);
  const lowerNames = names.map((name: string) => name.toLowerCase());
  const executable = names.find((name: string) => name.toLowerCase().endsWith('.exe'));
  if (!executable || names.some((name: string) => !regularName(name)) ||
    new Set<string>(lowerNames).size !== names.length) {
    return null;
  }
  const openGL = preferOpenGL && !lowerNames.includes('opengl32.dll') && !lowerNames.includes(OPENGL_MARKER);

  const folder = 'Hondows-' + util.generateRandomUUID(false);
  const profile = root + '/Users/user';
  if (!(await fs.lstat(profile).catch(() => undefined))) {
    await fs.mkdir(profile, true);
  }
  const destination = profile + '/' + folder;
  await fs.mkdir(destination);
  try {
    for (let i = 0; i < uris.length; i++) {
      const file = await fs.open(uris[i], fs.OpenMode.READ_ONLY);
      try {
        await fs.copyFile(file.fd, destination + '/' + names[i]);
      } finally {
        await fs.close(file);
      }
    }
    if (openGL) {
      const bytes = new util.TextEncoder('utf-8').encodeInto(executable);
      const marker = await fs.open(destination + '/' + OPENGL_MARKER, fs.OpenMode.CREATE | fs.OpenMode.WRITE_ONLY);
      try {
        if (await fs.write(marker.fd, bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength)) !==
          bytes.byteLength) throw new Error('Unable to set OpenGL preference');
      } finally {
        await fs.close(marker);
      }
    }
  } catch (error) {
    await fs.rmdir(destination).catch(() => {});
    throw new Error('Unable to copy the application files');
  }
  return { path: 'C:\\Users\\user\\' + folder + '\\' + executable, openGL: openGL };
}

export async function exchangeFiles(directory: string): Promise<string[]> {
  const entries = await fs.listFile(directory);
  const files: string[] = [];
  for (const name of entries.sort()) {
    if (regularName(name) && (await fs.lstat(directory + '/' + name).catch(() => undefined))?.isFile()) {
      files.push(name);
    }
  }
  return files;
}

export async function importFile(uri: string, directory: string): Promise<string> {
  let name = new fileUri.FileUri(uri).name;
  const token = util.generateRandomUUID(false);
  if (!regularName(name)) {
    name = '文件-' + token;
  }
  const existing = (await fs.listFile(directory)).map((entry: string) => entry.toLowerCase());
  if (existing.includes(name.toLowerCase())) {
    const dot = name.lastIndexOf('.');
    const suffix = ' (' + token.slice(0, 8) + ')';
    name = dot > 0 ? name.slice(0, dot) + suffix + name.slice(dot) : name + suffix;
  }
  const temporary = directory + '/.import-' + token;
  const source = await fs.open(uri, fs.OpenMode.READ_ONLY);
  try {
    await fs.copyFile(source.fd, temporary);
    await fs.rename(temporary, directory + '/' + name);
  } finally {
    await fs.close(source);
    await fs.unlink(temporary).catch(() => {});
  }
  return name;
}

export async function exportFile(context: common.UIAbilityContext, directory: string, name: string): Promise<boolean> {
  const path = directory + '/' + name;
  if (!regularName(name) || !(await fs.lstat(path)).isFile()) {
    throw new Error('Select a regular file');
  }
  const options = new picker.DocumentSaveOptions();
  options.newFileNames = [name];
  const picked = await new picker.DocumentViewPicker(context).save(options);
  if (picked.length === 0) {
    return false;
  }
  const target = await fs.open(picked[0], fs.OpenMode.WRITE_ONLY);
  try {
    const selected = new fileUri.FileUri(picked[0]);
    if (selected.path === path) {
      return true;
    }
    await fs.copyFile(path, target.fd);
  } finally {
    await fs.close(target);
  }
  return true;
}
