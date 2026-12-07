# 玄牍 (Qt 6 / C++20)

## 环境路径

- **Qt 6.8.3 (MSVC 2022 64-bit, LGPLv3)**：`C:\Qt\6.8.3\msvc2022_64`
- **vcpkg**：`C:\vcpkg`
- **构建工具**：Visual Studio 2022 Community (MSVC v143 + CMake + Ninja)

## 命令行构建与运行

在「Developer PowerShell for VS 2022」中（或先执行 `vcvars64.bat`）：

```powershell
cmake --preset debug
cmake --build --preset debug
C:\Qt\6.8.3\msvc2022_64\bin\windeployqt.exe .\build\debug\xuandu_qt.exe
.\build\debug\xuandu_qt.exe
```

## IDE 打开方式

- **CLion / VS Code / Visual Studio 2022**：直接打开本目录，自动识别 `CMakePresets.json`，选择 `Windows MSVC Debug (Qt 6.8.3)` 即可一键编译调试。
- **Qt Creator**：打开 `CMakeLists.txt`，选择 `MSVC 2022 64-bit` Kit。

## 商业闭源 LGPLv3 合规提示

1. `CMakeLists.txt` 仅允许链接 LGPLv3 模块（Core / Gui / Widgets / OpenGL / OpenGLWidgets 等），勿引入 GPL 专用模块（如 Qt Charts / Qt Quick 3D）。
2. 发布时通过 `windeployqt` 动态分发 Qt DLL，不静态链接 Qt。
3. 随安装包附带 LGPLv3 / GPLv3 声明并在「关于」页标注 Qt 版本与源码获取方式。
