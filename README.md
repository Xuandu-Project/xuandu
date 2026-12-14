# 云画 (Qt 6 / C++20)

## 环境路径

- **Qt 6.8.3 (MSVC 2022 64-bit, LGPLv3)**：`C:\Qt\6.8.3\msvc2022_64`
- **vcpkg**：`C:\vcpkg`
- **构建工具**：Visual Studio 2022 Community (MSVC v143 + CMake + Ninja)

## 命令行构建与运行

在「Developer PowerShell for VS 2022」中（或先执行 `vcvars64.bat`）：

```powershell
cmake --preset debug
cmake --build --preset debug
$sourceName = Split-Path -Leaf (Get-Location).Path
$app = Join-Path $env:LOCALAPPDATA "Xuandu\build\$sourceName\debug\xuandu_qt.exe"
C:\Qt\6.8.3\msvc2022_64\bin\windeployqt.exe --debug $app
& $app
```

## IDE 打开方式

- **CLion / VS Code / Visual Studio 2022**：直接打开本目录，自动识别 `CMakePresets.json`，选择 `Windows MSVC Debug (Qt 6.8.3)` 即可一键编译调试。
- **Qt Creator**：打开 `CMakeLists.txt`，选择 `MSVC 2022 64-bit` Kit。

### Windows 调试时无法保存项目

如果源码目录带有可继承的低完整性标记，目录中生成的程序可能受 [Windows 强制完整性控制](https://learn.microsoft.com/zh-cn/windows/win32/secauthz/mandatory-integrity-control) 限制，即使从 IDE 启动也无法写入桌面等普通用户目录。可以用 `icacls .\build\debug\xuandu_qt.exe` 检查旧程序是否带有 `Low Mandatory Level`。

`debug` 预设将构建目录放在 `%LOCALAPPDATA%\Xuandu\build\<源码目录名>\debug`。已有工程首次切换时，在 IDE 中重新加载 CMake 预设并运行 `xuandu_qt` 目标。若 IDE 固定了可执行文件路径，请改为新目录下的程序。

同一台电脑上如果有多份同名源码目录，可在 `CMakeUserPresets.json` 中继承 `debug`，为每份源码指定不同的 `binaryDir`，避免共用 CMake 缓存。

## 商业闭源 LGPLv3 合规提示

1. `CMakeLists.txt` 仅允许链接 LGPLv3 模块（Core / Gui / Widgets / OpenGL / OpenGLWidgets 等），勿引入 GPL 专用模块（如 Qt Charts / Qt Quick 3D）。
2. 发布时通过 `windeployqt` 动态分发 Qt DLL，不静态链接 Qt。
3. 随安装包附带 LGPLv3 / GPLv3 声明并在「关于」页标注 Qt 版本与源码获取方式。
