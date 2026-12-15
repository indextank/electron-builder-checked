# AGENTS.md

本文件是本仓库对 AI / 自动化协作者的**强制约定**。任何与下列规则冲突的“图省事做法”都以本文件为准；修改本文件需要人工确认。

## 强制规则 1：每次变更都必须修正版本号（MUST）

`package.json` 的 `version` 是本项目**唯一**版本来源（`package-lock.json` 必须同步，`build.ps1` 会把它写入 exe 版本资源并在不一致时直接构建失败）。

**任何一次提交所包含的改动，都必须在同一次改动内提升版本号。** 级别按“变更内容大小”判定；一次改动命中多档时取最高档，且默认只升一档：

| 级别 | 版本变化 | 判定标准（满足任一即适用） |
| --- | --- | --- |
| PATCH | x.y.Z → x.y.(Z+1) | 仅修复缺陷；界面文案/布局微调；内部重构；测试、构建、CI、文档改动；不改变用户可见功能与配置语义 |
| MINOR | x.y.z → x.(y+1).0 | 新增用户可见功能；新增或调整内置软件目录条目、版本源；新增配置项 / CLI 输出字段 / 界面控件（向后兼容） |
| MAJOR | x.y.z → (x+1).0.0 | 破坏性变更：默认行为改变、配置 INI 语义或 CLI 输出不兼容、移除或重命名既有入口/字段、需要用户手工迁移 |

示例：新增一个内置软件条目或一个界面复选框 → MINOR；只修一个解包/检测 bug → PATCH；改动 `--config` 字段语义或移除 CLI 输出字段 → MAJOR。

**同一次改动必须同时完成以下四件事：**

1. 提升版本：`npm version <x.y.z> --no-git-tag-version`（会同时更新 `package.json` 与 `package-lock.json`；不要让它自动打 tag）。
2. 写 `CHANGELOG.md`：在顶部新增 `## [x.y.z] - YYYY-MM-DD` 段落，按 `### Added` / `### Fixed` / `### Performance` / `### Other` 归类（与 `scripts/lib/version.ts` 的分组一致），条目写清“改了什么、为什么”。
3. 重新构建 `bin\electron-builder-checked.exe`（`build.ps1`），产物 ProductVersion 必须等于新版本。
4. 通过验证门禁（见规则 4）。

**禁止：**

- 有功能或修复改动却不升版本（“下次一起升”）。
- 版本号、`CHANGELOG.md`、exe ProductVersion 三者不一致。
- 只升版本不写 CHANGELOG，或只写 CHANGELOG 不升版本。
- 手工打 `vX.Y.Z` 标签却不同步 `package.json`。

**与发布流程的关系：** `.github/workflows/release.yml` 的 `check-version-tag` 步骤要求 HEAD 存在当前版本的 `vX.Y.Z` 标签。因此推送包含版本提升的提交时，必须同时创建并推送同名标签（`git tag -a vX.Y.Z -m vX.Y.Z`）；`npm run release:*` 仍是完整发布动作（升版本 + 生成 CHANGELOG + 提交 + 打标签），它产出的版本同样要符合上表。

## 强制规则 2：单文件便携与零残留

- 输出只有 `bin\electron-builder-checked.exe` 一个文件；运行期间只允许使用 `%TEMP%\electron-builder-checked-*` 临时目录，正常退出全部清理。
- 不得向 `%LOCALAPPDATA%`、exe 所在目录或仓库写入配置、缓存、忽略状态、许可文本；不得生成 `software.ini`。
- `--config` 严格只读：程序绝不创建或回写配置文件。

## 强制规则 3：测试脚本与断言的约定

- `tests\*.ps1` 必须是 **ASCII-only**（Windows PowerShell 5.1 会按 ANSI 读取无 BOM 文件）；需要中文断言时用 `[char]0xXXXX` 拼接。
- 修改检测 / 升级 / 解包逻辑时，必须在 `tests\run-software-tests.ps1`（或 `tests\run-tests.ps1`）补充对应断言，而不是只靠手工验证。
- 新增内置软件条目时，测试里用“INI 只覆盖 `path1`”的方式验证真实内置升级源，不要复制一份条目定义。

## 强制规则 4：完成前的验证门禁

下列命令全部通过才能声称完成（按改动范围裁剪，但不得省略）：

```powershell
npm run typecheck
npm test
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File .\tests\run-software-tests.ps1          # 离线，当前 374 项
powershell -NoProfile -ExecutionPolicy Bypass -File .\tests\run-software-tests.ps1 -Online   # 改动涉及在线版本源时
powershell -NoProfile -ExecutionPolicy Bypass -File .\tests\run-tests.ps1                   # 改动涉及安装包解析时
```

- 涉及 Inno Setup 解析时，额外用 `-InnoInstaller <安装包>` / `-ModernInnoInstaller <安装包>` 跑 `-Full`。
- 测试失败时不得用“环境问题”搪塞：先定位是产品缺陷、测试自身缺陷还是宿主机差异，并把结论写进提交说明。

## 其它既有约定（保持现状）

- 版本徽标与标题栏版本号来自 exe 版本资源；界面不提供许可弹框，许可证随 `res\License-*.txt` 与内嵌资源分发。
- 内置软件目录（检测路径、显示名、版本源、下载地址）全部编译进 exe，不读取默认配置文件。
- 忽略状态仅本次运行有效；关闭程序即清空。
- 仓库只提交源码、资源、测试与文档；`/bin/`、`/build/`、`/tests/work*/` 等生成物不入库。
