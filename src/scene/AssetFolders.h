#pragma once

#include <cstddef>
#include <string>
#include <vector>

// アセットパネルのフォルダ（assets/ の本物のフォルダ）。Unity の Project ウィンドウと同じく、
// パネルは assets/ の下のフォルダの木をそのまま見せ、フォルダの作成・名前の変更・ファイル /
// フォルダの移動はここが本当のファイルを動かす。
//
// - **見せないフォルダ**: web（ブラウザの UI）と materials（.filamat）。
// - **名前で引くフォルダ**: scenes / events / formulas / prefabs / nodebeams / ui / terrains /
//   transmissions。中のファイルは「名前 = 語幹」で引く約束（ライブラリの参照名・シーン名）で、
//   エンジンはサブフォルダまで名前で探す（core/AssetFind）。だから中にサブフォルダを作って
//   整理できる。ただし
//     ・フォルダ自体（assets/events など）は動かさない・名前を変えない（エンジンが決まった
//       場所を読む）
//     ・中のファイルは同じ種類のフォルダの中でだけ動かせる（events のファイルを prefabs へは
//       移さない・外のファイルを入れない）
//     ・中のファイルの名前は変えない（名前 = 資産の名前 = シーンが名前で参照している。改名は
//       テレインなら右クリックの「名前を変更」など、その種類の操作で）
//     ・formulas/lib（計算式の関数ファイル。`use "lib/x"` で引く）とその中は固定
// - それ以外（models / textures / audio / env / fonts / data / robots / generated と、作った
//   フォルダ）は自由に整理できる。
// - **移動すると参照を書き換える**: assets/ の下の .xml / .json（シーン・プレハブ・UI・AI の
//   目録など）の引用符で囲んだ値が、動かしたファイルのパス（フォルダならその下）と一致する
//   ところを新しいパスへ直し、.terrain（層の画像・散布物のモデル）も読み直して書き直す。
//
// Chrono も Filament もシーンも知らない（ファイルとテキストだけ）。失敗の理由（error）は
// ブラウザのステータスに出すので日本語、ログに流す文字列は呼び手が英語にする。
namespace wizengine {
namespace assetfolders {

// 一覧の 1 項目（assets/ 相対、/ 区切り）。kind は "dir" か、ファイルの種類
// （model splat image hdr audio font data robot scene event formula prefab nodebeam ui
//  terrain transmission formulalib file）。fixed = 動かせない・名前を変えられない、
// sealed = 中へ入れられない（フォルダだけ）。
struct Entry {
    std::string path;
    std::string kind;
    bool fixed = false;
    bool sealed = false;
};

// assets/ の下のフォルダとファイルの一覧（並びはパスの順）。limit を超えたら打ち切り
// truncated を立てる。
std::vector<Entry> listTree(std::size_t limit, bool& truncated);

// 計算式・関数・イベント・ノード＆ビームのファイルを、シーンに取り込まずに読む。
bool readPreview(const std::string& path, std::string& kind, std::string& text);

// 名前で引くフォルダの名前（scenes / events …）か。rel のいちばん上の段を見る。
bool isNamedKindTop(const std::string& top);
// 動かせない・名前を変えられない物か（名前で引くフォルダそのもの・formulas/lib とその中・
// 見せないフォルダ）。"" = assets/ そのものも動かせない。
bool isFixed(const std::string& rel);
// 中へ物を入れられない（フォルダを作れない）フォルダか（formulas/lib とその中・見せないフォルダ）。
bool isSealed(const std::string& rel);
// 見せないフォルダ（web / materials）かその中か。
bool isHidden(const std::string& rel);

// 1 つの名前の付け替え（ファイル、またはフォルダ = その下全部）。
struct Rename {
    std::string from;  // assets/ 相対
    std::string to;
    bool folder = false;
};

// フォルダを作る（parent = assets/ 相対、"" = assets/ の直下）。作ったパスを created に返す。
bool makeFolder(const std::string& parent, const std::string& name, std::string& created,
                std::string& error);

// 動かす計画を立てる（ディスクは触らない）。paths を dest フォルダ（"" = assets/ の直下）へ。
bool planMove(const std::vector<std::string>& paths, const std::string& dest,
              std::vector<Rename>& out, std::string& error);
// 名前を変える計画（同じフォルダの中で newName へ。ファイルは拡張子を省けば元のまま）。
bool planRename(const std::string& path, const std::string& newName, std::vector<Rename>& out,
                std::string& error);
// 計画どおりにディスクの上で動かす（途中で失敗したらそこまでに動かしたぶんを戻す）。
bool applyRenames(const std::vector<Rename>& renames, std::string& error);

// テキストの中の参照を書き換える（引用符で囲んだ値が from と一致、フォルダならその下も。
// "assets/" を前に付けた書き方も）。changed に書き換えた数。
std::string rewriteText(const std::string& text, const std::vector<Rename>& renames,
                        std::size_t& changed);
// assets/ の下の .xml / .json / .terrain の参照を書き換えて保存する。書き換えたファイル
// （assets/ 相対）を返し、書けなかったものは errors に（英語）。
std::vector<std::string> rewriteReferences(const std::vector<Rename>& renames,
                                           std::vector<std::string>& errors);

}  // namespace assetfolders
}  // namespace wizengine
