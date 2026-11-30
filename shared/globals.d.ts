import type { RendererApi } from './contracts';

declare global {
  interface Window {
    readonly api: RendererApi;
  }

  /** Compile-time version injected by Vite/esbuild `define` as a fallback. */
  const __APP_VERSION__: string;
}

export {};
