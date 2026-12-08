cmake_minimum_required(VERSION 3.24)

project(xuandu_qt
  VERSION 0.1.0
  DESCRIPTION "玄牍 - 文物修复软件 (Qt 6 / C++20)"
  LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# 仅链接 LGPLv3 授权模块，避免引入 Qt Charts / Qt Quick 3D 等 GPLv3 专用模块
find_package(Qt6 6.8 REQUIRED COMPONENTS
  Core
  Gui
  Widgets
  OpenGL
  OpenGLWidgets
)
find_package(TIFF REQUIRED)
find_package(lcms2 CONFIG REQUIRED)

qt_standard_project_setup()

# 纯核心逻辑层（路由元数据、布局与视口相机数学，不依赖 Qt Gui/Widgets）
add_library(xuandu_core STATIC
  src/app/AppRoutes.h
  src/app/AppRoutes.cpp
  src/pages/home/HomeLayoutMetrics.h
  src/pages/home/HomeLayoutMetrics.cpp
  src/pages/painting-restoration/PaintingLayoutMetrics.h
  src/pages/painting-restoration/PaintingLayoutMetrics.cpp
  src/pages/painting-restoration/ViewportCamera.h
  src/pages/painting-restoration/ViewportCamera.cpp
)

target_include_directories(xuandu_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(xuandu_core PUBLIC
  Qt6::Core
)

if(MSVC)
  target_compile_options(xuandu_core PUBLIC /utf-8 /W4)
else()
  target_compile_options(xuandu_core PUBLIC -Wall -Wextra)
endif()

# 图像与文档核心层（解码、大图像代理尺寸、多级 Mipmap 金字塔、仿制图章引擎与图层文档模型，不依赖 Qt Widgets）
add_library(xuandu_imaging STATIC
  src/core/imaging/CloneStampEngine.h
  src/core/imaging/CloneStampEngine.cpp
  src/core/imaging/ColorManagement.h
  src/core/imaging/ColorManagement.cpp
  src/core/imaging/ColorRangeEngine.h
  src/core/imaging/ColorRangeEngine.cpp
  src/core/imaging/GpuProbe.h
  src/core/imaging/GpuProbe.cpp
  src/core/imaging/ImageSurface.h
  src/core/imaging/ImageSurface.cpp
  src/core/imaging/ImageLoader.h
  src/core/imaging/ImageLoader.cpp
  src/core/imaging/SelectionMask.h
  src/core/imaging/SelectionMask.cpp
  src/core/imaging/SpotHealingEngine.h
  src/core/imaging/SpotHealingEngine.cpp
  src/core/imaging/TiledImagePyramid.h
  src/core/imaging/TiledImagePyramid.cpp
  src/core/imaging/ViewportResampler.h
  src/core/imaging/ViewportResampler.cpp
  src/pages/painting-restoration/PaintingTypes.h
  src/pages/painting-restoration/PaintingDocumentModel.h
  src/pages/painting-restoration/PaintingDocumentModel.cpp
)

target_link_libraries(xuandu_imaging PUBLIC
  xuandu_core
  Qt6::Gui
  TIFF::TIFF
  lcms2::lcms2
)
if(WIN32)
  target_link_libraries(xuandu_imaging PRIVATE gdi32)
endif()

# 桌面 UI 壳层与页面模块
add_library(xuandu_app STATIC
  src/app/AppTheme.h
  src/app/AppTheme.cpp
  src/app/MainWindow.h
  src/app/MainWindow.cpp
  src/components/ImageProgressDialog.h
  src/components/ImageProgressDialog.cpp
  src/components/TaskProgressRunner.h
  src/components/TaskProgressRunner.cpp
  src/pages/home/HomePage.h
  src/pages/home/HomePage.cpp
  src/pages/painting-restoration/PaintingWorkspace.h
  src/pages/painting-restoration/PaintingWorkspace.cpp
  src/pages/painting-restoration/components/ColorWheel.h
  src/pages/painting-restoration/components/ColorWheel.cpp
  src/pages/painting-restoration/components/ColorRangeDialog.h
  src/pages/painting-restoration/components/ColorRangeDialog.cpp
  src/pages/painting-restoration/components/PaintingInspector.h
  src/pages/painting-restoration/components/PaintingInspector.cpp
  src/pages/painting-restoration/components/PaintingCanvas.h
  src/pages/painting-restoration/components/PaintingCanvas.cpp
  src/pages/painting-restoration/components/PaintingGpuSurface.h
  src/pages/painting-restoration/components/PaintingGpuSurface.cpp
  src/pages/painting-restoration/components/PaintingTools.h
  src/pages/painting-restoration/components/PaintingTools.cpp
  src/pages/painting-restoration/components/LayerTrackPanel.h
  src/pages/painting-restoration/components/LayerTrackPanel.cpp
)

target_link_libraries(xuandu_app PUBLIC
  xuandu_imaging
  Qt6::Widgets
  Qt6::OpenGL
  Qt6::OpenGLWidgets
)

qt_add_executable(xuandu_qt
  src/main.cpp
)

target_link_libraries(xuandu_qt PRIVATE xuandu_app)

set_target_properties(xuandu_qt PROPERTIES
  WIN32_EXECUTABLE TRUE
  MACOSX_BUNDLE TRUE
)

include(CTest)
if(BUILD_TESTING)
  add_executable(xuandu_home_tests
    tests/home_page_test.cpp
  )
  target_link_libraries(xuandu_home_tests PRIVATE xuandu_app)
  add_test(NAME xuandu_home_tests COMMAND xuandu_home_tests)

  add_executable(xuandu_painting_tests
    tests/painting_workspace_test.cpp
  )
  target_link_libraries(xuandu_painting_tests PRIVATE xuandu_app TIFF::TIFF)
  add_test(NAME xuandu_painting_tests COMMAND xuandu_painting_tests)
endif()
