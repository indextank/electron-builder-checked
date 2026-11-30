import { app, BrowserWindow, ipcMain, shell } from 'electron';
import path from 'node:path';

import { GITHUB_REPOSITORY_URL, IPC } from '../shared/channels';
import type { OpenExternalResult, VersionResult } from '../shared/contracts';
import { isAllowedExternalUrl } from '../shared/url';

const SEMVER = /^\d+\.\d+\.\d+$/;

function isValidVersion(value: unknown): value is string {
  return typeof value === 'string' && SEMVER.test(value);
}

/**
 * app.getVersion() is authoritative. The compile-time `__APP_VERSION__` value
 * injected by esbuild is only a fallback, never the primary source.
 */
function resolveVersion(): VersionResult {
  try {
    const version = app.getVersion();
    if (isValidVersion(version)) return { ok: true, version };
    if (isValidVersion(__APP_VERSION__)) return { ok: true, version: __APP_VERSION__ };
    return { ok: false, error: `应用版本号格式无效：${String(version)}` };
  } catch (error) {
    if (isValidVersion(__APP_VERSION__)) return { ok: true, version: __APP_VERSION__ };
    return { ok: false, error: error instanceof Error ? error.message : String(error) };
  }
}

let mainWindow: BrowserWindow | null = null;

function createWindow(): void {
  mainWindow = new BrowserWindow({
    width: 1000,
    height: 700,
    minWidth: 820,
    minHeight: 560,
    frame: false,
    show: false,
    backgroundColor: '#f3f3f3',
    title: 'electron-builder-checked',
    webPreferences: {
      preload: path.join(__dirname, 'preload.js'),
      contextIsolation: true,
      nodeIntegration: false,
      sandbox: false,
    },
  });

  mainWindow.loadFile(path.join(__dirname, '../dist/renderer/index.html'));
  mainWindow.once('ready-to-show', () => mainWindow?.show());
  mainWindow.on('closed', () => {
    mainWindow = null;
  });
}

function registerIpc(): void {
  ipcMain.handle(IPC.getVersion, (): VersionResult => resolveVersion());

  ipcMain.handle(IPC.openExternal, async (_event, url: unknown): Promise<OpenExternalResult> => {
    if (!isAllowedExternalUrl(url)) {
      return { ok: false, error: '该链接不在允许打开的范围内' };
    }
    try {
      await shell.openExternal(url);
      return { ok: true };
    } catch (error) {
      return { ok: false, error: error instanceof Error ? error.message : String(error) };
    }
  });

  ipcMain.on(IPC.windowMinimize, () => mainWindow?.minimize());
  ipcMain.on(IPC.windowToggleMaximize, () => {
    if (!mainWindow) return;
    if (mainWindow.isMaximized()) mainWindow.unmaximize();
    else mainWindow.maximize();
  });
  ipcMain.on(IPC.windowClose, () => mainWindow?.close());
}

app.whenReady().then(() => {
  registerIpc();
  createWindow();
  app.on('activate', () => {
    if (BrowserWindow.getAllWindows().length === 0) createWindow();
  });
});

app.on('window-all-closed', () => {
  if (process.platform !== 'darwin') app.quit();
});

// Keep the whitelisted URL referenced from the main process bundle as well, so a
// future change cannot silently drop it from the shipped artifact.
void GITHUB_REPOSITORY_URL;
