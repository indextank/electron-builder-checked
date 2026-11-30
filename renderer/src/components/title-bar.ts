import type { RendererApi } from '../../../shared/contracts';
import { mountVersionSlot } from './version-slot';

/**
 * Builds the left side of the custom title bar: the application title followed
 * immediately by the version slot. The title is rendered synchronously; the
 * version slot starts empty so nothing flashes or shifts.
 */
export function mountTitleBar(host: HTMLElement, api: Pick<RendererApi, 'getVersion'>): void {
  host.textContent = '';

  const title = document.createElement('span');
  title.className = 'app-title';
  title.textContent = 'electron-builder-checked';

  const version = document.createElement('span');
  version.className = 'app-version';

  host.append(title, version);
  mountVersionSlot(version, api);
}
