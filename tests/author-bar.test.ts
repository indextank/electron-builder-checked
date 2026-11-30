import { afterEach, describe, expect, it, vi } from 'vitest';

import { GITHUB_REPOSITORY_URL } from '../shared/channels';
import {
  AUTHOR_LABEL,
  GITHUB_LINK_LABEL,
  type OpenExternalResult,
  type RendererApi,
} from '../shared/contracts';
import { mountAuthorBar } from '../renderer/src/components/author-bar';

type OpenExternal = RendererApi['openExternal'];

const flush = (): Promise<void> => new Promise((resolve) => window.setTimeout(resolve, 0));

function deferred<T>(): {
  promise: Promise<T>;
  resolve: (value: T) => void;
} {
  let resolvePromise: (value: T) => void = () => undefined;
  const promise = new Promise<T>((resolve) => {
    resolvePromise = resolve;
  });
  return { promise, resolve: resolvePromise };
}

afterEach(() => {
  document.body.innerHTML = '';
});

describe('作者栏与 GitHub 图标', () => {
  it('显示作者文本与可访问的 GitHub 按钮', () => {
    const openExternal = vi.fn<OpenExternal>(async () => ({ ok: true }));
    const host = document.createElement('div');
    document.body.append(host);

    mountAuthorBar(host, { openExternal });

    expect(host.textContent).toContain(AUTHOR_LABEL);
    const button = host.querySelector('button.github-button');
    expect(button).not.toBeNull();
    expect(button?.getAttribute('aria-label')).toBe(GITHUB_LINK_LABEL);
  });

  it('点击时通过 preload 请求打开白名单仓库，并在请求期间禁用', async () => {
    const pending = deferred<OpenExternalResult>();
    const openExternal = vi.fn<OpenExternal>(() => pending.promise);
    const scheduled: Array<() => void> = [];
    const host = document.createElement('div');
    document.body.append(host);
    mountAuthorBar(host, { openExternal }, { schedule: (callback) => scheduled.push(callback) });

    const button = host.querySelector<HTMLButtonElement>('button.github-button');
    expect(button).not.toBeNull();
    button?.click();

    expect(openExternal).toHaveBeenCalledWith(GITHUB_REPOSITORY_URL);
    expect(button?.disabled).toBe(true);

    pending.resolve({ ok: true });
    await flush();
    scheduled.forEach((callback) => callback());
    expect(button?.disabled).toBe(false);
  });

  it('键盘 Enter 可以触发打开', () => {
    const openExternal = vi.fn<OpenExternal>(async () => ({ ok: true }));
    const host = document.createElement('div');
    document.body.append(host);
    mountAuthorBar(host, { openExternal }, { schedule: () => undefined });

    const button = host.querySelector<HTMLButtonElement>('button.github-button');
    button?.dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter', bubbles: true }));

    expect(openExternal).toHaveBeenCalledTimes(1);
  });

  it('失败时给出可见提示且不崩溃', async () => {
    const openExternal = vi.fn<OpenExternal>(async () => ({
      ok: false,
      error: '链接不在白名单内',
    }));
    const host = document.createElement('div');
    document.body.append(host);
    mountAuthorBar(host, { openExternal }, { schedule: () => undefined });

    host.querySelector<HTMLButtonElement>('button.github-button')?.click();
    await flush();

    const status = host.querySelector<HTMLElement>('.author-status');
    expect(status?.hidden).toBe(false);
    expect(status?.textContent).toContain('打开浏览器失败');
    expect(status?.textContent).toContain('链接不在白名单内');
  });

  it('openExternal 抛异常同样转为可见错误', async () => {
    const openExternal = vi.fn<OpenExternal>(async () => {
      throw new Error('shell 不可用');
    });
    const host = document.createElement('div');
    document.body.append(host);
    mountAuthorBar(host, { openExternal }, { schedule: () => undefined });

    host.querySelector<HTMLButtonElement>('button.github-button')?.click();
    await flush();

    const status = host.querySelector<HTMLElement>('.author-status');
    expect(status?.hidden).toBe(false);
    expect(status?.textContent).toContain('shell 不可用');
  });
});
