# electron-builder-checked

一个 Windows 下的**单文件、绝对便携 GUI 工具**，用于检测 Electron 应用的官方安装包/应用目录，并解包出应用文件，随后可一键覆盖到对应的便携化目录，完成升级；同时内置宿主机已安装 IDE/工具的检测与升级。

- 默认解包引擎：**内嵌 7z.dll（进程内解压）**
- 界面单选项可一键切换到：**内嵌 7za.exe（释放到会话临时目录后以外部进程解压，适合大文件）**
- 内置 **Inno Setup 引擎**，支持 Cursor 等 Inno Setup 安装包的原生检测、文件清单解析与逐文件校验解包（7-Zip 本身不支持 Inno Setup）
- 输出：单个 exe（约 3.9 MB，内含图标、7-Zip 引擎、许可文本与全部内置软件目录），无需安装、无需额外运行库
- **便携承诺**：exe 运行期间不读写任何配置文件；关闭后除 exe 本身外不在系统留下配置/缓存/残留文件（引擎临时文件在 `%TEMP%` 的本次会话目录中，退出即清理，异常退出遗留会在下次启动时清理）。忽略状态因此仅在本次运行有效。

## 目录结构

```text
D:\electron-builder-checked\
  bin\electron-builder-checked.exe   最终单文件程序
  src\main.cpp                       GUI + 命令行入口
  src\sevenzip.h/.cpp                7z.dll 进程内解包引擎及原始 LZMA/LZMA2 等解码器
  src\cli7za.h/.cpp                  7za.exe 外部进程解包引擎
  src\inno.h/.cpp                    Inno Setup 检测、头部解析与校验解包引擎
  src\package.h/.cpp                 检测 / 解包 / 覆盖升级逻辑
  src\http.h/.cpp                    WinHTTP 下载与版本接口客户端（无第三方依赖，支持 file://）
  src\software.h                     软件检测/升级数据模型、状态枚举、内置目录与升级接口
  src\software.cpp                   内置软件目录（编译进 exe）、可选只读 INI 解析、版本比较
  src\detect.cpp                     宿主机软件检测、目录扫描发现、版本来源解析
  src\upgrade.cpp                    升级状态机（校验→下载→解包→备份→应用→刷新版本）
  src\softwareui.h/.cpp              主窗口“软件检测与升级”标签页面板（列表、按钮、进度）
  src\softwarecli.h/.cpp             --cli software ... 自动化命令行
  src\util.h/.cpp                    资源释放、进程、文件复制、会话临时目录等公共工具
  src\resource.h                     资源与控件 ID
  res\app.rc / app.manifest          资源脚本与清单
  res\7z.dll, res\7za.exe            内嵌的 7-Zip 25.01 (x64) 引擎
  res\License-7zip.txt                7-Zip 许可（LGPL）
  res\License-7za.txt                 extra 包许可
  vendor\CPP\...                     7-Zip 25.01 SDK 头文件（构建用）
  build.ps1                          构建脚本（MSVC x64）
  icon.ico                           嵌入 exe 与 GUI 窗口的应用图标
  tests\run-tests.ps1                自动化测试（检测/解包/应用基线）
  tests\run-software-tests.ps1       自动化测试（软件检测/升级/并发/界面/便携零残留）
  .gitignore                         仓库忽略规则（构建产物、测试临时目录、编辑器状态）
  README.md
```

## 功能

1. **检测**
   - 输入官方安装包（electron-builder NSIS 安装包、Inno Setup 安装包、普通 7z 包；CLI 模式还支持 zip），或已安装的 Electron 应用 exe/目录。
   - Inno Setup：读取加载器偏移表、数据版本及 `[Files]` 清单，显示应用名称/版本；已实现 4.0.0–6.4.1 数据版本解析，其中 Cursor 的 6.4.0.1 已完整实测。
   - 通过 `resources\app.asar`、`resources\app\package.json`、`LICENSE.electron.txt`、`version` 文件等特征判断是否为 Electron 应用。
   - 读取应用名称/版本（解析 `resources\app.asar` 头部 package.json）与 Electron 运行时版本（`version` 文件）。

2. **解包**
   - 进程内引擎：通过 7z.dll 的 `CreateObject`/`IInArchive` COM 接口直接解包；对 electron-builder NSIS 安装包会先识别内嵌 `app-64.7z`，必要时提取后再解压。
   - Inno Setup 引擎：解析实体数据块，调用内嵌 7z.dll 的 LZMA/LZMA2/Deflate/BZip2 原始解码器，按 `[Files]` 目标路径写出；还原可执行文件的 CALL/JMP 指令变换，并用安装包内的 Adler32/CRC32/MD5/SHA-1/SHA-256 逐文件校验。
   - Inno 的 `{app}\...` 与 `{code:...}\...` 目标会映射到解包根目录；安装到应用目录之外的条目、临时条目和卸载程序数据不会混入便携目录。
   - 外部引擎：把内嵌的 `7za.exe` 释放到会话临时目录，调用 `7za.exe x` 解包；失败时自动回退到 7z.dll 引擎。选择 7za.exe 处理 Inno Setup 时会明确提示并直接使用内置 Inno 引擎。
   - 输出到指定目录（GUI 会自动给出 `<安装包名>-unpacked`）。

3. **应用到便携目录（升级）**
   - GUI 不再要求目标目录预先包含 `version.dll`，也不显示“允许无 version.dll 的目录”选项；无论该文件和 `portable.ini` 是否存在，都允许应用。
   - 已有 `version.dll`、`portable.ini` 和 `data\` 始终保留，不会被安装包中的同名文件覆盖。
   - GUI 会复用本次会话中匹配的解包结果；没有匹配结果时，点击“应用到便携目录”会自动先解包再复制，无需先手工点击“解包”。
   - “删除解包目录”默认选中：应用成功后自动清理解包目录；取消勾选则保留。应用失败不会执行该清理，危险路径会跳过并记录原因。
   - 命令行模式保持原有行为：默认要求目标有 `version.dll`，可通过 `--force` 覆盖。
   - 覆盖前检查目标目录下是否还有进程在运行，若有则拒绝。
   - 默认覆盖前备份现有应用文件到 `<目标目录>\portable-shim-backup\update-<时间戳>\`（可取消勾选）。
   - **保留**：`data\`、`version.dll`、`portable.ini`、`portable-shim-backup\`。
   - 不删除新版本中不存在的旧文件（避免误删用户数据）。

4. **宿主机已安装软件检测与升级（主窗口“软件检测与升级”标签页）**
   - 内置软件目录（Qoder CN IDE、Cursor、CodeBuddy CN、OpenCode Desktop、Hermes Desktop、Trae、EdgeEver、WorkBuddy、Zed、ZCode、Kimi Code、DeepSeek Harness）**全部编译在 exe 内**，不生成、不读取默认配置文件。
   - 默认检测 `%LOCALAPPDATA%\Programs`、`%USERPROFILE%\AppData\Local\Programs`、`C:\Users\<用户名>\AppData\Local\Programs`、`C:\Program Files (x86)`、`C:\Program Files`、`D:\Common\CodeTools`；扫描根目录一层还能发现未列入内置目录的 Electron 软件。
   - 列表列：软件名称 / 当前版本 / 最新版本 / 升级状态 / 操作（“升级”“忽略”）；“升级状态”列取值为 **可升级 / 已是最新 / 未配置升级源 / 检测失败 / 已忽略**，升级过程中显示校验中、下载中 N%、解包中、备份中、应用中、升级完成、失败。“当前版本”和“最新版本”展示相同时一律显示“已是最新”，不会再出现“空闲”等歧义状态（与按钮判断共用同一逻辑）。覆盖加载中、空结果、部分失败、整体失败四种界面状态，失败行显示“重试检测”。默认窗口大小下列表不出现横向滚动条，拖动窗口大小后列宽与布局自动适配。
   - 当前版本优先取**软件产品版本**而不是内置 VS Code 基线版本：依次读取 `resources\app\product.json` 的 `appVersion`/`productVersion`（如 Trae 3.6.13）、exe 版本资源中的 `ProductVersion`（如 CodeBuddy CN 4.12.4、Kimi Code 1.5.1.0、ZCode 4.0.0.10870）或带预发布后缀的 `FileVersion`（如 DeepSeek Harness 0.2.2-rc.5）；Hermes Desktop 这类无 exe 版本资源、`package.json` 未随包放出的应用，读取 `resources\install-stamp.json`（发布版取 `displayVersion`/`baseVersion`/`tag`；本地构建则用其中 commit 在安装目录上方查找同一 commit 的源码仓库 stamp，如 Hermes 本机 `v0.23.5`）；只有都缺失时才回退到 `package.json`/`app.asar`（该处通常是 VS Code 基线版本，会出现 1.107.1 这类错误值）。最新版本来自官方更新接口/重定向/GitHub releases/latest，取不到时显示“未知”且不阻塞当前版本展示。
   - 只有点击软件名称文字时才打开所在文件夹（点击名称列空白区域或其他列不会触发）；路径不存在或无法打开时提示，不改变列表状态。“自定义检测路径”对话框始终居中显示在当前主窗口上，且**仅本次运行有效**（不写文件）。
   - “忽略”状态只保存在内存：本次运行内被忽略的软件在“重新检测”后也不会重新出现（自动发现同样遵守）；勾选“显示已忽略项”可恢复。关闭程序后忽略状态清空（绝对零残留的直接结果）。
   - 升级流程：校验下载地址/便携目录/软件状态 → 下载到 `%TEMP%` 唯一临时文件（0~100% 进度条）→ 用现有引擎解包 → 沿用现有备份能力覆盖便携目录 → 刷新当前版本 → 清理临时文件；失败停在可重试状态，覆盖失败保留 `portable-shim-backup` 备份可回滚。
   - 全流程只允许一个升级任务；进行中禁用按钮并拒绝重复触发。升级过程状态（内部枚举）：空闲/校验中/下载中/解包中/备份中/应用中/成功/失败；按钮展示：升级（浅绿色背景）、进度百分比+进度条、安装中、重试、升级完成，重启后回到初始“升级”。升级成功后自动重新读取并刷新该行的“当前版本”。
   - 升级源覆盖：Qoder CN IDE 使用官方更新接口（`lingma-api.tongyi.aliyun.com` 的 `qodercn/update`，取 `productVersion` 与安装包地址）、Trae 使用官方更新接口（`icube-normal.trae.ai` 的 `check_update`，取 `appVersion` 与分区安装包 URL）、DeepSeek Harness 使用官方更新源 `nightly.yml`（`version` 字段，下载仍为 `dsh-latest`）、Hermes Desktop 用 GitHub `NousResearch/hermes-agent` 的 `releases/latest` 取版本（下载为官方 `Hermes-Setup.exe`）、EdgeEver 使用 GitHub `tianma-if/edgeever` 的 `releases/latest`、WorkBuddy 使用 `workbuddy.cn/v2/update?platform=workbuddy-win32-x64-user` 的 JSON 接口（`version`/`url`）。
   - “当前版本”“最新版本”列默认都只显示前三位（如 `4.0.0.10870` 显示为 `4.0.0`、`5.11.3.43806934` 显示为 `5.11.3`）；带预发布/构建后缀的版本（如 `0.2.2-rc.5`）保持完整。升级判断使用同一“展示版本”比较：当两列显示相同（如 WorkBuddy 的 `5.11.3.0` 与 `5.11.3.43806934` 都显示 `5.11.3`）时按钮显示“已是最新”且不可点击，避免显示相同却仍可升级的错位。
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
11. 工具栏：“重新检测”“自定义检测路径...”（仅本次运行生效，不写文件）、“显示已忽略项”。检测/升级进行中会禁用相关按钮，关闭窗口会先确认。程序不会生成 `software.ini`，也没有“打开配置文件”入口，不提供任何许可弹框。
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

# 升级（STAGES 输出状态流转，TEMP_FILE/TEMP_CLEANED 用于验证临时文件策略）
& $exe --cli software upgrade trae --offline
& $exe --cli software upgrade trae --concurrency-check
```

`software list` 输出 `CONFIG_PATH`（空 = 内置配置）、`CONFIG_STATUS`、`ROWn_SOURCE`（`static|json-api|url-redirect|github-latest`）、`ROWn_STATUS`（与界面“升级状态”列同源：`upgrade|up-to-date|unavailable|detect-failed|ignored`）等字段；`ROWn_BUTTON` 取值为 `upgrade|progress|installing|retry|completed|up-to-date|unavailable|detect-failed|restore`。`software upgrade` 额外输出 `ERROR_CODE`（`download-url-missing`、`portable-dir-missing`、`download-failed`、`extract-failed`、`apply-failed`、`busy` 等）与 `STAGES=verifying,downloading,extracting,backing-up,applying,succeeded`。

## 内置软件目录与可选只读配置

内置软件目录（检测路径、名称、版本来源、下载地址）全部编译在 exe 内，运行时不需要任何配置文件。高级用户/自动化测试可以通过 `--config <ini>` 或 GUI 的 `--config` 参数提供一份**外部只读** INI（程序只读取，绝不创建或写回；文件不存在时自动回退内置目录），格式如下：

```ini
[detect]
; roots=...        替换默认检测根目录（分号分隔）
; customRoots=...  在默认根目录之外追加自定义检测路径
customRoots=D:\MyTools
discover=1        ; 0=不扫描根目录发现未配置软件
catalog=1         ; 0=只使用本文件中定义的 [software.*]
schemaVersion=2   ; 配置结构版本（旧版自动生成的配置会自动合并新版检测路径与升级源）

[software.cursor]
name=Cursor
path1=%LOCALAPPDATA%\Programs\cursor\Cursor.exe
path2=D:\Common\CodeTools\Cursor\Cursor.exe
portableDir=       ; 留空=检测到的安装目录
requireElectron=1
versionSource=url-redirect   ; static | json-api | url-redirect | github-latest
versionUrl=https://api2.cursor.sh/updates/download/golden/win32-x64-user/cursor/latest
downloadUrl=https://api2.cursor.sh/updates/download/golden/win32-x64-user/cursor/latest
```

- `versionSource=json-api` 时可用 `jsonVersionField`/`jsonUrlField` 指定 JSON/YAML 字段（如 CodeBuddy/WorkBuddy 的 `version`/`url`，DeepSeek Harness 的 `version`）。
- `versionSource=github-latest` 时填 `versionUrl=.../releases/latest`、`tagPrefix`（如 `v`、`kimi-code-desktop@`）和 `assetTemplate`（可用 `{version}` 占位）；只取版本、下载地址固定时可填 `downloadUrl` 而不填 `assetTemplate`（Hermes 即如此）。
- `versionSource=static` 表示下载地址手工维护、最新版本显示“未知”，但仍可点击升级。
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

- `bin\electron-builder-checked.exe`：4,053,504 字节，SHA-256 `D88CDA21996A394B62A3745F49DDF97A774BB074405ED0DA28C641D9BB4F1DE7`
- 构建：MSVC x64，`/Brepro` 可复现构建（连续两次构建哈希一致）。
- 自动化测试：`tests\run-tests.ps1`（两个测试安装包均存在时为 21 项基础检查，含图标、NSIS 与 Inno/Cursor 检测；本机未放置测试安装包时为 14 项）；加 `-Full` 会额外用两种引擎完整解包 NSIS 安装包，并完整解包、校验 Inno 安装包（共 31 项，NSIS 两种引擎各解出 7,811 个文件，Cursor 解出 13,018 个文件）。
- 软件检测/升级测试：`tests\run-software-tests.ps1`（本机实测 143 项，覆盖内置目录、缺失/非法/旧版配置回退与迁移、单软件失败隔离、版本未知、状态流转、下载失败不进入解包、升级成功刷新版本、临时文件清理、备份可恢复、并发拦截、便携零残留，以及单窗口“两个标签页 / 原界面控件保留 / 列表嵌入”、默认与缩放后无横向滚动条、自定义检测路径弹框居中、仅点击名称文字打开目录、会话内忽略与重新检测、当前版本取产品版本、“当前版本/最新版本”只显示前三位且显示相同时统一显示“已是最新”（不再出现“空闲”）、界面升级后状态栏显示刷新后的新版本；加 `-Online` 会额外验证 Cursor/CodeBuddy/OpenCode/Zed/Trae/EdgeEver/WorkBuddy/Qoder/DeepSeek Harness/Hermes 的在线版本来源，共 164 项）。界面另已通过窗口截图验证（`tests\screenshots\`）：安装包标签页、软件标签页默认列表、加载中、空结果、部分失败、大窗口自适应布局、旧配置迁移、内置目录便携界面；并实测点击软件名称可打开所在文件夹。
- 可用 `-Installer <路径>`、`-InnoInstaller <路径>` 指定测试安装包；文件不存在时对应测试会跳过。
- 便携性另已单独验证：把 `LOCALAPPDATA`/`TEMP` 指向全新空目录后启动 GUI（打开软件标签页）、关闭，目标目录无任何文件；CLI 运行后 `%TEMP%` 无 `electron-builder-checked-*` 残留；exe 目录不产生任何新文件。

## 与 version.dll 便携 shim 的配合

便携化应用默认由 `version.dll` 禁用官方自动更新（把 `resources\app-update.yml` 改名为 `.off`）。升级流程：

```text
下载官方安装包
  → electron-builder-checked 检测并解包
  → 应用到便携目录（保留 data、version.dll、portable.ini）
  → 启动应用（新包内的 app-update.yml 会由 version.dll 在下次启动时再次禁用）
```

## 已知限制

- 自动识别范围以 electron-builder NSIS、Inno Setup、普通 7z / zip（CLI 模式）为主；Squirrel.Windows、Forge 等其它打包器暂不保证。
- Inno Setup 当前实现覆盖 4.0.0–6.4.1 的数据版本，已完整实测 6.4.0.1 / LZMA2（Cursor 3.32.4）；其余历史版本与分卷场景未逐一实测。6.4.3 及更新数据版本会明确报告“不支持的数据版本”，不会再报含糊的 7z/NSIS 错误。
- 加密的 Inno Setup 文件暂不支持解密，检测时会给出明确原因。
- 进程内引擎与外部引擎都需要可写的 `%TEMP%`（用于本次会话的引擎临时目录）；若系统策略禁止写入临时目录，解包/升级会失败并给出原因。
- 外部 7za.exe 模式没有逐文件百分比进度（显示为等待态）；7z.dll 模式有进度百分比。
- 单文件 exe 目前未做数字签名；分发时建议自行签名，并从官方来源获取安装包。
- 覆盖升级不删除旧版本遗留文件；如需要干净安装，请先删除目标目录中的应用文件（保留 data 等）再覆盖。
- 软件检测默认只扫描检测根目录的一层子目录；未列入内置目录且不在检测根目录内的软件，需要通过 `--config` 提供只读配置（`[software.<id>]`，`path1..path8`），程序不会生成配置文件。
- `versionSource=static` 的软件最新版本显示“未知”，升级使用配置中的固定下载地址；`versionSource=url-redirect` 从下载重定向文件名解析版本，若上游改变了文件名格式会转为“未知”而不是误报。
- 检测到的“默认安装”与“便携目录”副本会各自成为一行（名称后带“（默认安装）/（便携目录）”），升级只作用于该行对应的目录。
- 内置目录中的 Kimi Code 来自 GitHub `releases/latest`（当前为 1.5.1），本机安装版本较新时会显示“已是最新”而不会降级；如需跟随其它更新渠道，需通过 `--config` 覆盖。
- Trae 更新接口需要客户端标识参数（`mid`/`did`/`uid` 等匿名遥测 ID，现已写入内置目录）并固定用 `appVersion=0.0.1` 查询以始终拿到最新清单；若官方调整接口参数，需要通过 `--config` 覆盖 `versionUrl`。Trae 的安装包 URL 与产品版本来自同一接口（`appVersion` + 分区 `x64` 下载地址）。
- WorkBuddy 使用官方 `?platform=workbuddy-win32-x64-user` 接口（当前返回 5.11.3.43806934，下载为 `WorkBuddy-win32-x64-user-*.exe`）；本机安装版本为 5.11.3.0，两列均显示为 `5.11.3`，因此按钮显示“已是最新”且不可点击（构建号差异不再触发升级）。
- 升级判断基于“展示版本”（前三位）。若某软件只更新了第 4 段构建号而前三位不变，界面不会再提供升级；需要强制升级时可使用 `--cli software upgrade <id>` 显式执行。
- Qoder CN IDE 的最新版本来自官方 CN 更新通道（当前为 1.42.1，与安装版本一致时显示“已是最新”）；其版本号与 VS Code 内核版本（1.106.3）不同。
- Hermes Desktop 的“当前版本”来自 `resources\install-stamp.json`：发布版直接读 `displayVersion`/`baseVersion`/`tag`；本地源码构建（如本机 `D:\Hermes Desktop\hermes-agent\...\win-unpacked`，exe 无版本资源、package.json 未打包）则用 stamp 中的 commit 向上查找同 commit 的源码仓库 `install-stamp.json`，读取其 `displayVersion`（本机为 `0.23.5`）。“最新版本”由 GitHub `NousResearch/hermes-agent` releases/latest 提供；两者一致时显示“已是最新”。
- “当前版本”和“最新版本”列都为普通数字版本保留前三位（版本比较使用完整值）；带 `-rc`/`+build` 后缀的版本保持完整显示。
- 单实例限制基于当前登录会话的命名互斥量：同一用户会话只能运行一个 GUI 实例（重复启动会激活已有窗口并立即退出）；不同 Windows 用户可各自运行一个；`--cli` 命令行不参与该限制，便于自动化与并发测试。
- 绝对便携的直接取舍：忽略状态与本次运行的自定义检测路径不跨重启保存；如需持久化，请保留旧版本或改用 `--config` 显式传入配置。
- 旧版本（本改造之前）可能在 `%LOCALAPPDATA%\electron-builder-checked\` 留下 `software.ini`、`software-ignore.ini`、`7z.dll`、`licenses\`；当前 exe 不再读取或使用它们，可手动删除该目录。

## Electron 桌面应用（Electron + electron-builder + TypeScript）

仓库原先只有 C++/Win32 便携引擎；本次按“缺少技术栈则补齐”的要求，在同一仓库根目录新增了 Electron + TypeScript 桌面应用，C++ 源码保持不变。

### 目录与脚本

```text
package.json                 Electron 应用与唯一版本来源（version: x.y.z）
electron/main.ts             主进程：app.getVersion()、IPC、URL 白名单、窗口
electron/preload.ts          contextBridge 暴露 getVersion / openExternal / 窗口控制
renderer/index.html + src/   渲染进程界面（标题版本位、标签行作者/GitHub 图标）
shared/                      IPC 常量、共享类型、URL 白名单、全局 window 声明
scripts/lib/version.ts       版本解析/递增/提交判定/CHANGELOG 生成（纯函数）
scripts/release.ts           release:patch|minor|major 发布脚本
scripts/check-version-tag.ts 校验 package.json 版本与 vX.Y.Z tag 一致
scripts/release-notes.ts     从 CHANGELOG 生成 Release 说明
tests/                       Vitest 单元测试与组件状态测试
.github/workflows/release.yml GitHub Actions 构建与发布
```

常用命令：

```powershell
npm ci
npm run typecheck
npm test
npm run build
npm run dist          # Windows NSIS 安装包 -> release/electron-builder-checked-x.y.z-setup.exe
npm start             # 构建后启动 Electron 应用
```

### 版本规则

- `package.json` 的 `version` 是**唯一事实来源**；格式严格 `x.y.z`（不允许 `v` 前缀、`1.2`、`1.2.3.4` 或字母）。
- `npm run release:patch|minor|major`：读取自上一个 tag 以来的提交，存在 `BREAKING CHANGE` 或 `type!:` 时升 major，存在 `feat:` 时至少升 minor，否则按请求/补丁递增；随后更新 `package.json` 与 `package-lock.json`、生成 CHANGELOG 条目、`git commit`、打 `vX.Y.Z` tag。发布后执行 `git push origin main --follow-tags`。
- tag 固定为 `vX.Y.Z`；安装包名为 `electron-builder-checked-X.Y.Z-setup.exe`；Release 标题为 `vX.Y.Z`。
- 运行期主进程用 `app.getVersion()` 读取版本，经 preload 暴露为异步接口；构建时通过 Vite/esbuild `define` 注入 `__APP_VERSION__` 作为后备来源，界面代码不硬编码版本字符串。读取失败返回 `{ok:false,error}`，标题版本位隐藏且仅 `console.warn`。

### 界面与安全

- 自定义标题栏左上角：应用标题后紧跟版本号（同一行垂直居中，版本号字号更小、次要色，格式 `vX.Y.Z`）；加载期间标题立即渲染、版本位留空不抖动。
- 标签行最右侧：`作者：indextank` 与 GitHub 图标；图标带 `aria-label`、可键盘聚焦（Enter/空格）、有悬停态。
- 版本接口与 `openExternal` 接口在 `shared/contracts.ts` 定义共享类型，`shared/globals.d.ts` 提供 `window.api` 声明；IPC 通道名集中在 `shared/channels.ts`；TypeScript strict、无 `any`。
- `contextIsolation: true`、`nodeIntegration: false`；渲染进程不能访问 `shell`。主进程仅允许 `openExternal('https://github.com/indextank/electron-builder-checked')`，校验失败或调用失败返回可见提示；点击后短暂禁用按钮防重复打开。

### 测试与发布流水线

- 单元测试覆盖：版本解析/递增/升级类型判定/CHANGELOG 生成（含非法输入）、URL 白名单；组件测试覆盖标题版本位与作者栏的加载中、成功、失败三种状态，共 39 个用例。
- GitHub Actions（`.github/workflows/release.yml`）：push 到 `main` 或 `workflow_dispatch` 触发，`contents: write`；依次检出、安装 Node 22 与依赖、校验版本与 tag、类型检查、单元测试、electron-builder 打 NSIS、校验安装包名称、生成发布说明、用 GitHub CLI 创建/更新 `vX.Y.Z` Release 并上传 exe。缺少 token、依赖安装、类型检查、测试、打包或上传失败都会以非零状态退出并输出明确原因。

