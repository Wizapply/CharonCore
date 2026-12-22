#include "scene/TableImport.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <system_error>

#include "control/ControlSignals.h"
#include "control/TableData.h"
#include "core/Ascii.h"
#include "core/AssetError.h"
#include "core/Clock.h"
#include "core/FileBytes.h"
#include "core/Log.h"
#include "core/SafeName.h"
#include "document/EditorTypes.h"
#include "scene/EditorState.h"

namespace fs = std::filesystem;
namespace ed = wizengine::editor;
namespace ctl = wizengine::control;

namespace wizengine {
namespace tableimport {
namespace {

using Bytes = std::vector<std::uint8_t>;

// 取込先のフォルダ（assets/ 相対）。
constexpr const char* kFolder = "data";

std::mutex g_listMutex;
std::vector<std::string> g_list;
double g_listAt = -1.0e9;

// どの表を替えるか。空の名前は、表が 1 つだけのシーンならそれ。
bool resolveTable(EditorState& state, const std::string& name, ed::TableDesc& out,
                  std::string& error) {
    const std::vector<ed::TableDesc> tables = state.tables();
    if (tables.empty()) {
        error = "このシーンには表（CSV）を読む設定（<control> の <table>）がありません";
        return false;
    }
    if (name.empty() && tables.size() == 1) {
        out = tables[0];
        return true;
    }
    for (const auto& t : tables) {
        if (t.name == name) {
            out = t;
            return true;
        }
    }
    error = name.empty() ? "どの表に読み込むかを選んでください" : "表「" + name + "」がありません";
    return false;
}

// 付いている制御器の計算式が読む、その表の列（time / duration / changes は列ではない）。
std::vector<std::string> usedColumns(EditorState& state, const std::string& table) {
    std::vector<std::string> out;
    const auto controllers = state.controllers();
    for (const auto& f : state.formulaAssets()) {
        const bool attached =
            std::any_of(controllers.begin(), controllers.end(),
                        [&](const ed::ControllerDesc& c) { return c.formula == f.name; });
        if (!attached) continue;
        for (const auto& n : f.nodes) {
            if (n.kind != "in" || n.name.rfind("table:", 0) != 0) continue;
            ctl::SignalRef ref;
            std::string err;
            if (!ctl::parseSensor(n.name, ref, err) || ref.source != ctl::Source::Table) continue;
            if (ref.target != table || ref.sub == "time" || ref.sub == "duration" ||
                ref.sub == "changes") {
                continue;
            }
            if (std::find(out.begin(), out.end(), ref.sub) == out.end()) out.push_back(ref.sub);
        }
    }
    return out;
}

std::string joined(const std::vector<std::string>& list) {
    std::string s;
    for (const auto& v : list) s += (s.empty() ? "" : " ") + v;
    return s;
}

// 中身を確かめる。使えるなら読んだ内容の要約を summary に。
bool check(EditorState& state, const ed::TableDesc& t, const Bytes& bytes, std::string& summary,
           std::string& error) {
    const auto headEnd = bytes.begin() + std::ptrdiff_t(std::min<std::size_t>(bytes.size(), 4096));
    if (std::find(bytes.begin(), headEnd, std::uint8_t(0)) != headEnd) {
        error = "テキストの CSV ではありません（Excel なら「CSV UTF-8」で保存してください）";
        return false;
    }
    ctl::TableOptions opt;
    opt.rate = t.rate;
    opt.timeColumn = t.time;
    opt.loop = t.loop;
    opt.zeroOutside = t.outside == "zero";
    opt.columns = ed::tableColumnNames(t.columns);
    ctl::TableData data;
    std::string why;
    std::vector<std::string> warnings;
    if (!data.parse(reinterpret_cast<const char*>(bytes.data()), bytes.size(), opt, why, warnings)) {
        error = why == "no numeric rows" ? "数値の行が見つかりません" : "CSV として読めません（" + why + "）";
        return false;
    }
    std::vector<std::string> missing;
    for (const auto& c : usedColumns(state, t.name)) {
        if (data.findColumn(c) < 0) missing.push_back(c);
    }
    if (!missing.empty()) {
        error = "必要な列がありません: " + joined(missing) + "（このファイルの列: " +
                joined(data.columns()) + "）";
        return false;
    }
    char head[96];
    std::snprintf(head, sizeof head, "%.1f 秒・%.4g Hz・列 ", data.duration(), data.rate());
    summary = head + joined(data.columns());
    return true;
}

// 確かめて、表のファイルを替える。
Result apply(EditorState& state, const ed::TableDesc& t, const std::string& file,
             const std::string& summary) {
    Result r;
    r.table = t.name;
    r.file = file;
    if (!state.setTableFile(t.name, file)) {
        r.message = "表「" + t.name + "」を替えられません: assets/" + file;
        return r;
    }
    r.ok = true;
    r.message = "表「" + t.name + "」を assets/" + file + " に替えました（" + summary + "）";
    LOGI("control", "table '%s' -> %s", t.name.c_str(), file.c_str());
    return r;
}

Result fail(const std::string& table, const std::string& message) {
    Result r;
    r.table = table;
    r.message = message;
    return r;
}

// assets/data/ に置く（同じ中身が既にあればそれを使う）。file に assets/ 相対のパス。
bool store(const std::string& table, const std::string& filename, const Bytes& bytes,
           std::string& file, std::string& error) {
    const std::size_t slash = filename.find_last_of("/\\");
    const std::string base = slash == std::string::npos ? filename : filename.substr(slash + 1);
    const std::size_t dot = base.rfind('.');
    const std::string ext = dot == std::string::npos ? std::string() : toLowerAscii(base.substr(dot));
    // 英数字の残らない名前（日本語だけなど）は表の名前から。
    std::string stem = sanitizeSafeName(base.substr(0, dot));
    if (stem.find_first_not_of("_-") == std::string::npos) stem = table;
    auto pathOf = [&](const std::string& s) { return std::string(kFolder) + "/" + s + ext; };
    bool reuse = false;
    // 「空いている」= ファイルが無いか、中身が同じ。
    const std::string name = firstFreeName(stem, kSafeNameMaxLength, [&](const std::string& s) {
        const fs::path p = utf8Path(assetPath(pathOf(s)));
        std::error_code ec;
        if (!fs::exists(p, ec)) {
            reuse = false;
            return false;
        }
        if (fs::file_size(p, ec) != bytes.size() || ec) return true;
        Bytes have;
        std::string why;
        if (!readFileBytes(p, bytes.size(), have, why) || have != bytes) return true;
        reuse = true;
        return false;
    });
    if (name.empty()) {
        error = "assets/data/ に空いている名前が見つかりません: " + stem + ext;
        return false;
    }
    file = pathOf(name);
    if (reuse) return true;
    std::string why;
    if (!writeFileBytes(utf8Path(assetPath(file)), bytes, why)) {
        LOGW("control", "table import: %s", why.c_str());
        error = "書き込めません: assets/" + file;
        return false;
    }
    LOGI("control", "table file imported: %s (%zu bytes)", file.c_str(), bytes.size());
    std::lock_guard<std::mutex> lk(g_listMutex);
    g_listAt = -1.0e9;  // 一覧にすぐ出す
    return true;
}

Result importChecked(EditorState& state, const ed::TableDesc& t, const std::string& filename,
                     const Bytes& bytes) {
    if (!ed::tableFileExtension(filename)) {
        return fail(t.name, "読めるのは .csv / .tsv / .txt だけです");
    }
    std::string summary, error, file;
    if (!check(state, t, bytes, summary, error)) return fail(t.name, error);
    if (!store(t.name, filename, bytes, file, error)) return fail(t.name, error);
    return apply(state, t, file, summary);
}

}  // namespace

Result useAssetFile(EditorState& state, const std::string& table, const std::string& file) {
    ed::TableDesc t;
    std::string error, summary, why;
    if (!resolveTable(state, table, t, error)) return fail(table, error);
    if (!ed::tableFileAllowed(file)) return fail(t.name, "使えないパスです: " + file);
    Bytes bytes;
    if (!readFileBytes(utf8Path(assetPath(file)), ctl::TableData::kMaxBytes, bytes, why)) {
        LOGW("control", "table '%s': %s", t.name.c_str(), why.c_str());
        return fail(t.name, "読めません: assets/" + file);
    }
    if (!check(state, t, bytes, summary, error)) return fail(t.name, file + ": " + error);
    return apply(state, t, file, summary);
}

Result importBytes(EditorState& state, const std::string& table, const std::string& filename,
                   const std::string& body) {
    ed::TableDesc t;
    std::string error;
    if (!resolveTable(state, table, t, error)) return fail(table, error);
    if (body.size() > ctl::TableData::kMaxBytes) {
        return fail(t.name, "大きすぎます（上限 " +
                                std::to_string(ctl::TableData::kMaxBytes >> 20) + " MB）");
    }
    return importChecked(state, t, filename, Bytes(body.begin(), body.end()));
}

Result importFile(EditorState& state, const std::string& table, const std::string& path) {
    ed::TableDesc t;
    std::string error, why;
    if (!resolveTable(state, table, t, error)) return fail(table, error);
    const fs::path p = utf8Path(path);
    // assets/ の下のファイルを選んだときは写さずにそのまま指す。
    std::error_code ec;
    const fs::path root = fs::weakly_canonical(utf8Path(kAssetRoot), ec);
    if (!ec) {
        const fs::path rel = fs::relative(fs::weakly_canonical(p, ec), root, ec);
        // パスの字が ASCII だけのときに限る（文書のパスは UTF-8、u8string は版で型が違う）。
        bool ascii = !ec && !rel.empty();
        for (const auto c : rel.native()) ascii = ascii && c > 0 && c < 0x80;
        if (ascii) {
            const std::string file = rel.generic_string();
            if (ed::tableFileAllowed(file)) return useAssetFile(state, t.name, file);
        }
    }
    Bytes bytes;
    if (!readFileBytes(p, ctl::TableData::kMaxBytes, bytes, why)) {
        LOGW("control", "table '%s': %s", t.name.c_str(), why.c_str());
        return fail(t.name, "ファイルを読めません（上限 " +
                                std::to_string(ctl::TableData::kMaxBytes >> 20) + " MB）");
    }
    const std::size_t slash = path.find_last_of("/\\");
    return importChecked(state, t, slash == std::string::npos ? path : path.substr(slash + 1), bytes);
}

std::vector<std::string> listFiles() {
    std::lock_guard<std::mutex> lk(g_listMutex);
    const double now = steadyNowSeconds();
    if (now - g_listAt <= 5.0) return g_list;
    g_listAt = now;
    g_list.clear();
    std::error_code ec;
    const fs::path root(kAssetRoot);
    // 表を置く見込みの無いフォルダは見ない。
    static const char* kSkip[] = {"web", "scenes", "materials", "terrains", "events", "formulas",
                                  "prefabs", "models", "confidential", "generated"};
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        std::error_code one;
        if (it->is_directory(one)) {
            const std::string name = it->path().filename().u8string();
            bool skip = !name.empty() && name[0] == '.';
            if (it.depth() == 0) {
                for (const char* s : kSkip) skip = skip || name == s;
            }
            if (skip) it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file(one)) continue;
        const std::string rel = it->path().lexically_relative(root).generic_u8string();
        if (!ed::tableFileAllowed(rel)) continue;
        const std::string ext = toLowerAscii(rel.substr(rel.rfind('.')));
        if (ext == ".txt" && rel.rfind(std::string(kFolder) + "/", 0) != 0) continue;
        g_list.push_back(rel);
        if (g_list.size() >= 1000) break;
    }
    std::sort(g_list.begin(), g_list.end());
    return g_list;
}

}  // namespace tableimport
}  // namespace wizengine
