import { execFileSync } from 'node:child_process';
import { existsSync, readFileSync } from 'node:fs';
import { resolve } from 'node:path';

import { extractChangelogSection, parseVersion } from './lib/version';

const pkg = JSON.parse(readFileSync(resolve(process.cwd(), 'package.json'), 'utf8')) as {
  version?: unknown;
};
const version = process.argv[2] ?? (typeof pkg.version === 'string' ? pkg.version : '');
parseVersion(version);

const changelogPath = resolve(process.cwd(), 'CHANGELOG.md');
let notes = '';
if (existsSync(changelogPath)) {
  notes = extractChangelogSection(readFileSync(changelogPath, 'utf8'), version);
}

if (!notes) {
  try {
    const raw = execFileSync('git', ['log', '--format=- %s', '-n', '50'], { encoding: 'utf8' });
    notes = `## [${version}]\n\n${raw.trim()}`;
  } catch {
    notes = `## [${version}]\n\n- 维护性发布`;
  }
}

console.log(notes);
