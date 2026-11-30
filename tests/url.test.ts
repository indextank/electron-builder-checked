import { describe, expect, it } from 'vitest';

import { GITHUB_REPOSITORY_URL } from '../shared/channels';
import { isAllowedExternalUrl } from '../shared/url';

describe('isAllowedExternalUrl', () => {
  it('只允许项目仓库地址', () => {
    expect(isAllowedExternalUrl(GITHUB_REPOSITORY_URL)).toBe(true);
  });

  it.each([
    `${GITHUB_REPOSITORY_URL}/`,
    'https://github.com/indextank/other-repo',
    'http://github.com/indextank/electron-builder-checked',
    'https://github.com/indextank/electron-builder-checked/issues',
    'javascript:alert(1)',
    'file:///C:/Windows/System32/calc.exe',
    '',
    123,
    null,
    { url: GITHUB_REPOSITORY_URL },
  ])('拒绝非白名单输入 %s', (value) => {
    expect(isAllowedExternalUrl(value)).toBe(false);
  });
});
