# electron-builder-checked

一个 Windows 下的**单文件、绝对便携 GUI 工具**，用于检测 Electron 应用的官方安装包/应用目录，并解包出应用文件，随后可一键覆盖到对应的便携化目录，完成升级；同时内置宿主机已安装 IDE/工具的检测与升级。

- 默认解包引擎：**内嵌 7z.dll（进程内解压）**
- 界面单选项可一键切换到：**内嵌 7za.exe（释放到会话临时目录后以外部进程解压，适合大文件）**
- 内置 **Inno Setup 引擎**，支持 Cursor 等 Inno Setup 安装包的原生检测、文件清单解析与逐文件校验解包（7-Zip 本身不支持 Inno Setup）
- 输出：单个 exe（约 4.3 MB，内含图标、7-Zip 引擎、许可文本与全部内置软件目录），无需安装、无需额外运行库
- **便携承诺**：exe 运行期间不读写任何配置文件；关闭后除 exe 本身外不在系统留下配置/缓存/残留文件（引擎临时文件在 `%TEMP%` 的本次会话目录中，退出即清理，异常退出遗留会在下次启动时清理）。忽略状态因此仅在本次运行有效。


## 界面截图

### 安装包升级

![安装包升级界面](tests/screenshots/01-tab-installer.png)

### 软件检测与升级

![软件检测与升级界面](tests/screenshots/02-tab-software.png)

### 自定义检测路径（含“包含子目录”选项）

![自定义检测路径对话框](tests/screenshots/11-dialog-subdir-option.png)

## 功能

1. **检测**
   - 输入官方安装包（electron-builder NSIS 安装包、Inno Setup 安装包、普通 7z 包；CLI 模式还支持 zip），或已安装的 Electron 应用 exe/目录。
   - Inno Setup：读取加载器偏移表、数据版本及 `[Files]` 清单，显示应用名称/版本；已实现 4.0.0–6.4.3 与 6.7.0 数据版本解析，其中 Cursor 的 6.4.0.1、Zed 1.33.0 的 6.4.3、CodeBuddy CN 5.0.0 / 5.1.0 与 OpenBitFun 2.0.0-preview 的 6.7.0 均已完整实测。
   - 通过 `resources\app.asar`、`resources\app\package.json`、`LICENSE.electron.txt`、`version` 文件等特征判断是否为 Electron 应用。
   - 读取应用名称/版本（解析 `resources\app.asar` 头部 package.json）与 Electron 运行时版本（`version` 文件）。

2. **解包**
   - 进程内引擎：通过 7z.dll 的 `CreateObject`/`IInArchive` COM 接口直接解包；对 electron-builder NSIS 安装包会先识别内嵌 `app-64.7z`，必要时提取后再解压。
   - Inno Setup 引擎：解析实体数据块，调用内嵌 7z.dll 的 LZMA/LZMA2/Deflate/BZip2 原始解码器，按 `[Files]` 目标路径写出；还原可执行文件的 CALL/JMP 指令变换，并用安装包内的 Adler32/CRC32/MD5/SHA-1/SHA-256 逐文件校验。
   - Inno 的 `{app}\...` 与 `{code:...}\...` 目标会映射到解包根目录；安装到应用目录之外的条目、临时条目和卸载程序数据不会混入便携目录。6.4.2 的头部新增 `CloseApplicationsFilterExcludes` 字符串，6.4.3 把位置记录的开头 flags 缩减为 5 个布尔值（VersionInfoValid、时间戳 UTC、调用指令优化、加密块、压缩块）并移除了每个位置的 `Sign` 字节；这些数据版本差异、6.5+ 的加载器表（64 位偏移、13 字节块头）与 6.7.0 记录布局分别单独解析。文件名本身是 `{code:...}` 脚本常量的条目（如 CodeBuddy CN 的主程序、`bin\buddycn*.cmd`）在升级时用目标目录中同类（exe/dll/xml/cmd/sh）的现有文件还原真实文件名，找不到唯一对应文件时保留常量名并在日志中说明。CodeBuddy CN 5.1.0 起同一 `bin` 目标有两个条件变体（`UsesIdentityExeName` / `UsesDisplayNameExeName`），解包保留首个（与现有安装目录一致的 Identity 命名）；被跳过变体的字节仍占用压缩流位置，等待下一个有效条目时会按跳过的长度消耗这些字节，不会越过目标条目。
   - 外部引擎：把内嵌的 `7za.exe` 释放到会话临时目录，调用 `7za.exe x` 解包；失败时自动回退到 7z.dll 引擎。选择 7za.exe 处理 Inno Setup 时会明确提示并直接使用内置 Inno 引擎。
   - Rune 自解压安装包（如 OpenCode Desktop 2.6+）：当 7z.dll 无法打开时，自动用内置 `7za.exe` 从 PE 中提取内嵌的 zstd→tar 载荷并解包（忽略安装器尾部元数据导致的 7z 告警退出码，以提取出的有效 tar 为准），中间文件放在本次会话临时目录并清理。
   - 输出到指定目录（GUI 会自动给出 `<安装包名>-unpacked`）。

3. **应用到便携目录（升级）**
   - GUI 不再要求目标目录预先包含 `version.dll`，也不显示“允许无 version.dll 的目录”选项；无论该文件和 `portable.ini` 是否存在，都允许应用。
   - 已有 `version.dll`、`portable.ini` 和 `data\` 始终保留，不会被安装包中的同名文件覆盖。
   - GUI 会复用本次会话中匹配的解包结果；没有匹配结果时，点击“应用到便携目录”会自动先解包再复制，无需先手工点击“解包”。
   - “删除解包目录”默认选中：应用成功后自动清理解包目录；取消勾选则保留。应用失败不会执行该清理，危险路径会跳过并记录原因。
   - 命令行模式保持原有行为：默认要求目标有 `version.dll`，可通过 `--force` 覆盖。
   - 覆盖前检查目标目录下是否还有进程在运行，若有则拒绝。
   - 默认覆盖前备份现有应用文件到 `<目标目录>\portable-shim-backup\update-<时间戳>\`（可取消勾选）。备份最多保留最近 3 份，创建新备份前会自动清理更早的备份（对“安装包升级”与“软件检测与升级”两条升级路径一致生效）。
   - **保留**：`data\`、`version.dll`、`portable.ini`、`portable-launch.exe`、`portable-shim-backup\`。
   - **桌面快捷方式**：升级成功后，如果便携目录中存在 `portable-launch.exe`（如 WorkBuddy 这类不能加载 `version.dll`、只能经启动器重定向数据目录的应用）且桌面（含公共桌面）没有该软件的快捷方式（按名称或按目标位于安装目录内判断），会自动在桌面创建指向 `portable-launch.exe` 的快捷方式；已有快捷方式时保持不动；快捷方式创建失败只记录警告，不影响升级结果。可通过环境变量 `ELECTRON_BUILDER_CHECKED_DESKTOP_DIR` 覆盖桌面目录（用于测试）。
   - 不删除新版本中不存在的旧文件（避免误删用户数据）。
   - **版本化布局**（`versions\<版本>\` + `.versioned-layout-complete.json`，如 WorkBuddy 5.12.3+）：整体复制完成后会自动补写 `activation.record`（`WB-ACTIVATION-1` / revision 递增 / `healthy` / 新版本 / `-`（无待定候选版本）/ `0`（失败启动次数）），与官方安装器写入的内容一致；否则其启动器会以 “The application cannot start safely. Please repair or reinstall it.” 拒绝启动（这是文件级复制升级唯一缺失的步骤）。该记录会被启动器严格校验：6 行均以 LF 结尾且无 BOM，`healthy` 状态第 5 行必须恒为 `-`，写入旧版本号会被判定为损坏并拒绝启动（已验证 WorkBuddy 5.13.1）。升级时新版本号优先取自本次解包载荷的 `versions\<版本>\.versioned-layout-complete.json`；已有记录只有在严格符合 6 行规范且指向当前版本时才原样保留，任何不合规记录（缺尾换行、CRLF、多空行、损坏 revision、非 healthy）都会重写为规范格式。记录通过临时文件 + 原子替换写入，写入/替换失败会让本次升级失败（`ERROR_CODE=apply-failed`，错误信息点名 `activation.record`），不会误报升级成功。
   - **损坏记录的恢复**：如果安装已被旧版本工具写坏了 `activation.record`（启动提示“应用无法安全启动”），而检测显示已是最新版、界面不再提供升级按钮，可以用命令行同版本重装修复：`electron-builder-checked.exe --cli software upgrade <软件 id> --config <配置文件> --no-backup`（命令行 `software upgrade` 不拦截同版本重装，完成后会重写规范记录）；也可以手工把 `<安装目录>\activation.record` 写成 6 行 `WB-ACTIVATION-1` / `1` / `healthy` / 当前版本 / `-` / `0`（LF 换行、无 BOM）后重新启动应用。

4. **宿主机已安装软件检测与升级（主窗口“软件检测与升级”标签页）**
   - 内置软件目录（Qoder CN IDE、Cursor、CodeBuddy CN、OpenCode Desktop、Hermes Desktop、Trae、EdgeEver、WorkBuddy、Zed、OpenBitFun、ZCode、Kimi Code、DeepSeek Harness、Netcatty、Another Redis Desktop Manager、Clash Party、Xiaomi MiMo、ImFile、Koodo Reader、MoonBeam、ChatGPT）**全部编译在 exe 内**，不生成、不读取默认配置文件。
   - 其中 Netcatty 与 Another Redis Desktop Manager 的安装向导支持“为所有用户安装”，因此检测路径除默认的 `%LOCALAPPDATA%\Programs\<产品名>`、`%USERPROFILE%\AppData\Local\Programs\<产品名>`、`C:\Users\<用户名>\AppData\Local\Programs\<产品名>` 与便携目录 `D:\Common\CodeTools\<产品名>` 外，还包含 `C:\Program Files\<产品名>` 与 `C:\Program Files (x86)\<产品名>`；同时存在多份安装时名称后标注“（默认安装）/（全用户安装）/（便携目录）”。
   - 默认检测 `%LOCALAPPDATA%\Programs`、`%USERPROFILE%\AppData\Local\Programs`、`C:\Users\<用户名>\AppData\Local\Programs`、`C:\Program Files (x86)`、`C:\Program Files`、`D:\Common\CodeTools`、`D:\Common\DevTools`、`D:\Common`。扫描根目录时还会发现未列入内置目录的 Electron 软件：**如果该目录里的可执行文件名与内置目录中的某个软件一致，就直接沿用该条目的 id、显示名与升级源**（名称后标注“（扫描发现）”），因此装在任意目录下的已知软件同样能显示最新版本并升级；只有完全未知的软件才显示为“未配置升级源”。“自定义检测路径”对话框里的**“包含子目录（递归扫描）”**复选框决定自定义路径是否向下递归（最多 6 层、最多扫描 40000 个目录），默认只扫描一级。
   - **不完整安装过滤**：只剩 exe + `app.asar`、缺少 Chromium 运行时（`resources.pak` / `chrome_*_percent.pak` / `locales`）的目录（典型是软件运行中“搬家”后留下的残留）会被跳过并在日志说明原因，不再作为一条“未配置升级源”的重复行出现。
   - 列表列：软件名称 / 当前版本 / 最新版本 / 升级状态 / 操作（“升级”“忽略”）；“升级状态”列取值为 **可升级 / 已是最新 / 未配置升级源 / 检测失败 / 已忽略**，升级过程中显示校验中、下载中 N%、解包中、备份中、应用中、升级完成、失败。“当前版本”和“最新版本”展示相同时一律显示“已是最新”，不会再出现“空闲”等歧义状态（与按钮判断共用同一逻辑）。覆盖加载中、空结果、部分失败、整体失败四种界面状态，失败行显示“重试检测”。默认窗口大小下列表不出现横向滚动条，拖动窗口大小后列宽与布局自动适配。
   - 当前版本优先取**软件产品版本**而不是内置 VS Code 基线版本：依次读取 `resources\app\product.json` 的 `appVersion`/`productVersion`（如 Trae 3.6.13）、OpenCode Desktop 2.6+ 的 `opencode-cli.version`（缺失时读 `opencode-desktop.dll` 版本资源）、OpenBitFun 的 `openbitfun-package.json` 中的 `version`（如 2.0.0-preview）、exe 版本资源中的 `ProductVersion`（如 CodeBuddy CN 4.12.4、Kimi Code 1.5.1.0、ZCode 4.0.0.10870）或带预发布后缀的 `FileVersion`（如 DeepSeek Harness 0.2.2-rc.5）；Hermes Desktop 这类无 exe 版本资源、`package.json` 未随包放出的应用，读取 `resources\install-stamp.json`（发布版取 `displayVersion`/`baseVersion`/`tag`；本地构建则用其中 commit 在安装目录上方查找同一 commit 的源码仓库 stamp，如 Hermes 本机 `v0.23.5`）；只有都缺失时才回退到 `package.json`/`app.asar`（该处通常是 VS Code 基线版本，会出现 1.107.1 这类错误值）。若 exe 还是未改写的 Electron 二进制（`FileDescription=Electron` / `OriginalFilename=electron.exe`，如 MoonBeam 会报 Electron 35.7.5），则跳过 exe 版本资源，直接读 `resources\app.asar` 的 `package.json`（MoonBeam 1.0.7）。OpenCode Desktop 同时兼容旧版 `OpenCode.exe` 与 2.6+ Rune 布局 `opencode-desktop.exe`（不要求 Electron 特征，同目录同时存在时只列一行并优先使用新启动器）。最新版本来自官方更新接口/重定向/GitHub releases/latest，取不到时显示“未知”且不阻塞当前版本展示。
   - 只有点击软件名称文字时才打开所在文件夹（点击名称列空白区域或其他列不会触发）；路径不存在或无法打开时提示，不改变列表状态。“自定义检测路径”对话框始终居中显示在当前主窗口上，且**仅本次运行有效**（不写文件）；对话框中的“包含子目录（递归扫描）”复选框控制自定义路径是否向下遍历（状态同样只保留到程序退出）。
   - “忽略”状态只保存在内存：本次运行内被忽略的软件在“重新检测”后也不会重新出现（自动发现同样遵守）；勾选“显示已忽略项”可恢复。关闭程序后忽略状态清空（绝对零残留的直接结果）。
   - 升级流程：校验下载地址/便携目录/软件状态 → 下载到 `%TEMP%` 唯一临时文件（0~100% 进度条）→ 用现有引擎解包 → 覆盖便携目录 → 刷新当前版本 → 清理临时文件；失败停在可重试状态。
   - **安装时软件仍在运行**：解包完成后若检测到目标目录里的程序还在运行，会弹提示并进入“等待关闭”状态，每隔 0.5 秒检查一次，用户关闭软件后**自动继续安装**（最多等待 10 分钟）；超时才失败，并提示关闭后点“重试”继续。命令行用 `--wait-for-close <秒>` 获得同样行为（默认 0 = 立即失败，保持旧行为）。
   - **安装包保留与重试**：下载完成的安装包在**失败时默认保留**（`%TEMP%\electron-builder-checked-update-*`），行内状态变为“重试”，点击“重试”直接复用该安装包继续安装，**不会重新下载**；升级成功后自动删除安装包（`TEMP_CLEANED=1`）。下载地址变化或文件已不存在时才会重新下载，并顺手删除过期的旧安装包；超过 1 天未被复用的残留安装包会在程序启动清理时移除。命令行对应 `--installer <安装包路径>`，输出新增 `REUSED_DOWNLOAD` / `WAITING_FOR_CLOSE` / `INSTALLER_KEPT` / `DOWNLOAD_URL`。
   - **由软件自带更新器升级**（`mechanism=official-updater`，Hermes Desktop 默认使用）：不下载、不解包，而是就地运行软件自己的更新器（Hermes 为 `<安装目录>\bin\hermes.exe update`）。工作目录固定为**现有安装目录**；`requireNonSystemDrive=1` 时**拒绝系统盘（C:）上的安装**，从源头避免“升级装到 C 盘”。若某软件的“安装目录”是靠环境变量传进去的，可用 `updaterHomeEnv` 把它固定到该目录——**只有该变量确实代表安装目录时才设**：Hermes 的 `HERMES_HOME` 是**按用户的数据根**（默认 `%LOCALAPPDATA%\hermes`，存放 pm 运行时、会话与缓存），把它指到应用目录会让启动器在应用目录里另建一套运行时、并以“checkout 的更新属于 <安装目录>”为由不动真正的源码目录，所以 Hermes 条目**不设**该变量，交给 `bin\hermes.exe` 按自身路径定位 checkout。升级前若软件仍在运行会等待其关闭（同上面的等待/超时逻辑），更新器输出会写入日志并在失败时附在错误里；成功的判定是更新器退出码 0，随后重新读取版本。命令行输出新增 `MECHANISM` / `UPDATER_EXE` / `UPDATER_EXIT`，列表每行新增 `ROWn_MECHANISM`。更新器路径可以是绝对路径或相对安装目录的路径（相对路径里的 `..` 段会先解析成绝对路径再报告和使用）。更新器文件若**当前账户无权读取**（典型场景：安装目录由其他 Windows 账户或管理员进程写入），升级会在启动前就失败，并给出错误码、系统消息与修复提示（`takeown /f <安装目录> /r /d y` 与 `icacls <安装目录> /reset /t /c /q`，或以有权限的账户运行），命令行输出 `ERROR_CODE=updater-failed`。
    - **代理设置**：工具栏“代理设置...”对话框可选择**系统代理**（默认，自动使用 Windows 静态代理、PAC 或 WPAD）、**HTTP 代理**或 **SOCKS5 代理**（填写主机与端口，可选填写用户名与密码；HTTP 代理使用 Basic 认证，SOCKS5 使用 RFC 1929 用户名/密码认证）；界面设置仅在本次运行有效，符合零残留约定。生效优先级为：界面设置 / 命令行 `--proxy` > `--config` 的 `[proxy]` 配置 > 系统代理。所有版本查询、重定向探测、下载以及官方更新器子进程共用同一份进程级代理配置；系统代理每次请求都从当前用户 Internet Settings 实时解析（避免 WinHTTP 自动代理缓存滞留旧端口）；SOCKS5 通过内置 Winsock 回环桥接交给 WinHTTP，不引入第三方依赖。
   - **“自动备份老版本”复选框**（位于“显示已忽略项”之后，默认不勾选）：不勾选时升级直接覆盖便携目录、不做任何备份；勾选后覆盖前先把现有程序备份到 `<便携目录>\portable-shim-backup\update-<时间戳>\`，并**最多保留最近 3 份**——每次备份前自动清理更早的备份。备份保留策略同样适用于“安装包升级”页的“覆盖前备份”；命令行 `software upgrade` 默认仍创建备份（可用 `--no-backup` 关闭）。
   - 升级任务按软件隔离：一次只锁定当前行的按钮；其他软件行仍可正常点击“升级/忽略”，不同软件可以并行升级（每个升级线程各自加载独立的 7z 引擎实例）。同一软件重复点击仍会被拒绝，避免同一目录被并发覆盖。升级过程状态（内部枚举）：空闲/校验中/下载中/解包中/等待关闭/备份中/应用中/成功/失败；按钮展示：升级（浅绿色背景）、进度百分比+进度条、安装中、等待关闭、重试、升级完成，重启后回到初始“升级”。升级成功后自动重新读取并刷新该行的“当前版本”。
   - 升级源覆盖：Qoder CN IDE 使用官方更新接口（`lingma-api.tongyi.aliyun.com` 的 `qodercn/update`，取 `productVersion` 与安装包地址）、Trae 使用官方更新接口（`icube-normal.trae.ai` 的 `check_update`，取 `appVersion` 与分区安装包 URL）、DeepSeek Harness 使用官方更新源 `nightly.yml`（`version` 字段，下载仍为 `dsh-latest`）、Hermes Desktop 用 GitHub `NousResearch/hermes-agent` 的 `releases/latest` 取版本，升级交给软件自带的 `bin\hermes.exe update`（`mechanism=official-updater`，见下）、EdgeEver 使用 GitHub `tianma-if/edgeever` 的 `releases/latest`、WorkBuddy 使用 `workbuddy.cn/v2/update?platform=workbuddy-win32-x64-user` 的 JSON 接口（`version`/`url`）、Netcatty 使用 GitHub `binaricat/Netcatty` 的 `releases/latest`（下载为官方 NSIS 安装包 `Netcatty-<版本>-win-x64.exe`）、Another Redis Desktop Manager 使用 GitHub `qishibo/AnotherRedisDesktopManager` 的 `releases/latest`（下载为官方 NSIS x64 安装包 `Another-Redis-Desktop-Manager-win-<版本>-x64.exe`；安装包文件名用 `-` 连接，安装目录与 EXE 仍是带空格的产品名 `Another Redis Desktop Manager`）、Clash Party 使用 GitHub `mihomo-party-org/clash-party` 的 `releases/latest`（下载为官方 NSIS 安装包 `clash-party-windows-<版本>-x64-setup.exe`）、Xiaomi MiMo 使用官方 `manifest.json`（嵌套字段 `platforms.win-x64.version` 取版本、`platforms.win-x64.url` 取当前安装包地址，清单缺失时回退到 `XiaomiMiMo-latest-x64-setup.exe`）、ImFile 使用 GitHub `imfile-io/imfile-desktop` 的 `releases/latest`（下载为官方 NSIS 安装包 `imFile-Setup-<版本>-x64.exe`）、Koodo Reader 使用 GitHub `koodo-reader/koodo-reader` 的 `releases/latest`（下载为官方 NSIS 安装包 `Koodo-Reader-<版本>-x64.exe`）、Zed 使用 GitHub `zed-industries/zed` 的 `releases/latest`（tag 前缀 `v`、资源模板 `Zed-x86_64.exe`，下载为官方 Inno Setup 安装包）、OpenBitFun 使用 GitHub `openBitFun/OpenBitFun` 的 `releases/latest`（tag 前缀 `v`，支持 `2.0.0-preview` 这类预发布 tag；资源模板 `OpenBitFun-Desktop-{version}-windows-x64.exe`，下载为官方 Inno Setup 安装包）、MoonBeam 使用 GitHub `yelle233/MoonBeam` 的 `releases/latest`（下载为官方 NSIS 安装包 `MoonBeam-<版本>-windows-x64.exe`）。
   - “当前版本”“最新版本”列默认都只显示前三位（如 `4.0.0.10870` 显示为 `4.0.0`、`5.11.3.43806934` 显示为 `5.11.3`）；带预发布/构建后缀的版本（如 `0.2.2-rc.5`）保持完整。升级判断使用同一“展示版本”比较：当两列显示相同（如 WorkBuddy 的 `5.11.3.0` 与 `5.11.3.43806934` 都显示 `5.11.3`）时按钮显示“已是最新”且不可点击，避免显示相同却仍可升级的错位。
   - **ChatGPT（OpenAI.Codex Windows 桌面版）**：检测常规安装位置与便携布局 `D:\Common\CodeTools\ChatGPT-Portable\app\ChatGPT.exe`（安装目录/便携目录都落在 `app\`）；当前版本读取 `resources\owl-app.ini` 的 `[Owl] AppVersion`。最新版本来自官方商店更新清单 `windows-store-update.json` 的 `releaseVersion`，再用 `buildVersion` 与 `windows-release.json` 的 `packageVersion` 交叉核对，并取 `packages[]` 中 `architecture=x64` 的官方 MSIX 地址。升级时用内置 7z.dll 的 ZIP 处理器解包官方 MSIX，仅覆盖便携目录 `app\` 中的应用本体（`ChatGPT.exe`、`chrome.dll`、`resources\app.asar` 等），保留便携层自身的 `version.dll`、`portable.ini`、`portable-launch.exe` 与用户数据，外层启动器/目录结构不受影响。本机实测 2026-12-26：`owl-app.ini` 报告 `26.1218.51550`，官方清单返回 `releaseVersion=26.1218.51550`、`buildVersion=packageVersion=26.1218.6710.0`，工具因此判定“已是最新”，不会因为 MSIX 包构建号更高而误报升级。
   - **零残留**：运行期间只在 `%TEMP%\electron-builder-checked-*` 使用本次会话的临时目录（引擎、下载、解包），正常退出时全部删除；不再向 `%LOCALAPPDATA%` 写配置、忽略状态、`7z.dll` 缓存或许可文本。程序不提供许可弹框，许可文本随 exe 内嵌资源与仓库 `res\License-*.txt` 分发。

## 图形界面使用

1. 运行 `bin\electron-builder-checked.exe`。
2. “安装包 / 应用 EXE”选择下载到的官方安装包（也可直接把文件拖入窗口）。
3. “解包输出目录”保持默认或选择其他目录；“检测”可先确认是 Electron 应用并查看版本。
4. “检测”、“解包”、“应用到便携目录”每次都会先清空上一次日志，再输出本次操作日志。
5. 解包和应用需要解包时，会根据安装包大小及可用物理内存推荐引擎：安装包达到 256 MiB 或可用内存低于估算工作集时建议 7za.exe，否则建议 7z.dll。若与界面选择不一致，会弹框供用户选择“使用建议”、“保持当前”或“取消”。Inno Setup 最终仍使用内置 Inno 引擎。
6. 可单独点击“解包”，也可直接选择便携目标目录并点击“应用到便携目录”，由软件自动完成解包和复制。
7. “删除解包目录”默认选中，应用成功后自动清理；如需保留解包结果，请在应用前取消勾选。
8. 启动应用验证；如失败，可从 `portable-shim-backup\update-*` 中手工恢复。
9. 主窗口为单一窗口 + 两个标签页：“安装包升级”（原有界面）与“软件检测与升级”（已安装软件列表）。切换标签页即可，原界面控件与行为完全保留；窗口可拖动边缘调整大小，两个标签页会按比例自适应布局（也可用 `--software` 直接打开软件标签页）。
10. 软件标签页首次显示时异步检测，界面依次展示“加载中 → 结果/空结果/部分失败/整体失败”。列表操作：只有点击软件名称文字才打开所在文件夹；点击浅绿色的“升级”先校验再下载并静默覆盖便携目录（进度条显示百分比，随后“安装中”，完成后“升级完成”，并自动刷新该行“当前版本”）；点击“忽略”隐藏该软件（仅本次运行），勾选“显示已忽略项”后可点“恢复”。默认大小及缩放后列表都不出现横向滚动条。
11. 工具栏：“重新检测”“自定义检测路径...”“代理设置...”（均仅本次运行生效，不写文件）、“显示已忽略项”。检测/升级进行中会禁用相关按钮，关闭窗口会先确认。程序不会生成 `software.ini`，也没有“打开配置文件”入口，不提供任何许可弹框。
12. 默认只允许一个 GUI 实例：重复启动时新进程会激活已运行的窗口并立即退出，不会出现第二个窗口。命令行 `--cli` 不参与该限制（便于自动化/并发测试）。

## 命令行（便于自动化/测试）

```powershell
$exe = "D:\electron-builder-checked\bin\electron-builder-checked.exe"

# 检测
& $exe --cli inspect "<安装包.exe>"

# 解包（默认 7z.dll 进程内）
& $exe --cli extract "<安装包.exe>" -o "<输出目录>" --engine dll

# 解包（7za.exe 外部进程）
& $exe --cli extract "<安装包.exe>" -o "<输出目录>" --engine cli

# 解包并覆盖到便携目录（保留 data / version.dll / portable.ini，默认备份）
& $exe --cli apply "<安装包.exe>" --target "<便携目录>" --engine dll
# 可加 --no-backup 跳过备份；--force 允许目标无 version.dll
```

输出为 `KEY=VALUE` 文本（`OK=`、`ERROR=`、`TYPE=`、`APP_VERSION=` 等），已设置环境变量 `ELECTRON_BUILDER_CHECKED_CLI_LOG=<文件路径>` 时会同时把输出追加到该文件（GUI 子系统进程在部分无控制台的场景下使用）。

软件检测与升级同样提供命令行入口（便于自动化与测试；`--config` 只读取用户显式指定的 INI，不会创建或修改文件，`--offline` 跳过网络版本查询）：

```powershell
$exe = "D:\electron-builder-checked\bin\electron-builder-checked.exe"

# 列出检测结果（内置目录；ROWn_* 为逐行字段，DETECT_STATUS=ready|empty|partial-failure|total-failure）
& $exe --cli software list --offline

# 可选：读取外部只读配置（不存在时自动回退内置目录，绝不创建文件）
& $exe --cli software list --config ".\software.ini" --offline

# 代理：默认使用系统代理；可显式指定 HTTP / SOCKS5，命令行优先于配置文件
& $exe --cli software list --proxy "http://127.0.0.1:7890"
& $exe --cli software list --proxy "http://user:pass@127.0.0.1:7890"
& $exe --cli software list --proxy "socks5://127.0.0.1:7891"
& $exe --cli software list --proxy "socks5://user:pass@127.0.0.1:7891"
& $exe --cli software list --proxy system

# 升级（STAGES 输出状态流转，TEMP_FILE/TEMP_CLEANED 用于验证临时文件策略）
& $exe --cli software upgrade trae --offline
& $exe --cli software upgrade trae --concurrency-check
# 并发检查：验证同一软件被拦截，而不同软件（--second <id>）可同时升级
& $exe --cli software upgrade trae --concurrency-check --second cursor
```

`software list` 输出 `CONFIG_PATH`（空 = 内置配置）、`CONFIG_STATUS`、`ROWn_SOURCE`（`static|json-api|url-redirect|github-latest|web-download|windows-store-msix`）、`ROWn_STATUS`（与界面“升级状态”列同源：`upgrade|up-to-date|unavailable|detect-failed|ignored`）等字段；`ROWn_BUTTON` 取值为 `upgrade|progress|installing|retry|completed|up-to-date|unavailable|detect-failed|restore`。代理相关输出为 `PROXY_MODE`（`system|http|socks5`）、`PROXY_SERVER`（`host:port`，系统代理为空，不包含用户名/密码）与 `PROXY_SOURCE`（`system|config|cli`）；`--proxy` 的 URL 可用 `user:pass@` 指定凭据（特殊字符按 URL 规则百分号编码）。`software upgrade` 额外输出 `ERROR_CODE`（`download-url-missing`、`portable-dir-missing`、`download-failed`、`extract-failed`、`apply-failed`、`busy` 等）与 `STAGES=verifying,downloading,extracting,backing-up,applying,succeeded`。

## 内置软件目录与可选只读配置

内置软件目录（检测路径、名称、版本来源、下载地址）全部编译在 exe 内，运行时不需要任何配置文件。高级用户/自动化测试可以通过 `--config <ini>` 或 GUI 的 `--config` 参数提供一份**外部只读** INI（程序只读取，绝不创建或写回；文件不存在时自动回退内置目录），格式如下：

```ini
[detect]
; roots=...        替换默认检测根目录（分号分隔）
; customRoots=...  在默认根目录之外追加自定义检测路径
customRoots=D:\MyTools
recursive=1       ; 1=自定义检测路径向下遍历子目录（默认只扫描一级）
discover=1        ; 0=不扫描根目录发现未配置软件
catalog=1         ; 0=只使用本文件中定义的 [software.*]
schemaVersion=2   ; 配置结构版本（旧版自动生成的配置会自动合并新版检测路径与升级源）

[software.cursor]
name=Cursor
path1=%LOCALAPPDATA%\Programs\cursor\Cursor.exe
path2=D:\Common\CodeTools\Cursor\Cursor.exe
portableDir=       ; 留空=检测到的安装目录
requireElectron=1
versionSource=url-redirect   ; static | json-api | url-redirect | github-latest | web-download | windows-store-msix
versionUrl=https://api2.cursor.sh/updates/download/golden/win32-x64-user/cursor/latest
downloadUrl=https://api2.cursor.sh/updates/download/golden/win32-x64-user/cursor/latest

[proxy]
; 可选。默认（无此段或 mode=system）跟随 Windows 系统代理（静态代理 / PAC / WPAD）
mode=http         ; system | http | socks5
host=127.0.0.1
port=7890
; 可选，代理需要认证时填写；用户名与密码必须同时提供或同时留空
; username=user
; password=pass
```

- `versionSource=json-api` 时可用 `jsonVersionField`/`jsonUrlField` 指定 JSON/YAML 字段（如 CodeBuddy/WorkBuddy 的 `version`/`url`，DeepSeek Harness 的 `version`）；字段名带 `.` 时按 JSON 对象层级查找（如 Xiaomi MiMo 的 `platforms.win-x64.version`/`platforms.win-x64.url`）。
- `versionSource=github-latest` 时填 `versionUrl=.../releases/latest`、`tagPrefix`（如 `v`、`kimi-code-desktop@`）和 `assetTemplate`（可用 `{version}` 占位）；tag 版本允许 semver 预发布后缀（如 `v2.0.0-preview` → `2.0.0-preview`）；只取版本、下载地址固定时可填 `downloadUrl` 而不填 `assetTemplate`（Hermes 即如此）。
- `versionSource=web-download` 时 `versionUrl` 指向一个内嵌下载链接的页面（如官网下载页），`assetTemplate` 是带 `{version}` 占位符的完整下载地址模板；程序从页面中提取所有匹配模板的链接，按版本号取最高的作为最新版本和下载地址（ZCode 即如此：其 GitHub releases 更新滞后于官方 CDN）。
- `versionSource=windows-store-msix` 用于 Windows Store MSIX 分发的应用：`versionUrl` 指向商店更新清单（取 `releaseVersion` 作为对用户展示的最新版本、`buildVersion` 作为对应包构建号），`releaseFeedUrl` 指向 MSIX 发布清单（取 `packageVersion` 与 `packages[]` 的 `architecture`/`downloadUrl`）。两份清单的 `buildVersion` 与 `packageVersion` 必须一致；缺少所选架构（`architecture`，默认 `x64`）的下载地址或版本不一致时，最新版本保持“未知”、下载地址为空，并把原因写入 `ROWn_LATEST_SOURCE`。最新版本按 `releaseVersion` 比较（不能用更高的 MSIX `packageVersion` 代替，否则会出现“已是最新却提示升级”或装完仍提示升级）；升级时只把 MSIX 包内 `app\` 载荷目录复制到应用的 `app\` 目录，不复制顶层 `AppxManifest.xml`、`AppxSignature.p7x`、`AppxBlockMap.xml`、`[Content_Types].xml` 等包元数据，也不把 `app\` 再嵌套一层。
- `versionSource=static` 表示下载地址手工维护、最新版本显示“未知”，但仍可点击升级。
- `[proxy]` 段可选；`mode=system`（或 `auto`/`default`）跟随系统代理，`mode=http` / `socks5` 时读取 `host` 与 `port` 作为显式代理，可选 `username` / `password`（两者须同时提供或同时留空；HTTP 使用 Basic 认证，SOCKS5 使用 RFC 1929 用户名/密码认证；日志与 `PROXY_SERVER` 不输出凭据；配置无效时记录警告并回退系统代理，不会中断检测）。由于 `--config` 严格只读，程序不会写回此段。
- `enabled=0` 可从检测列表移除某个内置软件条目。
- `schemaVersion=2` 表示按本文件完全接管内置软件条目；若该键缺失且文件由旧版程序自动生成（首行带 “electron-builder-checked 软件检测配置” 标记），加载时会把内置条目的**检测路径并入**并用**新版官方升级源**替换旧值（旧版本遗留的 `software.ini` 可作为 `--config` 传入完成迁移，程序本身不再自动读取它）。

## 仓库与忽略文件

仓库根目录的 `.gitignore` 只排除生成物与本地状态，不排除构建所需的第三方资源：

- 忽略：`/bin/`（构建出的 exe）、`/build/`（obj/pdb/res 等中间文件）、`*.obj/*.pdb/*.ilk/*.res/*.lib`、`/tests/work*/`（测试脚本生成的临时夹具）、编辑器/系统文件（`.vs/`、`*.user`、`Thumbs.db` 等）。
- 保留：`src/`、`res/`（含 `7z.dll`、`7za.exe`、许可文本与引擎）、`vendor/CPP`（7-Zip SDK 头文件）、`build.ps1`、`icon.ico`、`tests/*.ps1`、`tests/screenshots/`（界面验证截图）以及 `README.md`。
- 重新构建：`powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1`。

## 构建

要求：Visual Studio 2022 C++ Build Tools + Windows SDK（x64）。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
```

构建依赖的 7-Zip 25.01 官方文件（x64 `7z.dll` 来自 7-Zip 安装包，`7za.exe` 来自 `7z2501-extra.7z`）已放在 `res\` 下；SDK 头文件已裁剪于 `vendor\CPP`。根目录 `icon.ico` 会同时嵌入 exe 文件资源和 GUI 窗口类，用于资源管理器、标题栏与任务栏图标。

新增的软件检测/升级功能只使用 Windows 自带的 `winhttp.lib`（下载与版本接口）和 `version.lib`（读取 exe 文件版本），未引入第三方依赖；内置软件目录直接编译进 exe，运行时不读写任何配置文件。

## 许可 / 第三方组件

- 程序内嵌 7-Zip 25.01 (x64) 组件：
  - `7z.dll`、`7za.exe`（7-Zip，LGPL + unRAR restriction）
  - 许可文本编译在 exe 内并随仓库 `res\License-7zip.txt`、`res\License-7za.txt` 分发；程序不提供许可弹框，不写入磁盘。
- 运行时仅在本次会话的 `%TEMP%\electron-builder-checked-engine-<pid>-<tick>\` 中临时释放 `7z.dll`/`7za.exe`，退出时删除；异常退出的遗留目录会在下次启动时按进程存活状态清理。

## 当前构建

- `bin\electron-builder-checked.exe`：单文件绿色便携 exe（约 4.3 MB），版本由 `package.json` 决定并由 `build.ps1` 写入版本资源、校验一致；本地与 GitHub Actions 产物相同，不生成安装程序。
- 构建：MSVC x64，`/Brepro` 可复现构建；`build.ps1` 同时生成 `build\ebc_version.h` / `build\version.rc`。
- 自动化测试：`tests\run-tests.ps1`（两个测试安装包均存在时为 21 项基础检查，含图标、NSIS 与 Inno/Cursor 检测；本机未放置测试安装包时为 14 项）；加 `-Full` 会额外用两种引擎完整解包 NSIS 安装包，并完整解包、校验 Inno 安装包（共 31 项）。另可用 `-ModernInnoInstaller <6.7.0 安装包>`（如 CodeBuddy CN 5.1.0）追加 6 项 Inno 6.7 检测（单个该安装包时为 20 项），`-Full` 时再做一次完整解包与逐文件校验；5.1.0 还验证条件重复变体解包后的文件数、字面脚本名与保留的 Identity 命名变体（追加 4 项）。可用 `-ZedInstaller <6.4.3 安装包>`（如 Zed 1.33.0）追加 2 项 Inno 6.4.3 检测（无 `version.dll` 的安装包可被识别、应用名与版本正确），`-Full` 时再做完整解包、逐文件校验并检查 9 个载荷条目全部提取且无字面 `{code$` 文件名（追加 5 项）。可用 `-OpenBitFunInstaller <6.7.0 非 Electron 安装包>`（如 OpenBitFun 2.0.0-preview）追加 7 项 Inno 6.7 检测（处理器、可解包、非 Electron、数据版本、应用名与版本等），`-Full` 时再做完整解包、逐文件校验并验证 171 个载荷条目全部提取、无字面 `{code$` 文件名（追加 8 项）。五个测试安装包（DeepSeek Harness、Cursor、CodeBuddy CN 5.1.0、Zed 1.33.0、OpenBitFun 2.0.0-preview）均存在并加 `-Full` 时本机共 68 项通过。
- 软件检测/升级测试：`tests\run-software-tests.ps1`（本机实测 444 项离线 / 500 项 `-Online`，覆盖内置目录与显示名、便携目录 Zed 与 OpenBitFun 的默认检测（仅本机存在该安装时各执行 3 项断言）、Clash Party / Xiaomi MiMo / ImFile / Koodo Reader 的升级源、扫描发现时按可执行文件名关联内置条目、自定义路径的递归扫描开关（含 GUI 复选框勾选与状态保持）、版本/tag 一致性、标题栏版本号、左下角作者与右上角 GitHub 图标、缺失/非法/旧版配置回退与迁移、单软件失败隔离、自带更新器（成功且不改动安装目录、非 0 退出码、缺文件、无权限、无输出诊断、系统盘拒绝、`updaterHomeEnv` 固定）、状态流转、更新源临时故障自动重试、备份保留（最多 3 份）与“自动备份老版本”复选框默认态、下载失败不进入解包、安装时软件仍在运行时等待其关闭后自动继续安装、等待超时保留安装包、失败重试复用安装包（REUSED_DOWNLOAD）、升级成功自动删除安装包、升级成功刷新版本、临时文件清理、备份可恢复、并发隔离（同软件拦截、不同软件可并行）、版本化布局 `activation.record` 字节级校验与损坏记录修复、激活记录写入失败使升级失败、代理配置/凭据解析与优先级、本地 HTTP/SOCKS5 模拟代理（含 HTTP Basic 与 SOCKS5 RFC 1929 认证）、系统代理实时解析与升级下载临时故障重试、OpenCode Rune 自解压安装包升级与新旧布局检测去重、OpenBitFun 的 `openbitfun-package.json` 版本读取、GitHub 预发布 tag（2.0.0-preview）与在线来源、便携零残留、双标签页与布局、版本展示规则等；加 `-Online` 共 500 项，额外验证各软件在线版本来源、全部 GitHub 源在同一轮检测中都给出最新版本、各 GitHub 源（含 Zed、OpenBitFun 等）的下载地址模板与实际安装包是否真的可下载、Xiaomi MiMo 从官方 manifest 取版本与安装包地址、ZCode 从官网取最新版、ChatGPT 官方 MSIX 双清单与真实安装包可达性，以及请求是否遵循 Windows 系统代理；ChatGPT 块还覆盖 `owl-app.ini` 版本读取、架构筛选、版本不一致保护及合成 MSIX 便携升级）。
- 界面截图：`tests\screenshots\`（安装包标签页、软件列表、自定义检测路径对话框、加载中/空结果/部分失败、大窗口、旧配置迁移、标题栏版本号与左下角作者等）。
- 可用 `-Installer <路径>`、`-InnoInstaller <路径>`、`-ModernInnoInstaller <路径>`、`-ZedInstaller <路径>`、`-OpenBitFunInstaller <路径>` 指定测试安装包；文件不存在时对应测试会跳过。
- 便携性另已单独验证：把 `LOCALAPPDATA`/`TEMP` 指向全新空目录后启动 GUI（打开软件标签页）、关闭，目标目录无任何文件；CLI 运行后 `%TEMP%` 无 `electron-builder-checked-*` 残留；exe 目录不产生任何新文件。

## 与 version.dll 便携 shim 的配合

便携化应用默认由 `version.dll` 禁用官方自动更新（把 `resources\app-update.yml` 改名为 `.off`）。升级流程：

```text
下载官方安装包
  → electron-builder-checked 检测并解包
  → 应用到便携目录（保留 data、version.dll、portable.ini）
  → 启动应用（新包内的 app-update.yml 会由 version.dll 在下次启动时再次禁用）
```

### Zed（Inno Setup 6.4.3）的便携安装示例

Zed 的 Windows 官方安装包（`Zed-x86_64.exe`）使用 Inno Setup 6.4.3。`Zed.exe` 不是 Electron 应用，但它的导入表包含 `version.dll`，可以加载同目录的便携 shim。本机采用的布局：

```text
D:\Common\CodeTools\Zed\
  Zed.exe, conpty.dll, appx\, arm64\, bin\, tools\, x64\   ← 解包/升级载荷（9 个文件，约 279 MB）
  version.dll         ← portable-shim 的 dist\version.dll
  portable-launch.exe ← portable-shim 的 build\portable-launch.exe
  portable.ini        ← shim 配置
D:\portable-data\Zed\
  AppData\Local\Zed\    ← 默认 %LOCALAPPDATA%\Zed 的目录联接目标
  AppData\Roaming\Zed\  ← 默认 %APPDATA%\Zed 的目录联接目标
```

`portable.ini` 要点：`[general]` 的 `dataDirName=D:\portable-data`、`requireElectron=0`；`[redirect]` 设 `enabled=1`、`skipChromiumChildren=1`，并设置 `USERPROFILE={base}`、`APPDATA={base}\AppData\Roaming`、`LOCALAPPDATA={base}\AppData\Local`、`TEMP`/`TMP`，再用 `dirs=C:\Users\<用户名>\AppData\Local\Zed={base}\AppData\Local\Zed;C:\Users\<用户名>\AppData\Roaming\Zed={base}\AppData\Roaming\Zed` 让 `version.dll` 创建目录联接。Zed 在 Windows 上通过已知文件夹 API 取得 `%LOCALAPPDATA%\Zed`（数据/状态/日志/扩展）与 `%APPDATA%\Zed`（配置/主题），不读取被 shim 改写的环境变量；实测仅改环境变量不会改变这两个位置，必须建立上述两个目录联接。`version.dll` 不解析 `[env]`，所以把 `ZED_UPDATE_EXPLANATION=This portable copy is managed by electron-builder-checked. Use that tool to check for updates.` 写进 `portable.ini` 的 `[env]`，由 `portable-launch.exe` 传给子进程，以停用 Zed 内置的自动更新轮询；同时在 `D:\portable-data\Zed\AppData\Roaming\Zed\settings.json` 写入 `{"auto_update": false}`。shim 原有的 Electron `app-update.yml` / Inno updater 禁用逻辑对 Zed 不适用（没有那些文件）。`portable-launch.exe` 会把收到的命令行参数传给目标；升级时 `electron-builder-checked` 保留便携文件，并在桌面没有该软件快捷方式时创建指向 `portable-launch.exe` 的快捷方式。

### OpenBitFun（Inno Setup 6.7.0）的便携安装示例

OpenBitFun Desktop 2.0.0-preview 的官方 Windows x64 安装包（`OpenBitFun-Desktop-2.0.0-preview-windows-x64.exe`）使用 Inno Setup 6.7.0 / LZMA2，解包得到 171 个文件（约 287.9 MB），根目录含 `openbitfun-desktop.exe`、`openbitfun_desktop_lib.dll`、`openbitfun-package.json`、`nsh\`、`nsh-web\`、`resources\`、`third-party\`。主程序不导入 `version.dll`、也没有 exe 版本资源，产品版本取 `openbitfun-package.json` 的 `version`，因此这里只用 `portable-launch.exe` 重定向环境并建立目录联接：

```text
D:\Common\CodeTools\OpenBitFun\
  openbitfun-desktop.exe, openbitfun_desktop_lib.dll, openbitfun-package.json,
  nsh\, nsh-web\, resources\, third-party\, ...   ← 官方载荷（171 个文件，约 288 MB）
  portable-launch.exe ← portable-shim 的 build\portable-launch.exe（以 assets\openbitfun.ico 编译，图标同应用）
  portable.ini
D:\portable-data\OpenBitFun\
  AppData\Roaming\OpenBitFun\             ← 默认 %APPDATA%\OpenBitFun（配置、数据、日志）
  AppData\Roaming\com.openbitfun.desktop\ ← 默认 %APPDATA%\com.openbitfun.desktop
  .openbitfun\                            ← 默认 %USERPROFILE%\.openbitfun（设备身份、工作区）
```

`portable.ini` 要点：`[general]` 设 `dataDirName=D:\portable-data`、`requireElectron=0`；`[redirect]` 设 `enabled=1`、`skipChromiumChildren=1`，设置 `USERPROFILE={base}`、`APPDATA={base}\AppData\Roaming`、`LOCALAPPDATA={base}\AppData\Local`、`TEMP=D:\TEMP`、`TMP=D:\TEMP`、`ensure=D:\TEMP`，并用 `dirs=C:\Users\<用户名>\AppData\Roaming\OpenBitFun={base}\AppData\Roaming\OpenBitFun;C:\Users\<用户名>\AppData\Roaming\com.openbitfun.desktop={base}\AppData\Roaming\com.openbitfun.desktop;C:\Users\<用户名>\.openbitfun={base}\.openbitfun` 让启动器建立三个目录联接（`<用户名>` 需替换为实际用户；已有数据要先移走或先手工建立联接，启动器不会删除非空目录）。`[env]` 设 `OPENBITFUN_USER_ROOT={base}\AppData\Roaming\OpenBitFun;OPENBITFUN_HOME={base}\.openbitfun`：OpenBitFun 的路径管理器优先用这两个环境变量定位用户数据与产品主目录，但仍有部分子路径直接取 Windows 已知文件夹的 `%APPDATA%\OpenBitFun` 等位置，所以还需要上述目录联接兜底。`[launch]` 设 `exe=openbitfun-desktop.exe`、`wait=1`、`showErrors=1`。

`portable-launch.exe` 不需要 `version.dll`。升级时 `electron-builder-checked` 保留 `portable-launch.exe`、`portable.ini`（以及 `portable-shim-backup\`），覆盖官方 171 个文件；桌面没有该软件快捷方式时会创建指向 `portable-launch.exe` 的快捷方式。实测从模拟旧版 1.0.0 的便携副本在线下载官方 2.0.0-preview 安装包并升级成功，升级后版本刷新为 2.0.0-preview、便携文件原样保留。

**需关闭 OpenBitFun 的内置自更新**：它的 Windows 更新会下载官方 zip，并用 `tools\auto_update_helper.exe` 在重启时整目录替换安装位置，可能删掉 `portable-launch.exe`、`portable.ini` 并把数据写回默认位置。本机把 `D:\portable-data\OpenBitFun\AppData\Roaming\OpenBitFun\config\app.json` 的 `app.auto_update` 设为 `false`，日常升级统一使用本工具。`portable.ini` 的 `[updates]` 规则只适用于 Electron / Inno updater，不适用于这个自带更新器。

### ChatGPT 桌面版（Windows Store MSIX）的便携升级

本机布局为 `D:\Common\CodeTools\ChatGPT-Portable\app\` 直接存放官方解包载荷（`ChatGPT.exe`、`chrome.dll`、`resources\app.asar`、`resources\owl-app.ini` 等），外层 `D:\Common\CodeTools\ChatGPT-Portable\` 放便携启动器/`version.dll`/`portable.ini` 等便携层文件；**不要**把新版 MSIX 解包出的整个目录覆盖到外层，否则只会得到一个 `app\app\` 的嵌套目录。本工具升级时会自动识别 MSIX 载荷根 `app\` 并只覆盖到应用的 `app\` 目录。

- **版本语义**：`owl-app.ini` 的 `[Owl] AppVersion` 与官方 `windows-store-update.json` 的 `releaseVersion` 是应用展示版本；`buildVersion` / `packageVersion` 是 MSIX 包构建号（如 `26.1218.6710.0` 高于 `26.1218.51550` 但并不是新版本）。只有 `releaseVersion` 大于当前 `AppVersion` 才会提示升级；包构建号更新但 `releaseVersion` 未变时应显示“已是最新”。若官方清单缺失、超时、`buildVersion` 与 `packageVersion` 不一致或没有当前架构的包，最新版本显示“未知”并在详细信息/日志中给出原因，不会用错误的包执行升级。
- **升级过程**：`bin\electron-builder-checked.exe --cli software upgrade chatgpt --config <只读 INI>`（也可在 GUI 中点击升级）→ 下载 `windows-release.json` 中 `architecture=x64` 的 `ChatGPT-*.msix` 到 `%TEMP%\electron-builder-checked-update-*` → 用内置 7z.dll ZIP 处理器解包（MSIX 是 ZIP 容器，无需 `MakeAppx` / 外部工具）→ 定位解包结果中的 `app\ChatGPT.exe` 作为载荷根 → 仅把 `app\` 内文件覆盖到便携目录的 `app\` → 重新读取 `owl-app.ini` 刷新版本 → 清理临时目录。升级失败时安装包保留以便重试；成功后自动删除。
- **自定义只读配置示例**（仅用于覆盖路径或演练；内置目录已包含 ChatGPT，不需要此文件）：

  ```ini
  [detect]
  catalog=0
  discover=0

  [software.chatgpt]
  name=ChatGPT
  path1=D:\Common\CodeTools\ChatGPT-Portable\app\ChatGPT.exe
  versionSource=windows-store-msix
  versionUrl=https://persistent.oaistatic.com/codex-app-prod/windows-store-update.json
  releaseFeedUrl=https://persistent.oaistatic.com/codex-app-prod/windows-release.json
  architecture=x64
  ```

- **便携层自身**（`D:\Common\CodeTools\ChatGPT-Portable\` 下的启动器、`version.dll`、`portable.ini`、用户数据）不由本工具生成或修改；若新版 MSIX 载荷中出现同名 `version.dll`/`portable.ini`，升级会保留现有便携层文件不被覆盖。本机当前安装已是官方最新版（`releaseVersion` 等于当前 `AppVersion`），无需为了验证而真实升级；测试使用合成 MSIX 与真实官方 MSIX 的安全副本。

## 已知限制

- 自动识别范围以 electron-builder NSIS、Inno Setup、普通 7z / zip（CLI 模式）为主；Squirrel.Windows、Forge 等其它打包器暂不保证。
- Inno Setup 当前实现覆盖 4.0.0–6.4.3 与 6.7.0 的数据版本，已完整实测 6.4.0.1 / LZMA2（Cursor 3.29.15、3.32.4）、6.4.3 / LZMA（Zed 1.33.0；9 个文件、279.0 MB 载荷，逐文件校验通过）与 6.7.0 / LZMA2（CodeBuddy CN 5.0.0 / 5.1.0；5.1.0 为 12081 个文件、1.04 GB，逐文件 SHA-256 校验通过；OpenBitFun 2.0.0-preview 为 171 个文件、287.9 MB，逐文件校验通过且解包内容与官方 zip 一致）；6.5.x 与 6.6.x 及更早的历史版本、分卷场景未逐一实测，遇到时会明确报告“不支持的数据版本”。
- 加密的 Inno Setup 文件暂不支持解密，检测时会给出明确原因。
- 进程内引擎与外部引擎都需要可写的 `%TEMP%`（用于本次会话的引擎临时目录）；若系统策略禁止写入临时目录，解包/升级会失败并给出原因。
- 外部 7za.exe 模式没有逐文件百分比进度（显示为等待态）；7z.dll 模式有进度百分比。
- 单文件 exe 目前未做数字签名；分发时建议自行签名，并从官方来源获取安装包。
- 构建需要 MSVC 工具链：`build.ps1` 会依次查找 `EBC_VCVARS`、`vswhere`、`C:\Program Files\Microsoft Visual Studio`、`C:\Program Files (x86)\...` 与 `D:\Devtools\VS2022`；换机或重装系统后先运行 `D:\Devtools\install-vs2022-buildtools.ps1`（VS 2022 Build Tools + VC++ 工作负载，安装到 `D:\Devtools\VS2022`，带编译自检）。
- 覆盖升级不删除旧版本遗留文件；如需要干净安装，请先删除目标目录中的应用文件（保留 data 等）再覆盖。版本化布局升级后，旧扁平布局（根目录的 `resources\app.asar`、`chrome_*.pak` 等）仍会留在原处，不影响启动，可手工清理。
- **WorkBuddy 的自带更新器不受便携屏蔽机制控制**：它由应用内 `UpdateService` 轮询 `https://www.workbuddy.cn/v2/update?platform=workbuddy-win32-x64&version=<当前版本>`，下载官方 NSIS 安装包并校验 Authenticode/SHA-256 后静默安装，不使用 electron-updater（因此没有 `app-update.yml`，`portable.ini` 的 `[updates] disableOfficialUpdates` 没有可禁用的对象）；`WorkBuddy.exe` 以 `/DEPENDENTLOADFLAG:0x800` 链接，`version.dll` 也不会被它加载，屏蔽只能通过 `portable-launch.exe` 生效。装到最新版后该提示即消失；若要彻底禁止其自更新，只能改网络层（屏蔽上述三个官方域名）或接受它用官方安装器自更新。
- **OpenBitFun 的官方 Windows 自更新会整目录替换安装位置**：它的更新器下载官方 zip 后用 `tools\auto_update_helper.exe` 在启动时替换应用目录，不保留 `portable-launch.exe` 与 `portable.ini`。请保持 `D:\portable-data\OpenBitFun\AppData\Roaming\OpenBitFun\config\app.json` 中的 `app.auto_update` 为 `false`，用本工具升级；本工具的官方 Inno 安装包解包、逐文件校验与覆盖流程已用在线下载实测通过，升级后保留便携文件。
- 软件检测默认只扫描检测根目录的一层子目录；未列入内置目录且不在检测根目录内的软件，需要通过 `--config` 提供只读配置（`[software.<id>]`，`path1..path8`），程序不会生成配置文件。
- `versionSource=static` 的软件最新版本显示“未知”，升级使用配置中的固定下载地址；`versionSource=url-redirect` 从下载重定向文件名解析版本，若上游改变了文件名格式会转为“未知”而不是误报。
- 最新版本需要联网查询，默认遵循 Windows 的系统代理设置（静态代理、PAC 或自动检测；每次请求实时读取当前用户 Internet Settings，避免自动代理缓存沿用旧端口）；也可通过界面“代理设置...”、`--config` 的 `[proxy]` 段或命令行 `--proxy` 显式指定 HTTP / SOCKS5 代理（优先级：界面/命令行 > 配置文件 > 系统代理），代理需要认证时可填写用户名与密码（HTTP Basic / SOCKS5 RFC 1929）。SOCKS5 由进程内的回环 HTTP 桥接经 Winsock 转发，HTTPS 的 TLS 仍在 WinHTTP 内完成，不需要新增第三方库。查询失败时该行“最新版本”显示“未知”，具体原因见日志或选中该行后下方的详细信息；超时、连接中断、限流等临时故障会在同一轮检测中自动重试一次（整轮最多两次，离线时不会因此多等）；升级包下载遇到同类临时传输错误或 408/429/5xx 状态时会退避重试，最多 3 次并支持取消。
- 检测到的“默认安装”与“便携目录”副本会各自成为一行（名称后带“（默认安装）/（便携目录）”），升级只作用于该行对应的目录。
- 内置目录中的 Kimi Code 来自 GitHub `releases/latest`（当前为 1.5.1），本机安装版本较新时会显示“已是最新”而不会降级；如需跟随其它更新渠道，需通过 `--config` 覆盖。
- 内置目录中的 ZCode 的最新版本来自官网 `zcode.z.ai` 首页内嵌的 Windows x64 下载链接（取页面中的最高版本）：其 GitHub `releases/latest` 更新滞后于官方渠道（2026-12-02 时 GitHub 仍为 4.0.0，官方已发布 4.1.2）。若官网改版导致链接模板不再匹配，该行“最新版本”会显示“未知”并注明原因，可在日志或详细信息中看到。
- Trae 更新接口需要客户端标识参数（`mid`/`did`/`uid` 等匿名遥测 ID，现已写入内置目录）并固定用 `appVersion=0.0.1` 查询以始终拿到最新清单；若官方调整接口参数，需要通过 `--config` 覆盖 `versionUrl`。Trae 的安装包 URL 与产品版本来自同一接口（`appVersion` + 分区 `x64` 下载地址）。
- WorkBuddy 使用官方 `?platform=workbuddy-win32-x64-user` 接口（当前返回 5.11.3.43806934，下载为 `WorkBuddy-win32-x64-user-*.exe`）；本机安装版本为 5.11.3.0，两列均显示为 `5.11.3`，因此按钮显示“已是最新”且不可点击（构建号差异不再触发升级）。
- 升级判断基于“展示版本”（前三位）。若某软件只更新了第 4 段构建号而前三位不变，界面不会再提供升级；需要强制升级时可使用 `--cli software upgrade <id>` 显式执行。
- Qoder CN IDE 的最新版本来自官方 CN 更新通道（当前为 1.42.1，与安装版本一致时显示“已是最新”）；其版本号与 VS Code 内核版本（1.106.3）不同。
- Hermes Desktop 的“当前版本”来自 `resources\install-stamp.json`：发布版直接读 `displayVersion`/`baseVersion`/`tag`；本地源码构建（如本机 `D:\Hermes Desktop\hermes-agent\...\win-unpacked`，exe 无版本资源、package.json 未打包）则用 stamp 中的 commit 向上查找同 commit 的源码仓库 `install-stamp.json`，读取其 `displayVersion`（本机为 `0.23.5`）。“最新版本”由 GitHub `NousResearch/hermes-agent` releases/latest 提供；两者一致时显示“已是最新”。
- “当前版本”和“最新版本”列都为普通数字版本保留前三位（版本比较使用完整值）；带 `-rc`/`+build` 后缀的版本保持完整显示。
- 单实例限制基于当前登录会话的命名互斥量：同一用户会话只能运行一个 GUI 实例（重复启动会激活已有窗口并立即退出）；不同 Windows 用户可各自运行一个；`--cli` 命令行不参与该限制，便于自动化与并发测试。
- 绝对便携的直接取舍：忽略状态与本次运行的自定义检测路径不跨重启保存；如需持久化，请保留旧版本或改用 `--config` 显式传入配置。
- 旧版本（本改造之前）可能在 `%LOCALAPPDATA%\electron-builder-checked\` 留下 `software.ini`、`software-ignore.ini`、`7z.dll`、`licenses\`；当前 exe 不再读取或使用它们，可手动删除该目录。

## 版本管理、便携界面与自动发布

本仓库的最终交付物**始终是单文件绿色便携 exe**（`bin\electron-builder-checked.exe`，约 4.3 MB），本地 `build.ps1` 与 GitHub Actions 构建出的产物一致，不存在安装版分发包。此前误加的 Electron/NSIS 安装版外壳已移除。

### 版本号单一来源

- `package.json` 的 `version` 是唯一事实来源，严格 `x.y.z`（不允许 `v` 前缀、`1.2`、`1.2.3.4` 或字母）。
- **每次改动都要按改动规模升版本**（PATCH=修复/重构/文档/测试，MINOR=新增功能或内置条目，MAJOR=破坏性变更），并同步 CHANGELOG、重建 exe；完整强制规则见仓库根目录 `AGENTS.md`。
- `build.ps1` 读取该版本并生成 `build\ebc_version.h` 与 `build\version.rc`：exe 的 `ProductVersion`/`FileVersion`、窗口标题显示的 `vX.Y.Z` 全部来自它；构建结束会校验 exe 版本与 `package.json` 一致，不一致直接失败。
- `npm run release:patch|minor|major`（`scripts/release.ts`）读取自上一个 tag 以来的提交：存在 `BREAKING CHANGE`/`type!:` 升 major，存在 `feat:` 至少升 minor，否则按请求递增；同步 `package.json`/`package-lock.json`、生成 CHANGELOG 条目、`git commit`、打 `vX.Y.Z` tag。版本解析/递增/判定/CHANGELOG 生成是纯函数，非法版本抛出明确错误。
- 发布后：`git push origin main --follow-tags`。

### 便携 exe 界面

- 两个标签页（安装包升级 / 软件检测与升级）保持不变。窗口标题为 `electron-builder-checked - Electron 便携升级助手 vX.Y.Z`，版本号紧跟在标题后面；`作者：indextank` 显示在窗口**左下角**的页脚栏（两个标签页都可见）；**标签行最右侧**只保留 GitHub 图标。
- 页脚栏位于标签控件下方（约 24 像素高），标签控件与页面内容相应缩短，其余布局不变。
- GitHub 图标具备悬停态与键盘焦点（Tab 聚焦，Enter/空格触发），点击通过 `ShellExecute` 打开 `https://github.com/indextank/electron-builder-checked`；成功后 1.2 秒内忽略重复点击，失败弹窗提示，不影响主界面。
- 版本号在编译期注入自 `package.json`，标题与界面代码不硬编码版本。

本地构建与验证：

```powershell
npm ci
npm run typecheck
npm test
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
# 产物：bin\electron-builder-checked.exe（绿色便携单文件，无安装程序）
```

### 自动发布流水线

`.github/workflows/release.yml` 在 push 到 `main` 或 `workflow_dispatch` 时运行，`contents: write`：

1. 检出（含 tag）→ 安装 Node 22 与版本工具依赖；
2. 校验 `package.json` 版本与当前 `vX.Y.Z` tag 完全一致；
3. TypeScript strict 类型检查、版本/CHANGELOG 单元测试；
4. `build.ps1` 构建便携 exe，并校验 exe `ProductVersion` 与 `package.json` 一致、体积小于 20 MB（防止误传安装包）；
5. 复制为 `electron-builder-checked-X.Y.Z-portable.exe`；
6. 依据 CHANGELOG 生成发布说明，用 GitHub CLI 创建/更新 `vX.Y.Z` Release 并上传该便携 exe。

缺少 `GITHUB_TOKEN`、版本/tag 不一致、依赖安装、类型检查、测试、构建、体积/版本校验或上传失败都会以非零状态退出并输出明确原因。

> 历史说明：v1.0.0–v1.0.4 是早期 Electron 外壳的调试标签（其中仅 v1.0.0 带有旧安装包资产）。当前及后续 Release 只发布上述绿色便携 exe。
