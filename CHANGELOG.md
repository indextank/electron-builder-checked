# Changelog

本项目遵循语义化版本；版本号以 package.json 的 version 为唯一来源。

## [1.11.0] - 2026-12-26

### Added

- feat: 新增内置软件条目 `chatgpt`（ChatGPT / OpenAI.Codex Windows 桌面版）。除常见安装位置外，识别本机便携布局 `D:\Common\CodeTools\ChatGPT-Portable\app\ChatGPT.exe`；当前版本读取 `resources\owl-app.ini` 的 `[Owl] AppVersion`（本机实测 `26.1218.51550`），不使用可能仍是 Electron 基线的 `package.json` 版本。
- feat: 新增版本来源 `versionSource=windows-store-msix`（配置字段 `versionUrl`、`releaseFeedUrl`、`architecture`；CLI 输出 `ROWn_SOURCE=windows-store-msix`）。它读取官方 `windows-store-update.json` 的 `releaseVersion`/`buildVersion`，并用 `windows-release.json` 的 `packageVersion` 交叉核对，再从 `packages[]` 按 `architecture`（默认 `x64`）取官方 MSIX `downloadUrl`。最新版本以 `releaseVersion` 为准（本机当前 `26.1218.51550`，MSIX 包构建号 `26.1218.6710.0` 更高但不是新版本，因此正确判定“已是最新”）；清单失败、构建号不一致或缺少架构包时最新版本保持“未知”、下载地址为空并报告原因。
- feat: 内置 7z.dll 增加 ZIP/MSIX 处理器（`CLSID_CFormatZip`，`--cli inspect` 显示 `HANDLER=ZIP/MSIX`、`KIND=ZIP/MSIX archive (extractable)`）。官方 MSIX 是 ZIP 容器，原实现只尝试 7z / NSIS 处理器会报“无法作为 7z / NSIS 归档打开”；现在可直接解包并保留既有 7z / NSIS 行为。软件升级对 MSIX 自动定位解包结果内的 `app\ChatGPT.exe` 作为载荷根，只把 `app\` 下的程序本体覆盖到便携目录的 `app\`，不复制顶层 `AppxManifest.xml`/`AppxSignature.p7x`/`AppxBlockMap.xml`/`[Content_Types].xml` 等元数据，不产生 `app\app\` 嵌套，并保留便携层的 `version.dll`、`portable.ini`、`portable-launch.exe` 与用户数据。
- 验证：本机真实官方 `ChatGPT-x64-26.1218.6710.0.msix`（855,231,348 字节）用内置引擎完整解包成功（约 40 秒，3530 个条目；`app\` 载荷 3404 个文件、1,938,567,887 字节，`owl-app.ini` 的 `AppVersion` 仍为 `26.1218.51550`，`AppxManifest.xml` 的 Identity 为 `OpenAI.Codex` / x64 / `26.1218.6710.0`）。对真实便携路径的在线检测：当前 `26.1218.51550`、最新 `26.1218.51550`、`SOURCE=windows-store-msix`、`STATUS=up-to-date`、下载地址 `https://persistent.oaistatic.com/codex-app-prod/releases/26.1218.6710.0/ChatGPT-x64.msix`。未覆盖本机现有便携目录。

### Other

- tests: `tests\run-software-tests.ps1` 新增 ChatGPT 内置目录（INI 只覆盖 `path1`）、`owl-app.ini` 版本读取、两份官方式清单 fixture、x64/arm64 包选择、同 `releaseVersion` 不误报升级、缺少 x64 包与构建号不一致保护，以及合成 MSIX 升级（顶层包元数据不落入 `app\`、不嵌套 `app\app\`、程序与 `owl-app.ini` 被替换、用户数据/现有 `version.dll`/`portable.ini`/外层启动器保留、升级后版本刷新且再次检测为已是最新）。`-Online` 额外校验 ChatGPT 官方清单最新版本、官方 x64 MSIX 地址可达且动作与展示版本一致。本机离线 444 项、`-Online` 500 项全部通过；`tests\run-tests.ps1` 的 27 项基础检查通过。
- docs: README 补充 `windows-store-msix` 配置语义、ChatGPT 内置条目、便携布局/版本语义/MSIX 升级流程与只读配置示例，并更新测试计数。

## [1.10.0] - 2026-12-21

### Added

- feat: 新增内置 OpenBitFun 条目（`openbitfun`，安装程序 `openbitfun-desktop.exe`，默认安装目录与 `D:\Common\CodeTools\OpenBitFun` 便携目录均可识别，不强制 Electron 特征）。当前版本读取安装目录 `openbitfun-package.json` 的 `version`（如 `2.0.0-preview`）；在线来源使用官方 `https://github.com/openBitFun/OpenBitFun/releases/latest`，tag 前缀 `v`，资源模板 `OpenBitFun-Desktop-{version}-windows-x64.exe`（官方 Inno Setup 6.7.0 安装包）。实测官方最新版 2.0.0-preview 在线下载、Inno 解包（171 个文件、287.9 MB，逐文件校验通过）、覆盖以 1.0.0 模拟的便携副本后刷新为 2.0.0-preview，`portable-launch.exe` 与 `portable.ini` 保留。
- feat: GitHub `releases/latest` 的 tag 版本解析支持 semver 预发布后缀（如 `v2.0.0-preview` → `2.0.0-preview`），不再对这类官方预发布 tag 报“无法解析版本号”。

### Other

- tests: `tests\run-tests.ps1` 新增 `-OpenBitFunInstaller`（默认 `E:\Downloads\OpenBitFun-Desktop-2.0.0-preview-windows-x64.exe`，缺失时跳过）：7 项 Inno 6.7 非 Electron 安装包检测（退出码、处理器、可解包、`ELECTRON=0`、数据版本、应用名与版本），`-Full` 时追加 8 项完整解包断言（退出码、数据版本、校验和、关键文件、载荷条目数 171、无字面 `{code$` 文件名）。五个安装包（DeepSeek Harness、Cursor、CodeBuddy CN 5.1.0、Zed 1.33.0、OpenBitFun 2.0.0-preview）均存在并加 `-Full` 时本机共 68 项通过。`tests\run-software-tests.ps1` 追加 OpenBitFun 默认便携目录条件断言（3 项）、内置条目与版本读取离线断言（6 项）、GitHub 预发布 tag 与在线版本源断言（5 项）；本机离线 411 项 / `-Online` 462 项通过。
- docs: README 补充 OpenBitFun 的检测、升级源、测试计数，以及其 `portable-launch.exe` + 目录联接 + `OPENBITFUN_USER_ROOT` / `OPENBITFUN_HOME` 便携示例；说明其内置 Windows 自更新会整目录替换安装位置，需关闭 `app.auto_update` 后由本工具升级。

## [1.9.0] - 2026-12-21

### Added

- feat: 支持 Inno Setup 6.4.2 / 6.4.3 数据版本：解析 6.4.2 新增的 `CloseApplicationsFilterExcludes` 头部字符串，以及 6.4.3 将位置记录 flags 缩减为 5 个布尔值并移除 `Sign` 字节后的布局。Zed 1.33.0 官方安装包（Inno Setup 6.4.3，LZMA，9 个文件 / 279.0 MB 载荷）现可被检测、完整解包并应用到便携目录；实测逐文件校验通过，`--cli apply`、软件升级与重试复用安装包均成功。
- feat: 内置 Zed 条目在原有默认安装位置之外补充便携路径 `D:\Common\CodeTools\Zed\Zed.exe`，并更正安装包说明为 Inno Setup。在线来源沿用 GitHub `zed-industries/zed` 的 `releases/latest`（tag 前缀 `v`，资源模板 `Zed-x86_64.exe`）并实测识别 1.33.0；应用升级后保留 `version.dll`、`portable-launch.exe`、`portable.ini`，并按既有规则创建指向 `portable-launch.exe` 的桌面快捷方式。

### Other

- tests: `tests\run-tests.ps1` 新增 `-ZedInstaller` 参数（默认 `E:\Downloads\Zed-x86_64.exe`，文件不存在时跳过）：追加 2 项 Inno 6.4.3 检测，以及 `-Full` 时 5 项解包断言（数据版本、退出码、逐文件校验、关键载荷文件、全部载荷条目已提取且无字面 `{code$` 文件名）。`tests\run-software-tests.ps1` 为便携目录的 Zed 默认检测追加 3 项条件断言。四个测试安装包（DeepSeek Harness、Cursor、CodeBuddy CN、Zed）均存在并加 `-Full` 时 `run-tests.ps1` 共 53 项通过；`run-software-tests.ps1` 离线 402 项 / `-Online` 448 项通过。
- docs: README 补充 Inno 6.4.2 / 6.4.3 的字段差异、Zed 便携安装与用户数据重定向（`version.dll` 目录联接 + `portable-launch.exe`）说明，并更新测试计数与安装包参数。

## [1.8.3] - 2026-12-21

### Fixed

- fix: 修复 Inno Setup 6.7.0 安装包含条件重复 `[Files]` 条目时，解包报“文件数据偏移无效或发生重叠”并导致 CodeBuddy CN 升级失败的问题。CodeBuddy CN 5.1.0 的 `bin\buddycn.cmd` 与 `bin\buddycn` 各有两个分别以 `UsesIdentityExeName` / `UsesDisplayNameExeName` 为条件的变体；首个变体之后仍夹着被跳过变体的压缩数据，而 `ChunkSink::Write` 在等待下一个有效条目时会把本次写入的剩余字节整体当作末尾无用数据跳过，导致读取位置越过下一个条目的偏移。现在等待期间只按跳过的长度消耗字节，仅在没有后续条目时丢弃剩余字节；两个变体仍保留首个（与现有安装目录一致的 Identity 命名）。实测 CodeBuddy CN 5.1.0 的 12,081 个文件 / 1.04 GB 完整解包并逐文件校验通过，旧版 5.0.0 便携目录升级后保留 `CodeBuddy CN.exe` 与便携文件并更新为 5.1.0。

### Other

- tests: `tests\run-tests.ps1` 更新默认现代 Inno 安装包为 CodeBuddy CN 5.1.0，并在 `-Full` 解包检查中新增 4 个断言：条件变体仍以字面脚本名解包、cmd / cli 保留 Identity 命名变体、实际文件数与安装包清单一致。`run-tests.ps1 -Full` 29 项通过（含 6.7.0 完整解包），`run-software-tests.ps1` 离线 401 项通过。
- docs: README 补充 Inno 6.7 条件重复条目的解包与命名保留行为，更新 CodeBuddy CN 5.1.0 实测说明与测试计数。

## [1.8.2] - 2026-12-18

### Fixed

- fix: 软件检测与升级支持 OpenCode Desktop 2.6+ 的 Rune 自解压安装包（PE 内嵌 zstd 压缩的 tar 载荷，尾部附带安装器元数据，7z.dll 无法直接打开）。当 7z.dll 解包失败且输出目录为空时，使用会话临时目录释放的内置 `7za.exe` 先提取内嵌 tar 再解包到目标目录（外层因尾部元数据返回退出码 2 时以提取出有效 tar 为准），临时目录随会话清理；解决 OpenCode 升级报“解包失败，便携目录未改动：无法作为 7z / NSIS 归档打开”的问题。
- fix: OpenCode Desktop 内置条目兼容新旧布局：检测路径新增 `opencode-desktop.exe` 并保留旧版 `OpenCode.exe` 路径，不再强制要求 Electron 特征；同一安装目录同时存在新旧可执行文件时只列一行且优先使用新启动器；当前版本优先读取 Rune 布局的 `opencode-cli.version`（缺失时读 `opencode-desktop.dll` 版本资源），避免被旧 Electron 文件或启动器自带的 stub 版本误导。

### Other

- tests: 新增合成 Rune 自解压安装包（zstd + tar + 尾部元数据）的离线升级与检测断言：升级成功、版本刷新为 2.6.3、新的启动器/DLL/版本文件/子目录载荷被复制、旧便携文件与 `data\` 保留、临时目录清理、新旧可执行文件去重偏好；软件测试 381 → 401 项（离线）/ 427 → 447 项（`-Online`）。
- docs: README 补充 Rune 自解压安装包解包流程与 OpenCode 新旧布局检测/版本读取说明。

## [1.8.1] - 2026-12-18

### Fixed

- fix: 系统代理改为每次请求从当前用户 Windows Internet Settings 实时解析（PAC 脚本 → 启用时的 WPAD 自动检测 → 静态代理 → 机器级 WinHTTP 代理，静态代理支持 `host:port` 与 `http=...;https=...;socks=...` 键值格式并保留 `ProxyOverride` 绕过列表），不再依赖 WinHTTP `AUTOMATIC_PROXY` 缓存；修复代理客户端更换监听端口或更新系统代理设置后，检测与升级仍访问旧端口导致 `12029 无法连接到服务器` 的问题。
- fix: HTTP 下载遇到临时性传输错误（超时、连接失败/重置、DNS 异常、下载中断）或可重试状态码（408/429/5xx）时自动退避重试，最多 3 次并继续响应取消；解决升级下载偶发 `12029` 时直接失败、只能手工重试的问题。

### Other

- tests: 新增离线断言：临时将当前用户系统代理指向本地模拟代理并验证 `--proxy system` 的版本查询确实经过该代理（结束后恢复注册表原值）；用本地偶发 503 服务器验证升级下载自动重试并成功应用；软件测试 374 → 381 项（离线）/ 420 → 427 项（`-Online`）。
- docs: README 补充系统代理实时解析与升级下载临时故障重试说明。
## [1.8.0] - 2026-12-15

### Added

- feat: 升级成功后，如果便携目录中存在 `portable-launch.exe`，且桌面（当前用户桌面与公共桌面）没有该软件的快捷方式（按快捷方式名称或快捷方式目标位于安装目录内判断），自动创建指向 `portable-launch.exe` 的桌面快捷方式（工作目录为便携目录、图标取自启动器）；已有快捷方式时不重复创建，创建失败只记录警告、不影响升级成功。适用于 WorkBuddy 这类不能加载 `version.dll`、只能经启动器重定向数据目录的应用，避免升级后仍从旧快捷方式直接启动主程序导致数据写回系统盘或绕过便携配置。桌面目录可用 `ELECTRON_BUILDER_CHECKED_DESKTOP_DIR` 环境变量覆盖（测试用）。

### Fixed

- fix: 文件级复制升级的保留列表新增 `portable-launch.exe`，避免安装包载荷中的同名文件覆盖便携启动器；该文件与 `version.dll`、`portable.ini`、`data\`、`portable-shim-backup\` 一样始终保留。

### Other

- tests: 新增 `portable-launch.exe` 保留与桌面快捷方式断言：无启动器的应用不创建快捷方式且载荷中的 `portable-launch.exe` 不会被复制、有启动器时创建指向 `portable-launch.exe` 的快捷方式（目标/工作目录/图标）并记录日志、同名已有快捷方式不覆盖、目标位于安装目录内的已有快捷方式抑制创建、桌面目录不可用时升级仍成功、自带更新器路径同样创建快捷方式；软件测试 358 → 374 项（离线）/ 404 → 420 项（`-Online`）。
- docs: README 补充保留列表中的 `portable-launch.exe` 与桌面快捷方式行为说明；AGENTS.md 同步软件测试离线计数。
## [1.7.0] - 2026-12-15

### Added

- feat: 代理设置新增可选用户名/密码认证：HTTP 代理使用 Basic 认证（预置 `Proxy-Authorization` 并对 CONNECT 挑战通过 `WinHttpSetCredentials` 重试一次），SOCKS5 桥接支持 RFC 1929 用户名/密码子协商；用户名与密码须同时填写或同时留空，日志与 `PROXY_SERVER` 不输出凭据。
- feat: “代理设置...”对话框新增用户名/密码输入框（密码掩码显示，仅在手动代理时启用），并把认证菜单文案与提示改为支持用户名/密码；移除对话框顶部的代理优先级说明文字。
- feat: `--config` 的 `[proxy]` 段新增可选 `username` / `password` 键（支持 `%VAR%` 环境变量展开）；CLI `--proxy` 支持 `http://user:pass@host:port` 与 `socks5://user:pass@host:port`（凭据支持百分号编码）。

### Other

- tests: 扩展本地 HTTP/SOCKS5 模拟代理支持认证校验（HTTP Basic 407 挑战与 SOCKS5 RFC 1929），补充凭据解析、成对校验、配置与 CLI 凭据生效、错误密码拒绝及输出不泄露凭据断言；离线软件测试 337 → 358 项（`-Online` 383 → 404 项）。
- docs: README 补充代理认证（HTTP Basic / SOCKS5 RFC 1929）、界面用户名/密码、`[proxy]` 的 `username`/`password` 与 `--proxy` 凭据 URL 说明。

## [1.6.2] - 2026-12-14

### Fixed

- fix: `activation.record` 的读取与校验改为与 WorkBuddy 启动器同等严格：仅精确 6 行、全部以 LF 结尾、无 CR/无 BOM/NUL、`WB-ACTIVATION-1`、合法正整数 revision（拒绝符号、前导零、溢出，范围 1..4294967294）、`healthy`、3~4 段数字版本号、第 5 行 `-`、第 6 行 `0` 才视为有效并允许跳过重写；此前宽容解析会把无尾换行、CRLF、多余空行或损坏字段误判为 healthy 而跳过修复。不合规记录一律重写为规范格式，结构合法但其它字段损坏的记录保留并递增原 revision，结构或 revision 无法解析时从 1 开始。
- fix: `activation.record` 写入改为原子替换（同目录临时文件 `activation.record.ebc-tmp` + `MoveFileExW(MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)`），并检查 `WriteFile` 实际写入字节数与每一步 `GetLastError`；`ActivateVersionedLayout` 返回失败原因，写入/替换失败时 `ApplyExtracted` 返回错误、升级以 `ERROR_CODE=apply-failed` 失败并点名 `activation.record`，不再截断旧记录或误报升级成功。
- fix: 版本化布局的激活版本号优先从本次解包目录的 `versions\<版本>\.versioned-layout-complete.json` 读取，读不到才回退扫描目标目录，避免目标目录中旧版本 marker 的修改时间更新时把记录写成旧版本。

### Other

- docs: README 补充 `activation.record` 严格校验/原子写入说明，以及已损坏且显示“已是最新”的安装如何用命令行同版本重装（`--cli software upgrade <id> --config <ini> --no-backup`）或手工 6 行格式恢复。
- tests: 新增版本化布局 `activation.record` 字节级与修复路径断言：精确 6 行 LF、无 BOM、有效记录原样保留且不递增 revision、旧工具坏记录（第 5 行旧版本）保留并递增 revision、9 种非规范边界（缺尾换行 / CRLF / 多余空行 / 非数字 / 超长溢出 / 负数 / 超上限 / pending 状态 / 非零失败计数）、优先使用解包载荷版本、`activation.record` 不可替换时升级失败且无临时文件残留、修复路径后复用保留安装包重试成功；软件测试 299 → 337 项（离线）/ 383 项（`-Online`）。

## [1.6.1] - 2026-12-14

### Fixed

- fix: 版本化布局（WorkBuddy 5.12.3+）的 `activation.record` 第 5 行恒写 `-`（healthy 状态没有待定候选版本）。此前把“上一版本号”写在第 5 行：首次激活（没有旧记录）碰巧写成 `-`，所以 5.12.3 能正常启动；第二次文件级升级到 5.13.1 时写成了 `5.12.3`，被 WorkBuddy 启动器严格校验（healthy 要求 6 行记录、第 5 行必须为 `-`、第 6 行必须为 `0`，经逆向 `WorkBuddy.exe` 验证）拒绝，弹出“应用无法安全启动，安装可能已损坏”。修复后第 5 行恒为 `-`，第 5 行不合法的旧记录在下次激活时会被重写；已对 5.13.1 安装补写合法记录并实测启动成功。

### Other

- tests: 版本化布局断言补全为 6 行，并断言第 5 行 `-`、第 6 行 `0`（第二次升级后第 5 行仍为 `-`，不再写入旧版本号）；软件测试 296 → 299 项（离线）/ 345 项（`-Online`）。
- docs: README 修正 `activation.record` 字段说明与启动器校验规则。

## [1.6.0] - 2026-12-14

### Added

- feat: “软件检测与升级”新增统一代理设置：默认使用 Windows 系统代理（`WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY`，自动支持静态代理 / PAC / WPAD），支持手动指定 HTTP 代理与 SOCKS5 代理，优先级为界面设置 / 命令行 `--proxy` > `--config` 的 `[proxy]` 段 > 系统代理；版本查询、重定向探测、下载以及官方更新器子进程共用同一份进程级配置，无需在各请求处零散实现。
- feat: SOCKS5 支持通过内置 Winsock 回环桥接（无需新增第三方依赖）交给 WinHTTP，TLS 仍由 WinHTTP 完成；HTTP 代理使用 WinHTTP 命名代理；显式代理同时导出 `HTTP_PROXY` / `HTTPS_PROXY` / `ALL_PROXY` / `NO_PROXY` 给官方更新器子进程。
- feat: 软件页工具栏新增“代理设置...”对话框（系统 / HTTP / SOCKS5，仅本次运行有效，保持零残留）；CLI 新增 `--proxy system|http://host:port|socks5://host:port` 及 `PROXY_MODE` / `PROXY_SERVER` / `PROXY_SOURCE` 输出；`--config` 支持只读 `[proxy]` 配置段（非法配置记录警告并回退系统代理）。

### Other

- tests: 新增代理配置解析、优先级（CLI 覆盖配置、配置覆盖系统）、非法配置回退与错误处理断言，并用本地 HTTP / SOCKS5 模拟代理验证真实版本请求走代理；离线软件测试 263 → 296 项。
- docs: README 补充代理设置说明、`[proxy]` 配置段、CLI `--proxy` 与输出字段，以及 SOCKS5 桥接原理。

## [1.5.1] - 2026-12-14

### Fixed

- fix: 补齐 1.5.0 新增的四个升级错误码的 CLI token（`updater-missing` / `updater-failed` / `updater-timeout` / `system-drive-refused`）：`UpgradeErrorCodeToken` 当时没有加分支，导致这几类失败在命令行里 `ERROR_CODE` 为空，只剩错误文案可读（首次构建后由测试发现）。
- fix: 自带更新器在**当前账户无权读取**时给出可诊断的错误：升级前先用 `CreateFileW(GENERIC_READ)` 预检（不再等到 `CreateProcessW` 才报一个光秃秃的“错误码 5”），错误里写明更新器完整路径、`错误码 N：系统消息`，并在拒绝访问时附带修复提示（`takeown /f <安装目录> /r /d y` 与 `icacls <安装目录> /reset /t /c /q`，或以有权账户运行）。`RunProcess` / `RunProcessCapture` 的启动失败消息同样补上系统错误描述与可执行文件路径。
- fix: `CapturedProcess` 新增 `win32Error`，升级结果据此区分“没启动起来”和“起来了但退出码非 0”。
- fix: 官方更新器路径在报告前先解析为绝对路径（`FullPath`）：Hermes 的条目从 `apps\desktop\release\win-unpacked` 用 `..\..\..\..\..\bin\hermes.exe` 指回去，`UPDATER_EXE`、日志和“请手动运行该命令”的提示里不再出现相对段，可直接复制。
- fix: Hermes 条目不再把 `HERMES_HOME` 固定到安装目录——`HERMES_HOME` 是该软件**按用户的数据根**（默认 `%LOCALAPPDATA%\hermes`，存放 pm 运行时、会话与缓存），之前固定到 `apps\desktop\release\win-unpacked` 会让启动器在应用目录里另建一套运行时（本机实测多出 718 MB 数据），并以“checkout 的更新属于 `<安装目录>`”为由不动真正的源码目录；现在交给 `bin\hermes.exe` 按自身路径定位 checkout。`updaterHomeEnv` 机制本身保留（仅当该变量确实代表安装目录时才用）。

### Other

- tests: 自带更新器新增“更新器文件不可读”断言（用 `icacls /deny` 造拒绝读权限的更新器，断言 `updater-failed`、`UPDATER_EXIT=-1`、错误里点名更新器路径、含“拒绝访问”与修复提示，且安装目录未被改动），并保留原来的成功用例作为负控。
- tests: 新增一条源码级守卫，断言内置 `hermes` 条目没有把 `updaterHomeEnv` 设成 `HERMES_HOME`（该变量是按用户的数据根，不是安装目录）。
- docs: README 补充自带更新器遇到权限问题时的排查方式。
- tests: `-Online` 里 WorkBuddy 的两条断言不再假设“本机装的正好是最新版”（官方源已升到 5.13.1，本机 5.12.3），改为按显示出来的当前/最新版本推导期望动作（新增 `Compare-DottedVersion` 辅助函数）；“同版本不提升级”的原意仍由离线夹具覆盖。软件测试 263 项（离线）/ 309 项（`-Online`）。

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
