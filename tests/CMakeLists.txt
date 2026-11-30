# 单元测试：只编译纯数学/IO 源文件，不依赖窗口、GPU 或模型文件。
find_package(Qt6 6.9 REQUIRED COMPONENTS Test)

add_executable(ModelViewerTests
    test_core.cpp
    ../src/math/BoundingBox.cpp
    ../src/math/Camera.cpp
    ../src/math/TrackBall.cpp
    ../src/core/TriangleBvh.cpp
    ../src/core/Log.cpp
    ../src/loader/ModelExporter.cpp
    ../src/loader/ModelLoader.cpp
)

target_include_directories(ModelViewerTests PRIVATE
    "${CMAKE_SOURCE_DIR}/src"
)

target_link_libraries(ModelViewerTests PRIVATE
    Qt6::Core Qt6::Gui Qt6::Test
    assimp::assimp
)

# 校验翻译文件可加载：.qm 由 ModelViewer 目标在构建时生成
add_dependencies(ModelViewerTests ModelViewer)
target_compile_definitions(ModelViewerTests PRIVATE
    MODELVIEWER_QM_PATH="${CMAKE_BINARY_DIR}/src/modelviewer_zh_CN.qm")

# 测试程序使用控制台子系统，保证 CTest / CI 能捕获 QtTest 输出
set_target_properties(ModelViewerTests PROPERTIES WIN32_EXECUTABLE OFF)

add_test(NAME core COMMAND ModelViewerTests)

# ── 截图冒烟：启动真实程序渲染固定场景，与基线图比对 ──────────────
add_executable(ModelViewerSmoke smoke_compare.cpp)
target_link_libraries(ModelViewerSmoke PRIVATE Qt6::Core Qt6::Gui)
set_target_properties(ModelViewerSmoke PROPERTIES WIN32_EXECUTABLE OFF)

add_test(NAME smoke_screenshots
    COMMAND ModelViewerSmoke
        --app "$<TARGET_FILE:ModelViewer>"
        --baseline "${CMAKE_CURRENT_SOURCE_DIR}/baseline"
        --work "${CMAKE_CURRENT_BINARY_DIR}/smoke"
)
set_tests_properties(smoke_screenshots PROPERTIES
    TIMEOUT 180
    LABELS smoke
    RUN_SERIAL TRUE
)
