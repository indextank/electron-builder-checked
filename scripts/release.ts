import { execFileSync, execSync } from 'node:child_process';
import { existsSync, readFileSync, writeFileSync } from 'node:fs';
import { resolve } from 'node:path';

import {
  buildChangelogEntry,
  bumpVersion,
  isValidVersion,
  parseVersion,
  resolveBump,
  type BumpLevel,
  type CommitInfo,
} from './lib/version';

const LEVELS: readonly BumpLevel[] = ['patch', 'minor', 'major'];

function git(args: readonly string[]): string {
  return execFileSync('git', [...args], { encoding: 'utf8' }).trim();
}

function packagePath(): string {
  return resolve(process.cwd(), 'package.json');
}

function readPackageVersion(): string {
  const text = readFileSync(packagePath(), 'utf8');
  const parsed = JSON.parse(text) as { version?: unknown };
  if (typeof parsed.version !== 'string') throw new Error('package.json 缺少字符串 version 字段');
  return parsed.version;
}

function lastTag(): string | null {
  try {
    return git(['describe', '--tags', '--abbrev=0']);
  } catch {
    return null;
  }
}

function commitsSince(tag: string | null): CommitInfo[] {
  const range = tag ? `${tag}..HEAD` : 'HEAD';
  const raw = git(['log', range, '--format=%s%x1f%b%x1e']);
  return raw
    .split('\x1e')
    .map((record) => record.trim())
    .filter((record) => record.length > 0)
    .map((record) => {
      const [subject = '', ...bodyParts] = record.split('\x1f');
      return { subject: subject.trim(), body: bodyParts.join('\x1f').trim() };
    });
}

function ensureCleanWorktree(): void {
  const status = git(['status', '--porcelain']);
  if (status) throw new Error('工作区存在未提交的改动，请先提交或还原后再发布');
}

function updatePackageVersion(version: string): void {
  execSync(`npm version ${version} --no-git-tag-version`, {
    stdio: 'inherit',
    env: { ...process.env, npm_config_ignore_scripts: 'true' },
  });
}

function prependChangelog(entry: string): void {
  const path = resolve(process.cwd(), 'CHANGELOG.md');
  const header = '# Changelog\n\n本项目遵循语义化版本；版本号以 package.json 的 version 为唯一来源。\n\n';
  const existing = existsSync(path) ? readFileSync(path, 'utf8') : '';
  const body = existing.startsWith('# Changelog') ? existing.slice(existing.indexOf('\n\n') + 2) : existing;
  writeFileSync(path, `${header}${entry}\n${body}`.replace(/\n{3,}/g, '\n\n'), 'utf8');
}

function main(): void {
  const requested = process.argv[2];
  if (!requested || !LEVELS.includes(requested as BumpLevel)) {
    throw new Error('用法: npm run release:patch|release:minor|release:major');
  }
  ensureCleanWorktree();

  const current = readPackageVersion();
  parseVersion(current);
  const tag = lastTag();
  const commits = commitsSince(tag);
  const level = resolveBump(requested as BumpLevel, commits);
  const next = bumpVersion(current, level);
  if (!isValidVersion(next)) throw new Error(`生成的版本号非法：${next}`);

  const date = new Date().toISOString().slice(0, 10);
  const entry = buildChangelogEntry(next, date, commits);

  updatePackageVersion(next);
  prependChangelog(entry);

  git(['add', 'package.json', 'package-lock.json', 'CHANGELOG.md']);
  git(['commit', '-m', `chore(release): v${next} [skip ci]`]);
  git(['tag', '-a', `v${next}`, '-m', `v${next}`]);

  console.log(`已发布 v${next}（${level}，自 ${tag ?? '仓库起始'} 以来的 ${commits.length} 个提交）`);
  console.log('下一步: git push origin main --follow-tags');
}

main();
