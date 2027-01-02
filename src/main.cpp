#include <algorithm>
#include <cctype>
#include <optional>
#include <atomic>
#include <chrono>
#include <fstream>

#ifdef _WIN32
#include <direct.h>   // _getcwd, for the "where did we look?" message
#else
#include <unistd.h>
#endif
#include <cmath>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>
#include <thread>

#include <functional>
#include <memory>
#include <mutex>

#include <nlohmann/json.hpp>

#include <math/mat4.h>
#include <math/vec3.h>

#include "streaming/AudioDecode.h"
#include "streaming/HttpServer.h"
#include "core/Ascii.h"
#include "core/Json.h"
#include "core/KeyName.h"
#include "core/Log.h"
#include "core/Versions.h"
#include "core/AssetError.h"
#include "core/CpuAffinity.h"
#include "components/EditorComponent.h"
#include "audio/AudioClip.h"
#include "audio/AudioOutput.h"
#include "streaming/AudioPlayer.h"
#include "document/AudioTypes.h"
#include "document/EditorTypes.h"
#include "document/SceneDocument.h"
#include "core/PortScan.h"
#include "components/PhysicsControlComponent.h"
#include "components/StreamControlComponent.h"
#include "components/TerrainComponent.h"
#include "components/ControlComponent.h"
#include "control/FormulaTools.h"
#include "control/TableData.h"
#include "components/ClothComponent.h"
#include "components/SharedMemoryComponent.h"
#include "components/EffectsComponent.h"
#include "components/FluidComponent.h"
#include "components/NodeBeamComponent.h"
#include "components/VehicleComponent.h"
#include "components/PrefabComponent.h"
#include "components/SoftTireComponent.h"
#include "components/ScatterComponent.h"
#include "components/AutoGenComponent.h"
#include "app/AppConfig.h"
#include "app/BatchRun.h"
#include "app/EngineComponents.h"
#include "app/EventCommands.h"
#include "app/FileDialog.h"
#include "app/PadInput.h"
#include "app/PhysicsLoop.h"
#include "app/RockyLink.h"
#include "app/XrControllerModels.h"
#include "autogen/AiConfig.h"
#include "autogen/HttpClient.h"
#include "physics/PhysicsTuning.h"
#include "openxr/OpenXrSession.h"
#include "xr/XrHand.h"
#include "xr/XrRig.h"
#include "physics/PhysicsWorld.h"
#include "physics/PluginWorld.h"
#include "render/Renderer.h"
#include "scene/Scene.h"
#include "scene/AssetFolders.h"
#include "scene/AssetUpload.h"
#include "scene/TableImport.h"
#include "physics/ModelImport.h"
#include "core/Stats.h"
#include "streaming/VideoStreamer.h"
#include "streaming/WebRtcStreamer.h"
#include "scene/MathBridge.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace {
// シグナル / コンソールのハンドラ（別スレッド）と 3 本のスレッドが読み書きする。
// ロックフリーの atomic はシグナルハンドラからも触れる。
std::atomic<int> g_run{1};
void onSignal(int) { g_run = 0; }

#ifdef _WIN32
// Windows: std::signal(SIGINT) rides on the console control handler installed
// by the CRT, and whether the process survives after the handler returns is
// not guaranteed - in practice Ctrl-C could kill the process before the clean
// shutdown path (thread joins, pipeline teardown, "stopped.") ever ran.
// Registering our own handler and returning TRUE marks the event as fully
// handled, so nothing terminates the process behind our back.
BOOL WINAPI onConsoleCtrl(DWORD type) {
    switch (type) {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT:
        case CTRL_CLOSE_EVENT:  // window close: ~5 s grace to shut down
            g_run = 0;
            return TRUE;
        default:
            return FALSE;
    }
}
#endif

// 計算式の道具（/formula/spec・check・run。保存しない・シーンを触らない純粋な処理）。
// 関数ファイルを書く（lib.write）のはエディタカメラのページだけ（canWrite）。
std::string formulaToolsHandler(const std::string& op, const std::string& name,
                                const std::string& body, bool canWrite) {
    namespace ctl = wizengine::control;
    if (op == "spec") return ctl::formulaSpecMarkdown();
    if (op == "check") return ctl::formulaCheckJson(body);
    if (op == "run") return ctl::formulaRunJson(body);
    if (op == "lib.list") return ctl::formulaLibraryListJson();
    if (op == "lib.read") return ctl::formulaLibraryRead(name);
    if (op == "lib.check") return ctl::formulaLibraryCheckJson(name, body);
    if (op == "lib.write") {
        if (!canWrite) {
            return "{\"ok\":false,\"error\":\"関数ファイルを書けるのはエディタカメラのページだけです\"}";
        }
        return ctl::formulaLibraryWriteJson(name, body);
    }
    return "{}";
}

// 制御盤の「CSV を選ぶ」（POST /table）。assets/data/ へ書くので、エディタのある起動では
// エディタカメラのページだけ（allowed）。Window / OpenXR モードの制御盤からは受ける。
std::string tableUploadHandler(Scene& scene, bool allowed, const std::string& table,
                               const std::string& file, const std::string& body, int& status) {
    nlohmann::json reply;
    if (!allowed) {
        status = 403;
        reply["ok"] = false;
        reply["error"] = "CSV の取込はエディタカメラのページからだけできます";
        return wizengine::jsonDumpLenient(reply);
    }
    const auto r = wizengine::tableimport::importBytes(scene.editor(), table, file, body);
    scene.editor().setStatus(r.message);
    if (!r.ok) status = 400;
    reply["ok"] = r.ok;
    reply["file"] = r.file;
    reply[r.ok ? "message" : "error"] = r.message;
    return wizengine::jsonDumpLenient(reply);
}

// 制御器の table:<名前>.open（UI の「波形CSVロード」など）とイベントの appControl: ファイル選択ダイアログで
// CSV を選び、シーンの表（<control><table>）を替える。only = 表の名前（空 = ダイアログで選ばせる）。
// 確かめと写しはダイアログのスレッドで（描画も物理も止めない）。だめな理由はダイアログが
// 出して、もう一度選ばせる。
void openTableDialog(Scene& scene, FileDialog& dialog, const std::string& only = {}) {
    auto tables = scene.editor().tables();
    if (!only.empty()) {
        tables.erase(std::remove_if(tables.begin(), tables.end(),
                                    [&](const auto& t) { return t.name != only; }),
                     tables.end());
    }
    if (tables.empty()) {
        LOGW("control", "this scene has no <control><table> to load a CSV into");
        return;
    }
    FileDialog::Options opt;
    opt.title = "表（CSV）を読み込む";
    opt.filterLabel = "表 (*.csv; *.tsv; *.txt)";
    opt.filterPattern = "*.csv;*.tsv;*.txt";
    opt.folder = wizengine::assetPath("data");
    opt.choiceLabel = "読み込む表";
    for (const auto& t : tables) opt.choices.push_back(t.name);
    dialog.open(std::move(opt), [&scene, tables](const std::string& path, std::size_t choice) {
        const auto r = wizengine::tableimport::importFile(
            scene.editor(), choice < tables.size() ? tables[choice].name : std::string(), path);
        scene.editor().setStatus(r.message);
        return r.ok ? std::string() : r.message;
    });
}

void installStopHandler() {
#ifdef _WIN32
    SetConsoleCtrlHandler(onConsoleCtrl, TRUE);
#else
    std::signal(SIGINT, onSignal);
#endif
}
}  // namespace

// The real work; main() wraps it so a thrown exception is reported instead of
// terminating the process silently - which is what "it just closes" looks like
// when the .exe is started from Explorer and the console vanishes with it.
static int run(int argc, char** argv);

int main(int argc, char** argv) {
    wizengine::logging::init();
    wizengine::logging::setThreadName("main");
    try {
        return run(argc, argv);
    } catch (const wizengine::AssetError& e) {
        // Something the scene names (a material, a model, a texture) could
        // not be loaded. Stopping is
        // deliberate: running on with a missing model or texture produces a
        // scene that silently differs from the configured one.
        LOGE("app", "%s", e.what());
        std::printf(
            "\nCheck the file name (assets/scenes/*.xml or SceneConfig.h) and "
            "that the file sits under assets/ next to CharonCore.exe.\n"
            "(press Enter to close)\n");
        std::getchar();
        return 1;
    } catch (const std::exception& e) {
        LOGE("app", "%s", e.what());
        std::printf("(press Enter to close)\n");
        std::getchar();
        return 1;
    } catch (...) {
        LOGE("app", "unknown failure during startup");
        std::printf("(press Enter to close)\n");
        std::getchar();
        return 1;
    }
}

// ---- 起動設定（config.json）------------------------------------------------
// 実行環境・システムに関わる設定（出力モードとポート・映像・CPU コア・ログ・
// カメラのスロット・起動シーン・物理バックエンドの選び方・AI の接続先）は全部
// config.json（app/AppConfig.h）。exe 引数は従来どおり使え、config.json より
// 優先される。
//
// Codec guide: H264 = the compatibility baseline (every browser and device,
// hardware encode). H265 = better quality per bit, viewers Chrome 136+/
// Safari 18+ only (Edge and Firefox never offer it in WebRTC). AV1 = best
// compression, royalty free, Chrome/Edge/Firefox viewers, needs an
// AV1-capable GPU (RDNA3+/RTX40+/Arc) and rtpav1pay. VP9 = the software
// (CPU-encode) fallback. H265/AV1 fall back to H264 with a warning when
// their pieces are missing.
static std::optional<VideoCodec> codecFromName(std::string v) {
    v = wizengine::toLowerAscii(std::move(v));
    if (v == "h264") return VideoCodec::H264;
    if (v == "h265" || v == "hevc") return VideoCodec::H265;
    if (v == "av1") return VideoCodec::AV1;
    if (v == "vp9") return VideoCodec::VP9;
    return std::nullopt;
}

static void printUsage() {
    std::printf(
        "usage: CharonCore [web [httpPort] | window [scene] | stream [host] [port] | "
        "rtsp [url]]\n"
        "                 [--config FILE] [--scene NAME] [--port N] [--physics-cores SPEC] "
        "[--render-cores SPEC]\n"
        "                 [--physics-threads N] [--max-cameras N]\n"
        "                 [--codec CODEC] [--encoder ELEMENT]\n\n"
        "All settings live in config.json (next to assets/; --config picks "
        "another file).\nThe options above override it for one run.\n\n"
        "window shows the simulation in a local window (simulate only, no editor).\n"
        "Its scene is the given name in assets/scenes (default: default); the\n"
        "control panel is served at http://127.0.0.1:<httpPort>/ for a browser.\n"
        "--scene NAME picks the startup scene in any mode.\n"
        "batch <scene> runs the scene headless as fast as possible and writes CSV\n"
        "(CharonCore batch --help for --until / --out / --set / --sweep).\n"
        "--fullscreen / --windowed set how the windows start (config: window.fullscreen);\n"
        "F11 or Alt+Enter toggles it. Each active camera gets its own window\n"
        "(config: window.allCameras), on the monitor given by window.monitors.\n\n"
        "SPEC is a core list: \"0-11\", \"0,2,4\", \"3\" or \"0-3,8,12-13\".\n"
        "CODEC is h264 (default; every browser), h265 (Chrome/Safari only),\n"
        "av1 (needs an AV1-capable GPU) or vp9 (software).\n"
        "ELEMENT is a GStreamer encoder element for that codec (amfh264enc = "
        "primary GPU,\namfh264device1enc = next, ...; list them with "
        "gst-inspect-1.0 amfcodec).\n");
}

int run(int argc, char** argv) {
    // ---- 1. config.json の場所（--config）と --help だけ先に見る -------------
    std::string configPath = "config.json";
    bool configExplicit = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h" || arg == "/?") {
            // batch の使い方は runBatch が出す（下で batch として読む）。
            bool batch = false;
            for (int k = 1; k < argc; ++k) batch = batch || std::string(argv[k]) == "batch";
            if (!batch) {
                printUsage();
                return 0;
            }
        }
        if (arg == "--config" && i + 1 < argc) {
            configPath = argv[++i];
            configExplicit = true;
        }
    }

    // ---- 2. config.json を読む ----------------------------------------------
    wizengine::AppConfig cfg;
    {
        const wizengine::ConfigLoad load = wizengine::loadAppConfig(configPath, cfg);
        if (!load.found) {
            if (configExplicit) {
                throw std::runtime_error("config file not found: " + configPath);
            }
            LOGI("app", "config.json not found in the working directory - using "
                        "built-in defaults");
        } else if (!load.error.empty()) {
            // 壊れた設定で黙って既定値のまま動くと、どの値が効いているのか
            // 分からなくなるので止める（main が理由を出して Enter を待つ）。
            throw std::runtime_error(configPath + ": " + load.error);
        } else {
            LOGI("app", "config: %s", configPath.c_str());
        }
        for (const auto& w : load.warnings) {
            LOGW("app", "config: %s", w.c_str());
        }
    }
    // ログの段階: 環境変数 WIZENGINE_LOG があればそちら（logging::init が読んだ
    // まま）、無ければ config.json の log.level。
    if (!std::getenv("WIZENGINE_LOG")) {
        using wizengine::logging::Level;
        const std::string& lv = cfg.logLevel;
        wizengine::logging::setLevel(lv == "debug"  ? Level::Debug
                                     : lv == "warn" ? Level::Warn
                                     : lv == "error" ? Level::Error
                                                     : Level::Info);
    }
    // API キーは config.json が空なら環境変数から。
    wizengine::autogen::fillAiKeysFromEnvironment(cfg.ai);

    // ---- 3. exe 引数で上書き（従来の起動スクリプトがそのまま効く）------------
    //   CharonCore web [httpPort]         -> browser only (WebRTC video)
    //   CharonCore window                 -> local preview window on this PC
    //   CharonCore stream [host] [port]   -> RTP/UDP stream
    //   CharonCore rtsp [url]             -> publish to an RTSP server
    std::vector<std::string> positional;
    std::string sceneArg;  // --scene NAME（どのモードでも起動シーンを上書き）
    bool sceneArgGiven = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next = [&](const char* what) -> std::string {
            if (i + 1 < argc) return argv[++i];
            LOGW("app", "%s needs a value - ignoring", what);
            return {};
        };
        if (arg == "--config") {
            next("--config");  // 1. で読んだ
        } else if (arg == "--scene") {
            sceneArg = next("--scene");
            sceneArgGiven = true;
        } else if (arg == "--port") {
            const std::string v = next("--port");
            const int p = std::atoi(v.c_str());
            if (p >= 1 && p <= 65535) {
                cfg.server.httpPort = p;
            } else if (!v.empty()) {
                LOGW("http", "--port %s is out of range - using %d", v.c_str(), cfg.server.httpPort);
            }
        } else if (arg == "--fullscreen") {
            cfg.window.fullscreen = true;
        } else if (arg == "--windowed") {
            cfg.window.fullscreen = false;
        } else if (arg == "--physics-cores") {
            cfg.cpu.physicsCores = next("--physics-cores");
        } else if (arg == "--render-cores") {
            cfg.cpu.renderCores = next("--render-cores");
        } else if (arg == "--physics-threads") {
            const std::string v = next("--physics-threads");
            // windows.h の max マクロと衝突するので std::max は使わない。
            const int n = v.empty() ? cfg.cpu.physicsThreads : std::atoi(v.c_str());
            cfg.cpu.physicsThreads = n < 0 ? 0 : n;
        } else if (arg == "--max-cameras") {
            const std::string v = next("--max-cameras");
            const int n = v.empty() ? 0 : std::atoi(v.c_str());
            if (n >= 1 && n <= wizengine::editor::kMaxCameraSlots) {
                cfg.scene.maxCameras = std::size_t(n);
            } else if (!v.empty()) {
                LOGW("app", "--max-cameras %s is out of range (1-%d) - ignoring",
                     v.c_str(), wizengine::editor::kMaxCameraSlots);
            }
        } else if (arg == "--encoder") {
            const std::string v = next("--encoder");
            if (!v.empty()) cfg.video.encoder = v;
        } else if (arg == "--codec") {
            const std::string v = next("--codec");
            if (codecFromName(v)) {
                cfg.video.codec = v;
            } else if (!v.empty()) {
                LOGW("app", "--codec %s is not one of h264/h265/av1/vp9 - ignoring",
                     v.c_str());
            }
        } else {
            positional.push_back(arg);
        }
    }
    if (!positional.empty()) {
        cfg.server.mode = positional[0];
        if (cfg.server.mode == "stream") {
            if (positional.size() > 1) cfg.server.streamHost = positional[1];
            if (positional.size() > 2) cfg.server.streamPort = std::atoi(positional[2].c_str());
        } else if (cfg.server.mode == "rtsp") {
            if (positional.size() > 1) cfg.server.rtspUrl = positional[1];
        } else if (cfg.server.mode == "web" && positional.size() > 1) {
            const int p = std::atoi(positional[1].c_str());
            if (p >= 1 && p <= 65535) {
                cfg.server.httpPort = p;
            } else {
                LOGW("http", "port '%s' is out of range - using %d",
                     positional[1].c_str(), cfg.server.httpPort);
            }
        } else if ((cfg.server.mode == "window" || cfg.server.mode == "xr") &&
                   positional.size() > 1) {
            // CharonCore window <シーン名> / CharonCore xr <シーン名>
            sceneArg = positional[1];
            sceneArgGiven = true;
        } else if (cfg.server.mode != "web" && cfg.server.mode != "window" &&
                   cfg.server.mode != "xr" && cfg.server.mode != "batch") {
            LOGW("app", "unknown mode '%s' - using web", cfg.server.mode.c_str());
            cfg.server.mode = "web";
        }
    }
    // Window モード = このマシンの窓でシミュレーションを見るだけの起動。エディタは無く
    // （シミュレート固定）、起動シーンは引数（無ければ default）。config.json の
    // scene.startupScene / startMode は見ない = 「どのシーンを走らせるか」は起動の
    // たびに決める物なので。
    // XR モード = Window モード + HMD（OpenXR）。窓は XR カメラのミラーになる。
    // OpenXR が使えなければ（ランタイムが無い・HMD が無い）Window モードとして走る。
    const bool xrMode = cfg.server.mode == "xr";
    if (xrMode) cfg.server.mode = "window";
    if (cfg.server.mode == "window") {
        cfg.scene.editorEnabled = false;
        cfg.scene.startMode = wizengine::editor::AppMode::Simulate;
        cfg.scene.startupScene = "default";
    }
    if (sceneArgGiven) {
        // 拡張子を書いても、パスで書いても名前だけを使う（assets/scenes の中の物）。
        std::string name = sceneArg;
        const auto slash = name.find_last_of("/\\");
        if (slash != std::string::npos) name = name.substr(slash + 1);
        for (const char* ext : {".xml", ".json"}) {
            const std::size_t n = std::strlen(ext);
            if (name.size() > n && name.compare(name.size() - n, n, ext) == 0) {
                name.resize(name.size() - n);
            }
        }
        if (name.empty()) {
            LOGW("app", "--scene needs a name - using %s", cfg.scene.startupScene.c_str());
        } else {
            cfg.scene.startupScene = name;
        }
    }
    if (cfg.scene.editorCamera >= cfg.scene.maxCameras) cfg.scene.editorCamera = 0;
    if (!cfg.video.encoder.empty()) WebRtcStreamer::setEncoderOverride(cfg.video.encoder);

    // 以下は確定した設定の写し（従来の変数名のまま使う）。
    const int kWidth = cfg.video.width;
    const int kHeight = cfg.video.height;
    const int kFps = cfg.video.fps;
    const VideoCodec videoCodec = codecFromName(cfg.video.codec).value_or(VideoCodec::H264);
    const std::string& physicsCoreSpec = cfg.cpu.physicsCores;
    const std::string& renderCoreSpec = cfg.cpu.renderCores;
    const int physicsThreads = cfg.cpu.physicsThreads;
    OutputMode outputMode = OutputMode::None;
    const std::string& host = cfg.server.streamHost;
    const int port = cfg.server.streamPort;
    const int httpPort = cfg.server.httpPort;
    const std::string& rtspUrl = cfg.server.rtspUrl;
    if (cfg.server.mode == "window") outputMode = OutputMode::Window;
    else if (cfg.server.mode == "stream") outputMode = OutputMode::Stream;
    else if (cfg.server.mode == "rtsp") outputMode = OutputMode::Rtsp;
    const std::string materialPath = "shaded.filamat";

    // 頭の無いバッチ実行（CharonCore batch <シーン> ...。app/BatchRun.h）: 描画も配信も
    // ブラウザも使わずにシーンを最速で回して CSV を書く。引数は自分で読み直す。
    if (cfg.server.mode == "batch") return runBatch(argc, argv, cfg, materialPath);

    // Everything below is loaded from the working directory, so running the
    // .exe from somewhere else (double-clicking it, or a shortcut with the
    // wrong "start in") used to fail deep inside Filament with no explanation.
    // Check up front and say exactly what is missing and where we looked.
    {
        struct Required {
            const char* path;
            const char* what;
            bool fatal;
        };
        // Only files that NO loader checks for itself. The materials and any
        // model or texture are validated where they are read (AssetError), so
        // listing them here as well would be a second list to keep in sync -
        // the very thing that let a newly added file slip through before.
        //
        // The browser UI is the exception: it is served per request, so a
        // missing index.html would only show up as a blank page much later.
        const Required required[] = {
            {"assets/web/index.html", "browser UI", true},
        };

        std::vector<std::string> missing, optional;
        for (const auto& r : required) {
            std::ifstream f(r.path, std::ios::binary);
            if (f) continue;
            (r.fatal ? missing : optional)
                .push_back(std::string(r.path) + "  (" + r.what + ")");
        }

        if (!optional.empty()) {
            LOGW("app", "optional files not found:");
            for (const auto& m : optional) LOGW("app", "  %s", m.c_str());
        }
        if (!missing.empty()) {
            char cwd[1024] = {0};
#ifdef _WIN32
            _getcwd(cwd, sizeof(cwd));
#else
            getcwd(cwd, sizeof(cwd));
#endif
            LOGE("app", "required files are missing (current directory: %s)",
                 cwd);
            for (const auto& m : missing) LOGE("app", "  missing: %s", m.c_str());
            std::printf(
                "\nThese are produced by the build and live next to the "
                "executable.\n"
                "Run CharonCore.exe from that folder, for example:\n"
                "  cd build\\Release  (or wherever CharonCore.exe is)\n"
                "  CharonCore.exe\n"
                "If you started it by double-clicking, set the shortcut's "
                "\"Start in\" to that folder.\n\n(press Enter to close)\n");
            std::getchar();
            return 1;
        }
    }

    installStopHandler();

    // Backend (core / multicore): config.json の physics.backend。
    const PhysicsBackend requested = cfg.scene.backend;
    wizengine::physics::setPhysicsPluginPath(cfg.scene.physicsPlugin);
    PhysicsWorld physics(requested);
    if (wizengine::engineCodename()[0] != '\0') {
        LOGI("app", "%s %s \"%s\"", wizengine::productName(), wizengine::engineVersion(),
             wizengine::engineCodename());
    } else {
        LOGI("app", "%s %s", wizengine::productName(), wizengine::engineVersion());
    }
    LOGI("physics",
         "backend: requested=%s  compiled-in multicore=%s  using=%s",
         backendLabel(requested),
         multicoreAvailable() ? "yes" : "no", physics.backendName());
    // ---- OpenXR（XR モード）: Engine を作る前にランタイムと HMD を探す --------------
    // Filament の Vulkan のデバイスを OpenXR に作らせる（HMD がつながった GPU）ので、
    // Renderer より先。Renderer より後に壊れるようにここで宣言する（インスタンスは
    // Vulkan の後に返す）。
    wizengine::openxr::Session xrSession;
    // コントローラの本物のモデル（ランタイムの拡張がくれる glTF）を手の姿勢に描く。
    wizengine::XrControllerModels xrControllerModels;
    bool xrOn = false;
    if (xrMode) {
        std::string why;
        if (xrSession.createInstance(why)) {
            xrOn = true;
            LOGI("xr", "OpenXR runtime: %s, HMD: %s", xrSession.runtimeName().c_str(),
                 xrSession.systemName().c_str());
        } else {
            LOGW("xr", "OpenXR is not available (%s) - running as window mode", why.c_str());
        }
    }
    wizengine::Renderer renderer(kWidth, kHeight, materialPath,
                                 xrOn ? xrSession.platform() : nullptr);
    // カメラのスロット・起動シーンとモード・休止・バックエンドの選び方
    // （config.json の scene / physics）。
    Scene scene(physics, renderer, cfg.scene);
    // ---- CPU cores -------------------------------------------------------
    // Pin before anything starts: Chrono sizes its worker pool at build time,
    // and those workers inherit the affinity of the thread that creates them.
    const wizengine::CoreSet physicsCores =
        wizengine::parseCoreSet(physicsCoreSpec);
    const wizengine::CoreSet renderCores =
        wizengine::parseCoreSet(renderCoreSpec);
    {
        const wizengine::CoreSet available = wizengine::availableCores();
        LOGI("cpu", "this process may use %s", available.describe().c_str());
        if (!physicsCores.empty()) {
            LOGI("cpu", "physics on %s", physicsCores.describe().c_str());
        }
        if (!renderCores.empty()) {
            LOGI("cpu", "render/encode on %s",
                 renderCores.describe().c_str());
        }
        int threads = physicsThreads;
        if (threads < 1 && !physicsCores.empty()) {
            threads = physicsCores.count();  // one worker per pinned core
        }
        if (threads >= 1) physics.setNumThreads(threads);
    }

    scene.build();
    // ジョイントの線はシーンごとの設定（<visual> の <marks jointLines>）。Window / OpenXR モードでは
    // config.json で全シーンまとめて消せる。
    if (outputMode == OutputMode::Window) scene.setJointLinesAllowed(cfg.window.jointLines);
    // build() の中でシーン設定がエディタ文書の初期値になるので、レートや
    // モードを読むのはここから。
    LOGI("physics", "rate: %d Hz (scene default), substeps %d",
         scene.physicsHz(), scene.substeps());
    LOGI("app", "start mode: %s (%s)", wizengine::editor::modeName(scene.mode()),
         scene.editorEnabled() ? "switchable from the browser header"
                               : "window mode: simulate only, no editor");

    // ---- OpenXR: セッションと目 ---------------------------------------------------
    // 目で見るカメラ = 最初の有効な XR カメラ。無ければカメラ 0 を XR カメラにする
    // （今の視点の真下に立つ。シーンの文書は書き換えない = 保存しない起動なので）。
    std::size_t xrCam = 0;
    if (xrOn) {
        std::string why;
        if (!xrSession.start(why)) {
            LOGW("xr", "could not start the OpenXR session (%s) - running as window mode",
                 why.c_str());
            xrSession.releaseEyes();
            xrOn = false;
        }
    }
    if (xrOn) {
        // 見るカメラ（最初の有効な XR カメラ、無ければカメラ 0 を XR カメラにする）と、その
        // カメラだけ当たり判定を切る（床・段差・壁を見ずに自由に動く。頭は実際に動くので、
        // リグだけが段差を登る・壁で止まると体の感覚と食い違う）。規則は Scene が持ち、
        // イベントでシーンを切り替えたら Scene が選び直す（ループは毎フレーム hmdCamera を読む）。
        // TODO（Phase 3）: コントローラ（手）と物の当たり判定はここではなく別に持つ。
        xrCam = scene.ensureHmdCamera();
        for (int e = 0; e < xrSession.eyeCount(); ++e) {
            renderer.addXrEye(xrSession.eyeSwapChainToken(e), xrSession.eyeWidth(),
                              xrSession.eyeHeight());
        }
        LOGI("xr", "HMD view: camera %zu, %d x %d per eye (no collision for the rig)", xrCam,
             xrSession.eyeWidth(), xrSession.eyeHeight());
    }

    // This thread runs the render loop; keep it off the physics cores.
    if (!renderCores.empty() && !wizengine::pinCurrentThread(renderCores)) {
        LOGW("cpu", "could not pin the render thread");
    }

    // Render pacing (kFps) and the physics timestep are independent.
    const double dt = 1.0 / kFps;
    const auto frameStep = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
        std::chrono::duration<double>(dt));
    auto next = std::chrono::steady_clock::now();

    // One endpoint per camera: camera i is served on httpPort + i, with its
    // own page, its own WebRTC stream and its own viewer session. They all
    // drive the same scene, so anyone can grab and push objects.

    // 「まだ動画ビューが無い」印。予備スロットのビュー（スワップチェーン +
    // 読み戻しバッファ）は起動時には作らず、エディタで「カメラを追加」した
    // 時点（またはページに視聴者が来た時点）で描画スレッドが生成する。
    constexpr std::size_t kNoView = std::size_t(-1);

    struct CameraEndpoint {
        std::unique_ptr<HttpServer> http;
        std::unique_ptr<WebRtcStreamer> webrtc;
        std::function<void(const uint8_t*, size_t)> pushFrame;
        std::size_t viewIndex = 0;
        std::string path;  // "/cam0/", "/cam1/", ... on the shared listener

        // Stream format requested from the browser (StreamControlComponent,
        // INPUT thread) and applied by the render loop at a safe point.
        std::atomic<bool> formatDirty{false};
        std::atomic<int> reqW{0}, reqH{0}, reqFps{0}, reqKbps{0};
        // Per-camera frame pacing: frames are pushed at this rate even though
        // the loop runs at the global kFps.
        int fps = 0;
        std::chrono::steady_clock::time_point nextFrameDue{};
    };
    std::vector<std::unique_ptr<CameraEndpoint>> endpoints;
    // Window モードの制御盤（ブラウザで開く panel.html と、その /scene /stats /control /
    // /input）。カメラのページは無い = 映像は窓に出る。listener より先に宣言 = 後に壊れる
    // （listener のルートがこれを指しているため）。
    std::unique_ptr<HttpServer> controlHttp;
    std::unique_ptr<HttpListener> listener;  // the one port they all share
    // Window / OpenXR モードの音の出口（このマシンの音声デバイス）。耳は 1 つ = ミキサーも
    // 1 つ（audioOut のスロット 0）で、耳にするカメラ audioEar は最後に操作した窓のカメラ
    // （窓のスレッドが書く。XR モードは HMD のカメラ）。audioOut より前に宣言 = 後に壊れる。
    std::unique_ptr<wizengine::streaming::AudioPlayer> audioPlayer;
    std::atomic<std::size_t> audioEar{0};
    // オーディオ: クリップの読み込み（別スレッド）と、ミキサーを回す音声のスレッド。
    // web モードはカメラ（ページ）ごとのミキサーで、映像と同じ WebRTC の回線で送る。
    // Window / OpenXR モードは上の audioPlayer へ。
    // endpoints より後に宣言 = 先に壊れる（sink が WebRtcStreamer を指しているため）。
    std::unique_ptr<wizengine::audio::AudioClipCache> audioClips;
    std::unique_ptr<wizengine::audio::AudioOutput> audioOut;

    // web mode -> WebRTC to the browser (no GStreamer sink). stream / rtsp -> the
    // GStreamer VideoStreamer, which stays single-camera (camera 0).
    std::unique_ptr<VideoStreamer> streamer;
    std::function<void(const uint8_t*, size_t)> pushFrame;

    // Window モードの窓 = シーンの有効なカメラごとに 1 つ（config.json の window.allCameras、
    // 出すモニターは window.monitors）。窓のキー / マウスはその窓のカメラのコマンドになる。
    // **操作はブラウザ（app.js の映像の上の操作）に合わせる**（下の navigation の受け手）。
    struct WindowInput {  // 窓のスレッド（navigation）と描画ループが共有する
        using Key = std::atomic<bool>;  // 移動のキーは INPUT スレッドも読む（パッドと重ねる）
        Key w{false}, s{false}, a{false}, d{false}, space{false};
        Key q{false}, e{false}, c{false};  // XR カメラの回転（Q / E）と下降（C）
        Key shiftKey{false};
        bool ctrlKey = false, altKey = false;  // 押し離しで覚えた修飾キー
        std::atomic<bool> focused{false};      // 手前の窓か（描画ループが約 150 ms ごとに見る）
        // 運転・XR の移動（キーとパッドを重ねた値）。窓のスレッドと INPUT スレッドが送る。
        std::mutex moveMutex;
        wizengine::pad::State pad;             // 移動に使うパッド（遊びを切った値）
        bool grabbing = false;                 // 左ドラッグで物を掴んでいる
        // キーの押し離しは窓のスレッド、押下の有効期限の更新は描画ループ。
        std::mutex keyMutex;
        std::set<std::string> heldKeys;
        std::chrono::steady_clock::time_point nextKeyRefresh{};
        int dragButton = 0;                    // Ctrl + ドラッグのボタン（0 = なし）
        double lastX = 0.0, lastY = 0.0;
        double sent[4] = {0, 0, 0, 0};
        double xrSent[5] = {0, 0, 0, 0, 0};    // 最後に送った xr.move（x z y turn run）
        std::chrono::steady_clock::time_point lastHover{};
        // 全画面の切り替えの頼み（窓のスレッド = F11 が立て、描画ループが下ろす）。
        std::atomic<bool> fullscreenToggle{false};
        // この窓のカメラ（窓のスレッドが読む。XR モードのミラーは、イベントでシーンを
        // 切り替えて HMD のカメラが変わったら描画ループが書き換える）。
        std::atomic<std::size_t> camera{0};
    };
    // 窓のキーとパッドの移動の入力を送る（変わったときだけ）。割り当ては web/app.js・web/xr.js と同じ。
    auto sendWindowMove = [&scene](WindowInput& win) {
        namespace pad = wizengine::pad;
        const std::size_t cam = win.camera.load();
        // 歩く XR カメラか（物に載っている XR カメラは運転のまま = 車に載って運転する使い方）。
        const CameraObject& c = scene.camera(cam);
        const bool walking = c.isXr() && c.xrDesign().body < 0;
        std::lock_guard<std::mutex> lk(win.moveMutex);
        const pad::State& p = win.pad;
        const auto on = [&p](pad::Button b) { return (p.buttons & (1u << b)) ? 1.0 : 0.0; };
        const auto key = [](const WindowInput::Key& k) { return k.load() ? 1.0 : 0.0; };
        // 大きく倒した方。小数 2 桁に丸める（スティックの細かい揺れで送り続けない）。
        const auto big = [](double a, double b) {
            return std::round((std::abs(b) > std::abs(a) ? b : a) * 100.0) / 100.0;
        };
        const auto changed = [](double* sent, const double* v, int n) {
            if (std::equal(v, v + n, sent)) return false;
            std::copy(v, v + n, sent);
            return true;
        };
        if (walking) {
            const double v[5] = {big(key(win.d) - key(win.a), p.axis[pad::Lx]),
                                 big(key(win.w) - key(win.s), p.axis[pad::Ly]),
                                 big(key(win.space) - key(win.c), on(pad::A) - on(pad::B)),
                                 big(key(win.e) - key(win.q), p.axis[pad::Rx]),
                                 std::max(key(win.shiftKey), on(pad::Ls))};
            // 窓は離すまで押したままなので ttl は付けない（次の入力まで保つ）。
            if (!changed(win.xrSent, v, 5)) return;
            scene.postCommand(cam, {{"cmd", "xr.move"}, {"x", v[0]}, {"z", v[1]}, {"y", v[2]},
                                    {"turn", v[3]}, {"run", v[4] > 0.5}});
            return;
        }
        const double steer =
            std::clamp(on(pad::Left) - on(pad::Right) - p.axis[pad::Lx], -1.0, 1.0);
        const double v[4] = {big(key(win.w), p.axis[pad::Rt]), big(key(win.s), p.axis[pad::Lt]),
                             big(key(win.a) - key(win.d), steer), std::max(key(win.space), on(pad::A))};
        if (!changed(win.sent, v, 4)) return;
        scene.postCommand(cam, {{"cmd", "drive"}, {"throttle", v[0]}, {"brake", v[1]},
                                {"steer", v[2]}, {"handbrake", v[3]}});
    };
    struct CameraWindow {
        std::size_t cam = 0;   // カメラの番号
        std::size_t view = 0;  // そのカメラを描くビュー
        std::unique_ptr<VideoStreamer> streamer;  // 閉じた窓は null
        std::shared_ptr<WindowInput> input;
    };
    // 表の CSV のファイル選択ダイアログ（自分のスレッドで開く）。窓より先に宣言 = 後に
    // 壊れる。壊すと開いているダイアログを閉じて待つ。
    FileDialog tableDialog;
    std::vector<CameraWindow> windows;
    // 窓のタイトル（「Charon Core - シーン名」、窓が 2 つ以上なら「 - Camera N」を足す = 窓を
    // タイトルで探すので別々の文字列にする）。イベントでシーンを切り替えたら付け直す
    // （描画ループが windowScene と今のシーン名を比べる）。
    std::string windowScene;
    bool windowTitleMulti = false;
    auto windowTitle = [](const std::string& sceneName, std::size_t cam, bool multi) {
        const std::string base =
            sceneName.empty() ? std::string("Charon Core") : "Charon Core - " + sceneName;
        return multi ? base + " - Camera " + std::to_string(cam) : base;
    };

    // Live-tunable physics knobs, driven from any camera's browser page.
    // The commands land in PhysicsControlComponent (via dispatchCommand);
    // the physics loop below applies them - main owns the state because it
    // owns the loop.
    PhysicsTuning tuning;
    tuning.substeps.store(scene.substeps());
    tuning.physicsHz.store(scene.physicsHz());
    tuning.envelope.store(scene.collisionEnvelope());
    tuning.recovery.store(scene.contactRecovery());
    // エンジンの係（物理の調整・エディタ・車両・制御器・パーティクル・流体・布・ノード＆ビーム構造・
    // プレハブ・テレイン）。順番と理由は app/EngineComponents.cpp（XR ビューアも同じ）。
    const EngineComponents engine = addEngineComponents(
        scene, tuning, cfg.sharedMemory.enabled ? &cfg.sharedMemory.options : nullptr);
    wizengine::installEventCommands(scene, cfg.eventCommands,
        engine.shm && engine.shm->table() ? engine.shm->table()->name() : "");
    VehicleComponent* vehicleComp = engine.vehicle;
    ControlComponent* controlComp = engine.control;
    ClothComponent* clothComp = engine.cloth;
    NodeBeamComponent* nodeBeamComp = engine.nodeBeam;
    // AI のシーン自動構築（ai.generate / ai.cancel）。/scene に状態を出す
    // ため生ポインタも持つ（所有は Scene）。
    auto aiOwner = std::make_unique<AutoGenComponent>(cfg.ai);
    AutoGenComponent* aiComp = aiOwner.get();
    scene.addComponent(std::move(aiOwner));
    if (!wizengine::net::httpsSupported()) {
        LOGI("ai", "this build has no OpenSSL - only http:// AI endpoints can be used");
    }

    PerfStats stats;
    stats.substeps.store(scene.substeps());
    stats.iterations.store(scene.solverIterations());
    // シミュレートの AI が見る計測値（どのスレッドから呼ばれてもよい物だけ: atomic と、
    // 各係が自分のロックで写しを返す snapshot / statusJson）。
    aiComp->setRuntimeProbe([&stats, &tuning, vehicleComp, nodeBeamComp, controlComp] {
        nlohmann::json j;
        j["simTime"] = stats.simTime.load();
        j["paused"] = tuning.paused.load();
        j["timeScale"] = tuning.timeScale.load();
        j["turbo"] = tuning.turbo.load();
        j["runUntil"] = tuning.runUntil.load();
        if (const auto v = vehicleComp->snapshot(); v.present) {
            j["vehicle"] = {{"speed", v.speed}, {"rpm", v.rpm}, {"gear", v.gear},
                            {"count", v.count}};
        }
        if (const auto c = nodeBeamComp->snapshot(); c.present) {
            j["nodebeam"] = {{"speed", c.speed},   {"rpm", c.rpm},       {"gear", c.gear},
                             {"damage", c.damage}, {"wheels", c.wheels}, {"count", c.count},
                             {"powertrain", c.powertrain}};
        }
        j["control"] = controlComp->statusJson();
        return j;
    });

    if (outputMode == OutputMode::None) {
        // One port for everything: cameras live under path prefixes on a
        // single shared listener. A port already in use (another instance, an
        // unrelated program) is skipped instead of failing to bind.
        listener = std::make_unique<HttpListener>(
            wizengine::findFreePortRun(httpPort, 1),
            std::size_t(wizengine::assetupload::kMaxUploadBytes + (1u << 20)),
            cfg.server.httpLocalOnly);
        audioClips = std::make_unique<wizengine::audio::AudioClipCache>(wizengine::kAssetRoot);
        audioClips->setFallbackDecoder(wizengine::streaming::decodeAudioFileGst);
        audioOut = std::make_unique<wizengine::audio::AudioOutput>(scene.cameraCount(),
                                                                   *audioClips);
        for (std::size_t i = 0; i < scene.cameraCount(); ++i) {
            auto ep = std::make_unique<CameraEndpoint>();
            ep->path = "/cam" + std::to_string(i) + "/";
            // Camera 0 uses the view the renderer already created. 他の有効な
            // カメラはここで作り、無効（予備）スロットは kNoView のまま =
            // エディタで追加されるかページが訪問された時点で、描画ループが
            // フレーム境界で生成する（下の「動画ビューの遅延生成」）。
            // まだスレッドは動いていないので cameraActive はロック無しで
            // 読んでよい。
            if (i == 0) {
                ep->viewIndex = 0;
            } else if (scene.cameraActive(i)) {
                ep->viewIndex = renderer.addView();
            } else {
                ep->viewIndex = kNoView;
            }

            WebRtcStreamer::setPreferGpuConvert(cfg.video.gpuConvert);
            ep->webrtc = std::make_unique<WebRtcStreamer>(
                kWidth, kHeight, kFps, videoCodec, cfg.video.bitrate);
            ep->http = std::make_unique<HttpServer>("assets/web");
            listener->mount(*ep->http, "/cam" + std::to_string(i));

            WebRtcStreamer* rtc = ep->webrtc.get();
            ep->http->setOfferHandler(
                [rtc](const std::string& offer) { return rtc->handleOffer(offer); });
            ep->http->setViewerGoneHandler([rtc] { rtc->stopSession(); });
            ep->pushFrame = [rtc](const uint8_t* d, size_t sz) {
                rtc->pushFrame(d, sz);
            };

            const std::size_t camIndex = i;
            ep->http->setInputReplyProvider([&, camIndex] { return scene.gizmoReadout(camIndex); });
            ep->http->setStatsProvider([&, camIndex] {
                nlohmann::json j;
                j["physicsHz"] = stats.physicsHz.load();
                j["physicsMs"] = stats.physicsMs.load();
                j["substeps"] = stats.substeps.load();
                j["iterations"] = stats.iterations.load();
                j["bodies"] = stats.bodies.load();
                j["asleep"] = stats.asleep.load();
                j["solverMs"] = stats.solverMs.load();
                j["collisionMs"] = stats.collisionMs.load();
                j["renderFps"] = stats.renderFps.load();
                j["renderMs"] = stats.renderMs.load();
                j["frameMs"] = stats.frameMs.load();
                j["targetFps"] = kFps;
                j["physicsTarget"] = tuning.physicsHz.load();
                j["envelope"] = tuning.envelope.load();
                j["recovery"] = tuning.recovery.load();
                j["realtime"] = stats.realtime.load();
                j["simTime"] = stats.simTime.load();
                j["paused"] = tuning.paused.load();
                j["timeScale"] = tuning.timeScale.load();
                j["turbo"] = tuning.turbo.load();
                j["runUntil"] = tuning.runUntil.load();
                // 車両の計測値（車両があるときだけ）。オーバーレイの
                // 「car」欄がこれを出す。
                if (const auto v = vehicleComp->snapshot(); v.present) {
                    j["vehicle"] = {{"rpm", v.rpm},     {"gear", v.gear},
                                    {"speed", v.speed}, {"clutch", v.clutch},
                                    {"count", v.count}};
                }
                // 布（枚数・1 回の時間・飛ばした回数）。
                if (const auto c = clothComp->statsJson(); c.value("count", 0) > 0) j["cloth"] = c;
                // 車輪のソフトタイヤ（タイヤごとの接地の力と接地面のずれ）。
                if (engine.softTire) {
                    if (auto t = engine.softTire->statsJson(); !t.empty()) j["softtire"] = std::move(t);
                }
                // 共有メモリ（設定で有効にしたときだけ）。
                if (engine.shm) j["shm"] = engine.shm->statsJson();
                // ノード＆ビーム構造（最初の 1 体）。駆動系があって剛体の車両が無ければ「car」欄にも出す。
                if (const auto c = nodeBeamComp->snapshot(); c.present) {
                    j["nodebeam"] = {{"rpm", c.rpm},         {"gear", c.gear},
                                    {"speed", c.speed},     {"clutch", c.clutch},
                                    {"count", c.count},     {"damage", c.damage},
                                    {"broken", c.broken},   {"deformed", c.deformed},
                                    {"wheels", c.wheels},   {"wheelCount", c.wheelCount},
                                    {"nodes", c.nodes},     {"beams", c.beams},
                                    {"rate", c.rate},       {"ms", c.ms},
                                    {"powertrain", c.powertrain}};
                    if (!j.contains("vehicle") && c.powertrain) {
                        j["vehicle"] = {{"rpm", c.rpm},     {"gear", c.gear},
                                        {"speed", c.speed}, {"clutch", c.clutch},
                                        {"count", c.count}};
                    }
                }
                // エディタ / シミュレートのどちらで動いているか。ブラウザの
                // 再生ボタンとタブの見た目がこれで決まる。
                j["mode"] = wizengine::editor::modeName(scene.mode());
                j["joints"] = int(scene.editor().jointCount());
                j["streamW"] = endpoints[camIndex]->webrtc->width();
                j["streamH"] = endpoints[camIndex]->webrtc->height();
                j["streamFps"] = endpoints[camIndex]->webrtc->fps();
                j["streamKbps"] =
                    endpoints[camIndex]->webrtc->bitrateBps() / 1000;
                j["versions"] = wizengine::versionsJson();
                j["engine"] = physics.backendName();
                j["contact"] = physics.contactName();
                j["engineNote"] = scene.backendNote();
                j["codec"] = endpoints[camIndex]->webrtc->codecName();
                j["camera"] = int(camIndex);
                j["cameraCount"] = int(scene.cameraCount());
                // どのカメラがエディタか（ヘッダのラベルが名前で呼ぶため）。
                j["editorCam"] = int(scene.editorCamera());
                return wizengine::jsonDumpLenient(j);
            });

            // Hierarchy for the sidebar: cameras and objects, with this
            // page's own camera marked so it can show its selection.
            ep->http->setSceneProvider([&, camIndex] {
                // The page is told each camera's path on the shared port,
                // so switching cameras is a plain navigation.
                // 項目は書き出す前に足す（hierarchyJson の extend。書き出した文字列を
                // 解析し直さない）。
                return scene.hierarchyJson(camIndex, [&](nlohmann::json& j) {
                    for (auto& e : endpoints) {
                        j["paths"].push_back(e->path);
                        // Whether someone is watching that camera right now, so the
                        // sidebar can show which ones are taken - only one browser
                        // at a time can view a given camera.
                        j["busy"].push_back(e->http->hasViewer());
                    }
                    // AI のシーン自動構築の状態（🤖 AI モーダルが描く）。
                    j["ai"] = aiComp->statusJson(scene.editor().sceneFile());
                    j["eventCommands"] = wizengine::eventCommandNames(cfg.eventCommands, scene.editor().sceneFile());
                    // 制御器の実行状態（コンパイルの成否・警告・評価回数）。
                    j["control"] = controlComp->statusJson();
                });
            });
            // 制御器の記録（スコープの時系列と CSV）。
            ep->http->setControlProviders(
                [controlComp](std::uint64_t since) { return controlComp->samplesJson(since); },
                [controlComp](const std::string& formula) {
                    return controlComp->samplesCsv(formula);
                },
                [controlComp](const std::string& formula) {
                    return controlComp->probeJson(formula);
                });
            ep->http->setFormulaTools([&scene, camIndex](const std::string& op,
                                                         const std::string& name,
                                                         const std::string& body) {
                return formulaToolsHandler(op, name, body,
                                           scene.editorEnabled() && camIndex == scene.editorCamera());
            });

            // このカメラの音（音声のスレッドが 10 ms ごとに作る）→ 音声のトラック。
            audioOut->setSink(camIndex, [rtc](const int16_t* pcm, std::size_t frames,
                                              double latency) {
                rtc->pushAudio(pcm, frames, latency);
            });
            // Inspector の ▶ 試聴だけが使うクリップの配信。
            ep->http->setClipSource(wizengine::kAssetRoot, [](const std::string& file) {
                return wizengine::editor::audioClipAllowed(file);
            });

            ep->http->setTableHandler([&scene, camIndex](const std::string& table,
                                                         const std::string& file,
                                                         const std::string& body, int& status) {
                return tableUploadHandler(
                    scene, scene.editorEnabled() && camIndex == scene.editorCamera(), table, file,
                    body, status);
            });

            // アセットの取込（アセットパネルの「📥 アセットを取込」・ドロップ）。assets/ へ
            // 書くのは HTTP のスレッド（Chrono も Filament も触らない）、一覧の取り直しは
            // EditorState のロックの下。置いた後の配置・取込（URDF）はブラウザが
            // edit.* で頼む = 他の操作と同じ道。シーンを書き換える操作なので、他の
            // edit.* と同じくエディタカメラのページからだけ受ける。
            ep->http->setUploadHandler([&scene, camIndex](const std::string& name, bool overwrite,
                                                          const std::string& body, int& status) {
                nlohmann::json reply;
                if (!scene.editorEnabled() || camIndex != scene.editorCamera()) {
                    status = 403;
                    reply["error"] = "アセットの取込はエディタカメラのページからだけできます";
                    return wizengine::jsonDumpLenient(reply);
                }
                // ロボット（URDF など）は置いた後で取込（Chrono::Parsers）に回す。そのビルドで
                // 取り込めないなら、使い道の無いファイルを書く前に断る。
                {
                    wizengine::assetupload::Plan plan;
                    std::string why;
                    if (wizengine::assetupload::classify(name, body, plan, why) &&
                        plan.kind == "robot" && !wizengine::importAvailable()) {
                        status = 400;
                        reply["error"] = "このビルドには Chrono::Parsers が無いので、URDF / OpenSim / "
                                         "ADAMS は取り込めません (-DWIZ_WITH_CHRONO_PARSERS=ON)";
                        return wizengine::jsonDumpLenient(reply);
                    }
                }
                const auto r = wizengine::assetupload::store(name, body, overwrite);
                reply["ok"] = r.ok;
                reply["file"] = r.file;
                reply["kind"] = r.kind;
                reply["name"] = r.name;
                if (!r.ok) {
                    status = r.exists ? 409 : 400;
                    reply["exists"] = r.exists;
                    reply["error"] = r.error;
                    LOGW("http", "upload '%s' refused: %s", r.file.empty() ? "?" : r.file.c_str(),
                         r.exists ? "exists" : "invalid");
                    return wizengine::jsonDumpLenient(reply);
                }
                if (r.kind == "scene") scene.editor().refreshSceneFiles();
                else scene.editor().refreshLibraries();
                return wizengine::jsonDumpLenient(reply);
            });

            // シーン文書そのもの（保存されるのと同じ XML）。ブラウザの
            // アセットパネルの「📄 XML」から開く。
            ep->http->setSceneXmlProvider([&scene] { return scene.documentXml(); });
            // Charon Rocky（別のプログラム）との接続。
            ep->http->setRockyLink(
                [&scene, camIndex] {
                    return wizengine::rockylink::linkJson(scene, camIndex == scene.editorCamera());
                },
                [url = cfg.rocky.url] { return wizengine::rockylink::rockyStatusJson(url); },
                [&scene, camIndex](const std::string& ifMatch,
                                   const std::vector<std::string>& replace,
                                   const std::string& xml, int& status) {
                    return wizengine::rockylink::append(scene, camIndex == scene.editorCamera(),
                                                        ifMatch, replace, xml, status);
                });
            ep->http->setAssetPreviewProvider([&scene, camIndex](const std::string& path, std::string& reply) {
                namespace ed = wizengine::editor;
                std::string text, error, kind;
                if (!scene.editorEnabled() || camIndex != scene.editorCamera() ||
                    !wizengine::assetfolders::readPreview(path, kind, text)) return false;
                // シーンに登録せず、通常の読み込みと同じノード・配線・関数の階層を返す。
                nlohmann::json j;
                j["kind"] = kind;
                if (kind == "event") {
                    ed::EventAssetDesc event;
                    if (ed::parseEventAssetXml(text, event, error)) {
                        j["graph"] = ed::toJson(event);
                    }
                } else if (kind == "formula") {
                    wizengine::formula::FormulaGraphDesc formula;
                    if (ed::parseFormulaLibraryXml(text, formula, error)) {
                        j["graph"] = ed::toJson(formula);
                        j["graph"]["fromText"] = !formula.source.empty();
                    }
                }
                j["text"] = std::move(text);
                reply = wizengine::jsonDumpLenient(j);
                return true;
            });
            // アセットパネルのフォルダの木（assets/ の本物のフォルダ。HTTP のスレッドで読む）。
            ep->http->setAssetTreeProvider([&scene] {
                bool truncated = false;
                const auto entries = wizengine::assetfolders::listTree(20000, truncated);
                nlohmann::json j;
                j["version"] = scene.editor().assetTreeVersion();
                j["truncated"] = truncated;
                j["entries"] = nlohmann::json::array();
                for (const auto& e : entries) {
                    j["entries"].push_back({{"path", e.path}, {"kind", e.kind}, {"fixed", e.fixed},
                                            {"sealed", e.sealed}});
                }
                return wizengine::jsonDumpLenient(j);
            });

            endpoints.push_back(std::move(ep));
        }
        // Browser "stream" commands land here (INPUT thread): store, mark
        // dirty - the render loop applies at a frame boundary.
        scene.addComponent(std::make_unique<StreamControlComponent>(
            [&endpoints](std::size_t cam, int w, int h, int fps, int kbps) {
                if (cam >= endpoints.size()) return;
                auto& ep = *endpoints[cam];
                ep.reqW.store(w);
                ep.reqH.store(h);
                ep.reqFps.store(fps);
                ep.reqKbps.store(kbps);
                ep.formatDirty.store(true);
            }));

        audioOut->start();

        // ギズモ（エディタ専用レイヤ）はエディタカメラのビューにだけ映す。
        // 他のビューは addView が「見せない」で作っている。
        renderer.setViewEditorLayerVisible(
            endpoints[scene.editorCamera()]->viewIndex, true);

        LOGI("video", "%s @ %.1f Mbps, %zu camera(s)",
             endpoints[0]->webrtc->codecName(),
             endpoints[0]->webrtc->bitrateBps() / 1e6, endpoints.size());
    } else if (outputMode == OutputMode::Window) {
        // Window モードの窓: シーンの有効なカメラごとに 1 つ（window.allCameras = false なら
        // カメラ 0 だけ）。タイトルは「Charon Core - シーン名」（読めなかった・空のシーンは
        // 「Charon Core」）、窓が 2 つ以上なら「 - Camera N」を足す（窓をタイトルで探すので
        // 別々の文字列にする）。全画面で始めるかは window.fullscreen、出すモニターは
        // window.monitors[カメラ番号]。まだスレッドは動いていないので cameraActive は
        // ロック無しで読んでよい。
        std::vector<std::size_t> cams;
        if (xrOn) {
            cams.push_back(xrCam);  // XR モード: HMD で見ているカメラのミラーだけ
        } else {
            for (std::size_t i = 0; i < scene.cameraCount(); ++i) {
                if (i == 0 || (cfg.window.allCameras && scene.cameraActive(i))) {
                    cams.push_back(i);
                }
            }
        }
        const auto mons = VideoStreamer::monitors();
        for (std::size_t m = 0; m < mons.size(); ++m) {
            const auto& mi = mons[m];
            LOGI("video", "monitor %zu: %dx%d at (%d, %d)%s %s", m + 1, mi.width, mi.height,
                 mi.x, mi.y, mi.primary ? " primary" : "", mi.name.c_str());
        }
        windowScene = scene.editor().sceneFile();
        windowTitleMulti = cams.size() > 1;
        for (const std::size_t cam : cams) {
            CameraWindow w;
            w.cam = cam;
            // カメラ 0 は Renderer が最初から持つビュー 0。
            w.view = cam == 0 ? 0 : renderer.addView();
            WindowOptions winOpts;
            winOpts.title = windowTitle(windowScene, cam, windowTitleMulti);
            winOpts.fullscreen = cfg.window.fullscreen;
            winOpts.hideCursor = cfg.window.hideCursor;
            if (cam < cfg.window.monitors.size()) winOpts.monitor = cfg.window.monitors[cam];
            winOpts.width = cfg.window.width;
            winOpts.height = cfg.window.height;
            w.streamer = std::make_unique<VideoStreamer>(outputMode, kWidth, kHeight, kFps,
                                                         std::string(), 0, winOpts);
            w.input = std::make_shared<WindowInput>();
            w.input->camera.store(cam);
            windows.push_back(std::move(w));
        }
        std::string camList;
        for (const auto& w : windows) camList += " " + std::to_string(w.cam);
        LOGI("video", "%zu window(s): camera%s", windows.size(), camList.c_str());

        // 音: このマシンの音声デバイスへ（config.json の audio）。スピーカーは 1 つなので
        // ミキサーも 1 つで、耳 = 最後に操作した窓のカメラ（最初はいちばん先の窓。XR モードは
        // HMD のカメラ = 頭）。耳を替えても鳴っている音は続く（同じミキサーに別の耳を渡す）。
        if (!windows.empty()) audioEar.store(windows.front().cam);  // 音が無くても「見ている人」が使う
        if (cfg.audio.enabled && !windows.empty()) {
            wizengine::streaming::AudioPlayer::Options ao;
            ao.sink = cfg.audio.sink;
            ao.volume = cfg.audio.volume;
            audioPlayer = std::make_unique<wizengine::streaming::AudioPlayer>(ao);
            scene.setAudioMuted(cfg.audio.muted);  // イベントの appControl（mute）で戻せる
            audioClips = std::make_unique<wizengine::audio::AudioClipCache>(wizengine::kAssetRoot);
            audioClips->setFallbackDecoder(wizengine::streaming::decodeAudioFileGst);
            audioOut = std::make_unique<wizengine::audio::AudioOutput>(1, *audioClips);
            wizengine::streaming::AudioPlayer* player = audioPlayer.get();
            audioOut->setSink(0, [player](const int16_t* pcm, std::size_t frames,
                                          double latency) {
                player->push(pcm, frames, latency);
            });
            audioOut->start();
        } else if (!cfg.audio.enabled) {
            LOGI("audio", "local audio output: off (config audio.enabled = false)");
        }
    } else {
        streamer = std::make_unique<VideoStreamer>(
            outputMode, kWidth, kHeight, kFps,
            (outputMode == OutputMode::Stream) ? host.c_str() : rtspUrl.c_str(), port);
        pushFrame = [&](const uint8_t* d, size_t sz) { streamer->pushFrame(d, sz); };
    }

    // ---- Window モード: 制御盤（ブラウザ）と窓のキー / マウス --------------------
    // 窓はカメラごと（上）。エディタは無く（Scene::editorEnabled = false）、ブラウザ
    // からは制御盤だけを開ける: http://127.0.0.1:<port>/ → /cam0/（= panel.html）。
    // 制御盤の値・Play / Pause・速さ・Reset・運転・メッセージはカメラ 0 のコマンドとして
    // 入る（web モードの /cam0/ と同じ口。edit.* はパラメータの値だけが通る）。
    if (outputMode == OutputMode::Window) {
        // 受ける本文でいちばん大きいのは制御盤が送る CSV（POST /table）。
        listener = std::make_unique<HttpListener>(wizengine::findFreePortRun(httpPort, 1),
                                                  wizengine::control::TableData::kMaxBytes + 4096,
                                                  cfg.server.httpLocalOnly);
        controlHttp = std::make_unique<HttpServer>("assets/web");
        controlHttp->setIndexPage("panel.html");
        controlHttp->setStatsProvider([&] {
            nlohmann::json j;
            j["physicsHz"] = stats.physicsHz.load();
            j["physicsMs"] = stats.physicsMs.load();
            j["renderFps"] = stats.renderFps.load();
            j["renderMs"] = stats.renderMs.load();
            j["targetFps"] = kFps;
            j["physicsTarget"] = tuning.physicsHz.load();
            j["realtime"] = stats.realtime.load();
            j["simTime"] = stats.simTime.load();
            j["paused"] = tuning.paused.load();
            j["timeScale"] = tuning.timeScale.load();
            j["turbo"] = tuning.turbo.load();
            j["runUntil"] = tuning.runUntil.load();
            if (const auto v = vehicleComp->snapshot(); v.present) {
                j["vehicle"] = {{"rpm", v.rpm},     {"gear", v.gear},   {"speed", v.speed},
                                {"clutch", v.clutch}, {"count", v.count}};
            }
            if (const auto c = nodeBeamComp->snapshot(); c.present) {
                j["nodebeam"] = {{"rpm", c.rpm},       {"gear", c.gear},     {"speed", c.speed},
                                 {"count", c.count},   {"damage", c.damage}, {"wheels", c.wheels}};
            }
            if (engine.shm) j["shm"] = engine.shm->statsJson();
            j["mode"] = wizengine::editor::modeName(scene.mode());
            j["versions"] = wizengine::versionsJson();
            j["engine"] = physics.backendName();
            j["camera"] = 0;
            j["cameraCount"] = 1;
            j["window"] = true;
            return wizengine::jsonDumpLenient(j);
        });
        controlHttp->setSceneProvider([&] {
            return scene.hierarchyJson(0, [&](nlohmann::json& j) {
                j["ai"] = aiComp->statusJson(scene.editor().sceneFile());
                j["eventCommands"] = wizengine::eventCommandNames(cfg.eventCommands, scene.editor().sceneFile());
                j["control"] = controlComp->statusJson();
                j["window"] = true;
            });
        });
        controlHttp->setControlProviders(
            [controlComp](std::uint64_t since) { return controlComp->samplesJson(since); },
            [controlComp](const std::string& formula) {
                return controlComp->samplesCsv(formula);
            },
            [controlComp](const std::string& formula) {
                return controlComp->probeJson(formula);
            });
        controlHttp->setFormulaTools([](const std::string& op, const std::string& name,
                                        const std::string& body) {
            return formulaToolsHandler(op, name, body, false);  // Window モードにエディタは無い
        });
        controlHttp->setTableHandler([&scene](const std::string& table, const std::string& file,
                                              const std::string& body, int& status) {
            return tableUploadHandler(scene, true, table, file, body, status);
        });
        listener->mount(*controlHttp, "/cam0");

        // 窓のキー / マウス（GStreamer のスレッドから来る）→ その窓のカメラのコマンド。
        // **操作はブラウザ（app.js の映像の上の操作）に合わせる**:
        //   左ドラッグ … 物を掴む（pick → drag → release。引き寄せるのはシーンの
        //                イベントアセット = 既定の pickup。ブラウザと同じコマンド）
        //   Ctrl + 左ドラッグ … カメラを回す、Ctrl + 右 / 中ドラッグ … 平行移動、
        //   Ctrl + ホイール … 寄る / 引く（窓にはスクロールするページが無いので、
        //   Ctrl 無しのホイールも寄る / 引く）
        //   W / S / A / D・Space … 運転、Alt+F … 全画面（ブラウザと同じ）
        //   F11 / Alt+Enter … 全画面
        // 一時停止・Reset などのキーは窓には無い（シーンのイベントが onKey → appControl で決める。
        // 共通イベント assets/events/app_keys.xml がその見本）。
        // XR カメラ（一人称）の窓は運転の代わりに W / S / A / D = 歩く、Q / E = 回る、
        //   Space / C = 上下（fly）、Shift = 走る、Ctrl 無しの右ドラッグ = 見回す。
        // キー名はシンク（d3d11 / d3d12 / ximage …）で違うので、別名もまとめて受ける。
        // 運転（drive）はどの窓から送っても同じ車が走る。掴み・hover・カメラはその窓のカメラ。
        const double videoW = double(kWidth), videoH = double(kHeight);
        for (auto& cw : windows) {
        const auto win = cw.input;
        cw.streamer->setNavigationHandler([&scene, &audioEar, &sendWindowMove, win,
                                           videoW, videoH](const NavEvent& e) {
            // この窓のカメラ（XR モードのミラーはシーンの切り替えで変わることがある）。
            const std::size_t cam = win->camera.load();
            // 音の耳 = 最後に操作した（キーかボタンを押した）窓のカメラ。
            if (e.type == NavEvent::Type::KeyPress || e.type == NavEvent::Type::MousePress) {
                audioEar.store(cam);
            }
            auto post = [&scene, cam](nlohmann::json msg) {
                scene.postCommand(cam, std::move(msg));
            };
            auto is = [&e](std::initializer_list<const char*> names) {
                for (const char* n : names) {
                    if (e.key == n) return true;
                }
                return false;
            };
            // 映像の座標（ピクセル）→ ブラウザと同じ正規化座標（-1..1、上 = +1）。
            auto ndc = [&](double x, double y) {
                return nlohmann::json{{"x", x / videoW * 2.0 - 1.0},
                                      {"y", 1.0 - y / videoH * 2.0}};
            };
            // この窓のカメラが歩く XR カメラか（物に載っている XR カメラは運転のまま =
            // 車に載って運転する使い方）。
            auto xrWalking = [&scene, cam] {
                const CameraObject& c = scene.camera(cam);
                return c.isXr() && c.xrDesign().body < 0;
            };
            // ブラウザの endPointer: 掴んでいれば離し、カメラのドラッグも終える。
            auto endPointer = [&] {
                win->dragButton = 0;
                if (win->grabbing) {
                    win->grabbing = false;
                    post({{"cmd", "release"}});
                }
            };
            const bool ctrl = e.ctrl || win->ctrlKey;
            const bool alt = e.alt || win->altKey;
            using T = NavEvent::Type;
            if (e.type == T::KeyPress || e.type == T::KeyRelease) {
                LOGD("window", "cam %zu key %s: \"%s\"", cam, e.type == T::KeyPress ? "down" : "up",
                     e.key.c_str());
                const bool down = e.type == T::KeyPress;
                if (is({"ctrl", "control", "control_l", "control_r", "lcontrol", "rcontrol",
                        "right ctrl", "left ctrl"})) {
                    win->ctrlKey = down;
                    // ブラウザと同じく、Ctrl を離したらカメラのドラッグは終わる（XR カメラの
                    // Ctrl 無しの右ドラッグ = 見回しは Ctrl と関係ないので続ける）。
                    if (!down && win->dragButton != 0 &&
                        !(win->dragButton == 3 && scene.camera(cam).isXr())) {
                        win->dragButton = 0;
                    }
                    return;
                }
                if (is({"alt", "alt_l", "alt_r", "menu", "lmenu", "rmenu", "right alt",
                        "left alt", "alt gr"})) {
                    win->altKey = down;
                    return;
                }
                if (is({"shift", "shift_l", "shift_r", "lshift", "rshift", "left shift",
                        "right shift"})) {
                    win->shiftKey = down;
                    sendWindowMove(*win);  // XR カメラは Shift = 走る
                    return;
                }
                // OS のリピートは押した回数に足さない。解放は修飾キーに関係なく知らせる。
                {
                    const std::string kname = wizengine::normalizeKeyName(e.key);
                    if (!kname.empty()) {
                        std::lock_guard<std::mutex> lk(win->keyMutex);
                        if (!down) {
                            if (win->heldKeys.erase(kname))
                                post({{"cmd", "key"}, {"key", kname}, {"down", false}});
                        } else if (!ctrl && !alt) {
                            if (win->heldKeys.insert(kname).second)
                                post({{"cmd", "key"}, {"key", kname}, {"down", true}});

                        }
                    }
                }

                // 離した移動キーは修飾キーに関係なく下ろす（ブラウザの driveKey / xr.js と
                // 同じ）。Ctrl（カメラのドラッグ）や Alt を押している間に W を離すと、下の
                // 関所で捨てられて「押したまま」が残り、車が走り続けた。
                if (!down) {
                    WindowInput::Key* key = nullptr;
                    if (is({"w"})) key = &win->w;
                    else if (is({"s"})) key = &win->s;
                    else if (is({"a"})) key = &win->a;
                    else if (is({"d"})) key = &win->d;
                    else if (is({"q"})) key = &win->q;
                    else if (is({"e"})) key = &win->e;
                    else if (is({"c"})) key = &win->c;
                    else if (is({"space", " ", "spacebar"})) key = &win->space;
                    if (key) {
                        *key = false;
                        sendWindowMove(*win);
                        return;
                    }
                }
                if (alt) {
                    // Alt+F = 全画面（ブラウザと同じ）。Alt+Enter はシンク自身が受ける。
                    if (down && is({"f"})) win->fullscreenToggle.store(true);
                    return;
                }
                if (ctrl) return;  // Ctrl 付きは運転にしない（ブラウザと同じ）
                if (xrWalking()) {
                    // XR カメラ: W / S / A / D = 歩く、Q / E = 回る、Space / C = 上下（fly）。
                    WindowInput::Key* key = nullptr;
                    if (is({"w"})) key = &win->w;
                    else if (is({"s"})) key = &win->s;
                    else if (is({"a"})) key = &win->a;
                    else if (is({"d"})) key = &win->d;
                    else if (is({"q"})) key = &win->q;
                    else if (is({"e"})) key = &win->e;
                    else if (is({"c"})) key = &win->c;
                    else if (is({"space", " ", "spacebar"})) key = &win->space;
                    if (key) {
                        *key = down;
                        sendWindowMove(*win);
                        return;
                    }
                }
                if (is({"w"})) { win->w = down; sendWindowMove(*win); return; }
                if (is({"s"})) { win->s = down; sendWindowMove(*win); return; }
                if (is({"a"})) { win->a = down; sendWindowMove(*win); return; }
                if (is({"d"})) { win->d = down; sendWindowMove(*win); return; }
                if (is({"space", " ", "spacebar"})) { win->space = down; sendWindowMove(*win); return; }
                // F11 = 全画面（窓そのものの操作）。ほかの決まったキーは無い: 一時停止・Reset・音・
                // 速さ・カメラ・CSV の読み込みは、シーンのイベント（onKey → appControl など）が決める。
                // シンクのプロパティは描画スレッドで触る（ここは窓のスレッド）。
                if (down && is({"f11"})) win->fullscreenToggle.store(true);
                return;
            }
            if (e.type == T::MousePress) {
                LOGD("window", "cam %zu mouse %d down at (%.0f, %.0f)%s", cam, e.button, e.x, e.y,
                     ctrl ? " ctrl" : "");
                // X11 の古いシンクはホイールを「ボタン 4（上）/ 5（下）を押した」として送る
                // （スクロールのイベントにしない）。1 回 = 1 刻み（Windows のシンクは出さない）。
                if (e.button == 4 || e.button == 5) {
                    post({{"cmd", "mouse"}, {"type", "wheel"}, {"ctrl", ctrl},
                          {"shift", e.shift}, {"alt", alt}, {"dx", 0.0},
                          {"dy", e.button == 4 ? -100.0 : 100.0}});
                    return;
                }
                if (win->grabbing || win->dragButton != 0) return;  // 押している途中
                win->lastX = e.x;
                win->lastY = e.y;
                if (!ctrl) {
                    // XR カメラ: Ctrl 無しの右ドラッグ = 見回す（マウスのドラッグとして送る。
                    // サーバーは XR カメラのドラッグをボタンによらず見回しにする）。
                    if (e.button == 3 && scene.camera(cam).isXr()) {
                        win->dragButton = 3;
                        return;
                    }
                    // ブラウザの左ドラッグ: 押した所を pick し、すぐ drag を送る。
                    if (e.button != 1) return;
                    const auto p = ndc(e.x, e.y);
                    post({{"cmd", "pick"}, {"x", p["x"]}, {"y", p["y"]}});
                    post({{"cmd", "drag"}, {"x", p["x"]}, {"y", p["y"]}});
                    win->grabbing = true;
                    return;
                }
                if (e.button == 1 || e.button == 2 || e.button == 3) win->dragButton = e.button;
            } else if (e.type == T::MouseRelease) {
                if ((win->grabbing && e.button == 1) || e.button == win->dragButton) {
                    endPointer();
                }
            } else if (e.type == T::MouseMove) {
                if (win->grabbing) {
                    // 掴んでいる間は指す点（絶対位置）を送る = 物がカーソルから離れない。
                    const auto p = ndc(e.x, e.y);
                    post({{"cmd", "drag"}, {"x", p["x"]}, {"y", p["y"]}});
                    return;
                }
                if (win->dragButton == 0) {
                    // 何も押していない間はカーソルの位置（UI のボタンのハイライト用。
                    // ブラウザと同じく 14 Hz ほどに間引く）。
                    const auto now = std::chrono::steady_clock::now();
                    if (now - win->lastHover < std::chrono::milliseconds(70)) return;
                    win->lastHover = now;
                    const auto p = ndc(e.x, e.y);
                    post({{"cmd", "hover"}, {"x", p["x"]}, {"y", p["y"]}});
                    return;
                }
                const double dx = e.x - win->lastX, dy = e.y - win->lastY;
                win->lastX = e.x;
                win->lastY = e.y;
                if (dx == 0.0 && dy == 0.0) return;
                // ブラウザと同じくマウスの生の入力として送る（何に使うかはサーバーが決める =
                // シーンのイベントアセットが受ければそれ、無ければ組み込みの操作で左 = 回す、
                // 右 / 中 = 平行移動）。ボタンの番号は GStreamer の 1 / 2 / 3 → 0 / 1 / 2。
                post({{"cmd", "mouse"}, {"type", "drag"}, {"button", win->dragButton - 1},
                      {"ctrl", ctrl}, {"shift", e.shift}, {"alt", alt},
                      {"dx", dx}, {"dy", dy}});
            } else if (e.type == T::Scroll) {
                // 上へ回す = 寄る。量はブラウザと同じく 1 刻み = 100 px の縦の移動（手前へ
                // 回すと正）として送る。Windows の d3d11 / d3d12 シンクは WM_MOUSEWHEEL の
                // 値をそのまま渡す（1 刻み = WHEEL_DELTA = 120。高精度タッチパッドは端数）
                // ので 120 で割って刻みに直す。他の OS のシンクは 1 刻み = 1。
#ifdef _WIN32
                constexpr double kUnitsPerNotch = 120.0;
#else
                constexpr double kUnitsPerNotch = 1.0;
#endif
                LOGD("window", "cam %zu scroll dx %.3f dy %.3f", cam, e.dx, e.dy);
                if (e.dy != 0.0) {
                    post({{"cmd", "mouse"}, {"type", "wheel"}, {"ctrl", ctrl},
                          {"shift", e.shift}, {"alt", alt}, {"dx", 0.0},
                          {"dy", -e.dy / kUnitsPerNotch * 100.0}});
                }
            }
        });
        }
    }

    if (listener) listener->start();
    if (controlHttp) {
        LOGI("http", "control panel: http://127.0.0.1:%d/  (window mode: simulate only)",
             listener->port());
        LOGI("app", "window input (same as the browser): drag = grab, Ctrl+drag = orbit, "
                    "Ctrl+right drag = pan, wheel = zoom, W/S/A/D drive, Space handbrake, "
                    "Alt+F / F11 / Alt+Enter fullscreen; XR camera: W/S/A/D walk, Q/E turn, "
                    "Space/C up/down (fly), Shift run, right drag look; other keys are up to the scene (onKey)");
    }
    for (std::size_t i = 0; i < endpoints.size(); ++i) {
        // standby = エディタの「カメラを追加」用の予備スロット。ページは
        // あるが、動画ビューは追加（または初訪問）の時点で作られる。
        LOGI("http", "camera %zu%s: http://127.0.0.1:%d%s", i,
             i == scene.editorCamera()
                 ? " (editor)"
                 : (scene.cameraActive(i) ? "" : " (standby)"),
             listener->port(), endpoints[i]->path.c_str());
    }

    // ---- Physics thread --------------------------------------------------
    // Chrono runs here at a fixed timestep; it only writes pose snapshots.
    // False while nobody is watching: both threads go quiet (see below).
    std::atomic<bool> gActive{true};
    scene.setViewerCamera(xrOn ? xrCam : audioEar.load());  // 最初のステップから正しいカメラに
    std::thread physicsThread([&] {
        // 壁時計駆動の固定タイムステップ（中身は app/PhysicsLoop.cpp。XR ビューアも同じ）。
        // ループの中の受け皿（guarded）の外で投げられた例外がスレッドの外へ抜けると
        // std::terminate で理由も残らない。ここで受けて全体を止める。
        try {
            runPhysicsLoop(PhysicsLoopContext{scene, physics, tuning, stats,
                                              [] { return g_run != 0; }, &gActive, physicsCores,
                                              physicsThreads});
        } catch (const std::exception& e) {
            LOGE("physics", "physics thread stopped by an exception: %s", e.what());
            g_run = 0;
        } catch (...) {
            LOGE("physics", "physics thread stopped by an unknown exception");
            g_run = 0;
        }
    });

    // ---- Input thread ----------------------------------------------------
    // Browser commands are applied here rather than once per rendered frame:
    // at 1080p a frame can take long enough that key presses felt sluggish and
    // held arrow keys stacked up. Polling at 4 ms keeps input responsive
    // regardless of how heavy rendering gets.
    std::thread inputThread([&] {
        wizengine::logging::setThreadName("input");
        // /input は誰でも叩ける。受け手（onCommand）は型を信じない読み方をする約束だが、
        // 漏れた 1 か所で nlohmann が型違いの例外を投げると、このスレッドで未捕捉 =
        // プロセスごと落ちる（{"cmd":"camera","yaw":"x"} の 1 通で落ちた）。ここを最後の
        // 受け皿にして、そのコマンドだけ捨てて次へ進む。
        auto dispatch = [&](std::size_t camIndex, const nlohmann::json& msg) {
            try {
                scene.dispatchCommand(camIndex, msg);
            } catch (const std::exception& e) {
                LOGW("input", "command '%s' dropped (camera %zu): %s",
                     wizengine::jsonString(msg, "cmd", "").c_str(), camIndex, e.what());
            } catch (...) {
                LOGW("input", "command '%s' dropped (camera %zu): unknown exception",
                     wizengine::jsonString(msg, "cmd", "").c_str(), camIndex);
            }
        };
        // ゲームパッド（窓モード / XR モード。web モードはブラウザが読んで送ってくる）。手前の窓の
        // カメラへ渡す。XR モードは窓が後ろでもかぶっている人が遊んでいるので、いつも渡す。
        std::unique_ptr<PadInput> padInput;
        if (!windows.empty()) padInput = std::make_unique<PadInput>();
        struct PadSent {
            wizengine::pad::State state;
            WindowInput* to = nullptr;
            std::chrono::steady_clock::time_point at{};
        };
        std::array<PadSent, wizengine::pad::kPads> padSent;
        const auto sendPads = [&] {
            namespace pad = wizengine::pad;
            WindowInput* to = nullptr;
            for (const auto& w : windows) {
                if (!to && (xrOn || w.input->focused.load())) to = w.input.get();
            }
            const auto states = padInput->read();
            const auto now = std::chrono::steady_clock::now();
            pad::State all;
            for (std::size_t i = 0; i < states.size(); ++i) {
                PadSent& sent = padSent[i];
                // 送り先の窓が替わったら、前の窓では手を離したことにする。
                if (sent.to && (sent.to != to || !states[i].connected)) {
                    scene.postPad(int(i), sent.to->camera.load(), pad::State{});
                    sent.to = nullptr;
                }
                if (!to || !states[i].connected) continue;
                pad::State tidied = states[i];
                pad::tidy(tidied, sent.state.buttons);
                pad::merge(all, tidied);
                const bool same = sent.to && sent.state.buttons == tidied.buttons &&
                                  sent.state.axis == tidied.axis;
                sent.state = tidied;
                if (same && now - sent.at < std::chrono::milliseconds(300)) continue;
                sent.to = to;
                sent.at = now;
                scene.postPad(int(i), to->camera.load(), states[i]);
            }
            for (const auto& w : windows) {
                {
                    std::lock_guard<std::mutex> lk(w.input->moveMutex);
                    w.input->pad = w.input.get() == to ? all : pad::State{};
                }
                sendWindowMove(*w.input);
            }
        };
        while (g_run) {
        if (padInput) sendPads();
        for (std::size_t camIndex = 0; camIndex < endpoints.size(); ++camIndex) {
        for (const auto& body : endpoints[camIndex]->http->drainCommands()) {
            const auto msg = nlohmann::json::parse(body, nullptr, false);
            if (msg.is_discarded() || !msg.is_object()) continue;
            const auto it = msg.find("cmd");
            if (it == msg.end() || !it->is_string()) continue;

            // Every command is handled by whichever SceneComponent claims it
            // (camera, grabbing, picking - and engine tuning, which lives in
            // PhysicsControlComponent). Adding a command never touches this
            // file again.
            dispatch(camIndex, msg);
        }
        }
        // Window モードの制御盤（ブラウザ）からのコマンド = カメラ 0。
        if (controlHttp) {
            for (const auto& body : controlHttp->drainCommands()) {
                const auto msg = nlohmann::json::parse(body, nullptr, false);
                if (msg.is_discarded() || !msg.is_object()) continue;
                const auto it = msg.find("cmd");
                if (it == msg.end() || !it->is_string()) continue;
                dispatch(0, msg);
            }
        }
        // ほかのスレッドが積んだコマンド（シミュレートの AI の操作・窓のキー）。ブラウザのものと
        // 同じ口で、同じこのスレッドから渡す。
        for (const auto& posted : scene.takePostedCommands()) {
            dispatch(posted.first, posted.second);
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }
    });

    // 下の描画ループが例外で抜けたとき（遅延読込の材質が無い = AssetError など）、
    // 結合していない std::thread の破棄は std::terminate になり、main の catch が
    // 理由を出す前にプロセスが消える。ここで g_run を下ろして 2 本を待ってから
    // 巻き戻す。正常に抜けたときは下の join が先に済んでいて何もしない。
    struct ThreadJoiner {
        std::thread& a;
        std::thread& b;
        ~ThreadJoiner() {
            g_run = 0;
            if (a.joinable()) a.join();
            if (b.joinable()) b.join();
        }
    } joinThreads{inputThread, physicsThread};

    auto statWindow = std::chrono::steady_clock::now();
    int frames = 0;
    double renderMs = 0.0;
    double loopMs = 0.0;

    // In web mode the engine only works while a browser holds the viewer
    // session. The other output modes (window/stream/rtsp) always run.
    const bool gateOnViewer =
        scene.idleWhenUnwatched() && outputMode == OutputMode::None;
    bool wasActive = true;
    bool xrPadActive = false;  // OpenXR のコントローラを前のフレームで触っていたか
    // HMD の位置合わせ（Scene::hmdRecenterSerial）の番号。起動時の値から = 起動では合わせない。
    std::uint64_t xrRecenterSeen = scene.hmdRecenterSerial();

    while (g_run) {
        if (gateOnViewer) {
            bool viewer = false;
            for (auto& ep : endpoints) {
                if (ep->http->hasViewer()) viewer = true;  // check all: each
            }                                             // expires its own
            // Rocky が配置の結果を待っている間は、見ている人がいなくても動く。
            const bool active = viewer || scene.editor().hasLinkedWait();
            if (active != wasActive) {
                LOGI("app", "engine %s (%s)", active ? "resumed" : "idle",
                     viewer ? "viewer connected" : active ? "linked edit" : "viewer gone");
                wasActive = active;
                if (!active) {
                    stats.physicsHz.store(0.0);
                    stats.renderFps.store(0.0);
                    stats.realtime.store(0.0);
                }
            }
            gActive.store(active);
            if (!active) {
                // Nothing to render for. Poll for a viewer at a leisurely rate.
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                next = std::chrono::steady_clock::now();
                continue;
            }
        }

        const auto loopStart = std::chrono::steady_clock::now();

        // Window モード: 窓の世話（全画面の頼み・タイトル・モニターへの移動）。窓を閉じたら
        // （シンクがエラーで止まる）その窓だけ畳み、最後の 1 つを閉じたらアプリも終える。
        if (!windows.empty()) {
            // イベントでシーンを切り替えたら、窓のタイトルのシーン名を付け直す。
            const std::string nowScene = scene.editor().sceneFile();
            const bool retitle = nowScene != windowScene;
            if (retitle) windowScene = nowScene;
            std::size_t open = 0;
            for (auto& w : windows) {
                if (!w.streamer) continue;
                if (retitle) w.streamer->setTitle(windowTitle(windowScene, w.cam, windowTitleMulti));
                if (w.input->fullscreenToggle.exchange(false) && !w.streamer->toggleFullscreen()) {
                    LOGW("video", "this video sink has no fullscreen mode");
                }
                w.streamer->maintainWindow();
                // 同時押しでも OS のリピート対象に依存せず、押している全キーを更新する。
                const auto keyNow = std::chrono::steady_clock::now();
                if (keyNow >= w.input->nextKeyRefresh) {
                    w.input->nextKeyRefresh = keyNow + std::chrono::milliseconds(150);
                    w.input->focused.store(w.streamer->windowFocused());
                    std::lock_guard<std::mutex> lk(w.input->keyMutex);
                    if (!w.input->heldKeys.empty()) {
                        const bool focus = w.input->focused.load();
                        for (const auto& k : w.input->heldKeys) {
                            nlohmann::json msg = {{"cmd", "key"}, {"key", k}, {"down", focus}};
                            if (focus) msg["refresh"] = true;
                            scene.postCommand(w.input->camera.load(), std::move(msg));
                        }
                        if (!focus) {
                            // 離した知らせは窓に届かない（ファイル選択ダイアログ・Alt+Tab）。運転も止める。
                            w.input->heldKeys.clear();
                            w.input->w = w.input->s = w.input->a = w.input->d = w.input->space = false;
                            w.input->q = w.input->e = w.input->c = w.input->shiftKey = false;
                            sendWindowMove(*w.input);
                        }
                    }
                }
                w.streamer->updateCursor();
                std::string why;
                if (w.streamer->pollError(why)) {
                    LOGI("app", "window of camera %zu closed (%s)", w.cam, why.c_str());
                    w.streamer.reset();
                    w.input->focused.store(false);
                    continue;
                }
                ++open;
            }
            // 制御器（UI のボタンなど）の頼み: CSV を選ぶダイアログ・アプリの終了。
            std::string table;
            if (scene.takeTableDialogRequest(table)) {
                openTableDialog(scene, tableDialog, table == "*" ? std::string() : table);
            }
            if (scene.takeQuitRequest()) {
                LOGI("app", "quit requested by the scene - shutting down");
                g_run = 0;
                break;
            }
            // 耳にしていた窓を閉じたら、開いている最初の窓のカメラを耳にする。
            if (!xrOn) {
                const std::size_t ear = audioEar.load();
                bool earOpen = false;
                for (const auto& w : windows) earOpen = earOpen || (w.streamer && w.cam == ear);
                for (const auto& w : windows) {
                    if (earOpen || !w.streamer) continue;
                    audioEar.store(w.cam);
                    earOpen = true;
                }
            }
            if (open == 0) {
                LOGI("app", "all video windows closed - shutting down");
                g_run = 0;
                break;
            }
        }

        // 窓の無い起動（web モードなど）では、どちらもこのマシンの画面に出す物が無いので断る。
        if (windows.empty()) {
            std::string table;
            if (scene.takeTableDialogRequest(table)) {
                scene.editor().setStatus("CSV は制御盤の「表（CSV）」から選んでください");
            }
            if (scene.takeQuitRequest()) {
                scene.editor().setStatus("アプリの終了は Window / OpenXR モードだけで使えます");
            }
        }

        // ---- 動画ビューの遅延生成 -----------------------------------------
        // 予備スロットのビューは、エディタで「カメラを追加」されたか、その
        // ページに視聴者が来た時点で作る。Filament を触ってよいのはこの
        // スレッドだけなので、フレーム境界のここが安全な作成ポイント。
        // 一度作ったビューは返さない（カメラの削除は一覧から消すだけ。
        // 次の追加で同じスロットとビューを再利用する）。
        if (!endpoints.empty()) {
            std::vector<char> camActive(endpoints.size(), 0);
            {
                auto lk = scene.lockObjects();  // camerasActive_ は構造ロック下
                for (std::size_t i = 0; i < endpoints.size(); ++i) {
                    camActive[i] = scene.cameraActive(i) ? 1 : 0;
                }
            }
            for (std::size_t i = 0; i < endpoints.size(); ++i) {
                auto& ep = *endpoints[i];
                if (ep.viewIndex != kNoView) continue;
                if (!camActive[i] && !ep.http->hasViewer()) continue;
                ep.viewIndex = renderer.addView();
                LOGI("video", "camera %zu: video view created (%s)", i,
                     camActive[i] ? "added in editor" : "viewer arrived");
            }
        }

        // ---- OpenXR: フレームの始まり（xrWaitFrame が HMD のリフレッシュに合わせて待つ）--
        // 頭の向きとコントローラは applyToRenderer の前に入れる（リグの積分 =
        // updateXrRigs が「頭の向きに進む」「スティックで歩く」をこのフレームに使う）。
        using XrFrame = wizengine::openxr::Session::Frame;
        XrFrame xrFrame = XrFrame::Idle;
        wizengine::openxr::EyeView xrViews[2];
        bool xrFloor = true;
        if (xrOn) {
            // イベントでシーンを切り替えると、HMD のカメラは新しいシーンの XR カメラになる
            // （Scene::ensureHmdCamera）。ミラーの窓も同じカメラへ。
            const std::size_t hmd = scene.hmdCamera();
            if (hmd != xrCam) {
                LOGI("xr", "HMD view: camera %zu (the scene changed)", hmd);
                xrCam = hmd;
                for (auto& w : windows) {
                    w.cam = hmd;
                    w.input->camera.store(hmd);
                }
            }
            xrFrame = xrSession.beginFrame(xrViews, xrFloor);
            if (xrFrame == XrFrame::Quit) {
                LOGI("app", "the OpenXR session ended - shutting down");
                g_run = 0;
                break;
            }
            CameraObject& xc = scene.camera(xrCam);
            if (xrFrame == XrFrame::Render) {
                // 視線（左目の向き。両目は同じ向き）= 空間の -Z を回したもの。空間の -Z が
                // リグの前（CameraObject::xrStage）なので、リグから見た頭のヨー・ピッチに直す。
                const double* q = xrViews[0].rot;  // x y z w
                const wizengine::vehicle::Quat hq{q[3], q[0], q[1], q[2]};
                const wizengine::xr::Vec3 d = hq.rotate(wizengine::xr::Vec3{0.0, 0.0, -1.0});
                const double headYaw = std::atan2(-d.x, -d.z);
                const double headPitch = std::asin(std::clamp(d.y, -1.0, 1.0));
                // Reset（地震の見本の S）の後の最初のフレームで、今の頭をリグの足元と前へ
                // 合わせる（CameraObject::xrRecenter）。向きはこの後の xrSetHead から効く。
                const std::uint64_t recenter = scene.hmdRecenterSerial();
                if (recenter != xrRecenterSeen) {
                    xrRecenterSeen = recenter;
                    const double mid[3] = {(xrViews[0].pos[0] + xrViews[1].pos[0]) * 0.5,
                                           (xrViews[0].pos[1] + xrViews[1].pos[1]) * 0.5,
                                           (xrViews[0].pos[2] + xrViews[1].pos[2]) * 0.5};
                    xc.xrRecenter(mid, xrViews[0].rot);
                    LOGI("xr", "recentered: head (%.2f, %.2f) yaw %.0f deg in the tracking space",
                         mid[0], mid[2], headYaw * 57.29577951308232);
                }
                xc.xrSetHead(headYaw, headPitch);
                // UI の板（カメラの前の板・ビルボード）は、リグの目ではなく本当の頭から置く
                // （Scene::setHmdHead。頭 = 両目の中点・向きは左目）。
                const double headPos[3] = {(xrViews[0].pos[0] + xrViews[1].pos[0]) * 0.5,
                                           (xrViews[0].pos[1] + xrViews[1].pos[1]) * 0.5,
                                           (xrViews[0].pos[2] + xrViews[1].pos[2]) * 0.5};
                scene.setHmdHead(xrCam, headPos, xrViews[0].rot, xrFloor);
            }
            // コントローラ: 触っている間だけ入れ、離した瞬間に 0 を 1 回（窓のキーの
            // 入力を毎フレーム 0 で潰さない）。
            const wizengine::openxr::ControllerInput ci = xrSession.controllers();
            if (ci.active || xrPadActive) {
                wizengine::xr::RigInput in;
                if (ci.active) {
                    in.moveX = ci.moveX;
                    in.moveZ = ci.moveZ;
                    in.moveY = ci.moveY;
                    in.turn = ci.turn;
                    in.run = ci.run;
                }
                xc.xrSetInput(in, -1.0);
                xrPadActive = ci.active;
            }
        }
        // xrWaitFrame が待つ間は自前の間合い（sleep_until）を取らない。
        const bool xrPaced = xrFrame == XrFrame::Render || xrFrame == XrFrame::Skip;

        // Copy the latest physics poses to the renderables.
        scene.applyToRenderer();

        // Window / OpenXR モードの音: このフレームに描く状態（耳 = 操作した窓のカメラ、XR は
        // HMD のカメラ = 頭の位置と向き）をミキサーへ。HMD は描いた絵がすぐ目に出るので
        // 映像の遅れは 0、窓は読み戻しの遅れ（下の renderFrame の中で渡す）。
        const std::size_t localEar = xrOn ? xrCam : audioEar.load();
        scene.setViewerCamera(localEar);  // 計算式の view:viewer（下の earCam とは別）
        // 映像の遅れを測る窓のカメラ。<audiolistener camera> で耳を 1 台に決めたシーンは
        // そのカメラの窓（窓が無ければ操作した窓のまま）。
        std::size_t earCam = localEar;
        if (audioOut && !windows.empty()) {
            wizengine::audio::AudioFrame af;
            scene.buildAudioFrame(localEar, af);
            if (af.listener.camera >= 0) {
                for (const auto& w : windows) {
                    if (w.streamer && w.cam == std::size_t(af.listener.camera)) earCam = w.cam;
                }
            }
            af.paused = tuning.paused.load();
            audioOut->submit(0, std::move(af));
            if (xrPaced) audioOut->setVideoLatency(0, 0.0);
        }

        // ---- OpenXR: 目を描いて HMD へ ---------------------------------------------
        if (xrPaced) {
            bool rendered = false;
            if (xrFrame == XrFrame::Render) {
                // 空間（STAGE / LOCAL）のワールドでの置き場所 = リグの足元と向き（積分の後）。
                const CameraObject::XrStage st = scene.camera(xrCam).xrStage(xrFloor);
                // 手（コントローラ）: ステージの値をワールドへ直して Scene へ（掴む・テレポート・
                // 手の印。印はこの後に描く目に映る）。
                {
                    using wizengine::xr::Vec3;
                    using wizengine::vehicle::Quat;
                    wizengine::openxr::HandPose hp[2];
                    xrSession.hands(hp);
                    // コントローラのモデル（ランタイムの本物か汎用の物。描いた手は Scene が
                    // 灰色の柄を描かない）。
                    {
                        wizengine::openxr::ControllerModel cm[2];
                        xrSession.controllerModels(cm);
                        xrControllerModels.update(renderer, cm, hp, xrSession.controllers(), st.pos,
                                                  st.rot);
                    }
                    wizengine::xr::HandInput hands[2];
                    auto toWorld = [&st](const double p[3]) {
                        return st.pos + st.rot.rotate(Vec3{p[0], p[1], p[2]});
                    };
                    auto rotWorld = [&st](const double q[4]) {  // x y z w
                        return (st.rot * Quat{q[3], q[0], q[1], q[2]}).normalized();
                    };
                    for (int h = 0; h < 2; ++h) {
                        wizengine::xr::HandInput& hi = hands[h];
                        hi.tracked = hp[h].tracked;
                        hi.gripPos = toWorld(hp[h].gripPos);
                        hi.gripRot = rotWorld(hp[h].gripRot);
                        hi.aimTracked = hp[h].aimTracked;
                        hi.aimPos = toWorld(hp[h].aimPos);
                        hi.aimRot = rotWorld(hp[h].aimRot);
                        if (hp[h].hasVelocity) {
                            hi.vel = st.rot.rotate(Vec3{hp[h].vel[0], hp[h].vel[1], hp[h].vel[2]});
                            hi.angVel = st.rot.rotate(
                                Vec3{hp[h].angVel[0], hp[h].angVel[1], hp[h].angVel[2]});
                        }
                        hi.grab = hp[h].grab;
                        hi.teleport = hp[h].teleport;
                        hi.input = hp[h].input;
                        hi.modelShown = xrControllerModels.shown(h);
                    }
                    // 頭 = 両目の中点。
                    const Vec3 head = toWorld(xrViews[0].pos) * 0.5 + toWorld(xrViews[1].pos) * 0.5;
                    scene.updateXrHands(xrCam, hands, head);
                }
                rendered = true;
                // 目に出す UI の板は、HMD で見ているカメラのビューの板（姿勢と可視）。
                {
                    auto lk = scene.lockObjects();  // カメラの有効フラグは構造ロック下
                    renderer.setXrUiView(scene.cameraViewIndex(xrCam));
                }
                for (int e = 0; e < 2; ++e) {
                    const wizengine::openxr::EyeView& v = xrViews[e];
                    const wizengine::vehicle::Quat le{v.rot[3], v.rot[0], v.rot[1], v.rot[2]};
                    const wizengine::vehicle::Quat wq = (st.rot * le).normalized();
                    const wizengine::xr::Vec3 wp =
                        st.pos + st.rot.rotate(wizengine::xr::Vec3{v.pos[0], v.pos[1], v.pos[2]});
                    // 列優先の 4x4（回転 + 位置）。
                    const double w = wq.w, x = wq.x, y = wq.y, z = wq.z;
                    const double m[16] = {
                        1 - 2 * (y * y + z * z), 2 * (x * y + w * z), 2 * (x * z - w * y), 0,
                        2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x), 0,
                        2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y), 0,
                        wp.x, wp.y, wp.z, 1};
                    if (!renderer.renderXrEye(std::size_t(e), m, v.angleLeft, v.angleRight,
                                              v.angleUp, v.angleDown)) {
                        rendered = false;
                    }
                }
                renderer.finishXrFrame();
            }
            xrSession.endFrame(rendered);
        }

        // Each camera turns its state into eye/target for its own view.
        // applyToRenderer の後: イベントのカメラのアクション（注視・後ろへ・
        // 距離と仰角）はそこでこのフレームの姿勢からカメラを動かすので、先に
        // 当てると 1 フレーム古いカメラで描いて、追わせた車が画面の中で震える。
        for (std::size_t i = 0; i < endpoints.size(); ++i) {
            if (endpoints[i]->viewIndex == kNoView) continue;  // ビュー未生成
            scene.camera(i).applyTo(renderer, endpoints[i]->viewIndex);
        }
        for (const auto& w : windows) {
            if (w.streamer) scene.camera(w.cam).applyTo(renderer, w.view);
        }
        if (endpoints.empty() && windows.empty()) scene.camera(0).applyTo(renderer);
        const auto renderStart = std::chrono::steady_clock::now();
        bool drewView = false;  // この周にどれかのビューを描いたか
        // XR モードのミラーの窓は HMD のリフレッシュ（90 Hz など）ではなく video.fps で描く。
        bool drawWindows = true;
        if (xrPaced) {
            const auto nowTp = std::chrono::steady_clock::now();
            if (nowTp < next) {
                drawWindows = false;
            } else {
                next += frameStep;
                if (next < nowTp) next = nowTp;
            }
        }
        if (!windows.empty() && !drawWindows) {
            // このフレームは HMD だけ
        } else if (!windows.empty()) {
            // Window モード: 開いている窓ごとに描いて、その窓へ押し込む。
            for (auto& w : windows) {
                if (!w.streamer) continue;
                // onFrame はこの呼び出しの中で（前に描いた絵を）呼ばれるだけで、残らない。
                VideoStreamer* vs = w.streamer.get();
                // 耳の窓の「描いてから押し込むまでの遅れ」= 音をずらす量（HMD が走っている
                // 間は HMD に合わせるので渡さない）。
                const bool earWindow = audioOut && !xrPaced && w.cam == earCam;
                const std::size_t view = w.view;
                drewView = true;
                renderer.renderFrame(w.view, [&, vs, earWindow, view](const uint8_t* data,
                                                                      size_t size) {
                    if (earWindow) audioOut->setVideoLatency(0, renderer.readbackLatency(view));
                    vs->pushFrame(data, size);
                });
            }
        } else if (endpoints.empty()) {
            drewView = true;
            renderer.renderFrame([&](const uint8_t* data, size_t size) {
                pushFrame(data, size);
            });
        } else {
            // One render + encode per camera. Only cameras with a viewer are
            // drawn, so idle pages cost nothing.
            const auto nowTp = std::chrono::steady_clock::now();
            for (auto& ep : endpoints) {
                // ビュー未生成のスロットは描画も配信も無い。formatDirty は
                // 消さずに残す（ビューができた最初のフレームで適用される）。
                if (ep->viewIndex == kNoView) continue;
                if (ep->formatDirty.exchange(false)) {
                    // Safe point: this thread owns the renderer. The view
                    // resize completes inside renderFrame once its readbacks
                    // drain; the streamer format applies on the browser's
                    // reconnect.
                    renderer.requestViewResize(ep->viewIndex, ep->reqW.load(),
                                               ep->reqH.load());
                    ep->webrtc->setStreamFormat(ep->reqW.load(),
                                                ep->reqH.load(),
                                                ep->reqFps.load(),
                                                ep->reqKbps.load() * 1000);
                    ep->fps = ep->reqFps.load();
                    ep->nextFrameDue = nowTp;
                }
                if (!ep->http->hasViewer()) continue;
                // Per-camera rate: skip the whole render+readback for this
                // view until its next frame is due (a 30 fps camera costs
                // half of a 60 fps one, not just half the encode).
                // 描けるのはループの周（frameStep ごと）だけなので、予定に一番近い周で
                // 描く（半周ぶん早くてもよい）。次の予定は「描いた時刻」ではなく「前の予定」
                // から数える: 描いた時刻から数えると、起きる時刻の揺れで 1 周見送るたびに
                // 遅れが積もる（30 fps の指定が約 23 fps になっていた）。
                if (ep->fps > 0 && ep->fps < kFps) {
                    if (nowTp + frameStep / 2 < ep->nextFrameDue) continue;
                    const auto interval =
                        std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                            std::chrono::duration<double>(1.0 / ep->fps));
                    ep->nextFrameDue += interval;
                    // 止まっていた後（視聴者がいなかった・重い読み込み）は追いつこうとせず数え直す。
                    if (ep->nextFrameDue < nowTp) ep->nextFrameDue = nowTp + interval;
                }
                // このフレームに描く状態の音（耳 = このカメラ）。映像の絵と同じ瞬間。
                const std::size_t camIdx = std::size_t(&ep - endpoints.data());
                if (audioOut) {
                    wizengine::audio::AudioFrame af;
                    scene.buildAudioFrame(camIdx, af);
                    af.paused = tuning.paused.load();
                    audioOut->submit(camIdx, std::move(af));
                }
                drewView = true;
                renderer.renderFrame(ep->viewIndex,
                                     [&](const uint8_t* data, size_t size) {
                                         // 描いてから押し込むまでの遅れ = 音をずらす量。
                                         if (audioOut) {
                                             audioOut->setVideoLatency(
                                                 camIdx, renderer.readbackLatency(ep->viewIndex));
                                         }
                                         ep->pushFrame(data, size);
                                     });
            }
        }
        // 何も描かなかった周も、積んだバッファの更新は渡す（idleWhenUnwatched = false で視聴者が
        // いないときなど。溜め続けると落ちる）。HMD が走っている間は目の描画が渡している。
        if (!drewView && !xrPaced) renderer.skipFrame();
        // XR: ミラーの窓の描画（ドライバのスレッドの vkQueueSubmit）が次の xrWaitFrame /
        // xrBeginFrame と重ならないように、ここで終わりまで待つ。OpenXR の Vulkan はキューの
        // 排他をアプリに求める（ランタイムが同じキューへ提出する）。
        if (xrPaced && drawWindows && !windows.empty()) renderer.finishXrFrame();
        const auto renderEnd = std::chrono::steady_clock::now();

        renderMs +=std::chrono::duration<double, std::milli>(renderEnd - renderStart).count();
        loopMs += std::chrono::duration<double, std::milli>(renderEnd - loopStart).count();
        ++frames;
        const double statMs =
            std::chrono::duration<double, std::milli>(renderEnd - statWindow).count();
        if (statMs >= 500.0) {
            stats.renderFps.store(frames * 1000.0 / statMs);
            stats.renderMs.store(renderMs / frames);
            stats.frameMs.store(loopMs / frames);
            statWindow = renderEnd;
            frames = 0;
            renderMs = 0.0;
            loopMs = 0.0;
        }

        // XR モードで HMD が走っている間は xrWaitFrame が間合いを取る（上で待った）。
        if (xrPaced) continue;
        // Fixed-cadence pacing: fall back to "now" if we slipped a whole frame
        // so we never spin trying to catch up on a large stall.
        next += frameStep;
        const auto now = std::chrono::steady_clock::now();
        if (next < now) next = std::chrono::steady_clock::now();
        std::this_thread::sleep_until(next);
    }

    if (inputThread.joinable()) inputThread.join();
    if (physicsThread.joinable()) physicsThread.join();
    // AI の生成がまだ通信中でも、以後は結果を Scene へ渡さない（スレッドは
    // 切り離してあるので待たない）。
    aiComp->shutdown();
    // Readbacks are asynchronous, so let the in-flight ones land before the
    // encoders and their buffers go away.
    // sink（WebRtcStreamer / AudioPlayer）へ書くスレッドを先に止める
    if (audioOut) audioOut->stop();
    renderer.finishPendingReadbacks();
    // OpenXR: Filament の目（スワップチェーン）→ OpenXR のスワップチェーンとセッション →
    // （main を抜けて）Renderer = Vulkan のデバイス → OpenXR のインスタンス、の順で返す。
    renderer.releaseXrEyes();
    xrSession.releaseEyes();
    if (listener) listener->stop();
    std::puts("\nstopped.");
    return 0;
}
