#include "scene/AssetFolders.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <system_error>

#include "core/Ascii.h"
#include "core/AssetError.h"
#include "core/FileBytes.h"
#include "core/SafeName.h"
#include "splat/SplatCloud.h"
#include "terrain/TerrainFile.h"

namespace fs = std::filesystem;

namespace wizengine {
namespace assetfolders {

namespace {

// 見せないフォルダ（エンジンの実行時のファイル）。
constexpr const char* kHidden[] = {"web", "materials"};
// 名前で引くフォルダ（中のファイルは名前 = 語幹で引く・エンジンが決まった場所を読む）。
constexpr const char* kNamedKinds[] = {"scenes", "events", "formulas", "prefabs",
                                       "nodebeams", "ui", "terrains", "transmissions"};
// 計算式の関数ファイル（`use "lib/x"` で引く = パスが式のテキストの中にある）。
constexpr const char* kFormulaLib = "formulas/lib";

// 参照を書き換えるテキストの上限（大きな .json を丸ごと読まない安全弁）。
constexpr std::uintmax_t kMaxRewriteBytes = 64ull * 1024 * 1024;

std::string topOf(const std::string& rel) {
    const auto slash = rel.find('/');
    return slash == std::string::npos ? rel : rel.substr(0, slash);
}

bool inList(const std::string& top, const char* const* list, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) {
        if (top == list[i]) return true;
    }
    return false;
}

fs::path absPath(const std::string& rel) {
    return rel.empty() ? fs::path(kAssetRoot) : fs::path(kAssetRoot) / utf8Path(rel);
}

std::string relOf(const fs::path& p) {
    std::error_code ec;
    const fs::path r = fs::relative(p, fs::path(kAssetRoot), ec);
    if (ec) return std::string();
    return r.generic_u8string();
}

std::string parentOf(const std::string& rel) {
    const auto slash = rel.rfind('/');
    return slash == std::string::npos ? std::string() : rel.substr(0, slash);
}

std::string nameOf(const std::string& rel) {
    const auto slash = rel.rfind('/');
    return slash == std::string::npos ? rel : rel.substr(slash + 1);
}

std::string join(const std::string& dir, const std::string& name) {
    return dir.empty() ? name : dir + "/" + name;
}

// 送られてきたパスを整える（\ → /、前後の / を落とす、".." と空の段を断る）。
bool cleanRel(std::string rel, std::string& out) {
    std::replace(rel.begin(), rel.end(), '\\', '/');
    while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
    while (!rel.empty() && rel.back() == '/') rel.pop_back();
    if (rel.rfind("assets/", 0) == 0) rel = rel.substr(7);
    std::size_t start = 0;
    while (start <= rel.size() && !rel.empty()) {
        const auto slash = rel.find('/', start);
        const std::string seg = rel.substr(start, slash == std::string::npos ? std::string::npos
                                                                             : slash - start);
        if (seg.empty() || seg == "." || seg == ".." || seg.find(':') != std::string::npos) {
            return false;
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    out = rel;
    return true;
}

// ファイルの種類（パネルのタイルの絵柄と、ダブルクリックの動き）。
std::string kindOfFile(const std::string& rel, const fs::path& abs) {
    const std::string top = topOf(rel);
    const std::string ext = toLowerAscii(fs::path(utf8Path(rel)).extension().u8string());
    if (top == "scenes") return (ext == ".xml" || ext == ".json") ? "scene" : "file";
    if (top == "events") return ext == ".xml" ? "event" : "file";
    if (top == "formulas") {
        if (ext == ".fml") return "formulalib";
        return ext == ".xml" ? "formula" : "file";
    }
    if (top == "prefabs") return ext == ".xml" ? "prefab" : "file";
    if (top == "nodebeams") return ext == ".xml" ? "nodebeam" : "file";
    if (top == "ui") return ext == ".xml" ? "ui" : "file";
    if (top == "transmissions") return ext == ".xml" ? "transmission" : "file";
    if (ext == ".terrain") return "terrain";
    if (ext == ".glb" || ext == ".gltf") return "model";
    if (ext == ".ply") {
        std::vector<std::uint8_t> head;
        std::string reason;
        if (readFileHead(abs, 8192, head, reason) &&
            splat::looksLikeSplatPly(head.data(), head.size(), reason)) {
            return "splat";
        }
        return "file";
    }
    if (ext == ".png" || ext == ".jpg" || ext == ".jpeg") return "image";
    if (ext == ".hdr" || ext == ".exr") return "hdr";
    if (ext == ".wav" || ext == ".ogg" || ext == ".mp3" || ext == ".flac" || ext == ".m4a" ||
        ext == ".aac" || ext == ".opus" || ext == ".webm") {
        return "audio";
    }
    if (ext == ".ttf" || ext == ".otf") return "font";
    if (ext == ".csv" || ext == ".tsv" || ext == ".txt") return "data";
    if (ext == ".urdf" || ext == ".osim" || ext == ".adm") return "robot";
    return "file";
}

// 1 つの値（引用符の中）を書き換える。一致しなければ空を返す。
bool rewriteValue(const std::string& value, const std::vector<Rename>& renames, std::string& out) {
    for (const auto& prefix : {std::string(), std::string("assets/")}) {
        if (!prefix.empty() && value.rfind(prefix, 0) != 0) continue;
        const std::string v = value.substr(prefix.size());
        for (const Rename& r : renames) {
            if (v == r.from) {
                out = prefix + r.to;
                return true;
            }
            if (r.folder && v.size() > r.from.size() && v.compare(0, r.from.size(), r.from) == 0 &&
                v[r.from.size()] == '/') {
                out = prefix + r.to + v.substr(r.from.size());
                return true;
            }
        }
    }
    return false;
}

// 1 つのパスを書き換える（.terrain の中のパス）。
bool rewritePath(std::string& path, const std::vector<Rename>& renames) {
    std::string out;
    if (path.empty() || !rewriteValue(path, renames, out)) return false;
    path = out;
    return true;
}

}  // namespace

bool isHidden(const std::string& rel) {
    if (rel.empty()) return false;
    return inList(topOf(rel), kHidden, sizeof(kHidden) / sizeof(kHidden[0]));
}

bool isNamedKindTop(const std::string& top) {
    return inList(top, kNamedKinds, sizeof(kNamedKinds) / sizeof(kNamedKinds[0]));
}

namespace {
bool underFormulaLib(const std::string& rel) {
    const std::string lib = kFormulaLib;
    return rel == lib || rel.rfind(lib + "/", 0) == 0;
}
// 名前で引くフォルダの中なら、そのフォルダの名前（外なら空）。
std::string namedKindOf(const std::string& rel) {
    const std::string top = topOf(rel);
    return (!rel.empty() && isNamedKindTop(top)) ? top : std::string();
}
}  // namespace

bool isFixed(const std::string& rel) {
    if (rel.empty()) return true;
    if (isHidden(rel) || underFormulaLib(rel)) return true;
    return rel.find('/') == std::string::npos && isNamedKindTop(rel);
}

bool isSealed(const std::string& rel) {
    if (rel.empty()) return false;
    return isHidden(rel) || underFormulaLib(rel);
}

bool readPreview(const std::string& path, std::string& kind, std::string& text) {
    std::string rel;
    if (path.size() > 4096 || path.find('\0') != std::string::npos ||
        !cleanRel(path, rel) || path != rel || rel.find("/.") != std::string::npos) return false;
    const auto top = topOf(rel);
    if (top != "events" && top != "formulas" && top != "nodebeams") return false;
    try {
        const auto file = absPath(rel);
        kind = kindOfFile(rel, file);
        if (kind != "event" && kind != "formula" && kind != "formulalib" && kind != "nodebeam")
            return false;
        // リンクで別のカテゴリや assets/ の外へ抜けるパスも断る。
        std::error_code ec;
        const auto resolved = fs::canonical(file, ec);
        if (ec || relOf(resolved) != rel || !fs::is_regular_file(resolved, ec)) return false;
        std::vector<std::uint8_t> bytes;
        std::string reason;
        if (!readFileBytes(resolved, 8 * 1024 * 1024, bytes, reason)) return false;
        text.assign(bytes.begin(), bytes.end());
        return true;
    } catch (const std::exception&) {
        return false;  // 不正な文字コードなど、パスに変換できない入力
    }
}

std::vector<Entry> listTree(std::size_t limit, bool& truncated) {
    truncated = false;
    std::vector<Entry> out;
    std::error_code ec;
    const fs::path root(kAssetRoot);
    if (!fs::exists(root, ec)) return out;
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const auto& entry = *it;
        const std::string name = entry.path().filename().u8string();
        // 隠しファイル・フォルダ（.trash/ など）は見せない。
        if (!name.empty() && name[0] == '.') {
            if (entry.is_directory(ec)) it.disable_recursion_pending();
            continue;
        }
        const std::string rel = relOf(entry.path());
        if (rel.empty()) continue;
        if (isHidden(rel)) {
            if (entry.is_directory(ec)) it.disable_recursion_pending();
            continue;
        }
        if (out.size() >= limit) {
            truncated = true;
            break;
        }
        Entry e;
        e.path = rel;
        e.fixed = isFixed(rel);
        if (entry.is_directory(ec)) {
            e.kind = "dir";
            e.sealed = isSealed(rel);
        } else if (entry.is_regular_file(ec)) {
            // ビルドが assets/ の直下へ置く描画の材質（.filamat）はエンジンの実行時のファイル。
            if (toLowerAscii(entry.path().extension().u8string()) == ".filamat") continue;
            e.kind = kindOfFile(rel, entry.path());
        } else {
            continue;
        }
        out.push_back(std::move(e));
    }
    std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) { return a.path < b.path; });
    return out;
}

bool makeFolder(const std::string& parentIn, const std::string& name, std::string& created,
                std::string& error) {
    std::string parent;
    if (!cleanRel(parentIn, parent)) {
        error = "フォルダの場所が正しくありません";
        return false;
    }
    if (!isSafeName(name)) {
        error = "フォルダの名前は英数字と _ - で付けてください";
        return false;
    }
    const std::string rel = join(parent, name);
    if (isSealed(parent)) {
        error = "assets/" + parent + " の中には作れません（" +
                (underFormulaLib(parent) ? std::string("計算式の関数ファイルは use \"lib/名前\" で引く場所です")
                                         : std::string("エンジンの実行時のファイルの場所です")) + "）";
        return false;
    }
    if (parent.empty() && isNamedKindTop(name)) {
        error = "その名前（" + name + "）はエンジンのフォルダの名前なので使えません";
        return false;
    }
    std::error_code ec;
    if (!parent.empty() && !fs::is_directory(absPath(parent), ec)) {
        error = "フォルダ assets/" + parent + " がありません";
        return false;
    }
    if (fs::exists(absPath(rel), ec)) {
        error = "assets/" + rel + " は既にあります";
        return false;
    }
    if (!fs::create_directory(absPath(rel), ec) || ec) {
        error = "フォルダを作れませんでした: " + ec.message();
        return false;
    }
    created = rel;
    return true;
}

bool planMove(const std::vector<std::string>& paths, const std::string& destIn,
              std::vector<Rename>& out, std::string& error) {
    out.clear();
    std::string dest;
    if (!cleanRel(destIn, dest)) {
        error = "移動先が正しくありません";
        return false;
    }
    std::error_code ec;
    if (isSealed(dest)) {
        error = "assets/" + dest + " の中へは移せません";
        return false;
    }
    if (!dest.empty() && !fs::is_directory(absPath(dest), ec)) {
        error = "移動先のフォルダ assets/" + dest + " がありません";
        return false;
    }
    for (const auto& raw : paths) {
        std::string src;
        if (!cleanRel(raw, src) || src.empty()) {
            error = "移すパスが正しくありません";
            return false;
        }
        if (isFixed(src)) {
            error = "assets/" + src + " は動かせません（" +
                    (underFormulaLib(src) ? std::string("計算式の関数ファイルは use \"lib/名前\" で引きます")
                                          : std::string("エンジンが決まった場所を読むフォルダです")) + "）";
            return false;
        }
        // 名前で引くフォルダの中の物は、同じ種類のフォルダの中でだけ動かせる（外の物も入れない）。
        if (namedKindOf(src) != namedKindOf(dest)) {
            const std::string k = namedKindOf(src).empty() ? namedKindOf(dest) : namedKindOf(src);
            error = "assets/" + k + " の中の物は assets/" + k +
                    " の中でだけ動かせます（エンジンがそのフォルダの中を名前で探すため）";
            return false;
        }
        const fs::path abs = absPath(src);
        if (!fs::exists(abs, ec)) {
            error = "assets/" + src + " がありません";
            return false;
        }
        const bool folder = fs::is_directory(abs, ec);
        if (folder && (dest == src || dest.rfind(src + "/", 0) == 0)) {
            error = "フォルダを自分の中へは移せません";
            return false;
        }
        if (parentOf(src) == dest) continue;  // 同じ場所（何もしない）
        const std::string to = join(dest, nameOf(src));
        if (fs::exists(absPath(to), ec)) {
            error = "移動先に同じ名前の assets/" + to + " があります";
            return false;
        }
        for (const Rename& r : out) {
            if (r.to == to) {
                error = "同じ名前の物を 2 つ同じ場所へは移せません（" + nameOf(src) + "）";
                return false;
            }
        }
        out.push_back({src, to, folder});
    }
    return true;
}

bool planRename(const std::string& pathIn, const std::string& newName, std::vector<Rename>& out,
                std::string& error) {
    out.clear();
    std::string src;
    if (!cleanRel(pathIn, src) || src.empty()) {
        error = "名前を変えるパスが正しくありません";
        return false;
    }
    if (isFixed(src)) {
        error = "assets/" + src + " の名前は変えられません（エンジンが決まった場所を読みます）";
        return false;
    }
    std::error_code ec;
    const fs::path abs = absPath(src);
    if (!fs::exists(abs, ec)) {
        error = "assets/" + src + " がありません";
        return false;
    }
    const bool folder = fs::is_directory(abs, ec);
    // 名前で引くフォルダの中のファイルの名前 = 資産の名前（シーンが名前で参照している）。
    // フォルダ（整理用のサブフォルダ）の名前は変えてよい。
    if (!folder && !namedKindOf(src).empty()) {
        error = "assets/" + namedKindOf(src) + " の中のファイルの名前は資産の名前なので、ここでは"
                "変えられません（テレインは右クリックの「名前を変更」で）";
        return false;
    }
    // ファイルは語幹だけを付け替え、拡張子は元のまま（打ち込んだ名前の拡張子は無視）。
    std::string stem = newName;
    std::string ext;
    if (!folder) {
        ext = fs::path(utf8Path(src)).extension().u8string();
        const std::string lowerExt = toLowerAscii(ext);
        if (stem.size() > ext.size() &&
            toLowerAscii(stem.substr(stem.size() - ext.size())) == lowerExt) {
            stem = stem.substr(0, stem.size() - ext.size());
        }
    }
    if (!isSafeName(stem)) {
        error = "名前は英数字と _ - で付けてください";
        return false;
    }
    const std::string to = join(parentOf(src), stem + ext);
    if (to == src) return true;  // 変わらない
    if (parentOf(src).empty() && isNamedKindTop(stem)) {
        error = "その名前（" + stem + "）はエンジンのフォルダの名前なので使えません";
        return false;
    }
    // 大文字小文字だけの違いは同じファイルを指す OS がある = 存在の検査を飛ばす。
    if (toLowerAscii(to) != toLowerAscii(src) && fs::exists(absPath(to), ec)) {
        error = "assets/" + to + " は既にあります";
        return false;
    }
    out.push_back({src, to, folder});
    return true;
}

bool applyRenames(const std::vector<Rename>& renames, std::string& error) {
    std::vector<const Rename*> done;
    for (const Rename& r : renames) {
        std::error_code ec;
        fs::rename(absPath(r.from), absPath(r.to), ec);
        if (ec) {
            error = "assets/" + r.from + " を動かせませんでした: " + ec.message();
            // ここまでに動かしたぶんを戻す（半端な状態にしない）。
            for (auto it = done.rbegin(); it != done.rend(); ++it) {
                std::error_code back;
                fs::rename(absPath((*it)->to), absPath((*it)->from), back);
            }
            return false;
        }
        done.push_back(&r);
    }
    return true;
}

std::string rewriteText(const std::string& text, const std::vector<Rename>& renames,
                        std::size_t& changed) {
    changed = 0;
    std::string out;
    out.reserve(text.size());
    std::size_t i = 0;
    while (i < text.size()) {
        const char c = text[i];
        if (c != '"' && c != '\'') {
            out.push_back(c);
            ++i;
            continue;
        }
        // 同じ引用符の次まで（改行をまたがない = 属性値と JSON の文字列）。
        const std::size_t end = text.find_first_of(std::string(1, c) + "\n", i + 1);
        if (end == std::string::npos || text[end] != c) {
            out.push_back(c);
            ++i;
            continue;
        }
        const std::string value = text.substr(i + 1, end - i - 1);
        std::string replaced;
        out.push_back(c);
        if (rewriteValue(value, renames, replaced)) {
            out += replaced;
            ++changed;
        } else {
            out += value;
        }
        out.push_back(c);
        i = end + 1;
    }
    return out;
}

std::vector<std::string> rewriteReferences(const std::vector<Rename>& renames,
                                           std::vector<std::string>& errors) {
    std::vector<std::string> written;
    if (renames.empty()) return written;
    std::error_code ec;
    const fs::path root(kAssetRoot);
    if (!fs::exists(root, ec)) return written;
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const auto& entry = *it;
        const std::string rel = relOf(entry.path());
        if (rel.empty()) continue;
        if (isHidden(rel)) {
            if (entry.is_directory(ec)) it.disable_recursion_pending();
            continue;
        }
        if (!entry.is_regular_file(ec)) continue;
        const std::string ext = toLowerAscii(entry.path().extension().u8string());
        if (ext == ".terrain") {
            terrain::TerrainFileData data;
            std::string reason;
            if (!terrain::readFile(entry.path(), data, reason)) continue;
            bool any = false;
            for (auto& layer : data.layers) {
                any = rewritePath(layer.texture, renames) || any;
                any = rewritePath(layer.normal, renames) || any;
                any = rewritePath(layer.mask, renames) || any;
            }
            for (auto& proto : data.scatter.prototypes) any = rewritePath(proto.file, renames) || any;
            if (!any) continue;
            if (!terrain::writeFile(entry.path(), data.field, data.height, data.guid, reason,
                                    data.layers, data.scatter)) {
                errors.push_back(rel + ": " + reason);
                continue;
            }
            written.push_back(rel);
            continue;
        }
        if (ext != ".xml" && ext != ".json") continue;
        std::vector<std::uint8_t> bytes;
        std::string reason;
        if (!readFileBytes(entry.path(), kMaxRewriteBytes, bytes, reason)) continue;
        const std::string text(bytes.begin(), bytes.end());
        std::size_t changed = 0;
        const std::string next = rewriteText(text, renames, changed);
        if (changed == 0) continue;
        if (!writeFileBytes(entry.path(), std::vector<std::uint8_t>(next.begin(), next.end()),
                            reason)) {
            errors.push_back(rel + ": " + reason);
            continue;
        }
        written.push_back(rel);
    }
    std::sort(written.begin(), written.end());
    return written;
}

}  // namespace assetfolders
}  // namespace wizengine
