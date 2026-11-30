cmake_minimum_required(VERSION 3.21)

# ── vcpkg 工具链（Windows，找到才启用；VCPKG_ROOT 优先）────────────
# 不硬编码单一盘符：用户可能把 vcpkg 装在 D:/、C:/，或通过环境变量指定。
if(WIN32 AND NOT CMAKE_TOOLCHAIN_FILE)
    foreach(_vcpkg_root "$ENV{VCPKG_ROOT}" "D:/vcpkg" "C:/vcpkg" "C:/dev/vcpkg")
        if(_vcpkg_root AND EXISTS "${_vcpkg_root}/scripts/buildsystems/vcpkg.cmake")
            # 关闭 applocal 自动拷贝（运行时通过 PATH 提供依赖，避免某些环境的
            # PowerShell/AMSI 导致后置步骤崩溃）
            set(VCPKG_APPLOCAL_DEPS OFF CACHE BOOL "Copy vcpkg DLLs next to the app" FORCE)
            set(CMAKE_TOOLCHAIN_FILE "${_vcpkg_root}/scripts/buildsystems/vcpkg.cmake"
                CACHE FILEPATH "vcpkg toolchain" FORCE)
            message(STATUS "Using vcpkg toolchain: ${_vcpkg_root}")
            break()
        endif()
    endforeach()
endif()

project(ModelViewer VERSION 1.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ── Qt 安装位置自动探测（可用 -DQT_ROOT=... 覆盖）──────────────────
if(WIN32)
    # vcpkg 的已安装前缀（只有真实存在时才加入搜索路径）
    foreach(_vcpkg_installed
            "$ENV{VCPKG_ROOT}/installed/x64-windows"
            "D:/vcpkg/installed/x64-windows"
            "C:/vcpkg/installed/x64-windows")
        if(_vcpkg_installed AND EXISTS "${_vcpkg_installed}")
            list(APPEND CMAKE_PREFIX_PATH "${_vcpkg_installed}")
        endif()
    endforeach()
    if(NOT DEFINED QT_ROOT)
        file(GLOB _qt_kits "C:/Qt/6.*/msvc2022_64" "D:/Qt/6.*/msvc2022_64")
        if(_qt_kits)
            list(SORT _qt_kits)
            list(GET _qt_kits -1 QT_ROOT)
        endif()
    endif()
    if(DEFINED QT_ROOT AND EXISTS "${QT_ROOT}")
        message(STATUS "Using Qt from: ${QT_ROOT}")
        list(APPEND CMAKE_PREFIX_PATH "${QT_ROOT}")
    endif()
elseif(APPLE)
    list(APPEND CMAKE_PREFIX_PATH "/opt/homebrew")
endif()

# ── 依赖 ────────────────────────────────────────────────────────────
# 组件统一查找，桌面 / Android 各自按需链接：
#   桌面  ：Widgets + GuiPrivate + Network（MainWindow / 私有头 / 协作会话）
#   Android：Quick + QuickControls2 + CorePrivate（QML / Material / qandroidextras_p.h）
find_package(Qt6 6.9 REQUIRED COMPONENTS
    Core Gui Widgets Concurrent ShaderTools GuiPrivate CorePrivate Qml Quick
    QuickControls2 QuickDialogs2 Network)

# ── assimp ──────────────────────────────────────────────────────────
# 查找顺序：已安装的 SDK（vcpkg / brew / 系统包）→ 本地源码离线构建 → 联网拉源码。
# 桌面和 Android 共用同一套源码构建开关，只差 importer 白名单：
#   桌面  ：全量 importer（要覆盖 ModelLoader::isAssimpFormat 的整张格式表）
#   Android：常用格式子集（vcpkg 没有 arm64-android 包，基本只能走源码）
set(ASSIMP_LOCAL_SOURCE_DIR "" CACHE PATH
    "本地 assimp 源码目录（离线构建用；留空则自动探测 third_party/assimp*）")

find_package(assimp CONFIG QUIET)

if(NOT assimp_FOUND)
    include(FetchContent)
    set(ASSIMP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_ASSIMP_TOOLS OFF CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
    set(ASSIMP_INSTALL OFF CACHE BOOL "" FORCE)
    set(ASSIMP_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
    set(ASSIMP_NO_EXPORT ON CACHE BOOL "" FORCE)      # 只做导入，不需要 exporter
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)    # 静态链接，免 DLL 部署

    if(ANDROID)
        set(ASSIMP_BUILD_ZLIB OFF CACHE BOOL "" FORCE)   # 使用 NDK 自带 zlib
        set(ASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT OFF CACHE BOOL "" FORCE)
        set(ASSIMP_BUILD_ALL_EXPORTERS_BY_DEFAULT OFF CACHE BOOL "" FORCE)
        # 与 ModelLoader::isAssimpFormat 的常用格式子集对齐
        set(ASSIMP_BUILD_OBJ_IMPORTER ON CACHE BOOL "" FORCE)
        set(ASSIMP_BUILD_STL_IMPORTER ON CACHE BOOL "" FORCE)
        set(ASSIMP_BUILD_FBX_IMPORTER ON CACHE BOOL "" FORCE)
        set(ASSIMP_BUILD_GLTF_IMPORTER ON CACHE BOOL "" FORCE)
        set(ASSIMP_BUILD_PLY_IMPORTER ON CACHE BOOL "" FORCE)
        set(ASSIMP_BUILD_3DS_IMPORTER ON CACHE BOOL "" FORCE)
        set(ASSIMP_BUILD_COLLADA_IMPORTER ON CACHE BOOL "" FORCE)
        set(ASSIMP_BUILD_MD5_IMPORTER ON CACHE BOOL "" FORCE)
        set(ASSIMP_BUILD_BVH_IMPORTER ON CACHE BOOL "" FORCE)
        set(ASSIMP_BUILD_X_IMPORTER ON CACHE BOOL "" FORCE)
        set(ASSIMP_BUILD_SMD_IMPORTER ON CACHE BOOL "" FORCE)
        set(ASSIMP_BUILD_ASE_IMPORTER ON CACHE BOOL "" FORCE)
        set(ASSIMP_BUILD_BLEND_IMPORTER ON CACHE BOOL "" FORCE)
        set(ASSIMP_BUILD_MS3D_IMPORTER ON CACHE BOOL "" FORCE)
        set(ASSIMP_BUILD_MD2_IMPORTER ON CACHE BOOL "" FORCE)
        set(ASSIMP_BUILD_MD3_IMPORTER ON CACHE BOOL "" FORCE)
        set(ASSIMP_BUILD_AC_IMPORTER ON CACHE BOOL "" FORCE)
        set(ASSIMP_BUILD_B3D_IMPORTER ON CACHE BOOL "" FORCE)
    else()
        # 桌面保留全量 importer：OBJ/FBX/glTF/DAE/STL/3DS 以及 isAssimpFormat
        # 里列出的其它格式（ifc/off/dxf/lwo/pmx...）都要能加载
        set(ASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT ON CACHE BOOL "" FORCE)
        set(ASSIMP_BUILD_ALL_EXPORTERS_BY_DEFAULT OFF CACHE BOOL "" FORCE)
    endif()

    # 优先用本地源码（离线可用）；找不到才联网拉 v5.4.3
    if(NOT ASSIMP_LOCAL_SOURCE_DIR)
        file(GLOB _assimp_local_candidates
            "${CMAKE_CURRENT_SOURCE_DIR}/third_party/assimp"
            "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/assimp*")
        foreach(_cand ${_assimp_local_candidates})
            if(EXISTS "${_cand}/CMakeLists.txt")
                set(ASSIMP_LOCAL_SOURCE_DIR "${_cand}")
                break()
            endif()
        endforeach()
    endif()

    if(ASSIMP_LOCAL_SOURCE_DIR AND EXISTS "${ASSIMP_LOCAL_SOURCE_DIR}/CMakeLists.txt")
        message(STATUS "assimp not installed, building from local source: ${ASSIMP_LOCAL_SOURCE_DIR}")
        FetchContent_Declare(assimp SOURCE_DIR "${ASSIMP_LOCAL_SOURCE_DIR}")
    else()
        message(STATUS "assimp not installed, fetching v5.4.3 from GitHub")
        FetchContent_Declare(assimp
            GIT_REPOSITORY https://github.com/assimp/assimp.git
            GIT_TAG v5.4.3)
    endif()
    FetchContent_MakeAvailable(assimp)

    # assimp 在 MSVC 下总会把 code/res/assimp.rc 编进去（用于给 DLL 写版本信息）。
    # 静态库不需要它，而且中文版 MSVC 的 rc 输出是 "注意: 包含文件:"，
    # Ninja 的依赖扫描器（cmcldeps）按英文前缀解析会抛
    #   filesystem error: Cannot convert character sequence
    # 直接拷崩整个构建，所以这里把它从目标源文件里剔除。
    if(MSVC AND TARGET assimp)
        get_target_property(_assimp_sources assimp SOURCES)
        if(_assimp_sources)
            list(FILTER _assimp_sources EXCLUDE REGEX "assimp\\.rc$")
            set_target_properties(assimp PROPERTIES SOURCES "${_assimp_sources}")
        endif()
    endif()
endif()

qt_standard_project_setup()

# ── 子目录：桌面插件（QPluginLoader 脚本插件体系，移动端不编译）─────
if(NOT ANDROID AND NOT IOS)
    add_subdirectory(plugins_src/DemoPlugin)
endif()

add_subdirectory(src)

# ── 桌面单元测试（CTest；移动端不编译）─────────────────────────────
if(NOT ANDROID AND NOT IOS)
    enable_testing()
    add_subdirectory(tests)
endif()

# ── iOS：本轮不实现（仅保留占位，条件编译入口在 src/CMakeLists.txt）──
if(IOS)
    message(STATUS "iOS build is not implemented in this iteration (Android only)")
endif()
