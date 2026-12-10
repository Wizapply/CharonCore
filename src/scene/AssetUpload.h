#pragma once

#include <cstdint>
#include <string>

// アセットの取込（ブラウザからアップロードされたファイルを assets/ の下へ置く）。
// アセットパネルの「📥 アセットを取込」とパネルへのドラッグ & ドロップが
// POST <prefix>/upload?name=<ファイル名>&overwrite=1 で中身をそのまま送り、
// HTTP のスレッドがここを呼ぶ（Chrono も Filament も触らない = どのスレッドでもよい）。
//
// 置き場は拡張子（.xml は中のルート要素）で決まる（`classify` が唯一の定義）:
//   .glb .gltf                    -> models/      モデル（🌐 グローバルのタイル）
//   .ply                          -> models/      ガウシアンスプラッティング（3DGS の PLY だけ。
//                                                 見出しを見て、ただの点群・メッシュは断る）
//   .png .jpg .jpeg               -> textures/    地面・UI のテクスチャ
//   .hdr                          -> env/         環境光
//   .wav .ogg .mp3 .flac .m4a .aac .opus .webm -> audio/  音
//   .ttf .otf                     -> fonts/       UI のフォント
//   .urdf .osim .adm（<robot> の .xml も）-> robots/  取込（今のシーンに足す）
//   .csv .tsv                     -> data/        時系列の表（<control><table file>）
//   .xml <wizengine> -> scenes/、<event> -> events/、<formula> -> formulas/、
//        <prefab> -> prefabs/、<ui> -> ui/
// ファイル名の語幹は英数字と _ - だけに直す（sanitizeSafeName。ライブラリの参照名 =
// 語幹、の約束と、assets/ の外へ出さないため）。直して空になった名前は種類の名前から
// 空いている名前を採る。同じ名前のファイルがあれば overwrite が無い限り断る（exists）。
namespace wizengine {
namespace assetupload {

// 1 ファイルの上限（8K の HDR でも収まる大きさ）。HttpListener の受け付けの上限もこれ。
inline constexpr std::uintmax_t kMaxUploadBytes = 256ull * 1024 * 1024;

// 置き場の判定の結果。
struct Plan {
    std::string kind;    // model texture hdr audio font robot table scene event formula prefab ui
    std::string dir;     // assets/ 相対のフォルダ
    std::string stem;    // 直した語幹（空 = 採番する）
    std::string ext;     // 小文字の拡張子（"." 付き）
    std::string fallback;  // 語幹が空のときの元の名前
};

// ファイル名と中身から置き場を決める（ファイルには触らない = 単体で検査できる）。
// 受けない種類・中身が拡張子と合わない（.glb の印が無い等）は false と日本語の error。
bool classify(const std::string& filename, const std::string& body, Plan& out,
              std::string& error);

struct Result {
    bool ok = false;
    bool exists = false;   // 同じ名前があって上書きを頼まれていない
    std::string file;      // assets/ 相対の置いた（置こうとした）パス
    std::string kind;      // Plan::kind
    std::string name;      // ライブラリの参照名（語幹）。シーンならシーン名
    std::string error;     // 日本語（ブラウザのステータスに出す）
};

// classify してから書く（一時ファイル → 置き換え）。
Result store(const std::string& filename, const std::string& body, bool overwrite);

}  // namespace assetupload
}  // namespace wizengine
