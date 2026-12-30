# Charon XR ビューア。Steam Frame（Linux ARM64）・Quest / Pico（Android）・PC 版。
#
# 既定はエンジン版（本体と同じ Scene + Chrono。src/xrviewer/EngineApp.cpp）で、Chrono が無ければ
# 物理なしの版（シーン文書を設計の姿勢のまま描く。ViewerScene / XrViewerApp）。配信・ブラウザ・AI・
# LuaJIT・OpenSSL を使わないので、本体の CMakeLists.txt とは別のプロジェクトにしてある（ソースの
# 一覧は cmake/CharonSources.cmake を共用）。同じファイルを 3 通りに使う:
#
#   * Steam Frame: CHARON_STEAM_FRAME=ON。依存のビルドと転送は docs/dev/xr-viewer.md。
#   * PC（Windows / Linux）: CharonXrViewer.exe。PC の OpenXR ランタイム（SteamVR・
#     Quest Link / Air Link）で、スタンドアロン版と同じ描画を先に確かめる。
#       cmake -S xrviewer -B build-xrviewer -G "Visual Studio 18 2026"
#       cmake --build build-xrviewer --config Release
#       build-xrviewer\Release\CharonXrViewer.exe xr_gallery
#   * Android（arm64-v8a）: libcharonxr.so（NativeActivity）。android/ の Gradle が
#     externalNativeBuild でこのファイルを呼ぶ（ANDROID が立つ）。android/README.md。
#     assets/（シーン・モデル・マテリアル）は APK に入れず、PC 版のビルドが作った
#     build-xrviewer/assets を adb push で HMD のアプリの領域へ置く（マテリアルは PC 版が
#     PC 向けとモバイル向けの両方で作る）= シーンを差し替えても APK を作り直さなくてよい。
#
# 必要な物:
#   FILAMENT_ROOT … Filament のプレビルド（PC は filament-v<版>-windows / linux、
#                   Android は filament-v<版>-android-native）。
#   third_parties/openxr（OpenXR-SDK）・third_parties/filament-bluevk・eigen・stb・cgltf・json。
cmake_minimum_required(VERSION 3.22)
project(CharonXrViewer LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(CHARON_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
set(THIRD_PARTIES_DIR "${CHARON_ROOT}/third_parties")
set(FILAMENT_VERSION "1.81.2" CACHE STRING "Filament release (must match the prebuilt)")
option(CHARON_STEAM_FRAME "Build the native Steam Frame viewer (Linux ARM64)" OFF)
if(CHARON_STEAM_FRAME)
    string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" _wiz_cpu)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT _wiz_cpu MATCHES "^(aarch64|arm64)$")
        message(FATAL_ERROR "Steam Frame requires Linux ARM64; target is ${CMAKE_SYSTEM_NAME}/${CMAKE_SYSTEM_PROCESSOR}")
    endif()
    include(CheckCXXSourceCompiles)
    check_cxx_source_compiles("
        #if !defined(__aarch64__) || !defined(__linux__) || defined(__ANDROID__)
        #error Expected Linux ARM64
        #endif
        int main() { return 0; }" CHARON_COMPILER_LINUX_ARM64)
    if(NOT CHARON_COMPILER_LINUX_ARM64)
        message(FATAL_ERROR "Steam Frame requires a Linux ARM64 compiler and sysroot")
    endif()
endif()

# ---- Filament ---------------------------------------------------------------
if(ANDROID)
    set(_wiz_filament_default "${THIRD_PARTIES_DIR}/filament-v${FILAMENT_VERSION}-android-native")
elseif(CHARON_STEAM_FRAME)
    set(_wiz_filament_default "${THIRD_PARTIES_DIR}/filament-v${FILAMENT_VERSION}-arm-linux")
elseif(WIN32)
    set(_wiz_filament_default "${THIRD_PARTIES_DIR}/filament-v${FILAMENT_VERSION}-windows")
else()
    set(_wiz_filament_default "${THIRD_PARTIES_DIR}/filament-v${FILAMENT_VERSION}-linux")
endif()
set(FILAMENT_ROOT "${_wiz_filament_default}" CACHE PATH "Filament prebuilt for the target")
# プレビルドの tgz は展開すると filament/ の下に入る版がある。
if(NOT EXISTS "${FILAMENT_ROOT}/include/filament/Engine.h" AND EXISTS "${FILAMENT_ROOT}/filament/include")
    set(FILAMENT_ROOT "${FILAMENT_ROOT}/filament")
endif()
if(NOT EXISTS "${FILAMENT_ROOT}/include/filament/Engine.h")
    message(FATAL_ERROR "XR viewer: FILAMENT_ROOT=${FILAMENT_ROOT} is not a Filament release "
                        "(no include/filament/Engine.h). See docs/dev/xr-viewer.md.")
endif()
message(STATUS "XR viewer: Filament -> ${FILAMENT_ROOT}")

# ---- PC: マテリアル（matc。PC 向けとモバイル向けの両方）と assets/ の写し -------------
# 出力先 = 実行時の assets/ の直下（Renderer は assetPath("<名前>.filamat") で読む）。
# Android 版はこの assets/ を adb push で使う（上の注記）ので、モバイル向けも作る。
if(NOT ANDROID)
    if(CHARON_STEAM_FRAME AND CMAKE_CROSSCOMPILING AND NOT MATC)
        message(FATAL_ERROR "Set MATC to the host matc executable from Filament ${FILAMENT_VERSION}")
    endif()
    if(WIN32)
        set(MATC "${FILAMENT_ROOT}/bin/matc.exe" CACHE FILEPATH "Filament material compiler")
    else()
        set(MATC "${FILAMENT_ROOT}/bin/matc" CACHE FILEPATH "Filament material compiler")
    endif()
    if(NOT EXISTS "${MATC}")
        message(FATAL_ERROR "XR viewer: matc not found at ${MATC}")
    endif()
    set(XRVIEWER_ASSET_OUT "${CMAKE_BINARY_DIR}/assets")
    file(MAKE_DIRECTORY "${XRVIEWER_ASSET_OUT}")
    add_custom_target(xrviewer_assets ALL
        COMMAND "${CMAKE_COMMAND}" -E copy_directory "${CHARON_ROOT}/assets" "${XRVIEWER_ASSET_OUT}"
        COMMENT "Copying assets/ for the XR viewer")
    file(GLOB _wiz_mats "${CHARON_ROOT}/assets/materials/*.mat")
    set(_wiz_mat_outputs "")
    foreach(_mat IN LISTS _wiz_mats)
        get_filename_component(_name "${_mat}" NAME_WE)
        set(_out "${XRVIEWER_ASSET_OUT}/${_name}.filamat")
        add_custom_command(
            OUTPUT "${_out}"
            # -a all: HMD は Vulkan だが、--check（ヘッドレス）は Filament の既定のバック
            # エンドで読むので全部入れる。-p all: PC の目とモバイル（Quest / Pico）の両方。
            COMMAND "${MATC}" -a all -p all -o "${_out}" "${_mat}"
            DEPENDS "${_mat}" "${MATC}"
            COMMENT "matc ${_name}.mat (all backends, desktop + mobile)")
        list(APPEND _wiz_mat_outputs "${_out}")
    endforeach()
    add_custom_target(xrviewer_materials ALL DEPENDS ${_wiz_mat_outputs})
    add_dependencies(xrviewer_materials xrviewer_assets)  # 写しの後で .filamat を作る
endif()

# ---- ソース（本体と同じファイル。物理・配信・エディタは使わない）----------------
set(XRVIEWER_RENDER_SOURCES
    ${CHARON_ROOT}/src/render/EnvironmentLoader.cpp
    ${CHARON_ROOT}/src/render/GltfLoader.cpp
    ${CHARON_ROOT}/src/render/ImageLoader.cpp
    ${CHARON_ROOT}/src/render/Renderer.cpp
    ${CHARON_ROOT}/src/render/RendererSettings.cpp
    ${CHARON_ROOT}/src/render/RendererLighting.cpp
    ${CHARON_ROOT}/src/render/RendererShapes.cpp
    ${CHARON_ROOT}/src/render/RendererMeshes.cpp
    ${CHARON_ROOT}/src/render/RendererLines.cpp
    ${CHARON_ROOT}/src/render/RendererOverlays.cpp
    ${CHARON_ROOT}/src/render/RendererParticles.cpp
    ${CHARON_ROOT}/src/render/RendererLiquid.cpp
    ${CHARON_ROOT}/src/render/RendererWater.cpp
    ${CHARON_ROOT}/src/render/RendererGround.cpp
    ${CHARON_ROOT}/src/render/RendererTerrain.cpp
    ${CHARON_ROOT}/src/render/RendererTerrainSurface.cpp
    ${CHARON_ROOT}/src/render/RendererTextures.cpp
    ${CHARON_ROOT}/src/render/RendererUiMeshes.cpp
    ${CHARON_ROOT}/src/render/RendererUiTextures.cpp
    ${CHARON_ROOT}/src/render/RendererUiViews.cpp
    ${CHARON_ROOT}/src/render/RendererFade.cpp
    ${CHARON_ROOT}/src/render/RendererScreenDiscs.cpp
    ${CHARON_ROOT}/src/render/RendererSnapshot.cpp
    ${CHARON_ROOT}/src/render/RendererXr.cpp
    ${CHARON_ROOT}/src/render/SplatRenderer.cpp
    ${CHARON_ROOT}/src/openxr/OpenXrSession.cpp)
set(XRVIEWER_SOURCES
    ${CHARON_ROOT}/src/xrviewer/ViewerScene.cpp
    ${CHARON_ROOT}/src/xrviewer/XrViewerApp.cpp
    ${CHARON_ROOT}/src/core/AssetError.cpp
    ${CHARON_ROOT}/src/core/FileBytes.cpp
    ${CHARON_ROOT}/src/core/Log.cpp
    ${CHARON_ROOT}/src/core/Xml.cpp
    ${CHARON_ROOT}/src/document/SceneDocument.cpp
    ${CHARON_ROOT}/src/nodebeam/NodeBeamTypes.cpp
    ${CHARON_ROOT}/src/nodebeam/NodeBeamXml.cpp
    ${CHARON_ROOT}/src/formula/Formula.cpp
    ${CHARON_ROOT}/src/formula/FormulaSpec.cpp
    ${CHARON_ROOT}/src/formula/FormulaText.cpp
    ${CHARON_ROOT}/src/formula/FormulaXml.cpp
    ${CHARON_ROOT}/src/transmission/AtKinematics.cpp
    ${CHARON_ROOT}/src/transmission/AtTypes.cpp
    ${CHARON_ROOT}/src/transmission/AtXml.cpp
    ${CHARON_ROOT}/src/vehicle/VehicleTypes.cpp
    ${CHARON_ROOT}/src/vehicle/VehicleXml.cpp
    ${CHARON_ROOT}/src/splat/SplatCloud.cpp
    ${CHARON_ROOT}/src/splat/SplatSort.cpp
    ${CHARON_ROOT}/src/terrain/HeightField.cpp
    ${CHARON_ROOT}/src/terrain/HeightFieldOps.cpp
    ${CHARON_ROOT}/src/terrain/Heightmap.cpp
    ${CHARON_ROOT}/src/terrain/TerrainFile.cpp
    ${CHARON_ROOT}/src/ui/FontAtlas.cpp
    ${CHARON_ROOT}/src/ui/UiButton.cpp
    ${CHARON_ROOT}/src/ui/UiImage.cpp
    ${CHARON_ROOT}/src/ui/UiKinds.cpp
    ${CHARON_ROOT}/src/ui/UiLayout.cpp
    ${CHARON_ROOT}/src/ui/UiMesh.cpp
    ${CHARON_ROOT}/src/ui/UiProps.cpp
    ${CHARON_ROOT}/src/ui/UiSdf.cpp
    ${CHARON_ROOT}/src/ui/UiText.cpp
    ${CHARON_ROOT}/src/ui/UiValue.cpp
    ${CHARON_ROOT}/src/ui/UiXml.cpp
    ${CHARON_ROOT}/src/xr/XrRig.cpp)

# ---- エンジン版（Chrono の物理 + CharonCore の Scene）--------------------------------
# ON = ViewerScene（物理なし）の代わりに本体の Scene を使う（src/xrviewer/EngineApp.cpp）。
# Chrono（Core + FEA。Multicore・Parsers は使わない）が CHARON_CHRONO_ROOT に要る:
#   Android … android/build-chrono-android.ps1 が作る静的ライブラリ（third_parties/chrono-android-install）
#   PC      … 本体と同じインストール（third_parties/chrono-install。chrono-config.cmake で読む）
if(ANDROID)
    set(_wiz_chrono_default "${THIRD_PARTIES_DIR}/chrono-android-install")
elseif(CHARON_STEAM_FRAME)
    set(_wiz_chrono_default "${CHARON_ROOT}/build-steam-frame/chrono-install")
else()
    set(_wiz_chrono_default "${THIRD_PARTIES_DIR}/chrono-install")
endif()
set(CHARON_CHRONO_ROOT "${_wiz_chrono_default}" CACHE PATH
    "Chrono install for the engine build of the viewer")
if(CHARON_STEAM_FRAME)
    # 物理なしの版への意図しない切り替えを防ぐ。
    set(_wiz_engine_default ON)
elseif(ANDROID AND EXISTS "${CHARON_CHRONO_ROOT}/include/chrono/ChConfig.h")
    set(_wiz_engine_default ON)
elseif(NOT ANDROID AND (EXISTS "${CHARON_CHRONO_ROOT}/cmake/chrono-config.cmake" OR
                        EXISTS "${CHARON_CHRONO_ROOT}/lib/cmake/Chrono/chrono-config.cmake"))
    set(_wiz_engine_default ON)
else()
    set(_wiz_engine_default OFF)
endif()
option(CHARON_XRVIEWER_ENGINE "Run the full engine (Scene + Chrono) instead of the viewer"
       ${_wiz_engine_default})
if(CHARON_STEAM_FRAME AND (NOT CHARON_XRVIEWER_ENGINE OR
        NOT EXISTS "${CHARON_CHRONO_ROOT}/include/chrono/ChConfig.h" OR
        NOT EXISTS "${CHARON_CHRONO_ROOT}/lib/libChronoEngine.a"))
    message(FATAL_ERROR "Steam Frame requires the engine and static Linux ARM64 Chrono. Set CHARON_CHRONO_ROOT.")
endif()
if(CHARON_XRVIEWER_ENGINE)
    include(${CHARON_ROOT}/cmake/CharonSources.cmake)
    # 本体のソースから、配信（GStreamer）・ブラウザ（HTTP）・AI（autogen）・起動設定（config.json
    # = autogen を引く）を除いたもの。描画は本体の一覧をそのまま使う。
    set(XRVIEWER_RENDER_SOURCES ${WIZ_RENDER_SOURCES} ${WIZ_OPENXR_SOURCES})
    set(XRVIEWER_SOURCES
        ${CHARON_ROOT}/src/xrviewer/EngineApp.cpp
        ${WIZ_ENGINE_LOOP_SOURCES}
        ${WIZ_CORE_SOURCES}
        ${WIZ_SHM_SOURCES}
        ${WIZ_PHYSICS_SOURCES}
        ${WIZ_AUDIO_SOURCES}
        ${WIZ_DOCUMENT_SOURCES}
        ${WIZ_SCENE_SOURCES}
        ${WIZ_COMPONENT_SOURCES}
        ${WIZ_VEHICLE_SOURCES}
        ${WIZ_NODEBEAM_SOURCES}
        ${WIZ_FLUID_SOURCES}
        ${WIZ_SPLAT_SOURCES}
        ${WIZ_XR_SOURCES}
        ${WIZ_TRANSMISSION_SOURCES}
        ${WIZ_FORMULA_SOURCES}
        ${WIZ_CONTROL_SOURCES}
        ${WIZ_TERRAIN_SOURCES}
        ${WIZ_UI_SOURCES})
    # 音の出口（src/xrviewer/AudioDevice.h）: Android = AAudio、PC = GStreamer（本体の
    # streaming::AudioPlayer と WAV 以外の読み手 AudioDecode）、GStreamer が無ければ音なし。
    set(XRVIEWER_GST OFF)
    if(ANDROID)
        list(APPEND XRVIEWER_SOURCES ${CHARON_ROOT}/src/xrviewer/AudioDeviceAAudio.cpp)
    else()
        # クロスビルド時にホストの GStreamer を混ぜない。
        if(NOT CHARON_STEAM_FRAME OR NOT CMAKE_CROSSCOMPILING OR DEFINED ENV{PKG_CONFIG_LIBDIR})
            find_package(PkgConfig QUIET)
        endif()
        if(PkgConfig_FOUND)
            pkg_check_modules(XRVIEWER_GSTREAMER QUIET IMPORTED_TARGET
                gstreamer-1.0 gstreamer-app-1.0)
        endif()
        if(TARGET PkgConfig::XRVIEWER_GSTREAMER)
            set(XRVIEWER_GST ON)
            list(APPEND XRVIEWER_SOURCES
                ${CHARON_ROOT}/src/xrviewer/AudioDeviceGst.cpp
                ${CHARON_ROOT}/src/streaming/AudioPlayer.cpp
                ${CHARON_ROOT}/src/streaming/AudioDecode.cpp)
            message(STATUS "XR viewer: audio output = GStreamer")
        else()
            list(APPEND XRVIEWER_SOURCES ${CHARON_ROOT}/src/xrviewer/AudioDeviceNone.cpp)
            message(STATUS "XR viewer: GStreamer not found - no audio output")
        endif()
    endif()
    message(STATUS "XR viewer: engine build (Scene + Chrono from ${CHARON_CHRONO_ROOT})")
else()
    message(STATUS "XR viewer: viewer build (no physics)")
endif()

if(ANDROID)
    # NativeActivity の入口は android/ 側（android_main.cpp + native_app_glue）。
    if(NOT XRVIEWER_ANDROID_MAIN)
        message(FATAL_ERROR "XR viewer: XRVIEWER_ANDROID_MAIN (android_main.cpp) is not set")
    endif()
    add_library(native_app_glue STATIC
        ${ANDROID_NDK}/sources/android/native_app_glue/android_native_app_glue.c)
    target_include_directories(native_app_glue PUBLIC
        ${ANDROID_NDK}/sources/android/native_app_glue)
    add_library(charonxr SHARED ${XRVIEWER_ANDROID_MAIN} ${XRVIEWER_SOURCES}
                                ${XRVIEWER_RENDER_SOURCES})
    # ANativeActivity_onCreate を外から見えるように残す（native_app_glue の約束）。
    target_link_options(charonxr PRIVATE "SHELL:-u ANativeActivity_onCreate")
    set(XRVIEWER_TARGET charonxr)
else()
    add_executable(CharonXrViewer ${CHARON_ROOT}/src/xrviewer/main_desktop.cpp
                                  ${XRVIEWER_SOURCES} ${XRVIEWER_RENDER_SOURCES})
    set(XRVIEWER_TARGET CharonXrViewer)
endif()
if(NOT ANDROID)
    add_dependencies(${XRVIEWER_TARGET} xrviewer_materials)
endif()
if(CHARON_STEAM_FRAME)
    target_compile_definitions(${XRVIEWER_TARGET} PRIVATE CHARON_STEAM_FRAME CH_NO_PROFILE=1)
    # Devkit Client は指定フォルダを丸ごと送る。ビルド途中のファイルや非公開の素材を除く。
    install(TARGETS CharonXrViewer RUNTIME DESTINATION .)
    install(DIRECTORY "${CHARON_ROOT}/assets" DESTINATION . COMPONENT SteamFrameAssets
        PATTERN "confidential" EXCLUDE PATTERN "generated" EXCLUDE
        PATTERN "earthquake.xml" EXCLUDE PATTERN "materials" EXCLUDE)
    install(FILES ${_wiz_mat_outputs} DESTINATION assets COMPONENT SteamFrameAssets)
    install(FILES "${CHARON_ROOT}/LICENSE" "${CHARON_ROOT}/THIRD_PARTY_NOTICES.md" DESTINATION .)
    set(BUILD_WITH_SYSTEM_JSONCPP OFF CACHE BOOL "" FORCE)
endif()
# 共有メモリの shm_open（src/shm/。ビューアは作らないがリンクには入る）。glibc 2.34 より前は librt。
if(UNIX AND NOT APPLE AND NOT ANDROID)
    find_library(XRVIEWER_RT_LIB rt)
    if(XRVIEWER_RT_LIB)
        target_link_libraries(${XRVIEWER_TARGET} PRIVATE ${XRVIEWER_RT_LIB})
    endif()
endif()

target_compile_definitions(${XRVIEWER_TARGET} PRIVATE
    WIZ_HAVE_GLTFIO WIZ_HAVE_OPENXR
    WIZ_FILAMENT_VERSION="${FILAMENT_VERSION}")
target_include_directories(${XRVIEWER_TARGET} PRIVATE
    ${CHARON_ROOT}/src
    ${FILAMENT_ROOT}/include
    ${THIRD_PARTIES_DIR}/filament-bluevk/include
    ${THIRD_PARTIES_DIR}/openxr/include
    ${THIRD_PARTIES_DIR}/eigen
    ${THIRD_PARTIES_DIR}/stb
    ${THIRD_PARTIES_DIR}/cgltf
    ${THIRD_PARTIES_DIR}/json/single_include)

# Filament 1.81.2 の Android 版の配布物は backend/platforms/AndroidNdk.h が含む
# utils/api_level.h を入れ忘れている（include/utils に無い）。無いときだけ、同じ版の
# ソース（libs/utils/include/utils/api_level.h）と同じ中身をビルドフォルダに作って足す。
if(ANDROID AND NOT EXISTS "${FILAMENT_ROOT}/include/utils/api_level.h")
    set(_wiz_compat "${CMAKE_BINARY_DIR}/filament_compat")
    file(WRITE "${_wiz_compat}/utils/api_level.h" [=[
// Filament の配布物に無い utils/api_level.h の代わり（xrviewer/CMakeLists.txt が作る）。
#ifndef TNT_UTILS_APILEVEL_H
#define TNT_UTILS_APILEVEL_H
#include <utils/compiler.h>
#if defined(__ANDROID__)
#include <android/api-level.h>
#ifndef FILAMENT_ANDROID_PLATFORM_API_LEVEL
#define FILAMENT_ANDROID_PLATFORM_API_LEVEL __ANDROID_API__
#endif
#endif
namespace utils {
UTILS_PUBLIC int api_level();
} // namespace utils
#endif
]=])
    target_include_directories(${XRVIEWER_TARGET} PRIVATE "${_wiz_compat}")
    message(STATUS "XR viewer: Filament lacks utils/api_level.h - using ${_wiz_compat}")
endif()

if(ANDROID OR CHARON_STEAM_FRAME)
    # Filament の Android / Steam Frame 版は RTTI 無し（-fno-rtti）。OpenXrSession.cpp は
    # VulkanPlatform の派生を定義するので、RTTI 付きでコンパイルすると
    # 派生クラスの typeinfo が基底の typeinfo（ライブラリに無い）を参照してリンクで止まる。
    # この .cpp は dynamic_cast / typeid を使わない。
    set_source_files_properties(${CHARON_ROOT}/src/openxr/OpenXrSession.cpp
        PROPERTIES COMPILE_OPTIONS "-fno-rtti")
endif()

if(MSVC)
    # Filament のヘッダは designated initializer を使う = MSVC では C++20（本体と同じ）。
    set_source_files_properties(${XRVIEWER_RENDER_SOURCES} PROPERTIES COMPILE_OPTIONS "/std:c++20")
    target_compile_options(${XRVIEWER_TARGET} PRIVATE /utf-8 /MP)
    # CRT は /MD（GStreamer・Filament の md、本体の Chrono も /MD で作ってある）。
    set_property(TARGET ${XRVIEWER_TARGET} PROPERTY
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
endif()

# ---- OpenXR のローダー（Khronos の OpenXR-SDK。Android でも同じローダーで Quest / Pico を引く）--
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_API_LAYERS OFF CACHE BOOL "" FORCE)
set(BUILD_CONFORMANCE_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_SDK_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_CONFORMANCE_CLI OFF CACHE BOOL "" FORCE)
set(BUILD_ALL_EXTENSIONS OFF CACHE BOOL "" FORCE)
set(INSTALL_SYMBOLS OFF CACHE BOOL "" FORCE)
if(ANDROID)
    set(DYNAMIC_LOADER ON CACHE BOOL "" FORCE)  # Android の OpenXR ローダーは共有ライブラリ
else()
    set(DYNAMIC_LOADER OFF CACHE BOOL "" FORCE)
endif()
add_subdirectory(${THIRD_PARTIES_DIR}/openxr ${CMAKE_BINARY_DIR}/openxr EXCLUDE_FROM_ALL)
target_link_libraries(${XRVIEWER_TARGET} PRIVATE openxr_loader)

# ---- Filament のライブラリ ------------------------------------------------------
if(ANDROID)
    set(_wiz_libdir "${FILAMENT_ROOT}/lib/${ANDROID_ABI}")
elseif(WIN32)
    set(_wiz_libdir "${FILAMENT_ROOT}/lib/x86_64/$<IF:$<CONFIG:Debug>,mdd,md>")
elseif(CHARON_STEAM_FRAME)
    set(_wiz_libdir "${FILAMENT_ROOT}/lib/aarch64")
    if(NOT EXISTS "${_wiz_libdir}/libfilament.a" AND EXISTS "${FILAMENT_ROOT}/lib/arm64/libfilament.a")
        set(_wiz_libdir "${FILAMENT_ROOT}/lib/arm64")
    endif()
else()
    set(_wiz_libdir "${FILAMENT_ROOT}/lib/x86_64")
endif()
if(NOT CHARON_STEAM_FRAME)
    target_link_directories(${XRVIEWER_TARGET} PRIVATE "${_wiz_libdir}")
endif()
# 本体の FILAMENT_LIBS と gltfio の一覧と同じ（bluegl は PC だけ = Android は EGL / GLES）。
set(_wiz_filament_libs
    gltfio_core uberarchive uberzlib dracodec ktxreader image stb meshoptimizer mikktspace
    filament-iblprefilter filament-generatePrefilterMipmap
    filament backend bluevk filabridge filaflat utils geometry smol-v shaders ibl
    basis_transcoder zstd)
if(NOT ANDROID)
    list(APPEND _wiz_filament_libs bluegl)
endif()
if(CHARON_STEAM_FRAME AND EXISTS "${_wiz_libdir}/libwebgpu_dawn.a")
    # 公式の arm-linux 版は Vulkan を選んでも backend から WebGPU の実装を参照する。
    list(APPEND _wiz_filament_libs webgpu_dawn abseil)
    find_package(X11 REQUIRED)
    check_cxx_source_compiles("
        #include <features.h>
        #if !defined(__GLIBC__) || __GLIBC_PREREQ(2, 38)
        #error No legacy glibc compatibility needed
        #endif
        int main() { return 0; }" CHARON_GLIBC_BEFORE_238)
    if(CHARON_GLIBC_BEFORE_238)
        message(STATUS "Steam Frame: using pre-C23 number parsing for the Filament prebuilt")
        target_sources(${XRVIEWER_TARGET} PRIVATE ${WIZ_STEAM_FRAME_COMPAT_SOURCES})
        foreach(_func strtol strtoul strtoll strtoull sscanf)
            target_link_options(${XRVIEWER_TARGET} PRIVATE "LINKER:--wrap=__isoc23_${_func}")
        endforeach()
    endif()
endif()
# 配布物に無いライブラリ（版で増減する物）はリンクしない（configure で名前を出す）。
set(_wiz_present "")
foreach(_lib IN LISTS _wiz_filament_libs)
    if(WIN32)
        set(_probe "${FILAMENT_ROOT}/lib/x86_64/md/${_lib}.lib")
    else()
        set(_probe "${_wiz_libdir}/lib${_lib}.a")
    endif()
    if(EXISTS "${_probe}")
        if(CHARON_STEAM_FRAME)
            list(APPEND _wiz_present "${_probe}")
        else()
            list(APPEND _wiz_present ${_lib})
        endif()
    elseif(CHARON_STEAM_FRAME AND _lib MATCHES "^(filament|backend|bluevk|gltfio_core|utils)$")
        message(FATAL_ERROR "Steam Frame: missing Linux ARM64 Filament archive ${_probe}")
    else()
        message(STATUS "XR viewer: Filament library '${_lib}' not in this release - skipped")
    endif()
endforeach()
if(CHARON_STEAM_FRAME)
    # Filament の静的ライブラリ同士の循環参照を GNU ld でも解決する。
    target_link_libraries(${XRVIEWER_TARGET} PRIVATE -Wl,--start-group ${_wiz_present} -Wl,--end-group)
    if(TARGET X11::X11)
        target_link_libraries(${XRVIEWER_TARGET} PRIVATE X11::X11)
    endif()
else()
    target_link_libraries(${XRVIEWER_TARGET} PRIVATE ${_wiz_present})
endif()

find_package(Threads REQUIRED)
target_link_libraries(${XRVIEWER_TARGET} PRIVATE Threads::Threads)
if(ANDROID)
    target_link_libraries(${XRVIEWER_TARGET} PRIVATE native_app_glue android log EGL GLESv3)
elseif(WIN32)
    # backend に入っている OpenGL の platform（使わないがリンクされる）が opengl32 / gdi32 を引く。
    target_link_libraries(${XRVIEWER_TARGET} PRIVATE shlwapi opengl32 gdi32)
else()
    target_link_libraries(${XRVIEWER_TARGET} PRIVATE dl)
endif()

if(CHARON_XRVIEWER_ENGINE AND (ANDROID OR CHARON_STEAM_FRAME))
    # Chrono の chrono-config.cmake はクロスビルドのライブラリの場所を返さない（ホストの
    # find_library で探すため）ので、インストール先から直接つなぐ。
    target_include_directories(${XRVIEWER_TARGET} PRIVATE
        ${CHARON_CHRONO_ROOT}/include
        ${CHARON_CHRONO_ROOT}/include/chrono
        ${CHARON_CHRONO_ROOT}/include/chrono/collision/bullet
        ${CHARON_CHRONO_ROOT}/include/chrono/collision/gimpact
        ${CHARON_CHRONO_ROOT}/include/chrono_thirdparty/HACD
        ${CHARON_CHRONO_ROOT}/include/chrono_thirdparty/HACDv2)
    target_compile_definitions(${XRVIEWER_TARGET} PRIVATE EIGEN_DONT_PARALLELIZE)
    set(_wiz_chrono_lib "${CHARON_CHRONO_ROOT}/lib/libChronoEngine.a")
    if(NOT EXISTS "${_wiz_chrono_lib}")
        message(FATAL_ERROR "XR viewer: Chrono library not found: ${_wiz_chrono_lib}")
    endif()
    target_link_libraries(${XRVIEWER_TARGET} PRIVATE "${_wiz_chrono_lib}")
    if(ANDROID)
        target_link_libraries(${XRVIEWER_TARGET} PRIVATE aaudio)
    endif()
elseif(CHARON_XRVIEWER_ENGINE)
    # PC: 本体と同じく chrono-config.cmake の変数（include・ライブラリ・Chrono が求める
    # コンパイラ / リンカのフラグ）を使う。CRT のフラグ（/MT /MD）は外す = 上で /MD に揃えてある。
    find_package(Chrono CONFIG REQUIRED
        PATHS "${CHARON_CHRONO_ROOT}/cmake" "${CHARON_CHRONO_ROOT}/lib/cmake/Chrono"
        NO_DEFAULT_PATH)
    target_include_directories(${XRVIEWER_TARGET} PRIVATE ${CHRONO_INCLUDE_DIRS})
    target_link_libraries(${XRVIEWER_TARGET} PRIVATE ${CHRONO_LIBRARIES})
    if(CHRONO_CXX_FLAGS)
        string(REGEX REPLACE "/M[TD]d?" " " _wiz_chrono_cxx "${CHRONO_CXX_FLAGS}")
        separate_arguments(_wiz_chrono_cxx NATIVE_COMMAND "${_wiz_chrono_cxx}")
        target_compile_options(${XRVIEWER_TARGET} PRIVATE ${_wiz_chrono_cxx})
    endif()
    if(CHRONO_LINKER_FLAGS)
        separate_arguments(_wiz_chrono_link NATIVE_COMMAND "${CHRONO_LINKER_FLAGS}")
        target_link_options(${XRVIEWER_TARGET} PRIVATE ${_wiz_chrono_link})
    endif()
    # Chrono が共有ライブラリ（Windows の DLL）なら exe の隣へ写す。
    if(WIN32)
        # 写すのはこのビルドがつなぐライブラリの DLL（chrono-config.cmake の CHRONO_DLL_NAMES）。
        set(_wiz_chrono_dlls "")
        foreach(_dll IN LISTS CHRONO_DLL_NAMES)
            if(EXISTS "${CHARON_CHRONO_ROOT}/bin/${_dll}")
                list(APPEND _wiz_chrono_dlls "${CHARON_CHRONO_ROOT}/bin/${_dll}")
            endif()
        endforeach()
        if(_wiz_chrono_dlls)
            add_custom_command(TARGET ${XRVIEWER_TARGET} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_wiz_chrono_dlls}
                        $<TARGET_FILE_DIR:${XRVIEWER_TARGET}>
                COMMENT "Copying the Chrono DLLs next to the XR viewer")
        endif()
    endif()
endif()
if(XRVIEWER_GST)
    target_link_libraries(${XRVIEWER_TARGET} PRIVATE PkgConfig::XRVIEWER_GSTREAMER)
endif()
