#pragma once

#include <cctype>
#include <string>

// ASCII の文字列の小さな部品（どの層からも使える）。
namespace wizengine {

// 英字を小文字にした写し（拡張子・設定の値・ヘッダ名・キー名の比較用）。std::tolower に
// unsigned char で渡す形をここ 1 か所に書く（char のまま渡すと負の値で未定義）。
// ロケールは既定（C）のまま使う前提 = 変わるのは A〜Z だけで、UTF-8 の続きのバイトは
// そのまま通る。
inline std::string toLowerAscii(std::string s) {
    for (auto& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace wizengine
