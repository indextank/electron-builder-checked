import { contextBridge, ipcRenderer } from 'electron';

import { IPC } from '../shared/channels';
import type { OpenExternalResult, RendererApi, VersionResult } from '../shared/contracts';

const api: RendererApi = {
  getVersion: () => ipcRenderer.invoke(IPC.getVersion) as Promise<VersionResult>,
  openExternal: (url: string) =>
    ipcRenderer.invoke(IPC.openExternal, url) as Promise<OpenExternalResult>,
  minimizeWindow: () => ipcRenderer.send(IPC.windowMinimize),
  toggleMaximizeWindow: () => ipcRenderer.send(IPC.windowToggleMaximize),
  closeWindow: () => ipcRenderer.send(IPC.windowClose),
};

contextBridge.exposeInMainWorld('api', api);
