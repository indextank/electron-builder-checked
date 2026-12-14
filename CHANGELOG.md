# Changelog

本项目遵循语义化版本；版本号以 package.json 的 version 为唯一来源。

## [1.5.0] - 2026-12-14

### Added

- feat: 新增“由软件自带更新器升级”机制（`mechanism=official-updater`，INI 键 `updaterPath` / `updaterArgs` / `updaterHomeEnv` / `updaterTimeoutSeconds` / `requireNonSystemDrive`）：不下载、不解包，就地运行应用自己的更新器；工作目录固定为现有安装目录，`updaterHomeEnv` 固定到该目录，并从源头拒绝系统盘（C:）上的安装。
- feat: Hermes Desktop 改用该机制（`bin\hermes.exe update`，超时 1 小时）——官方 Windows 产物是 7.9 MB 的引导器（Rust，非 7z/NSIS 归档），没有可解包的安装载荷，此前点“升级”必然停在解包阶段。
- feat: 命令行新增 `MECHANISM` / `UPDATER_EXE` / `UPDATER_EXIT` 输出与列表 `ROWn_MECHANISM` 字段；升级前等待软件关闭的逻辑同样适用于自带更新器。
- feat: `build.ps1` 新增 `EBC_VCVARS` 环境变量与 `D:\Devtools\VS2022` 搜索路径，配合新的 `D:\Devtools\install-vs2022-buildtools.ps1`（VS 2022 Build Tools 一键安装 + 编译自检，装到 D 盘）。

### Fixed

- fix: 自带更新器路径可以是绝对路径或相对安装目录的路径；更新器输出被捕获并写入日志，失败时把退出码与最后几行输出写进错误。

### Other

- tests: 新增自带更新器断言（成功/退出码非 0/更新器缺失/系统盘拒绝/`updaterHomeEnv` 固定到安装目录），计数待首次构建后刷新。
- docs: README 更新 Hermes 升级方式、`official-updater` 机制、VS2022 工具链位置与环境脚本。

## [1.4.0] - 2026-12-11

### Added

- feat: 新增 MoonBeam 内置条目（GitHub `yelle233/MoonBeam` 的 `releases/latest`，下载为官方 `MoonBeam-<版本>-windows-x64.exe`），检测路径覆盖 `%LOCALAPPDATA%\Programs\MoonBeam`、`%USERPROFILE%\Programs\MoonBeam` 与 `D:\Common\MoonBeam`。

### Fixed

- fix: 未改写版本资源的 Electron 程序（exe 仍是 `FileDescription=Electron` / `OriginalFilename=electron.exe`）不再把内置 Electron 版本当作软件版本——MoonBeam 之前显示 35.7.5（Electron 35.7.5），实际产品版本 1.0.7 存在 `resources\app.asar` 的 `package.json` 中；现在这类 exe 会跳过 exe 版本资源，按 product.json → 安装戳记 → `app.asar`/`package.json` 的顺序取产品版本。
- fix: 只剩 exe + `app.asar`、缺少 Chromium 运行时（`resources.pak` / `chrome_*_percent.pak` / `locales`）的“搬家残留目录”不再被当作已安装软件列出（MoonBeam 在 `C:\Users\<用户>\AppData\Local\Programs\MoonBeam` 的残留此前会显示成第二个“未配置升级源”行）；目录扫描与配置路径都会跳过，并在日志中说明“跳过不完整的安装”。

### Other

- tests: 新增 MoonBeam 内置升级源、`app.asar` 版本读取、残留目录过滤（目录扫描 + 配置路径）断言，测试夹具补上 `resources.pak` 以贴近真实安装；软件测试 220 → 229 项，`-Online` 263 → 275 项。
- docs: README 更新内置软件目录、当前版本读取顺序与“不完整安装”过滤说明。

## [1.3.0] - 2026-12-11

### Added

- feat: 软件仍在运行时安装不再直接失败：解包完成后进入“等待关闭”状态并弹出提示，用户关闭软件后自动继续安装（每 0.5 秒检查一次，最多等待 10 分钟）；超时才失败并提示关闭后点“重试”。命令行新增 `--wait-for-close <秒>`。
- feat: 升级失败时默认保留下载完成的安装包，点击“重试”直接复用该文件继续安装、不再重新下载；升级成功后自动删除安装包。命令行新增 `--installer <安装包路径>`，并输出 `REUSED_DOWNLOAD` / `WAITING_FOR_CLOSE` / `INSTALLER_KEPT` / `DOWNLOAD_URL` 字段。

### Fixed

- fix: 覆盖阶段因软件正在运行（或文件被占用）失败时不再连带删除已下载的安装包——原实现无论成功失败都清理临时文件，重试必须重新下载 400 MB 级安装包。
- fix: 下载地址变化或缓存文件已不存在时不会误用旧安装包，会重新下载并删除过期副本；超过 1 天未被复用的残留安装包在启动清理时移除。

### Other

- tests: 新增“运行中等待关闭后自动继续安装”“等待超时保留安装包”“重试复用安装包且成功后删除”断言（软件测试 200 → 220 项，加 `-Online` 共 263 项）。
- docs: README 更新升级流程、等待关闭、安装包保留/重试与成功清理、新增 CLI 选项与输出字段说明。

## [1.2.1] - 2026-12-09

### Fixed

- fix: 升级“版本化布局”的应用（`versions\<版本>\` + `.versioned-layout-complete.json`，如 WorkBuddy 5.12.3）后补写 `activation.record`（`WB-ACTIVATION-1` / `healthy` / 新版本 / 旧版本 / `0`，revision 递增），修复“升级成功但启动时提示 The application cannot start safely. Please repair or reinstall it.”且只能用 `portable-shim-backup` 备份恢复的问题。

### Other

- docs: 说明 WorkBuddy 自带更新器（`https://www.workbuddy.cn/v2/update?platform=workbuddy-win32-x64`，非 electron-updater、无 `app-update.yml`）不受 `portable.ini` 的 `[updates] disableOfficialUpdates` 控制，装到最新版后“重启升级”提示自然消失。

## [1.2.0] - 2026-12-07

### Added

- feat: 官网下载页版本源（ZCode 从 zcode.z.ai 取最新版）与“自动备份老版本”保留策略（最多保留最近 3 份）。
- feat: Inno Setup 6.7.0 数据版本支持（加载器表 v2、13 字节压缩块头、6.7 记录布局）；CodeBuddy CN 5.0.0 安装包 11732 个文件 / 1.04 GB 全量解包并逐文件 SHA-256 校验通过。
- feat: 文件名是 `{code:...}` 脚本常量的条目在升级时按目标目录中同类现有文件还原真实文件名（CodeBuddy CN 主程序、`bin\buddycn*` 等）。
- feat: 内置软件目录新增 Netcatty、Another Redis Desktop Manager、Clash Party、Xiaomi MiMo、ImFile（imfile-desktop）、Koodo Reader 及对应官方升级源。
- feat: 扫描发现的软件按可执行文件名匹配内置目录，沿用其 id、显示名与升级源（名称标注“（扫描发现）”）。
- feat: “自定义检测路径”新增“包含子目录（递归扫描）”选项（仅本次运行有效，最多 6 层 / 40000 个目录），INI `[detect] recursive=1` 等效。
- feat: json-api 版本源支持点号嵌套字段（如 `platforms.win-x64.version`）。

### Fixed

- fix: 装在非内置路径（如 `D:\Common\DevTools`、`D:\Common\MiParty`）的已知软件不再显示“未配置升级源”，并能正常显示最新版本。
- fix: “为所有用户安装”的副本以“（全用户安装）”后缀区分，避免与默认安装的同类行重名。

### Other

- docs: 新增 `AGENTS.md`，把“每次变更按规模提升版本号 + 同步 CHANGELOG/重建 exe + 通过验证门禁”定为强制规则。
- test: 软件检测/升级测试在 GUI 小节开始前清理残留实例，避免单实例互斥导致误报；GUI 日志断言改用 `WM_GETTEXT` 读取跨进程 EDIT 文本。

## [1.1.1] - 2026-12-01

### Fixed

- fix: other software upgrades are not blocked by a running upgrade

## [1.1.0] - 2026-12-01

### Added

- feat: ship portable exe with version badge and GitHub link

## [1.0.4] - 2026-11-30

### Fixed

- fix: release commits trigger the release pipeline

## [1.0.3] - 2026-11-30

- 维护性变更与内部改进

## [1.0.2] - 2026-11-30

### Fixed

- fix: avoid duplicating changelog header on release

## [1.0.1] - 2026-11-30

### Other

- docs: add Electron UI verification screenshot

## [1.0.0] - 2026-11-30

### Added

- Electron + TypeScript 桌面界面（安装包升级 / 软件检测与升级两个标签页）。
- 标题栏显示应用版本（vX.X.X），标题立即渲染、版本位异步填充且失败时隐藏。
- 标签行右侧显示“作者：indextank”与可键盘聚焦的 GitHub 图标。
- 通过 preload 暴露版本读取与白名单 openExternal 接口，主进程校验 URL。
- package.json 单一版本来源，release:patch / release:minor / release:major 发布脚本。
- CHANGELOG 自动生成、git tag、Windows NSIS 安装包与 GitHub Actions 自动发布。
- 版本解析、升级类型判定、CHANGELOG 生成、URL 白名单及界面组件的单元测试。
