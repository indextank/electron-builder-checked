import { describe, expect, it } from 'vitest';

import {
  buildChangelogEntry,
  bumpVersion,
  detectBump,
  extractChangelogSection,
  mergeChangelog,
  parseVersion,
  resolveBump,
  VersionParseError,
} from '../scripts/lib/version';

describe('parseVersion', () => {
  it('解析合法的 x.y.z', () => {
    expect(parseVersion('1.2.3')).toEqual({ major: 1, minor: 2, patch: 3 });
    expect(parseVersion('0.0.0')).toEqual({ major: 0, minor: 0, patch: 0 });
    expect(parseVersion('10.20.30')).toEqual({ major: 10, minor: 20, patch: 30 });
  });

  it.each(['1.2', '1.2.3.4', 'v1.2.3', '1.2.3-beta', ' 1.2.3', '01.2.3', 'a.b.c', ''])(
    '拒绝非法版本 "%s"',
    (value) => {
      expect(() => parseVersion(value)).toThrow(VersionParseError);
    },
  );
});

describe('bumpVersion', () => {
  it('按类型递增并清零低位', () => {
    expect(bumpVersion('1.2.3', 'patch')).toBe('1.2.4');
    expect(bumpVersion('1.2.3', 'minor')).toBe('1.3.0');
    expect(bumpVersion('1.2.3', 'major')).toBe('2.0.0');
  });

  it('对非法起点抛出明确错误', () => {
    expect(() => bumpVersion('v1.2.3', 'patch')).toThrow(/非法版本号/);
  });
});

describe('detectBump / resolveBump', () => {
  it('fix 决定 patch', () => {
    expect(detectBump([{ subject: 'fix: 修复检测失败' }])).toBe('patch');
    expect(detectBump([])).toBe('patch');
  });

  it('feat 决定 minor', () => {
    expect(detectBump([{ subject: 'fix: a' }, { subject: 'feat(ui): 标题显示版本' }])).toBe('minor');
  });

  it('BREAKING CHANGE 或 !: 决定 major', () => {
    expect(detectBump([{ subject: 'feat: x', body: 'BREAKING CHANGE: 接口不兼容' }])).toBe('major');
    expect(detectBump([{ subject: 'refactor!: 重写版本接口' }])).toBe('major');
  });

  it('请求级别与提交历史取较高者', () => {
    expect(resolveBump('patch', [{ subject: 'feat: x' }])).toBe('minor');
    expect(resolveBump('minor', [{ subject: 'feat!: x' }])).toBe('major');
    expect(resolveBump('major', [{ subject: 'fix: x' }])).toBe('major');
    expect(resolveBump('patch', [{ subject: 'chore: x' }])).toBe('patch');
  });
});

describe('buildChangelogEntry', () => {
  const commits = [
    { subject: 'feat(ui): 标题栏显示版本号' },
    { subject: 'fix: 修复版本读取失败时的闪烁' },
    { subject: 'chore: 更新依赖' },
    { subject: 'refactor!: 重写 IPC 契约', body: 'BREAKING CHANGE: 旧接口移除' },
  ];

  it('生成带版本、日期和分组条目的 CHANGELOG 段落', () => {
    const entry = buildChangelogEntry('1.3.0', '2026-01-02', commits);
    expect(entry).toContain('## [1.3.0] - 2026-01-02');
    expect(entry).toContain('### Breaking Changes');
    expect(entry).toContain('### Added');
    expect(entry).toContain('### Fixed');
    expect(entry).toContain('### Other');
    expect(entry).toContain('- feat(ui): 标题栏显示版本号');
    expect(entry).toContain('- refactor!: 重写 IPC 契约');
  });

  it('非法版本或日期抛出明确错误', () => {
    expect(() => buildChangelogEntry('1.2', '2026-01-02', commits)).toThrow(/非法版本号/);
    expect(() => buildChangelogEntry('1.2.3', '2026/01/02', commits)).toThrow(/非法日期/);
  });

  it('mergeChangelog 不会重复文件头/说明', () => {
    const time = '2026-01-02';
    const v100 = buildChangelogEntry('1.0.0', '2026-01-01', [{ subject: 'feat: init' }]);
    const v101 = buildChangelogEntry('1.0.1', time, [{ subject: 'fix: bug' }]);
    const once = mergeChangelog('', v100);
    const twice = mergeChangelog(once, v101);
    expect(twice.match(/# Changelog/g)?.length).toBe(1);
    expect(twice.match(/本项目遵循语义化版本/g)?.length).toBe(1);
    expect(twice).toContain('## [1.0.1]');
    expect(twice).toContain('## [1.0.0]');
  });

  it('可以按版本提取段落', () => {
    const changelog = `${buildChangelogEntry('1.1.0', '2026-01-01', [
      { subject: 'feat: a' },
    ])}\n${buildChangelogEntry('1.2.0', '2026-01-02', [{ subject: 'fix: b' }])}`;
    const section = extractChangelogSection(changelog, '1.2.0');
    expect(section).toContain('## [1.2.0]');
    expect(section).toContain('fix: b');
    expect(section).not.toContain('feat: a');
  });
});
