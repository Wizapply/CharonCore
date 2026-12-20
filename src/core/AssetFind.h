#pragma once

#include <algorithm>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "core/AssetError.h"
#include "core/SafeName.h"

// 「名前 = 語幹」で引く資産（シーン・イベント・計算式・プレハブ・ノード＆ビーム構造・UI・
// テレイン・AT のプリセット）を、決まったフォルダ（assets/<subdir>）の**サブフォルダまで**
// 探す唯一の規則。名前はその種類の中で一つだけ、の約束で、同じ語幹のファイルが 2 つ
// あったら assets/ 相対のパスの順で先の物を使う（一覧にも先の物だけを出す）。
// 新しく作るファイル（まだどこにも無い名前）は assets/<subdir> の直下に置く。
// ドットで始まるフォルダ（.trash など）は見ない。ヘッダだけ（依存を足さずにどの
// ビルドからも使えるように）。
namespace wizengine {

namespace assetfind_detail {
inline bool sameExt(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = char(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = char(y - 'A' + 'a');
        if (x != y) return false;
    }
    return true;
}
}  // namespace assetfind_detail

// assets/<subdir> の下の <語幹><ext> の (語幹, assets/ 相対のパス) の一覧（語幹の順）。
// 名前に使えない文字の語幹（手で置いた物）は出さない。同じ語幹はパスの順で先の物だけ。
inline std::vector<std::pair<std::string, std::string>> listAssetsByStem(const std::string& subdir,
                                                                         const std::string& ext) {
    namespace fs = std::filesystem;
    std::vector<std::pair<std::string, std::string>> all;  // (パス, 語幹)
    std::error_code ec;
    const fs::path root(kAssetRoot);
    const fs::path dir = root / fs::u8path(subdir);
    if (!fs::is_directory(dir, ec)) return {};
    fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const auto& entry = *it;
        const std::string name = entry.path().filename().u8string();
        if (!name.empty() && name[0] == '.') {
            if (entry.is_directory(ec)) it.disable_recursion_pending();
            continue;
        }
        if (!entry.is_regular_file(ec)) continue;
        if (!assetfind_detail::sameExt(entry.path().extension().u8string(), ext)) continue;
        const std::string stem = entry.path().stem().u8string();
        if (!isSafeName(stem)) continue;
        std::error_code relEc;
        const std::string rel = fs::relative(entry.path(), root, relEc).generic_u8string();
        if (relEc || rel.empty()) continue;
        all.push_back({rel, stem});
    }
    std::sort(all.begin(), all.end());
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& [rel, stem] : all) {
        const bool dup = std::any_of(out.begin(), out.end(),
                                     [&](const auto& p) { return p.first == stem; });
        if (!dup) out.push_back({stem, rel});
    }
    std::sort(out.begin(), out.end());
    return out;
}

// 語幹 stem のファイル（assets/ 相対）。サブフォルダまで探し、無ければ空。
inline std::string findAssetByStem(const std::string& subdir, const std::string& stem,
                                   const std::string& ext) {
    if (!isSafeName(stem)) return {};
    for (const auto& [s, rel] : listAssetsByStem(subdir, ext)) {
        if (s == stem) return rel;
    }
    return {};
}

// 語幹 stem のファイルの置き場（assets/ 相対）: あればそのパス、無ければ assets/<subdir> の
// 直下（新しく作るとき）。名前が不正なら空。
inline std::string resolveAssetByStem(const std::string& subdir, const std::string& stem,
                                      const std::string& ext) {
    if (!isSafeName(stem)) return {};
    const std::string found = findAssetByStem(subdir, stem, ext);
    return found.empty() ? subdir + "/" + stem + ext : found;
}

}  // namespace wizengine
