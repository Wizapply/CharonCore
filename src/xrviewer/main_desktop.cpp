// XR ビューアの PC の入口（Windows / Linux）。Android 版（android/app/src/main/cpp/
// android_main.cpp）と同じ xrviewer::run を、PC の OpenXR ランタイム（SteamVR・Quest Link /
// Air Link・Pico Connect）で回す = スタンドアロン版と同じ描画を PC で先に確かめる。
//
//   CharonXrViewer [シーン名] [--root <assets/ のある場所>] [--check]
//   （--check = OpenXR を使わずにシーンを読み込んで終わる。HMD の無い PC での確かめ）
//
// assets/ はカレントディレクトリから読む（CharonCore と同じ）。カレントの assets/ に
// マテリアル（shaded.filamat）が無く、exe の 1 つ上（build-xrviewer/Release/ から見た
// build-xrviewer/）にあればそこへ移る。
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>

#include "core/FileBytes.h"
#include "core/Log.h"
#include "xrviewer/XrViewerApp.h"

int main(int argc, char** argv) {
    namespace fs = std::filesystem;
    wizengine::logging::init();

    wizengine::xrviewer::Options options;
    std::string root;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--root" && i + 1 < argc) {
            root = argv[++i];
        } else if (a == "--check") {
            options.check = true;
        } else if (a == "--help" || a == "-h") {
            std::puts("usage: CharonXrViewer [scene] [--root <folder that has assets/>] [--check]\n"
                      "  --check  load the scene headless (no OpenXR) and exit");
            return 0;
        } else {
            options.scene = a;
        }
    }

    std::error_code ec;
    if (!root.empty()) {
        fs::current_path(wizengine::utf8Path(root), ec);
    } else if (!fs::exists("assets/shaded.filamat", ec) && argc > 0) {
        // マテリアルの入った（ビルドした）assets/ を探す。リポジトリの直下の assets/ は
        // ソースなので .filamat が無い。
        const fs::path up = fs::absolute(fs::path(argv[0]), ec).parent_path().parent_path();
        if (fs::exists(up / "assets" / "shaded.filamat", ec)) fs::current_path(up, ec);
    }
    if (ec) LOGW("viewer", "could not change the working directory: %s", ec.message().c_str());

    return wizengine::xrviewer::run(options);
}
