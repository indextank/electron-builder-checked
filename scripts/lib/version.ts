/** Semantic version helpers shared by the release scripts and unit tests. */

export type BumpLevel = 'patch' | 'minor' | 'major';

export interface ParsedVersion {
  readonly major: number;
  readonly minor: number;
  readonly patch: number;
}

export interface CommitInfo {
  readonly subject: string;
  readonly body?: string;
}

export class VersionParseError extends Error {
  constructor(value: string) {
    super(`非法版本号 "${value}"：只接受严格的 x.y.z 数字格式（不接受 v 前缀、多余段或字母）`);
    this.name = 'VersionParseError';
  }
}

const STRICT_VERSION = /^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$/;

export function parseVersion(value: string): ParsedVersion {
  const match = STRICT_VERSION.exec(value);
  if (!match) throw new VersionParseError(value);
  const major = Number(match[1]);
  const minor = Number(match[2]);
  const patch = Number(match[3]);
  if (!Number.isSafeInteger(major) || !Number.isSafeInteger(minor) || !Number.isSafeInteger(patch)) {
    throw new VersionParseError(value);
  }
  return { major, minor, patch };
}

export function isValidVersion(value: string): boolean {
  return STRICT_VERSION.test(value);
}

export function formatVersion(version: ParsedVersion): string {
  return `${version.major}.${version.minor}.${version.patch}`;
}

export function bumpVersion(version: string, level: BumpLevel): string {
  const parsed = parseVersion(version);
  switch (level) {
    case 'major':
      return formatVersion({ major: parsed.major + 1, minor: 0, patch: 0 });
    case 'minor':
      return formatVersion({ major: parsed.major, minor: parsed.minor + 1, patch: 0 });
    case 'patch':
      return formatVersion({ major: parsed.major, minor: parsed.minor, patch: parsed.patch + 1 });
  }
}

const RANK: Record<BumpLevel, number> = { patch: 0, minor: 1, major: 2 };

export function higherBump(a: BumpLevel, b: BumpLevel): BumpLevel {
  return RANK[a] >= RANK[b] ? a : b;
}

function hasBreakingChange(commit: CommitInfo): boolean {
  const typeBang = /^[a-z]+(?:\([^)]*\))?!:/.test(commit.subject);
  const body = commit.body ?? '';
  return typeBang || /BREAKING[ -]CHANGE:/.test(body);
}

function isFeature(commit: CommitInfo): boolean {
  return /^feat(?:\([^)]*\))?:/.test(commit.subject);
}

/** Decide the bump type from Conventional Commits since the last tag. */
export function detectBump(commits: readonly CommitInfo[]): BumpLevel {
  let level: BumpLevel = 'patch';
  for (const commit of commits) {
    if (hasBreakingChange(commit)) return 'major';
    if (isFeature(commit)) level = 'minor';
  }
  return level;
}

/**
 * A release script may ask for patch/minor/major, but commit history wins when it
 * requires a larger bump (BREAKING CHANGE -> major, feat -> at least minor).
 */
export function resolveBump(requested: BumpLevel, commits: readonly CommitInfo[]): BumpLevel {
  return higherBump(requested, detectBump(commits));
}

function changelogGroup(subject: string): string {
  if (/^feat(?:\([^)]*\))?:/.test(subject)) return 'Added';
  if (/^fix(?:\([^)]*\))?:/.test(subject)) return 'Fixed';
  if (/^perf(?:\([^)]*\))?:/.test(subject)) return 'Performance';
  if (/^(?:refactor|docs|test|build|ci|chore)(?:\([^)]*\))?:/.test(subject)) return 'Other';
  return 'Other';
}

export function buildChangelogEntry(
  version: string,
  date: string,
  commits: readonly CommitInfo[],
): string {
  parseVersion(version);
  if (!/^\d{4}-\d{2}-\d{2}$/.test(date)) throw new Error(`非法日期 "${date}"，需要 YYYY-MM-DD`);

  const groups = new Map<string, string[]>();
  const order = ['Breaking Changes', 'Added', 'Fixed', 'Performance', 'Other'];
  for (const name of order) groups.set(name, []);
  const breaking: string[] = [];

  for (const commit of commits) {
    const subject = commit.subject.trim();
    if (!subject) continue;
    if (hasBreakingChange(commit)) breaking.push(subject);
    const group = changelogGroup(subject);
    groups.get(group)?.push(subject);
  }

  const lines: string[] = [`## [${version}] - ${date}`, ''];
  const breakingItems = [...breaking, ...(groups.get('Breaking Changes') ?? [])];
  const sections: Array<[string, readonly string[]]> = [
    ['Breaking Changes', breakingItems],
    ['Added', groups.get('Added') ?? []],
    ['Fixed', groups.get('Fixed') ?? []],
    ['Performance', groups.get('Performance') ?? []],
    ['Other', groups.get('Other') ?? []],
  ];
  let wrote = false;
  for (const [title, items] of sections) {
    if (items.length === 0) continue;
    wrote = true;
    lines.push(`### ${title}`, '');
    for (const item of items) lines.push(`- ${item}`);
    lines.push('');
  }
  if (!wrote) lines.push('- 维护性变更与内部改进', '');
  return lines.join('\n');
}

/** Extract the section for one version from CHANGELOG.md (used for release notes). */
export function extractChangelogSection(changelog: string, version: string): string {
  const heading = `## [${version}]`;
  const start = changelog.indexOf(heading);
  if (start < 0) return '';
  const rest = changelog.slice(start);
  const next = rest.indexOf('\n## [', 1);
  const section = next >= 0 ? rest.slice(0, next) : rest;
  return section.trim();
}

const CHANGELOG_HEADER =
  '# Changelog\n\n本项目遵循语义化版本；版本号以 package.json 的 version 为唯一来源。\n\n';

/** Prepend a generated section without duplicating the file header/description. */
export function mergeChangelog(existing: string, entry: string): string {
  const start = existing.indexOf('## [');
  const body = start >= 0 ? existing.slice(start).trimEnd() : '';
  const merged = `${CHANGELOG_HEADER}${entry.trim()}\n${body ? `\n${body}\n` : ''}`;
  return `${merged.replace(/\n{3,}/g, '\n\n').trimEnd()}\n`;
}