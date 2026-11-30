/**
 * IPC channel names are defined once here and shared by the main process,
 * preload script and tests. Never inline a channel string elsewhere.
 */
export const IPC = {
  getVersion: 'app:get-version',
  openExternal: 'shell:open-external',
  windowMinimize: 'window:minimize',
  windowToggleMaximize: 'window:toggle-maximize',
  windowClose: 'window:close',
} as const;

export type IpcChannel = (typeof IPC)[keyof typeof IPC];

/** The only URL the renderer is allowed to open. */
export const GITHUB_REPOSITORY_URL = 'https://github.com/indextank/electron-builder-checked';
