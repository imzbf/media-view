# MediaView

面向 macOS 和 Windows 的本地图片与视频查看器，提供文件夹浏览、照片选片、原图导出和重复媒体检查。媒体预览、选片记录与重复分析均在本机处理。

## 功能

- 浏览图片、GIF 和视频，支持缩略条、文件名搜索、文件信息、名称及修改时间排序。
- 缩放、拖动、旋转和镜像图片；视频支持首帧暂停、时间线定位、音量与静音。
- 用“待选、入选、跳过”整理照片，支持撤销重做、筛选、入选网格和自动保存。
- 导出入选原图，保留原文件内容和元数据，同名文件自动添加序号。
- 检查完全重复与疑似重复的照片、视频，逐组选择保留版本，经确认后将副本移到回收站或废纸篓。

两端使用各自的原生界面和系统媒体组件。窗口、菜单、文件对话框遵循对应平台习惯；可解码格式及色彩呈现可能因系统和解码器而异。

## 平台与媒体格式

| 平台 | 目标系统 | 实现 |
| --- | --- | --- |
| macOS | macOS 13 及以上，Apple Silicon / Intel | Swift、AppKit、ImageIO、AVFoundation |
| Windows | Windows 10 22H2 / Windows 11，x64 | C++、Win32、Direct2D、WIC、Media Foundation |

图片类型包括 JPEG、PNG、GIF、TIFF、WebP、HEIC/HEIF 和相机 RAW；视频容器包括 MP4、MOV、M4V。能否打开取决于系统对具体编码、格式和相机型号的支持。

Windows 的 HEIF/HEIC、HEVC、WebP 和 RAW 可能需要相应系统扩展。缺少解码能力时，应用提供提示、安装指引与重试入口，不自动下载扩展。Windows N 的视频功能需要 Media Feature Pack。应用无需预装 .NET、VLC、FFmpeg 或 Visual C++ Redistributable。

RAW 嵌入预览会明确标识；嵌入预览或无法确认原图质量的输出不用于相似查重。不能解码的文件仍可参与按完整文件内容的完全重复检查，已经入选的文件仍可导出。

## 安装与运行

### macOS

下载对应架构的 `MediaView-<版本>-arm64.dmg` 或 `MediaView-<版本>-x86_64.dmg`，打开后将 MediaView 拖入 Applications。

默认 DMG 构建使用 ad-hoc 签名，未经过 Apple 公证，首次打开时可能出现系统安全提示。

### Windows

运行 `MediaView-<版本>-windows-x64-setup.exe` 按当前用户安装，或将 `MediaView-<版本>-windows-x64.zip` 解压到独立文件夹后运行 `MediaView.exe`。

安装器注册“打开方式”候选，不更改默认应用。选片和重复检查记录位于 `%LOCALAPPDATA%\MediaView`，卸载会保留这些记录。开发或隔离运行时，可通过 `MEDIAVIEW_DATA_DIR` 指定其他记录目录。

## 使用

将文件或文件夹拖入窗口，或通过“文件 → 打开…”选择媒体。浏览默认包含子文件夹，可在“查看 → 包含子文件夹”中切换。

图片可使用滚轮缩放；放大后按住左键拖动，也可按住空格从画布留白处拖动。预览中的旋转和镜像不会改写原文件。视频打开后停在首帧，按空格播放或暂停。

### 选片与导出

打开照片文件夹，选择“选片 → 开始选片”。选片范围包含该文件夹及其子目录中的图片。

- 按 `P` 入选、`X` 跳过、`U` 恢复待选。跳过只做标记，不删除文件；默认标记后自动下一张，可关闭。
- 在“全部、待选、入选、跳过”间切换。“入选”提供网格预览；从入选中移除会恢复待选。
- 选片状态自动保存。重新打开同一目录后可继续；目录移动或改名后会作为新目录处理。保存失败时可重试。
- “导出入选原图”会新建输出文件夹并复制原文件。预览方向变换不写入副本；导出可取消，已完成的副本保留，失败或缺失文件会单独列出。

### 重复检查

选择“文件 → 检查重复照片与视频…”，检查当前文件夹及全部子目录。

“完全重复”表示整个文件内容相同；“疑似重复”用于辅助核对压缩、缩放、改格式或转码后的相同画面。疑似结果需要人工复核，不判断裁剪、水印、滤镜或视频片段是否同源，也不比较音频指纹。多帧图片只参与完全重复检查。

应用默认不勾选清理项。可以逐项勾选，或选择保留一个版本并勾选其余副本；每组至少保留一份。清理前会展示文件清单，并重新检查文件和保留件是否变化。确认后文件进入系统回收站或废纸篓。

审核决定和查看位置自动保存，重新检查后恢复仍有效的选择。检查和清理均可取消，已完成的回收操作不会自动撤销。返回浏览或选片后可继续之前的工作区。

## 常用快捷键

下表中 `主键` 表示 macOS 的 `⌘` 或 Windows 的 `Ctrl`；选片快捷键在选片模式下生效。

| 操作 | 快捷键 |
| --- | --- |
| 打开文件 / 文件夹 | 主键 + O / 主键 + Shift + O |
| 上一项 / 下一项 | ← / → |
| 查找文件 / 文件信息 | 主键 + F / 主键 + I |
| 适合窗口 / 原始尺寸 | 主键 + 0 / 主键 + 1 |
| 放大 / 缩小 | 主键 + + / 主键 + - |
| 向左 / 向右旋转 | 主键 + [ / 主键 + ] |
| 重新载入文件 / 刷新文件夹 | 主键 + R / 主键 + Shift + R |
| 播放 / 暂停视频 | 空格 |
| 开始 / 退出选片 | 主键 + Shift + P |
| 入选 / 跳过 / 恢复待选 | P / X / U |
| 撤销 / 重做 | 主键 + Z / 主键 + Shift + Z |
| 导出入选原图 | 主键 + Shift + E |
| 删除到回收站或废纸篓 | Windows：Delete；macOS：⌘ + ⌫ |
| 全屏 | Windows：F11；macOS：⌃ + ⌘ + F |

## 构建与测试

所有命令从仓库根目录执行。

### Windows

需要 PowerShell 7、Visual Studio 2022 Build Tools，以及“使用 C++ 的桌面开发”、Windows SDK 和 CMake 工具组件。源码使用 C++20，JSON 库已随仓库提供；安装器使用 Inno Setup。

检查工具链并构建测试：

```powershell
./Scripts/setup-windows.ps1
./Scripts/test-windows.ps1 -NoSetup
```

构建并运行 Debug 版本：

```powershell
./Scripts/native-build.ps1 -Configuration Debug
./build/windows-native/Debug/MediaView.exe
```

生成 ZIP 和安装器：

```powershell
./Scripts/build-windows.ps1 -Version 1.1.0
```

打包命令会运行测试，并在需要时下载固定版本的 Inno Setup。产物位于 `build/release`；添加 `-NoSetup` 会跳过工具准备及安装器生成，仅输出 ZIP。构建脚本会检查包内容、许可证、原生架构和文件完整性。

### macOS

需要 macOS 和 Swift 6 或更高版本的 Xcode / Command Line Tools。根目录 [Package.swift](Package.swift) 定义应用和测试目标。

```sh
swift run MediaView
./Scripts/test.sh
swift build -c release
```

构建通用应用或单架构 DMG：

```sh
./Scripts/build-universal.sh
./Scripts/build-dmg.sh --arch arm64 --version 1.1.0
```

通用应用输出为 `build/MediaView.app`，DMG 位于 `build/release`；Intel 版本将 `--arch` 改为 `x86_64`。自定义签名与公证参数见 `./Scripts/build-universal.sh --help`。

### 发布脚本测试

安装 Node.js 后执行：

```sh
node --test .github/scripts/*.test.cjs
```

## 项目结构

| 路径 | 内容 |
| --- | --- |
| [apps/macos](apps/macos) | Swift/AppKit 应用、测试与 macOS 包装资源 |
| [apps/windows](apps/windows) | CMake 工程；`include`、`src`、`tests`、`Packaging`、`third_party` |
| [shared/assets](shared/assets) | 两端共享图标 |
| [shared/test-support](shared/test-support) | 测试媒体与 Swift 资源入口 |
| [Scripts](Scripts) | 构建、测试、打包和开发工具脚本 |
| [.github](.github) | CI、发布工作流与发布脚本测试 |

## 发布

推送新的稳定版标签 `vX.Y.Z` 后，[发布工作流](.github/workflows/release.yml) 按标签提交运行测试和构建，产物包括 Apple Silicon / Intel DMG、Windows ZIP 和安装器。产物清单由 [release-manifest.json](release-manifest.json) 定义。

需要重跑时，可在 GitHub Actions 的“Release MediaView installers”中手动运行并填写已有稳定标签。工作流使用该标签的提交，已公开附件不会被覆盖。
