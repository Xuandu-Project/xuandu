cmake_minimum_required(VERSION 3.24)

project(xuandu_qt
  VERSION 0.1.0
  DESCRIPTION "云画 - 文物修复软件 (Qt 6 / C++20)"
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
  Network
  OpenGL
  OpenGLWidgets
)
find_package(TIFF REQUIRED)
find_package(lcms2 CONFIG REQUIRED)

qt_standard_project_setup()

# 纯核心逻辑层（路由元数据、线程/配置/日志基建、布局与视口相机数学，不依赖 Qt Gui/Widgets）
add_library(xuandu_core STATIC
  src/app/AppRoutes.h
  src/app/AppRoutes.cpp
  src/core/config/AiSettings.h
  src/core/config/AiSettings.cpp
  src/core/config/MemoryBudget.h
  src/core/config/MemoryBudget.cpp
  src/core/io/Lz4Codec.h
  src/core/io/Lz4Codec.cpp
  src/core/io/YunhuaTileStore.h
  src/core/io/YunhuaTileStore.cpp
  src/core/logging/Logger.h
  src/core/logging/Logger.cpp
  src/core/threading/ParallelFor.h
  src/core/threading/ParallelFor.cpp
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

# 纯图像算法与解码核心层（BigTIFF 分块金字塔、lcms2 ICC 色彩管理、选区、污点修复与仿制图章，零业务页面与 Widgets 依赖）
add_library(xuandu_imaging STATIC
  src/core/imaging/ImagingTypes.h
  src/core/imaging/AiRestorationEngine.h
  src/core/imaging/AiRestorationEngine.cpp
  src/core/imaging/CloneStampEngine.h
  src/core/imaging/CloneStampEngine.cpp
  src/core/imaging/ColorAdjustmentEngine.h
  src/core/imaging/ColorAdjustmentEngine.cpp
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
  src/core/imaging/ImageExporter.h
  src/core/imaging/ImageExporter.cpp
  src/core/imaging/PatchMatchInpainter.h
  src/core/imaging/PatchMatchInpainter.cpp
  src/core/imaging/PoissonBlender.h
  src/core/imaging/PoissonBlender.cpp
  src/core/imaging/SelectionMask.h
  src/core/imaging/SelectionMask.cpp
  src/core/imaging/SpotHealingEngine.h
  src/core/imaging/SpotHealingEngine.cpp
  src/core/imaging/TiledImagePyramid.h
  src/core/imaging/TiledImagePyramid.cpp
  src/core/imaging/ViewportResampler.h
  src/core/imaging/ViewportResampler.cpp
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

# 文档模型层（图层树、选区状态、浮动选区、局部合成与撤销/重做历史栈，不依赖 Qt Widgets）
add_library(xuandu_document STATIC
  src/pages/painting-restoration/PaintingTypes.h
  src/pages/painting-restoration/LayerCompositor.h
  src/pages/painting-restoration/LayerCompositor.cpp
  src/pages/painting-restoration/PaintingDocumentModel.h
  src/pages/painting-restoration/PaintingDocumentModel.cpp
  src/pages/painting-restoration/BackgroundSaveManager.h
  src/pages/painting-restoration/BackgroundSaveManager.cpp
  src/pages/painting-restoration/YunhuaProjectSerializer.h
  src/pages/painting-restoration/YunhuaProjectSerializer.cpp
)

target_link_libraries(xuandu_document PUBLIC
  xuandu_imaging
)

# 渲染层（OpenGL 3.3 Core 视口流式瓦片表面、GLSL 着色器与纯 2D 叠加层绘制器）
add_library(xuandu_render STATIC
  src/app/AppTheme.h
  src/app/AppTheme.cpp
  src/render/CanvasShaders.h
  src/render/CanvasOverlayRenderer.h
  src/render/CanvasOverlayRenderer.cpp
  src/pages/painting-restoration/components/PaintingGpuSurface.h
  src/pages/painting-restoration/components/PaintingGpuSurface.cpp
)

target_link_libraries(xuandu_render PUBLIC
  xuandu_document
  Qt6::Widgets
  Qt6::OpenGL
  Qt6::OpenGLWidgets
)

# 桌面 UI 壳层与页面模块
add_library(xuandu_app STATIC
  src/app/AppStyleSheets.h
  src/app/AppStyleSheets.cpp
  src/app/MainWindow.h
  src/app/MainWindow.cpp
  src/components/AiSettingsDialog.h
  src/components/AiSettingsDialog.cpp
  src/components/ImageProgressDialog.h
  src/components/ImageProgressDialog.cpp
  src/components/TaskProgressRunner.h
  src/components/TaskProgressRunner.cpp
  src/core/ai/QwenImageEditClient.h
  src/core/ai/QwenImageEditClient.cpp
  src/pages/home/HomePage.h
  src/pages/home/HomePage.cpp
  src/pages/painting-restoration/PaintingWorkspace.h
  src/pages/painting-restoration/PaintingWorkspace.cpp
  src/pages/painting-restoration/components/ColorWheel.h
  src/pages/painting-restoration/components/ColorWheel.cpp
  src/pages/painting-restoration/components/ColorCalibrationInfoDialog.h
  src/pages/painting-restoration/components/ColorCalibrationInfoDialog.cpp
  src/pages/painting-restoration/components/ColorRangeDialog.h
  src/pages/painting-restoration/components/ColorRangeDialog.cpp
  src/pages/painting-restoration/components/CurveEditorWidget.h
  src/pages/painting-restoration/components/CurveEditorWidget.cpp
  src/pages/painting-restoration/components/PaintingInspector.h
  src/pages/painting-restoration/components/PaintingInspector.cpp
  src/pages/painting-restoration/components/inspector/InspectorCardUtils.h
  src/pages/painting-restoration/components/inspector/InspectorCardUtils.cpp
  src/pages/painting-restoration/components/inspector/MoveInspectorCard.h
  src/pages/painting-restoration/components/inspector/MoveInspectorCard.cpp
  src/pages/painting-restoration/components/inspector/LassoInspectorCard.h
  src/pages/painting-restoration/components/inspector/LassoInspectorCard.cpp
  src/pages/painting-restoration/components/inspector/SelectionTransformInspectorCard.h
  src/pages/painting-restoration/components/inspector/SelectionTransformInspectorCard.cpp
  src/pages/painting-restoration/components/inspector/CloneStampInspectorCard.h
  src/pages/painting-restoration/components/inspector/CloneStampInspectorCard.cpp
  src/pages/painting-restoration/components/inspector/SpotHealingInspectorCard.h
  src/pages/painting-restoration/components/inspector/SpotHealingInspectorCard.cpp
  src/pages/painting-restoration/components/inspector/AiRestorationInspectorCard.h
  src/pages/painting-restoration/components/inspector/AiRestorationInspectorCard.cpp
  src/pages/painting-restoration/components/inspector/ColorCalibrationInspectorCard.h
  src/pages/painting-restoration/components/inspector/ColorCalibrationInspectorCard.cpp
  src/pages/painting-restoration/components/inspector/EyedropperInspectorCard.h
  src/pages/painting-restoration/components/inspector/EyedropperInspectorCard.cpp
  src/pages/painting-restoration/components/PaintingCanvas.h
  src/pages/painting-restoration/components/PaintingCanvas.cpp
  src/pages/painting-restoration/tools/ICanvasTool.h
  src/pages/painting-restoration/tools/CloneStampTool.h
  src/pages/painting-restoration/tools/CloneStampTool.cpp
  src/pages/painting-restoration/tools/ColorRangeTool.h
  src/pages/painting-restoration/tools/ColorRangeTool.cpp
  src/pages/painting-restoration/tools/EyedropperTool.h
  src/pages/painting-restoration/tools/EyedropperTool.cpp
  src/pages/painting-restoration/tools/LassoTool.h
  src/pages/painting-restoration/tools/LassoTool.cpp
  src/pages/painting-restoration/tools/MoveTool.h
  src/pages/painting-restoration/tools/MoveTool.cpp
  src/pages/painting-restoration/tools/SelectionTransformTool.h
  src/pages/painting-restoration/tools/SelectionTransformTool.cpp
  src/pages/painting-restoration/tools/SpotHealingTool.h
  src/pages/painting-restoration/tools/SpotHealingTool.cpp
  src/pages/painting-restoration/components/PaintingTools.h
  src/pages/painting-restoration/components/PaintingTools.cpp
  src/pages/painting-restoration/components/LayerTrackPanel.h
  src/pages/painting-restoration/components/LayerTrackPanel.cpp
)

target_link_libraries(xuandu_app PUBLIC
  xuandu_render
  Qt6::Network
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
  add_executable(xuandu_imaging_tests
    tests/imaging/imaging_core_tests.cpp
  )
  target_include_directories(xuandu_imaging_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
  target_link_libraries(xuandu_imaging_tests PRIVATE xuandu_imaging TIFF::TIFF)
  add_test(NAME xuandu_imaging_tests COMMAND xuandu_imaging_tests)

  add_executable(xuandu_document_tests
    tests/document/document_model_tests.cpp
  )
  target_include_directories(xuandu_document_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
  target_link_libraries(xuandu_document_tests PRIVATE xuandu_document TIFF::TIFF)
  add_test(NAME xuandu_document_tests COMMAND xuandu_document_tests)

  add_executable(xuandu_home_tests
    tests/home_page_test.cpp
  )
  target_link_libraries(xuandu_home_tests PRIVATE xuandu_app)
  add_test(NAME xuandu_home_tests COMMAND xuandu_home_tests)

  add_executable(xuandu_painting_tests
    tests/painting_workspace_test.cpp
  )
  target_include_directories(xuandu_painting_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
  target_link_libraries(xuandu_painting_tests PRIVATE xuandu_app TIFF::TIFF)
  add_test(NAME xuandu_painting_tests COMMAND xuandu_painting_tests)
endif()
