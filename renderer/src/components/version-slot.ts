import type { RendererApi } from '../../../shared/contracts';

export type VersionGetter = Pick<RendererApi, 'getVersion'>;

export interface VersionSlotOptions {
  readonly warn?: (message: string, error: unknown) => void;
}

/**
 * Renders into an existing (empty) slot:
 * - during loading: empty, keeps its reserved space via CSS;
 * - success: `vX.Y.Z`;
 * - failure: hidden, warning only in the console (never throws).
 */
export function mountVersionSlot(
  host: HTMLElement,
  api: VersionGetter,
  options: VersionSlotOptions = {},
): void {
  const warn =
    options.warn ??
    ((message: string, error: unknown): void => {
      console.warn(message, error);
    });

  host.textContent = '';
  host.dataset.state = 'loading';
  host.hidden = false;

  void api.getVersion().then(
    (result) => {
      if (host.dataset.state !== 'loading') return;
      if (result.ok) {
        host.textContent = `v${result.version}`;
        host.dataset.state = 'ready';
        host.hidden = false;
        return;
      }
      host.textContent = '';
      host.dataset.state = 'failed';
      host.hidden = true;
      warn('无法读取应用版本，版本位已隐藏', result.error);
    },
    (error: unknown) => {
      if (host.dataset.state !== 'loading') return;
      host.textContent = '';
      host.dataset.state = 'failed';
      host.hidden = true;
      warn('无法读取应用版本，版本位已隐藏', error);
    },
  );
}
