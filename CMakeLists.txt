cmake_minimum_required(VERSION 3.21)

# MSVC_RUNTIME_LIBRARY (rather than raw /MT|/MD flags) selects the CRT.
cmake_policy(SET CMP0091 NEW)

project(CharonCore LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# ---------------------------------------------------------------------------
# Filament (prebuilt, fetched automatically)
# By default the matching prebuilt release is downloaded and used - no manual
# download and no source build. To use a local copy instead, configure with
#   -DFILAMENT_ROOT=/path/to/filament
# and the download is skipped. Override the version with -DFILAMENT_VERSION=...
# ---------------------------------------------------------------------------
set(FILAMENT_VERSION "1.81.2" CACHE STRING "Filament prebuilt release to fetch")
set(FILAMENT_ROOT "" CACHE PATH "Use a local Filament release instead of fetching")

# The presets point FILAMENT_ROOT into third_parties/ so a local copy is used
# when present - but a fresh clone has no third_parties/, and that must not
# break the build: fall back to fetching instead.
if(FILAMENT_ROOT AND NOT EXISTS "${FILAMENT_ROOT}")
    message(STATUS
        "WizEngine: FILAMENT_ROOT=${FILAMENT_ROOT} does not exist - "
        "fetching the prebuilt release instead")
    set(FILAMENT_ROOT "")
endif()

if(NOT FILAMENT_ROOT)
    include(FetchContent)
    if(WIN32)
        set(_filament_os windows)
    elseif(APPLE)
        set(_filament_os mac)
    else()
        set(_filament_os linux)
    endif()
    FetchContent_Declare(filament_prebuilt
        URL https://github.com/google/filament/releases/download/v${FILAMENT_VERSION}/filament-v${FILAMENT_VERSION}-${_filament_os}.tgz
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_MakeAvailable(filament_prebuilt)

    # The archive extracts either directly (include/ at top) or under filament/.
    if(EXISTS "${filament_prebuilt_SOURCE_DIR}/include")
        set(FILAMENT_ROOT "${filament_prebuilt_SOURCE_DIR}")
    elseif(EXISTS "${filament_prebuilt_SOURCE_DIR}/filament/include")
        set(FILAMENT_ROOT "${filament_prebuilt_SOURCE_DIR}/filament")
    else()
        message(FATAL_ERROR "Unexpected Filament layout under ${filament_prebuilt_SOURCE_DIR}")
    endif()
    message(STATUS "WizEngine: using fetched Filament ${FILAMENT_VERSION} -> ${FILAMENT_ROOT}")
else()
    message(STATUS "WizEngine: using local Filament -> ${FILAMENT_ROOT}")
endif()

if(WIN32)
    # FILAMENT_LIBDIR is chosen further down, once the MSVC runtime is known:
    # Filament ships one set of libs per CRT (md/mdd for /MD, mt/mtd for /MT).
    set(MATC "${FILAMENT_ROOT}/bin/matc.exe")
else()
    set(FILAMENT_LIBDIR "${FILAMENT_ROOT}/lib/x86_64")
    set(MATC "${FILAMENT_ROOT}/bin/matc")
endif()

# ---------------------------------------------------------------------------
# Chrono (built from source and installed)
# This Chrono uses the variable-based CMake interface (no Chrono::main target):
# CHRONO_INCLUDE_DIRS / CHRONO_LIBRARIES / CHRONO_CXX_FLAGS / CHRONO_LINKER_FLAGS.
#
# Easiest setup: set CHRONO_ROOT to the install prefix (the folder you passed to
# CMAKE_INSTALL_PREFIX when installing Chrono). It shows up in cmake-gui and we
# work out Chrono_DIR from it. Setting Chrono_DIR directly also still works.
# ---------------------------------------------------------------------------
set(CHRONO_ROOT "" CACHE PATH
    "Chrono install prefix (the folder containing ChronoConfig.cmake, usually under cmake/)")

if(CHRONO_ROOT AND NOT Chrono_DIR)
    foreach(_chrono_candidate
            "${CHRONO_ROOT}/cmake"
            "${CHRONO_ROOT}/lib/cmake/Chrono"
            "${CHRONO_ROOT}/lib64/cmake/Chrono"
            "${CHRONO_ROOT}")
        if(EXISTS "${_chrono_candidate}/ChronoConfig.cmake")
            set(Chrono_DIR "${_chrono_candidate}" CACHE PATH "Chrono config dir" FORCE)
            message(STATUS "WizEngine: found Chrono config -> ${Chrono_DIR}")
            break()
        endif()
    endforeach()
    if(NOT Chrono_DIR)
        message(WARNING
            "CHRONO_ROOT=${CHRONO_ROOT} does not contain ChronoConfig.cmake. "
            "Search for that file and set Chrono_DIR to the folder holding it.")
    endif()
endif()

# Chrono::Multicore (OpenMP-parallel solver + collision) instead of the serial
# core solver. Requires a Chrono built with CH_ENABLE_MODULE_MULTICORE=ON
# (which in turn needs Blaze and Thrust). Off by default so the project still
# configures against a plain Chrono install.
option(WIZ_USE_MULTICORE
       "Use Chrono::Multicore (parallel) instead of the serial Chrono solver" OFF)

# ---- B の任意モジュール（どれも OFF が既定 = 素の Chrono で configure が
# 通る）。ON にすると find_package にコンポーネントを足し、コードは
# WIZ_WITH_* と __has_include で該当ヘッダを取り込む。
#   PARSERS … URDF / OpenSim / ADAMS の取込（chrono_parsers。URDF は
#             Chrono 側で urdfdom が要る）
#   MODAL   … モーダル解析（chrono_modal。Spectra 同梱）
#   PARDISO … 直接法ソルバ PardisoMKL（Intel MKL が要る）
#   MUMPS   … 直接法ソルバ MUMPS
# FEA（ケーブル）と ChLoad（ブッシュ・定常荷重）は Chrono 本体に入っている
# のでオプションは無い。どれも Core バックエンドで動く（Scene が自動で切替）。
option(WIZ_WITH_CHRONO_PARSERS "Link Chrono::Parsers (URDF / OpenSim / ADAMS import)" OFF)
option(WIZ_WITH_CHRONO_MODAL "Link Chrono::Modal (modal analysis)" OFF)
option(WIZ_WITH_PARDISO "Link Chrono::PardisoMKL (direct solver)" OFF)
option(WIZ_WITH_MUMPS "Link Chrono::MUMPS (direct solver)" OFF)

set(_wiz_chrono_components "")
if(WIZ_USE_MULTICORE)
    list(APPEND _wiz_chrono_components Multicore)
endif()
if(WIZ_WITH_CHRONO_PARSERS)
    list(APPEND _wiz_chrono_components Parsers)
endif()
if(WIZ_WITH_CHRONO_MODAL)
    list(APPEND _wiz_chrono_components Modal)
endif()
if(WIZ_WITH_PARDISO)
    list(APPEND _wiz_chrono_components PardisoMKL)
endif()
if(WIZ_WITH_MUMPS)
    list(APPEND _wiz_chrono_components Mumps)
endif()

if(_wiz_chrono_components)
    find_package(Chrono COMPONENTS ${_wiz_chrono_components} CONFIG REQUIRED)
    message(STATUS "WizEngine: Chrono modules = ${_wiz_chrono_components}")
else()
    find_package(Chrono CONFIG REQUIRED)
endif()
if(WIZ_USE_MULTICORE)
    message(STATUS "WizEngine: physics engine = Chrono::Multicore (parallel, core fallback for FEA / loads / direct solvers)")
else()
    message(STATUS "WizEngine: physics engine = Chrono core (serial)")
endif()

# ---------------------------------------------------------------------------
# GStreamer (via pkg-config)
# ---------------------------------------------------------------------------
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET
    gstreamer-1.0 gstreamer-app-1.0 gstreamer-webrtc-1.0 gstreamer-sdp-1.0
    gstreamer-video-1.0)  # video: force-key-unit events

# ---------------------------------------------------------------------------
# Compile the materials with matc -> *.filamat (next to the executable)
# ---------------------------------------------------------------------------
# Everything the program loads at runtime is gathered under one folder, so the
# executable has a single place to look and the whole set can be copied around
# together.
set(ASSET_DIR ${CMAKE_CURRENT_BINARY_DIR}/assets)
file(MAKE_DIRECTORY ${ASSET_DIR})
# エディタが保存するシーン（assets/scenes/*.xml）の置き場。実行時にも
# 作られるが、初回起動前から一覧に見えるように先に用意しておく。
file(MAKE_DIRECTORY ${ASSET_DIR}/scenes)

# assets/materials/*.mat をすべて matc に通す。追加は .mat を置くだけ
# （Renderer 側は assetPath("<name>.filamat") で読む）。
file(GLOB MAT_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/assets/materials/*.mat)
set(MAT_OUTPUTS "")
foreach(_mat IN LISTS MAT_SOURCES)
    get_filename_component(_mat_name ${_mat} NAME_WE)
    set(_mat_out ${ASSET_DIR}/${_mat_name}.filamat)
    add_custom_command(
        OUTPUT ${_mat_out}
        COMMAND ${MATC} -a all -p desktop -o ${_mat_out} ${_mat}
        # matc も依存に入れる: Filament の版を替えたら（マテリアルの形式が変わる
        # ことがある = "Recompile Materials"）.filamat を必ず作り直す。
        DEPENDS ${_mat} ${MATC}
        COMMENT "Compiling Filament material ${_mat_name}.mat (matc, all shader languages)")
    list(APPEND MAT_OUTPUTS ${_mat_out})
endforeach()

add_custom_target(materials ALL DEPENDS ${MAT_OUTPUTS})

# The ground texture lives in assets/textures/ and is carried to the runtime
# dir by the wholesale assets/ copy below (sceneassets). Drop your own PNG
# there (same name) to change the floor.
# Any .hdr in assets/ is used as-is at runtime; nothing to convert.

# Environment maps and any other model/texture the scene names: copied as they
# are, since the conversion to a cubemap now happens at load time on the GPU.
set(ASSET_SRC_DIR ${CMAKE_CURRENT_SOURCE_DIR}/assets)
if(EXISTS ${ASSET_SRC_DIR})
    file(GLOB SCENE_ASSETS ${ASSET_SRC_DIR}/*)
    add_custom_target(sceneassets ALL
        COMMAND ${CMAKE_COMMAND} -E copy_directory ${ASSET_SRC_DIR} ${ASSET_DIR}
        DEPENDS ${SCENE_ASSETS}
        COMMENT "Copying scene assets (models, environment maps)")
else()
    message(STATUS
        "WizEngine: no assets/ folder in the source tree - put .hdr and .glb "
        "files there and they will be copied next to the executable")
endif()

# 起動設定（config.json）: 実行フォルダ（assets/ と同じ場所）に**無いときだけ**
# 同梱の config.json を置く。編集されたビルド先のコピーは上書きしない（API キーを
# 書くのはこちら = build/ はリポジトリの外）。同梱側の新しいキーを取り込みたい
# ときはビルド先のファイルを消して configure し直すか、手で足す（書いていない
# キーは既定値で動くので、古いコピーのままでも起動は止まらない）。
if(NOT EXISTS ${CMAKE_CURRENT_BINARY_DIR}/config.json)
    file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/config.json
         DESTINATION ${CMAKE_CURRENT_BINARY_DIR})
    message(STATUS "WizEngine: placed config.json -> ${CMAKE_CURRENT_BINARY_DIR}/config.json")
endif()

# Web UI: the browser page and its assets are served from disk at runtime, so
# they are copied next to the binary. Editing a file under web/ and reloading
# the browser is enough - no rebuild needed.
set(WEB_SRC_DIR ${CMAKE_CURRENT_SOURCE_DIR}/web)
set(WEB_OUT_DIR ${ASSET_DIR}/web)
file(GLOB WEB_FILES ${WEB_SRC_DIR}/*)
add_custom_target(webui ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${WEB_SRC_DIR} ${WEB_OUT_DIR}
    DEPENDS ${WEB_FILES}
    COMMENT "Copying web UI")

# ---------------------------------------------------------------------------
# Header-only dependencies: cpp-httplib (control server), nlohmann/json
# (browser input), cgltf (glTF parsing for collision geometry) and stb_image
# (texture decoding).
#
# These live as git submodules under third_parties/ - fetch them with
#   git clone --recursive ...        (or)
#   git submodule update --init
# The submodules are pinned to the same versions the downloads used, and
# .gitmodules marks them shallow (nlohmann/json's full history is huge).
#
# A clone without --recursive must still build (same policy as FILAMENT_ROOT
# above), so any submodule that is missing falls back to downloading the
# single header into the build dir, exactly as before.
# ---------------------------------------------------------------------------
set(THIRD_PARTIES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_parties")
set(DEPS_INC "${CMAKE_BINARY_DIR}/_deps/single-include")
file(MAKE_DIRECTORY "${DEPS_INC}/nlohmann")

function(wiz_download_header url dest)
    if(EXISTS "${dest}")
        return()
    endif()
    message(STATUS "WizEngine: downloading ${url}")
    file(DOWNLOAD "${url}" "${dest}" TLS_VERIFY ON STATUS _dl_status)
    list(GET _dl_status 0 _dl_code)
    list(GET _dl_status 1 _dl_msg)
    if(NOT _dl_code EQUAL 0)
        file(REMOVE "${dest}")
        message(FATAL_ERROR "Download failed (${_dl_msg}): ${url}")
    endif()
endfunction()

# Use the submodule when its header is present; otherwise download the single
# header. Submodule include dirs are collected in WIZ_DEP_INCLUDE_DIRS and go
# in front of DEPS_INC, so a stale downloaded header can never shadow them.
set(WIZ_DEP_INCLUDE_DIRS "")

if(EXISTS "${THIRD_PARTIES_DIR}/cpp-httplib/httplib.h")
    list(APPEND WIZ_DEP_INCLUDE_DIRS "${THIRD_PARTIES_DIR}/cpp-httplib")
    message(STATUS "WizEngine: cpp-httplib -> submodule")
else()
    wiz_download_header(
        "https://raw.githubusercontent.com/yhirose/cpp-httplib/v0.15.3/httplib.h"
        "${DEPS_INC}/httplib.h")
endif()

if(EXISTS "${THIRD_PARTIES_DIR}/json/single_include/nlohmann/json.hpp")
    list(APPEND WIZ_DEP_INCLUDE_DIRS "${THIRD_PARTIES_DIR}/json/single_include")
    message(STATUS "WizEngine: nlohmann/json -> submodule")
else()
    wiz_download_header(
        "https://github.com/nlohmann/json/releases/download/v3.11.3/json.hpp"
        "${DEPS_INC}/nlohmann/json.hpp")
endif()

# cgltf: parses glTF/GLB on the CPU for collision geometry (the renderer's
# gltfio streams vertices straight to the GPU, so physics reads the file
# itself - with the same parser gltfio uses internally).
if(EXISTS "${THIRD_PARTIES_DIR}/cgltf/cgltf.h")
    list(APPEND WIZ_DEP_INCLUDE_DIRS "${THIRD_PARTIES_DIR}/cgltf")
    message(STATUS "WizEngine: cgltf -> submodule")
else()
    wiz_download_header(
        "https://raw.githubusercontent.com/jkuhlmann/cgltf/v1.14/cgltf.h"
        "${DEPS_INC}/cgltf.h")
endif()

# stb_image: decodes PNG/JPEG/TGA/BMP for the ground texture.
# stb_perlin: テレインの高さのノイズ（src/terrain/TerrainNoise.cpp）。
# stb_truetype / stb_rect_pack: UI の字の置き場（src/ui/FontAtlas.cpp）。
# stb_image_write: AI の見直しのスクリーンショット（src/autogen/ImageEncode.cpp）。
if(EXISTS "${THIRD_PARTIES_DIR}/stb/stb_image.h")
    list(APPEND WIZ_DEP_INCLUDE_DIRS "${THIRD_PARTIES_DIR}/stb")
    message(STATUS "WizEngine: stb_image -> submodule")
else()
    wiz_download_header(
        "https://raw.githubusercontent.com/nothings/stb/master/stb_image.h"
        "${DEPS_INC}/stb_image.h")
    wiz_download_header(
        "https://raw.githubusercontent.com/nothings/stb/master/stb_perlin.h"
        "${DEPS_INC}/stb_perlin.h")
    wiz_download_header(
        "https://raw.githubusercontent.com/nothings/stb/master/stb_truetype.h"
        "${DEPS_INC}/stb_truetype.h")
    wiz_download_header(
        "https://raw.githubusercontent.com/nothings/stb/master/stb_rect_pack.h"
        "${DEPS_INC}/stb_rect_pack.h")
    # stb_image_write: AI の見直しで送るスクリーンショットの JPEG（src/autogen/ImageEncode.cpp）。
    wiz_download_header(
        "https://raw.githubusercontent.com/nothings/stb/master/stb_image_write.h"
        "${DEPS_INC}/stb_image_write.h")
endif()

# ---------------------------------------------------------------------------
# Executable
# ---------------------------------------------------------------------------
# ソースは担当ごとのフォルダに分けてある（src/ が include のルートで、
# #include "core/Log.h" のようにフォルダ名から書く）:
#   core/       ログ・例外・版・計測・CPU ピン留め・XML の読み書きなど、エンジン非依存の土台
#   physics/    Chrono のラッパと glTF 凸包（当たり判定）
#   render/     Filament のラッパと画像 / HDR / glTF の読み込み
#   streaming/  HTTP・WebRTC・GStreamer の出力
#   document/   シーン文書の値型と MuJoCo 風 XML（エンジン非依存）
#   scene/      Scene の実体管理・エディタ状態・カメラ・数学の橋渡し
#   components/ ブラウザのコマンドを受ける SceneComponent 群
#   vehicle/    車両モデル（純粋な数値ライブラリ。tests/vehicle が使う）
#   softcar/    ソフトボディ車（BeamNG 風のノード＆ビームの網の生成と積分。純粋）
#   formula/    ノード式（計算式アセット）の検証・実行（C++ / LuaJIT）・XML・数式テキスト
#   control/    制御器の信号名とセンサの計算（ノード式をブロック線図として回す。純粋）
#   transmission/ 遊星歯車式 AT の構造・変速制御・信号・XML（純粋。動力学は Chrono のシャフト）
#   terrain/    テレインの高さ格子（純粋な計算。tests/terrain が使う）
#   app/        起動設定（config.json）の読み込み
#   autogen/    AI によるシーン自動構築（OpenAI 互換 LLM + Meshy 互換 Text to 3D。
#               Chrono も Filament も知らない）
#   ui/         UI の性質・矩形・文書の形（純粋な計算。tests/ui が使う）
#   xr/         XR カメラ（一人称のリグ）と移動の計算（純粋）
set(WIZ_APP_SOURCES
    src/app/AppConfig.cpp)
# OpenXR の係（XR モード）。Filament の Vulkan の platform のヘッダを含むので
# WIZ_RENDER_SOURCES と同じく MSVC では C++20。OpenXR が無いビルドでも同じファイルが
# 「使えない」を返す実装になる（WIZ_HAVE_OPENXR が無いとき）。
set(WIZ_OPENXR_SOURCES
    src/openxr/OpenXrSession.cpp)
set(WIZ_CORE_SOURCES
    src/core/AssetError.cpp
    src/core/CpuAffinity.cpp
    src/core/FileBytes.cpp
    src/core/Log.cpp
    src/core/PortScan.cpp
    src/core/Trash.cpp
    src/core/Versions.cpp
    src/core/Xml.cpp)
set(WIZ_PHYSICS_SOURCES
    src/physics/BodyFactory.cpp
    src/physics/BodyLoads.cpp
    src/physics/BodyMotion.cpp
    src/physics/BodyRegistry.cpp
    src/physics/Cables.cpp
    src/physics/ContactMaterials.cpp
    src/physics/ContactReport.cpp
    src/physics/Diagnostics.cpp
    src/physics/FluidParticles.cpp
    src/physics/GravityOverride.cpp
    src/physics/Joints.cpp
    src/physics/JointsManual.cpp
    src/physics/MeshCollision.cpp
    src/physics/ModalAnalysis.cpp
    src/physics/ModelImport.cpp
    src/physics/PhysicsSystem.cpp
    src/physics/PhysicsWorld.cpp
    src/physics/PhysicsWorldMotion.cpp
    src/physics/PhysicsWorldRegistry.cpp
    src/physics/PhysicsWorldSystem.cpp
    src/physics/PluginWorld.cpp
    src/physics/ShaftNetworks.cpp
    src/physics/ClothSim.cpp
    src/physics/Sleeping.cpp
    src/physics/SoftBodies.cpp
    src/physics/StaticPairs.cpp
    src/physics/TerrainContact.cpp
    src/physics/VelocityDamping.cpp)
set(WIZ_RENDER_SOURCES
    src/render/EnvironmentLoader.cpp
    src/render/GltfLoader.cpp
    src/render/ImageLoader.cpp
    src/render/Renderer.cpp
    src/render/RendererSettings.cpp
    src/render/RendererLighting.cpp
    src/render/RendererShapes.cpp
    src/render/RendererMeshes.cpp
    src/render/RendererLines.cpp
    src/render/RendererOverlays.cpp
    src/render/RendererParticles.cpp
    src/render/RendererLiquid.cpp
    src/render/RendererWater.cpp
    src/render/RendererGround.cpp
    src/render/RendererTerrain.cpp
    src/render/RendererTerrainSurface.cpp
    src/render/RendererTextures.cpp
    src/render/RendererUiMeshes.cpp
    src/render/RendererUiTextures.cpp
    src/render/RendererUiViews.cpp
    src/render/RendererFade.cpp
    src/render/RendererSnapshot.cpp
    src/render/RendererXr.cpp
    src/render/SplatRenderer.cpp)
set(WIZ_STREAMING_SOURCES
    src/streaming/HttpServer.cpp
    src/streaming/VideoStreamer.cpp
    src/streaming/X11Window.cpp
    src/streaming/WebRtcStreamer.cpp
    src/streaming/AudioDecode.cpp
    src/streaming/AudioPlayer.cpp
    src/audio/AudioClip.cpp
    src/audio/AudioMixer.cpp
    src/audio/AudioOutput.cpp)
set(WIZ_DOCUMENT_SOURCES
    src/document/SceneDocument.cpp)
set(WIZ_SCENE_SOURCES
    src/scene/CameraObject.cpp
    src/scene/EditorState.cpp
    src/scene/LibraryFlow.cpp
    src/scene/PrefabDefaults.cpp
    src/scene/Scene.cpp
    src/scene/SceneEdit.cpp
    src/scene/SceneEvents.cpp
    src/scene/SceneFluid.cpp
    src/scene/SceneAudio.cpp
    src/scene/SceneSwitch.cpp
    src/scene/SceneLibrary.cpp
    src/scene/SceneSerialize.cpp
    src/scene/SceneTerrain.cpp
    src/scene/SceneTerrainEdit.cpp
    src/scene/SceneTerrainFile.cpp
    src/scene/SceneTerrainPaint.cpp
    src/scene/SceneTerrainRender.cpp
    src/scene/SceneTerrainScatter.cpp
    src/scene/SceneTerrainScatterBody.cpp
    src/scene/SceneTerrainSculpt.cpp
    src/scene/SceneUiEvents.cpp
    src/scene/SceneUiPlane.cpp
    src/scene/SceneXr.cpp
    src/scene/SceneXrHands.cpp
    src/scene/SceneXrUi.cpp
    src/scene/UiHit.cpp
    src/scene/AssetUpload.cpp
    src/scene/SharedAssetFile.cpp
    src/scene/SoftLattice.cpp
    src/scene/UiFiles.cpp
    src/scene/UiJson.cpp
    src/scene/UiLibraryOps.cpp
    src/scene/UiOps.cpp
    src/scene/UiState.cpp)
set(WIZ_COMPONENT_SOURCES
    src/components/AtDriveline.cpp
    src/components/AutoGenComponent.cpp
    src/components/EditorComponent.cpp
    src/components/EffectsComponent.cpp
    src/components/ClothComponent.cpp
    src/components/FluidComponent.cpp
    src/components/GizmoComponent.cpp
    src/components/PrefabComponent.cpp
    src/components/ScatterComponent.cpp
    src/components/ControlComponent.cpp
    src/components/TerrainComponent.cpp
    src/components/UiInputComponent.cpp
    src/components/UiPointerInput.cpp
    src/components/UiRenderComponent.cpp
    src/components/UiSelectionFrame.cpp
    src/components/SoftCarComponent.cpp
    src/components/VehicleComponent.cpp)
set(WIZ_FORMULA_SOURCES
    src/formula/Formula.cpp
    src/formula/FormulaText.cpp
    src/formula/FormulaXml.cpp
    src/formula/LuaFormula.cpp)
set(WIZ_CONTROL_SOURCES
    src/control/ControlSignals.cpp
    src/control/ControlTemplates.cpp
    src/control/TableData.cpp)
set(WIZ_TRANSMISSION_SOURCES
    src/transmission/AtControl.cpp
    src/transmission/AtKinematics.cpp
    src/transmission/AtSignals.cpp
    src/transmission/AtTypes.cpp
    src/transmission/AtXml.cpp)
set(WIZ_VEHICLE_SOURCES
    src/vehicle/Powertrain.cpp
    src/vehicle/SoftTire.cpp
    src/vehicle/VehicleModel.cpp
    src/vehicle/VehicleTypes.cpp
    src/vehicle/VehicleXml.cpp
    src/vehicle/WheelController.cpp)
# ソフトボディ車（ノード＆ビームの網の生成と積分。純粋な計算 = Chrono も Filament も知らない）。
set(WIZ_SOFTCAR_SOURCES
    src/softcar/SoftCarBuilder.cpp
    src/softcar/SoftCarMesh.cpp
    src/softcar/SoftCarSolver.cpp)
# XR カメラ（一人称のリグと移動の計算。純粋 = Chrono も Filament も知らない）。
set(WIZ_XR_SOURCES
    src/xr/XrRig.cpp)
# 流体（水面の浮力・抗力と流体粒子の配置。純粋な計算 = Chrono も Filament も知らない）。
set(WIZ_FLUID_SOURCES
    src/fluid/FluidSeed.cpp
    src/fluid/FluidSurface.cpp
    src/fluid/WaterForces.cpp)
# ガウシアンスプラッティング（3DGS の .ply の読み込み・並べ替え・球面調和。純粋な計算）。
set(WIZ_SPLAT_SOURCES
    src/splat/SplatCloud.cpp
    src/splat/SplatSort.cpp)
set(WIZ_TERRAIN_SOURCES
    src/terrain/HeightField.cpp
    src/terrain/HeightFieldOps.cpp
    src/terrain/Heightmap.cpp
    src/terrain/TerrainAutoPaint.cpp
    src/terrain/TerrainBrush.cpp
    src/terrain/TerrainContact.cpp
    src/terrain/TerrainFile.cpp
    src/terrain/TerrainLibrary.cpp
    src/terrain/TerrainNoise.cpp
    src/terrain/TerrainScatter.cpp
    src/terrain/TerrainUndo.cpp)
set(WIZ_AUTOGEN_SOURCES
    src/autogen/AiClients.cpp
    src/autogen/AiConfig.cpp
    src/autogen/GlbBounds.cpp
    src/autogen/HttpClient.cpp
    src/autogen/ImageEncode.cpp
    src/autogen/SceneDigest.cpp
    src/autogen/SceneHistory.cpp
    src/autogen/ScenePrompt.cpp
    src/autogen/SceneGenerator.cpp
    src/autogen/SceneOperator.cpp
    src/autogen/SceneLayout.cpp)
set(WIZ_UI_SOURCES
    src/ui/FontAtlas.cpp
    src/ui/UiButton.cpp
    src/ui/UiImage.cpp
    src/ui/UiKinds.cpp
    src/ui/UiLayout.cpp
    src/ui/UiMesh.cpp
    src/ui/UiProps.cpp
    src/ui/UiSdf.cpp
    src/ui/UiText.cpp
    src/ui/UiValue.cpp
    src/ui/UiXml.cpp)

add_executable(CharonCore
    src/main.cpp
    ${WIZ_APP_SOURCES}
    ${WIZ_CORE_SOURCES}
    ${WIZ_PHYSICS_SOURCES}
    ${WIZ_RENDER_SOURCES}
    ${WIZ_STREAMING_SOURCES}
    ${WIZ_DOCUMENT_SOURCES}
    ${WIZ_SCENE_SOURCES}
    ${WIZ_COMPONENT_SOURCES}
    ${WIZ_VEHICLE_SOURCES}
    ${WIZ_SOFTCAR_SOURCES}
    ${WIZ_FLUID_SOURCES}
    ${WIZ_SPLAT_SOURCES}
    ${WIZ_XR_SOURCES}
    ${WIZ_OPENXR_SOURCES}
    ${WIZ_TRANSMISSION_SOURCES}
    ${WIZ_FORMULA_SOURCES}
    ${WIZ_CONTROL_SOURCES}
    ${WIZ_TERRAIN_SOURCES}
    ${WIZ_AUTOGEN_SOURCES}
    ${WIZ_UI_SOURCES})
# ノード式の実行エンジン（LuaJIT）。無ければ C++ の参照インタプリタに落ちる。
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/LuaJIT.cmake)
wiz_link_luajit(CharonCore)
# Version pins surfaced in the browser's About section (src/core/Versions.cpp).
# WIZ_CGLTF_VERSION must match the third_parties/cgltf submodule pin (and the
# wiz_download_header fallback URL above).
target_compile_definitions(CharonCore PRIVATE
    WIZ_FILAMENT_VERSION="${FILAMENT_VERSION}"
    WIZ_CGLTF_VERSION="1.14")

add_dependencies(CharonCore materials)
# Visual Studio でソリューションを開いたとき、F5 で起動するのを ALL_BUILD ではなく本体にする。
set_property(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT CharonCore)

# Filament's public headers use designated initializers. clang/gcc accept these
# in C++17, but MSVC requires C++20 for them - so compile the translation units
# that include Filament headers as C++20. The rest of the project stays C++17
# (CMAKE_CXX_STANDARD above).
if(MSVC)
    set_source_files_properties(${WIZ_RENDER_SOURCES} ${WIZ_OPENXR_SOURCES}
        PROPERTIES COMPILE_OPTIONS "/std:c++20")

    # Sources (and string literals) are UTF-8. Without this MSVC reads them as
    # the system code page - on a Japanese Windows that mangles the Japanese
    # text in log messages and comments (and once broke the HTML that used to
    # be embedded as a string literal).
    target_compile_options(CharonCore PRIVATE /utf-8)

    # .cpp を並列にコンパイルする。Visual Studio のジェネレータは /MP が無いと 1 つの
    # プロジェクトの .cpp を 1 本ずつ順にコンパイルする（MSBuild の /m が並べるのは
    # プロジェクトどうしだけ）。CharonCore は .cpp が 180 本を超える 1 プロジェクトなので、
    # 28 スレッドの機械で全部の作り直しが 444 秒 → 60 秒になった。Ninja では効かないが害もない。
    target_compile_options(CharonCore PRIVATE /MP)
endif()

if(WIZ_USE_MULTICORE)
    target_compile_definitions(CharonCore PRIVATE WIZ_USE_MULTICORE)
endif()
if(WIZ_WITH_CHRONO_PARSERS)
    target_compile_definitions(CharonCore PRIVATE WIZ_WITH_CHRONO_PARSERS)
endif()
if(WIZ_WITH_CHRONO_MODAL)
    target_compile_definitions(CharonCore PRIVATE WIZ_WITH_CHRONO_MODAL)
endif()
if(WIZ_WITH_PARDISO)
    target_compile_definitions(CharonCore PRIVATE WIZ_WITH_PARDISO)
endif()
if(WIZ_WITH_MUMPS)
    target_compile_definitions(CharonCore PRIVATE WIZ_WITH_MUMPS)
endif()

# ---- OpenXR（XR モード = server.mode "xr"。src/openxr/）-----------------------
# ローダーは third_parties/openxr（Khronos の OpenXR-SDK、サブモジュール）から一緒に
# ビルドする（Windows は静的ライブラリ + 動的 CRT = /MD）。Filament の Vulkan の
# platform を差し替えるので、Filament の配布に入っていない bluevk と Vulkan の
# ヘッダ（third_parties/filament-bluevk、Filament v1.81.2 の libs/bluevk/include）も使う。
# -DWIZ_WITH_OPENXR=OFF で外せる（XR モードは「このビルドには無い」で断る）。
set(_wiz_openxr_default OFF)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_parties/openxr/CMakeLists.txt"
   AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_parties/filament-bluevk/include/bluevk/BlueVK.h")
    set(_wiz_openxr_default ON)
endif()
option(WIZ_WITH_OPENXR "Build the OpenXR (HMD) mode" ${_wiz_openxr_default})
if(WIZ_WITH_OPENXR)
    set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(BUILD_API_LAYERS OFF CACHE BOOL "" FORCE)
    set(BUILD_CONFORMANCE_TESTS OFF CACHE BOOL "" FORCE)
    set(BUILD_SDK_TESTS OFF CACHE BOOL "" FORCE)
    set(BUILD_CONFORMANCE_CLI OFF CACHE BOOL "" FORCE)
    set(DYNAMIC_LOADER OFF CACHE BOOL "" FORCE)
    set(INSTALL_SYMBOLS OFF CACHE BOOL "" FORCE)
    add_subdirectory(third_parties/openxr EXCLUDE_FROM_ALL)
    target_link_libraries(CharonCore PRIVATE openxr_loader)
    target_include_directories(CharonCore PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_parties/openxr/include
        ${CMAKE_CURRENT_SOURCE_DIR}/third_parties/filament-bluevk/include)
    target_compile_definitions(CharonCore PRIVATE WIZ_HAVE_OPENXR)
    message(STATUS "WizEngine: OpenXR mode enabled (third_parties/openxr)")
else()
    message(STATUS "WizEngine: OpenXR mode disabled")
endif()

target_include_directories(CharonCore PRIVATE
    ${FILAMENT_ROOT}/include
    ${CHRONO_INCLUDE_DIRS}
    ${WIZ_DEP_INCLUDE_DIRS}
    ${DEPS_INC}
    ${CMAKE_CURRENT_SOURCE_DIR}/src)

# Chrono requires its own compile/link flags (AVX, EH handling) - and it also
# reports the CRT it was built against (/MT or /MD). Mixing CRTs across object
# files gives duplicate STL symbols (LNK2005 on std::ios_base::good and
# friends) or missing ones (unresolved type_info::`vftable'), so the CRT is set
# once, for the whole target, via MSVC_RUNTIME_LIBRARY.
#
# The default is auto-detected from Chrono's flags; if Chrono's flags do not
# mention it, override explicitly:
#   cmake -B build -DWIZ_MSVC_STATIC_RUNTIME=ON     (Chrono built with /MT)
#   cmake -B build -DWIZ_MSVC_STATIC_RUNTIME=OFF    (Chrono built with /MD)
if(MSVC)
    message(STATUS "WizEngine: CHRONO_CXX_FLAGS    = ${CHRONO_CXX_FLAGS}")
    message(STATUS "WizEngine: CHRONO_LINKER_FLAGS = ${CHRONO_LINKER_FLAGS}")

    string(FIND "${CHRONO_CXX_FLAGS}" "/MT" _chrono_static_crt)
    if(_chrono_static_crt GREATER -1)
        set(_wiz_static_default ON)
    else()
        set(_wiz_static_default OFF)
    endif()
    set(WIZ_MSVC_STATIC_RUNTIME ${_wiz_static_default} CACHE BOOL
        "Link the static MSVC runtime (/MT). Must match how Chrono was built.")

    if(WIZ_MSVC_STATIC_RUNTIME)
        message(STATUS "WizEngine: using the STATIC MSVC runtime (/MT)")
        set_property(TARGET CharonCore PROPERTY
            MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    else()
        message(STATUS "WizEngine: using the DYNAMIC MSVC runtime (/MD)")
        set_property(TARGET CharonCore PROPERTY
            MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
    endif()
endif()

# Filament must be linked against the same CRT. Its Windows release ships
# lib/x86_64/{md,mdd,mt,mtd}; pick the set that matches.
if(WIN32)
    if(WIZ_MSVC_STATIC_RUNTIME)
        set(FILAMENT_LIBDIR "${FILAMENT_ROOT}/lib/x86_64/$<IF:$<CONFIG:Debug>,mtd,mt>")
    else()
        set(FILAMENT_LIBDIR "${FILAMENT_ROOT}/lib/x86_64/$<IF:$<CONFIG:Debug>,mdd,md>")
    endif()
    message(STATUS "WizEngine: Filament libs -> ${FILAMENT_LIBDIR}")

    # GStreamer's official Windows builds use the dynamic CRT, so /MD is the
    # combination that works with every dependency here. If Chrono was built
    # with /MT, rebuild it with USE_MSVC_STATIC_RUNTIME=OFF rather than forcing
    # /MT on this target.
    if(WIZ_MSVC_STATIC_RUNTIME)
        message(WARNING
            "Building against the STATIC MSVC runtime (/MT). GStreamer expects "
            "/MD; if the link fails with duplicate or unresolved CRT symbols, "
            "rebuild Chrono with USE_MSVC_STATIC_RUNTIME=OFF and configure with "
            "-DWIZ_MSVC_STATIC_RUNTIME=OFF.")
    endif()
endif()

if(CHRONO_CXX_FLAGS)
    # Drop /MT, /MTd, /MD, /MDd - handled by MSVC_RUNTIME_LIBRARY above.
    string(REGEX REPLACE "/M[TD]d?" " " _chrono_cxx_flags "${CHRONO_CXX_FLAGS}")
    separate_arguments(_chrono_cxx_flags NATIVE_COMMAND "${_chrono_cxx_flags}")
    target_compile_options(CharonCore PRIVATE ${_chrono_cxx_flags})
endif()
if(CHRONO_LINKER_FLAGS)
    separate_arguments(_chrono_link_flags NATIVE_COMMAND "${CHRONO_LINKER_FLAGS}")
    target_link_options(CharonCore PRIVATE ${_chrono_link_flags})
endif()

target_link_directories(CharonCore PRIVATE ${FILAMENT_LIBDIR})

# Filament static libs, matched to a 1.81.x release's lib/x86_64/md contents.
# bluevk/bluegl are the Vulkan/GL loaders - bluevk provides the VkFormat symbols
# and must be linked on Windows too. 'shaders' replaced the old 'vkshaders'.
# If the linker reports a missing/absent .lib, adjust to your release's names.
set(FILAMENT_LIBS
    filament
    backend
    bluevk
    bluegl
    filabridge
    filaflat
    utils
    geometry
    smol-v
    shaders
    ibl
    basis_transcoder
    zstd)

# ---------------------------------------------------------------------------
# glTF / GLB loading (Filament's gltfio). The prebuilt releases ship it, but
# which helper libraries exist - and what they are called - varies between
# versions, so detect rather than assume. Anything in the optional list is
# linked when present and skipped when not; missing a required one turns the
# feature off and the build continues without model loading.
# ---------------------------------------------------------------------------
# Names as shipped in the 1.74-1.81 Windows releases: the uberz library is called
# uberzlib there (uberz elsewhere), so accept either.
set(GLTFIO_REQUIRED gltfio_core uberarchive)
set(GLTFIO_UBERZ_NAMES uberzlib uberz)
# ktxreader and image are back here because gltfio's Ktx2Provider references
# them for KTX2-compressed model textures, even though the environment map no
# longer goes through a KTX file.
set(GLTFIO_OPTIONAL dracodec ktxreader image stb meshoptimizer mikktspace
                    basis_transcoder camutils)
# The environment map is converted at load time on the GPU, which needs
# filament-iblprefilter (and the generatePrefilterMipmap helper it calls).
list(APPEND FILAMENT_LIBS filament-iblprefilter filament-generatePrefilterMipmap)

function(wiz_find_filament_lib name out_var)
    unset(_wiz_lib CACHE)
    find_library(_wiz_lib NAMES ${name}
                 PATHS ${FILAMENT_ROOT}/lib/x86_64
                       ${FILAMENT_ROOT}/lib/x86_64/md
                       ${FILAMENT_ROOT}/lib/x86_64/mt
                 NO_DEFAULT_PATH)
    set(${out_var} ${_wiz_lib} PARENT_SCOPE)
endfunction()

set(WIZ_HAVE_GLTFIO TRUE)
set(GLTFIO_LIBS "")
foreach(_lib IN LISTS GLTFIO_REQUIRED)
    wiz_find_filament_lib(${_lib} _path)
    if(_path)
        list(APPEND GLTFIO_LIBS ${_lib})
    else()
        message(STATUS "WizEngine: required gltfio lib not found: ${_lib}")
        set(WIZ_HAVE_GLTFIO FALSE)
    endif()
endforeach()
# uberz under whichever name this release uses.
set(_uberz_found FALSE)
foreach(_lib IN LISTS GLTFIO_UBERZ_NAMES)
    wiz_find_filament_lib(${_lib} _path)
    if(_path AND NOT _uberz_found)
        list(APPEND GLTFIO_LIBS ${_lib})
        set(_uberz_found TRUE)
    endif()
endforeach()
if(NOT _uberz_found)
    message(STATUS "WizEngine: required gltfio lib not found: uberz/uberzlib")
    set(WIZ_HAVE_GLTFIO FALSE)
endif()

foreach(_lib IN LISTS GLTFIO_OPTIONAL)
    wiz_find_filament_lib(${_lib} _path)
    if(_path)
        list(APPEND GLTFIO_LIBS ${_lib})
    endif()
endforeach()

if(WIZ_HAVE_GLTFIO)
    message(STATUS "WizEngine: glTF/GLB loading enabled -> ${GLTFIO_LIBS}")
    list(APPEND FILAMENT_LIBS ${GLTFIO_LIBS})
    target_compile_definitions(CharonCore PRIVATE WIZ_HAVE_GLTFIO)
else()
    message(WARNING
        "WizEngine: building without glTF/GLB support. Check which libraries "
        "exist under ${FILAMENT_ROOT}/lib/x86_64 and add them to "
        "GLTFIO_REQUIRED/GLTFIO_OPTIONAL in CMakeLists.txt.")
endif()

target_link_libraries(CharonCore PRIVATE
    ${FILAMENT_LIBS}
    ${CHRONO_LIBRARIES}
    PkgConfig::GST)

# cpp-httplib needs a thread library on every platform (header-only).
find_package(Threads REQUIRED)
target_link_libraries(CharonCore PRIVATE Threads::Threads)

# HTTPS（AI のシーン自動構築が OpenAI / Meshy を呼ぶ）。cpp-httplib は
# OpenSSL 3.x 以降（4.x も可）があれば HTTPS クライアントになる。CPPHTTPLIB_OPENSSL_SUPPORT は
# httplib の class の中身を変えるので、**ターゲット全体に**立てる（TU ごとに
# 立て分けると ODR 違反）。見つからなければ http:// の接続先（ローカルの
# Ollama / LM Studio など）だけ使える。Windows は -DOPENSSL_ROOT_DIR=... で
# OpenSSL（Shining Light の Win64 OpenSSL、vcpkg など）を指す。指定が無ければ
# FindOpenSSL 自身が C:/Program Files/OpenSSL-Win64 とレジストリを見る。
option(WIZ_WITH_OPENSSL "Enable HTTPS for AI scene generation (cpp-httplib + OpenSSL)" ON)
if(WIZ_WITH_OPENSSL)
    if(MSVC)
        # FindOpenSSL（3.28 で確認）が Windows で見落とす配置を、こちらで先に探す。
        #  - Win64 OpenSSL 3.2 以降 / 4.x（Shining Light）: インポートライブラリが
        #    lib/VC/x64/MD/libcrypto.lib。FindOpenSSL は lib/VC の下の x64/MD を見ない
        #  - FireDaemon などの zip: <展開先>/x64/{include,lib,bin}
        #  - 既定以外の場所に入れて OPENSSL_ROOT_DIR を指定していない（PATH にある
        #    openssl.exe の親から推す）
        # 見つけたら OPENSSL_ROOT_DIR と、FindOpenSSL の MSVC 分岐が使うキャッシュ変数
        # （LIB_EAY_RELEASE / SSL_EAY_RELEASE。見つかっていれば find_library は探し
        # 直さない）を渡す。OPENSSL_ROOT_DIR があると FindOpenSSL は NO_DEFAULT_PATH で
        # 探すので、CMAKE_LIBRARY_PATH に足すやり方は効かない。/MD のインポート
        # ライブラリは DLL 越しなので Debug（/MDd）のビルドからも使える。
        set(_ossl_cands "")
        if(OPENSSL_ROOT_DIR)
            list(APPEND _ossl_cands "${OPENSSL_ROOT_DIR}")
        endif()
        if(DEFINED ENV{OPENSSL_ROOT_DIR})
            list(APPEND _ossl_cands "$ENV{OPENSSL_ROOT_DIR}")
        endif()
        find_program(WIZ_OPENSSL_EXE NAMES openssl)
        if(WIZ_OPENSSL_EXE)
            get_filename_component(_ossl_exe_dir "${WIZ_OPENSSL_EXE}" DIRECTORY)
            get_filename_component(_ossl_exe_root "${_ossl_exe_dir}" DIRECTORY)
            list(APPEND _ossl_cands "${_ossl_exe_root}")
        endif()
        file(TO_CMAKE_PATH "$ENV{ProgramFiles}" _ossl_pf)
        if(NOT _ossl_pf)
            set(_ossl_pf "C:/Program Files")
        endif()
        list(APPEND _ossl_cands "${_ossl_pf}/OpenSSL-Win64" "${_ossl_pf}/OpenSSL"
             "${_ossl_pf}/FireDaemon OpenSSL 4" "${_ossl_pf}/FireDaemon OpenSSL 3"
             "C:/OpenSSL-Win64" "C:/OpenSSL")
        set(_ossl_notes "")
        set(_ossl_pick "")
        foreach(_c IN LISTS _ossl_cands)
            foreach(_r "${_c}" "${_c}/x64")
                if(NOT EXISTS "${_r}")
                    continue()
                endif()
                if(NOT EXISTS "${_r}/include/openssl/ssl.h")
                    file(GLOB _ossl_only_dlls "${_r}/bin/libssl-*.dll" "${_r}/libssl-*.dll")
                    if(_ossl_only_dlls)
                        list(APPEND _ossl_notes
                            "${_r}: DLLs only, no include/openssl/ssl.h (the 'Light' installer? install the full one)")
                    endif()
                    continue()
                endif()
                set(_ossl_libdirs "${_r}/lib/VC/x64/MD" "${_r}/lib/VC/x64/MDd"
                                  "${_r}/lib/VC" "${_r}/lib" "${_r}/lib64")
                unset(_ossl_crypto CACHE)
                unset(_ossl_ssl CACHE)
                find_library(_ossl_crypto NAMES libcrypto libcrypto64MD libcrypto64MDd
                    PATHS ${_ossl_libdirs} NO_DEFAULT_PATH NO_CACHE)
                find_library(_ossl_ssl NAMES libssl libssl64MD libssl64MDd
                    PATHS ${_ossl_libdirs} NO_DEFAULT_PATH NO_CACHE)
                if(_ossl_crypto AND _ossl_ssl)
                    set(_ossl_pick "${_r}")
                    break()
                endif()
                list(APPEND _ossl_notes
                    "${_r}: has headers but no libcrypto.lib / libssl.lib under lib/VC/x64/MD, lib/VC or lib")
            endforeach()
            if(_ossl_pick)
                break()
            endif()
        endforeach()
        if(_ossl_pick)
            set(OPENSSL_ROOT_DIR "${_ossl_pick}")
            if(NOT LIB_EAY_RELEASE)
                set(LIB_EAY_RELEASE "${_ossl_crypto}" CACHE FILEPATH "OpenSSL libcrypto import library" FORCE)
            endif()
            if(NOT SSL_EAY_RELEASE)
                set(SSL_EAY_RELEASE "${_ossl_ssl}" CACHE FILEPATH "OpenSSL libssl import library" FORCE)
            endif()
            message(STATUS "WizEngine: OpenSSL candidate -> ${_ossl_pick}")
        endif()
    endif()
    find_package(OpenSSL 3.0 COMPONENTS SSL Crypto)
endif()
if(WIZ_WITH_OPENSSL AND OpenSSL_FOUND)
    target_compile_definitions(CharonCore PRIVATE CPPHTTPLIB_OPENSSL_SUPPORT)
    target_link_libraries(CharonCore PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    if(WIN32)
        # httplib が Windows の証明書ストアを読む（CertOpenSystemStore）。
        target_link_libraries(CharonCore PRIVATE crypt32)
        # 実行時に要る DLL を exe の隣へ写す。PATH に頼ると、GStreamer の bin に
        # 入っている別の版の DLL を先に拾うことがある（exe の隣が最優先）。
        # DLL 名にはメジャー版が入る（3.x = libssl-3-x64.dll、4.x = libssl-4-x64.dll。
        # OpenSSL の VERSION.dat の SHLIB_VERSION）ので、見つけた版で探す。
        get_filename_component(_ossl_found_root "${OPENSSL_INCLUDE_DIR}" DIRECTORY)
        set(_ossl_major "${OPENSSL_VERSION_MAJOR}")
        if(NOT _ossl_major)
            string(REGEX MATCH "^[0-9]+" _ossl_major "${OPENSSL_VERSION}")
        endif()
        file(GLOB _ossl_dlls
            "${_ossl_found_root}/bin/libssl-${_ossl_major}*.dll"
            "${_ossl_found_root}/bin/libcrypto-${_ossl_major}*.dll"
            "${_ossl_found_root}/libssl-${_ossl_major}*.dll"
            "${_ossl_found_root}/libcrypto-${_ossl_major}*.dll")
        if(_ossl_dlls)
            add_custom_command(TARGET CharonCore POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_ossl_dlls} $<TARGET_FILE_DIR:CharonCore>
                COMMENT "Copying OpenSSL DLLs next to CharonCore.exe")
        else()
            message(WARNING
                "WizEngine: OpenSSL DLLs (libssl-${_ossl_major}*.dll / libcrypto-${_ossl_major}*.dll) "
                "not found under ${_ossl_found_root} - put them next to CharonCore.exe or on PATH")
        endif()
    endif()
    message(STATUS "WizEngine: HTTPS for AI scene generation -> OpenSSL ${OPENSSL_VERSION} (${OPENSSL_INCLUDE_DIR})")
else()
    message(STATUS
        "WizEngine: no OpenSSL 3 or later - AI scene generation can only reach http:// "
        "endpoints (set OPENSSL_ROOT_DIR to enable https)")
    if(WIZ_WITH_OPENSSL AND MSVC)
        # どこを見て、なぜ使えなかったかを出す（configure の出力だけで切り分けられるように）。
        if(NOT _ossl_cands)
            set(_ossl_cands "(none)")
        endif()
        string(REPLACE ";" ", " _ossl_cands_text "${_ossl_cands}")
        message(STATUS "WizEngine:   looked in: ${_ossl_cands_text}")
        foreach(_n IN LISTS _ossl_notes)
            message(STATUS "WizEngine:   ${_n}")
        endforeach()
        message(STATUS "WizEngine:   OPENSSL_INCLUDE_DIR=${OPENSSL_INCLUDE_DIR}")
        message(STATUS "WizEngine:   LIB_EAY_RELEASE=${LIB_EAY_RELEASE} SSL_EAY_RELEASE=${SSL_EAY_RELEASE}")
        message(STATUS "WizEngine:   pass -DOPENSSL_ROOT_DIR=<folder that has include/openssl/ssl.h>")
    endif()
endif()

if(UNIX AND NOT APPLE)
    target_link_libraries(CharonCore PRIVATE ${CMAKE_DL_LIBS})

    # Window モードの窓を X11 で世話する（モニターへ動かす・全画面。src/streaming/X11Window）。
    # 無ければ窓は出るが、モニターの選択と全画面が効かないだけ。XRandR はモニターの一覧
    # （無ければ画面全体を 1 台として扱う）。-DWIZ_WITH_X11=OFF で外せる。
    option(WIZ_WITH_X11 "Window mode: place windows on monitors and go fullscreen via X11" ON)
    if(WIZ_WITH_X11)
        find_package(X11)
        if(X11_FOUND)
            target_compile_definitions(CharonCore PRIVATE WIZ_HAVE_X11)
            target_include_directories(CharonCore PRIVATE ${X11_INCLUDE_DIR})
            target_link_libraries(CharonCore PRIVATE ${X11_LIBRARIES})
            if(X11_Xrandr_FOUND)
                target_compile_definitions(CharonCore PRIVATE WIZ_HAVE_XRANDR)
                target_include_directories(CharonCore PRIVATE ${X11_Xrandr_INCLUDE_PATH})
                target_link_libraries(CharonCore PRIVATE ${X11_Xrandr_LIB})
                message(STATUS "WizEngine: X11 + XRandR found - window mode can pick monitors")
            else()
                message(STATUS "WizEngine: X11 found, XRandR not (libxrandr-dev) - "
                               "window mode sees the whole screen as one monitor")
            endif()
        else()
            message(STATUS "WizEngine: X11 not found (libx11-dev) - window mode cannot pick "
                           "monitors or go fullscreen")
        endif()
    endif()
endif()

if(WIN32)
    # Filament's GL loader (bluegl) calls into Windows OpenGL/GDI; ws2_32 for httplib.
    # shlwapi: utils::Path (pulled in by gltfio) calls PathIsRelative.
    # shell32: SHFileOperationW (src/core/Trash.cpp, the recycle bin).
    target_link_libraries(CharonCore PRIVATE opengl32 gdi32 user32 ws2_32 shlwapi shell32)
endif()

# ---------------------------------------------------------------------------
# Tests. tests/vehicle は Chrono も Filament も要らない単体テストで、単独でも
# configure できる（tests/vehicle/CMakeLists.txt 参照）。本体と一緒に回すなら
#   cmake -B build -DWIZ_BUILD_TESTS=ON && cmake --build build && ctest --test-dir build
# ---------------------------------------------------------------------------
option(WIZ_BUILD_TESTS "Build the unit tests (vehicle, soft body, soft car, document, terrain, ui) alongside the engine" OFF)
if(WIZ_BUILD_TESTS)
    enable_testing()
    # テストは単独でも configure できる（tests/<名前>/CMakeLists.txt）。
    # ここでは「あるものだけ」取り込む - 片方だけ持っているクローンでも
    # -DWIZ_BUILD_TESTS=ON が configure エラーにならないように。
    foreach(_test vehicle softbody softcar document terrain ui)
        if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/tests/${_test}/CMakeLists.txt)
            add_subdirectory(tests/${_test})
        endif()
    endforeach()
endif()
