import { GITHUB_REPOSITORY_URL } from '../../../shared/channels';
import {
  AUTHOR_LABEL,
  GITHUB_LINK_LABEL,
  type OpenExternalResult,
  type RendererApi,
} from '../../../shared/contracts';

export type ExternalOpener = Pick<RendererApi, 'openExternal'>;

const GITHUB_ICON = `
<svg viewBox="0 0 16 16" width="16" height="16" aria-hidden="true" focusable="false">
  <path fill="currentColor" d="M8 0C3.58 0 0 3.58 0 8c0 3.54 2.29 6.53 5.47 7.59.4.07.55-.17.55-.38
  0-.19-.01-.82-.01-1.49-2.01.37-2.53-.49-2.69-.94-.09-.23-.48-.94-.82-1.13-.28-.15-.68-.52-.01-.53.63-.01
  1.08.58 1.23.82.72 1.21 1.87.87 2.33.66.07-.52.28-.87.51-1.07-1.78-.2-3.64-.89-3.64-3.95
  0-.87.31-1.59.82-2.15-.08-.2-.36-1.02.08-2.12 0 0 .67-.21 2.2.82a7.5 7.5 0 0 1 2-.27c.68 0 1.36.09
  2 .27 1.53-1.04 2.2-.82 2.2-.82.44 1.1.16 1.92.08 2.12.51.56.82 1.27.82 2.15 0 3.07-1.87 3.75-3.65
  3.95.29.25.54.73.54 1.48 0 1.07-.01 1.93-.01 2.2 0 .21.15.46.55.38A8.013 8.013 0 0 0 16 8c0-4.42-3.58-8-8-8Z"/>
</svg>`;

export interface AuthorBarOptions {
  readonly schedule?: (callback: () => void, delayMs: number) => void;
}

/**
 * Renders `作者：indextank` plus a keyboard-focusable GitHub button. The button
 * asks the main process to open the whitelisted URL, is disabled while a request
 * is in flight and shows a visible message when the request fails.
 */
export function mountAuthorBar(
  host: HTMLElement,
  api: ExternalOpener,
  options: AuthorBarOptions = {},
): void {
  const schedule =
    options.schedule ??
    ((callback: () => void, delayMs: number): void => {
      window.setTimeout(callback, delayMs);
    });

  host.textContent = '';

  const author = document.createElement('span');
  author.className = 'author-name';
  author.textContent = AUTHOR_LABEL;

  const button = document.createElement('button');
  button.type = 'button';
  button.className = 'github-button';
  button.setAttribute('aria-label', GITHUB_LINK_LABEL);
  button.title = GITHUB_LINK_LABEL;
  button.innerHTML = GITHUB_ICON;

  const status = document.createElement('span');
  status.className = 'author-status';
  status.setAttribute('role', 'status');
  status.hidden = true;

  let busy = false;

  const showError = (message: string): void => {
    status.textContent = message;
    status.dataset.state = 'error';
    status.hidden = false;
  };

  const activate = async (): Promise<void> => {
    if (busy) return;
    busy = true;
    button.disabled = true;
    status.hidden = true;
    status.textContent = '';

    let result: OpenExternalResult;
    try {
      result = await api.openExternal(GITHUB_REPOSITORY_URL);
    } catch (error) {
      result = { ok: false, error: error instanceof Error ? error.message : String(error) };
    }

    if (result.ok) {
      status.textContent = '已在浏览器中打开 GitHub 仓库';
      status.dataset.state = 'success';
      status.hidden = false;
    } else {
      showError(`打开浏览器失败：${result.error}`);
    }

    schedule(() => {
      busy = false;
      button.disabled = false;
    }, 800);
  };

  button.addEventListener('click', () => {
    void activate();
  });
  button.addEventListener('keydown', (event: KeyboardEvent) => {
    if (event.key !== 'Enter' && event.key !== ' ') return;
    event.preventDefault();
    void activate();
  });

  host.append(author, button, status);
}
