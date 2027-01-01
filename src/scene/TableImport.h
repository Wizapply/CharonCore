#pragma once

#include <cstddef>
#include <string>
#include <vector>

// 時系列の表（文書の <control><table>。地震波形・走行ログなどの CSV）のファイルを、
// 走らせたまま替える口。Window / OpenXR モードのファイル選択ダイアログ（制御器の table:<名前>.open /
// イベントの appControl =
// app/FileDialog）・制御盤のアップロード（POST <prefix>/table）・制御盤の一覧からの選択
// （edit.table.set）の 3 つが同じ関所を通る。
//
//   * 替える前に中身を読んで確かめる: CSV として読める・その表の列を読んでいる制御器の
//     計算式が使う列が全部ある（無い列は黙って 0 を読むので、「選んだのに揺れない」を
//     ここで理由付きで断る）。断ったら今の表のまま。
//   * 文書が持てるのは assets/ 相対のパスだけなので、assets/ の外のファイルは
//     assets/data/ へ写してから指す（元のファイルは触らない）。名前は英数字と _ - だけに
//     直す。同じ名前で中身の違うファイルがあれば _2, _3 … と番号を付ける（上書きしない）、
//     中身も同じならそれを使う。
//   * 実際に読み直すのは ControlComponent（EditorState::tableVersion が進んだとき）。
//
// どのスレッドから呼んでもよい（EditorState のロックの下だけを触る）。
class EditorState;

namespace wizengine {
namespace tableimport {

struct Result {
    bool ok = false;
    std::string table;    // 替えた表の名前
    std::string file;     // assets/ 相対のパス
    std::string message;  // 日本語（ok なら読んだ内容の要約、だめなら理由）
};

// table = 表の名前。空なら、シーンの表が 1 つのときだけそれ。
Result useAssetFile(EditorState& state, const std::string& table, const std::string& file);
// 中身を受けて assets/data/ へ置いてから使う（ブラウザのアップロード）。
Result importBytes(EditorState& state, const std::string& table, const std::string& filename,
                   const std::string& body);
// このマシンのファイル（UTF-8 のパス）。assets/ の下ならそのまま、外なら写して使う。
Result importFile(EditorState& state, const std::string& table, const std::string& path);

// assets/ の下の表のファイル（assets/ 相対。.csv .tsv と、assets/data/ の .txt）。5 秒ごとに
// 取り直す（写した直後はすぐ）。
std::vector<std::string> listFiles();

}  // namespace tableimport
}  // namespace wizengine
