import { afterEach, describe, expect, it, vi } from 'vitest';

import type { RendererApi, VersionResult } from '../shared/contracts';
import { mountTitleBar } from '../renderer/src/components/title-bar';
import { mountVersionSlot } from '../renderer/src/components/version-slot';

type GetVersion = RendererApi['getVersion'];
type Warn = (message: string, error: unknown) => void;

const flush = (): Promise<void> => new Promise((resolve) => window.setTimeout(resolve, 0));

function deferred<T>(): {
  promise: Promise<T>;
  resolve: (value: T) => void;
  reject: (error: unknown) => void;
} {
  let resolvePromise: (value: T) => void = () => undefined;
  let rejectPromise: (error: unknown) => void = () => undefined;
  const promise = new Promise<T>((resolve, reject) => {
    resolvePromise = resolve;
    rejectPromise = reject;
  });
  return { promise, resolve: resolvePromise, reject: rejectPromise };
}

afterEach(() => {
  document.body.innerHTML = '';
});

describe('标题与版本位', () => {
  it('同步渲染标题，版本位初始为空且预留位置（不闪烁）', () => {
    const getVersion = vi.fn<GetVersion>(() => deferred<VersionResult>().promise);
    const host = document.createElement('div');
    document.body.append(host);

    mountTitleBar(host, { getVersion });

    const title = host.querySelector('.app-title');
    const version = host.querySelector<HTMLElement>('.app-version');
    expect(title?.textContent).toBe('electron-builder-checked');
    expect(version).not.toBeNull();
    expect(version?.textContent).toBe('');
    expect(version?.dataset.state).toBe('loading');
    expect(version?.hidden).toBe(false);
  });

  it('读取成功后填入 vX.Y.Z', async () => {
    const pending = deferred<VersionResult>();
    const getVersion = vi.fn<GetVersion>(() => pending.promise);
    const host = document.createElement('div');
    document.body.append(host);

    mountTitleBar(host, { getVersion });
    pending.resolve({ ok: true, version: '1.2.3' });
    await flush();

    const version = host.querySelector<HTMLElement>('.app-version');
    expect(version?.textContent).toBe('v1.2.3');
    expect(version?.dataset.state).toBe('ready');
    expect(version?.hidden).toBe(false);
  });

  it('读取失败时隐藏版本位并在控制台告警，不抛异常', async () => {
    const warn = vi.fn<Warn>();
    const host = document.createElement('div');
    document.body.append(host);
    const getVersion = vi.fn<GetVersion>(() =>
      Promise.resolve({ ok: false, error: 'IPC 不可用' }),
    );

    mountVersionSlot(host, { getVersion }, { warn });
    await flush();

    expect(host.hidden).toBe(true);
    expect(host.textContent).toBe('');
    expect(warn).toHaveBeenCalledWith('无法读取应用版本，版本位已隐藏', 'IPC 不可用');
  });

  it('Promise 异常同样被捕获处理', async () => {
    const warn = vi.fn<Warn>();
    const host = document.createElement('div');
    document.body.append(host);
    const getVersion = vi.fn<GetVersion>(() => Promise.reject(new Error('boom')));

    mountVersionSlot(host, { getVersion }, { warn });
    await flush();

    expect(host.hidden).toBe(true);
    expect(warn).toHaveBeenCalled();
  });
});
