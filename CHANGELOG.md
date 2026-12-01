# Changelog

本项目遵循语义化版本；版本号以 package.json 的 version 为唯一来源。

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
