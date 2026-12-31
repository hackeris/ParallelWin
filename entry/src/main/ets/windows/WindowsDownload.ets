import { common } from '@kit.AbilityKit';
import { BusinessError, request } from '@kit.BasicServicesKit';
import { fileIo as fs, hash, statfs } from '@kit.CoreFileKit';

export const WINDOWS_ESD_LABEL: string = 'Windows 11 26H2 · 简体中文 · ARM64';
export const WINDOWS_ESD_BYTES: number = 6661209114;
const FILE_NAME: string = 'Windows11-26H2-26300.10251-arm64-zh-cn.esd';
// PocketNT's Microsoft Media Creation Tool catalog entry serves this ESD over HTTP.
// The pinned size and SHA-256 are checked before handing the file to the installer.
const URL: string = 'http://dl.delivery.mp.microsoft.com/filestreamingservice/files/' +
  '46ffa33a-ee7f-4ca7-83c8-1505e8816c76/' +
  '26300.10251.261209-2346.26h2_ge_release_svc_refresh_CLIENTCONSUMER_RET_A64FRE_zh-cn.esd';
const SHA256: string = 'b67c917daca0104ec1c01e35048f569026539d7f4ed082997d9200b7b055a795';
const TASK_NOT_FOUND: number = 21900006;

export enum ImageDownloadState {
  Idle, Waiting, Downloading, Paused, Interrupted, Checking, Ready, Invalid
}

export class ImageDownloadProgress {
  readonly state: ImageDownloadState;
  readonly bytes: number;

  constructor(state: ImageDownloadState, bytes: number = 0) {
    this.state = state;
    this.bytes = bytes;
  }
}

export class WindowsDownload {
  readonly image: string;
  private readonly context: common.UIAbilityContext;
  private readonly directory: string;
  private readonly partial: string;
  private taskId: string = '';

  constructor(context: common.UIAbilityContext, directory: string) {
    this.context = context;
    this.directory = directory;
    this.image = directory + '/' + FILE_NAME;
    this.partial = this.image + '.part';
  }

  async restore(): Promise<void> {
    const ids = await request.agent.search({ after: 0, action: request.agent.Action.DOWNLOAD,
      mode: request.agent.Mode.BACKGROUND });
    for (const id of ids) {
      const info = await this.taskInfo(id);
      if (info?.description === FILE_NAME) {
        this.taskId = id;
        return;
      }
    }
  }

  async progress(): Promise<ImageDownloadProgress> {
    if (await fs.access(this.image)) return new ImageDownloadProgress(ImageDownloadState.Ready, WINDOWS_ESD_BYTES);
    const state = (await this.taskInfo())?.progress.state;
    const bytes = await this.partialSize();
    if (state === request.agent.State.RUNNING) return new ImageDownloadProgress(ImageDownloadState.Downloading, bytes);
    if (state === request.agent.State.WAITING || state === request.agent.State.RETRYING) {
      return new ImageDownloadProgress(ImageDownloadState.Waiting, bytes);
    }
    if (state === request.agent.State.COMPLETED || bytes === WINDOWS_ESD_BYTES) {
      return new ImageDownloadProgress(ImageDownloadState.Checking, bytes);
    }
    if (state === request.agent.State.PAUSED) return new ImageDownloadProgress(ImageDownloadState.Paused, bytes);
    if (state !== undefined || bytes > 0) return new ImageDownloadProgress(ImageDownloadState.Interrupted, bytes);
    return new ImageDownloadProgress(ImageDownloadState.Idle);
  }

  async start(): Promise<boolean> {
    const progress = await this.progress();
    if (progress.state === ImageDownloadState.Ready || progress.state === ImageDownloadState.Checking ||
      progress.state === ImageDownloadState.Waiting || progress.state === ImageDownloadState.Downloading) return true;
    const info = await this.taskInfo();
    if (await statfs.getFreeSize(this.directory) < WINDOWS_ESD_BYTES - (info ? progress.bytes : 0)) return false;
    if (info) {
      const task = await request.agent.getTask(this.context, this.taskId);
      if (info.progress.state === request.agent.State.PAUSED) await task.resume();
      else await task.start();
      return true;
    }
    await this.unlink(this.partial);
    const task = await request.agent.create(this.context, {
      action: request.agent.Action.DOWNLOAD,
      mode: request.agent.Mode.BACKGROUND,
      title: WINDOWS_ESD_LABEL,
      description: FILE_NAME,
      url: URL,
      saveas: this.partial,
      headers: { 'Accept-Encoding': 'identity' },
      metered: false,
      retry: true
    });
    this.taskId = task.tid;
    await task.start();
    return true;
  }

  async pause(): Promise<void> {
    await (await request.agent.getTask(this.context, this.taskId)).pause();
  }

  async verify(): Promise<ImageDownloadProgress> {
    if (await this.partialSize() !== WINDOWS_ESD_BYTES ||
      (await hash.hash(this.partial, 'sha256')).toLowerCase() !== SHA256) {
      await this.discard();
      return new ImageDownloadProgress(ImageDownloadState.Invalid);
    }
    await fs.rename(this.partial, this.image);
    await this.removeTask();
    return new ImageDownloadProgress(ImageDownloadState.Ready, WINDOWS_ESD_BYTES);
  }

  async discard(): Promise<void> {
    await this.removeTask();
    await this.unlink(this.partial);
    await this.unlink(this.image);
  }

  private async taskInfo(id: string = this.taskId): Promise<request.agent.TaskInfo | undefined> {
    if (!id) return undefined;
    try {
      return await request.agent.show(id);
    } catch (error) {
      if ((error as BusinessError).code !== TASK_NOT_FOUND) throw new Error((error as BusinessError).message);
      return undefined;
    }
  }

  private async removeTask(): Promise<void> {
    if (!this.taskId) return;
    try {
      await request.agent.remove(this.taskId);
    } catch (error) {
      if ((error as BusinessError).code !== TASK_NOT_FOUND) throw new Error((error as BusinessError).message);
    }
    this.taskId = '';
  }

  private async partialSize(): Promise<number> {
    if (!await fs.access(this.partial)) return 0;
    return (await fs.stat(this.partial)).size;
  }

  private async unlink(path: string): Promise<void> {
    if (await fs.access(path)) await fs.unlink(path);
  }
}
