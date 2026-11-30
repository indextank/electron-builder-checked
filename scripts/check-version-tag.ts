import { execFileSync } from 'node:child_process';
import { readFileSync } from 'node:fs';
import { resolve } from 'node:path';

import { parseVersion } from './lib/version';

function git(args: readonly string[]): string {
  return execFileSync('git', [...args], { encoding: 'utf8' }).trim();
}

const pkg = JSON.parse(readFileSync(resolve(process.cwd(), 'package.json'), 'utf8')) as {
  version?: unknown;
};

if (typeof pkg.version !== 'string') {
  console.error('ERROR package.json 缺少字符串 version 字段');
  process.exit(1);
}

try {
  parseVersion(pkg.version);
} catch (error) {
  console.error(`ERROR ${error instanceof Error ? error.message : String(error)}`);
  process.exit(1);
}

const tag = `v${pkg.version}`;

let tagCommit: string;
try {
  tagCommit = git(['rev-parse', `${tag}^{}`]);
} catch {
  console.error(`ERROR 找不到 tag ${tag}；请先运行发布脚本并推送 tag（package.json version=${pkg.version}）`);
  process.exit(1);
}

const head = git(['rev-parse', 'HEAD']);
if (tagCommit !== head) {
  console.error(`ERROR tag ${tag} 指向 ${tagCommit}，与当前 HEAD ${head} 不一致`);
  process.exit(1);
}

console.log(`OK 版本与 tag 一致：${pkg.version} / ${tag} @ ${head}`);
