/** Result of reading the application version from the main process. */
export type VersionResult =
  | { readonly ok: true; readonly version: string }
  | { readonly ok: false; readonly error: string };

/** Result of asking the main process to open the whitelisted repository URL. */
export type OpenExternalResult = { readonly ok: true } | { readonly ok: false; readonly error: string };

/** API exposed on `window.api` by the preload script (contextBridge). */
export interface RendererApi {
  getVersion(): Promise<VersionResult>;
  openExternal(url: string): Promise<OpenExternalResult>;
  minimizeWindow(): void;
  toggleMaximizeWindow(): void;
  closeWindow(): void;
}

export const GITHUB_LINK_LABEL = '打开 GitHub 仓库：indextank/electron-builder-checked';
export const AUTHOR_LABEL = '作者：indextank';
