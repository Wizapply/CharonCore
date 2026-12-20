#include "scene/AssetUpload.h"

#include "core/AssetFind.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <system_error>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/Ascii.h"
#include "core/AssetError.h"
#include "core/FileBytes.h"
#include "core/Log.h"
#include "core/SafeName.h"
#include "splat/SplatCloud.h"

namespace wizengine {
namespace assetupload {
namespace {

bool startsWith(const std::string& body, const char* magic) {
    const std::size_t n = std::strlen(magic);
    return body.size() >= n && body.compare(0, n, magic) == 0;
}

// XML の最初の要素の名前（BOM・<?xml ?>・コメント・<!DOCTYPE> を飛ばす）。読めなければ空。
std::string xmlRootName(const std::string& body) {
    std::size_t i = 0;
    if (startsWith(body, "\xEF\xBB\xBF")) i = 3;
    const std::size_t limit = std::min<std::size_t>(body.size(), 64 * 1024);
    while (i < limit) {
        const std::size_t lt = body.find('<', i);
        if (lt == std::string::npos || lt + 1 >= body.size()) return {};
        const char c = body[lt + 1];
        if (c == '?') {
            const std::size_t e = body.find("?>", lt);
            if (e == std::string::npos) return {};
            i = e + 2;
        } else if (body.compare(lt, 4, "<!--") == 0) {
            const std::size_t e = body.find("-->", lt);
            if (e == std::string::npos) return {};
            i = e + 3;
        } else if (c == '!') {
            const std::size_t e = body.find('>', lt);
            if (e == std::string::npos) return {};
            i = e + 1;
        } else {
            std::size_t j = lt + 1;
            std::string name;
            while (j < body.size() && (std::isalnum(static_cast<unsigned char>(body[j])) ||
                                       body[j] == '_' || body[j] == '-' || body[j] == ':')) {
                name.push_back(body[j]);
                ++j;
            }
            return name;
        }
    }
    return {};
}

// .gltf が外のファイル（.bin・画像）を参照していないか。参照していれば 1 ファイルだけ
// 上げても読めないので断る（.glb に書き出してもらう）。
bool gltfSelfContained(const std::string& body, std::string& error) {
    const nlohmann::json j = nlohmann::json::parse(body, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        error = ".gltf を JSON として読めません";
        return false;
    }
    for (const char* key : {"buffers", "images"}) {
        if (!j.contains(key) || !j[key].is_array()) continue;
        for (const auto& item : j[key]) {
            if (!item.is_object() || !item.contains("uri") || !item["uri"].is_string()) continue;
            const std::string uri = item["uri"].get<std::string>();
            if (uri.rfind("data:", 0) != 0) {
                error = ".gltf が外のファイル（" + uri +
                        "）を参照しています。1 ファイルにまとめた .glb で取り込んでください";
                return false;
            }
        }
    }
    return true;
}

}  // namespace

bool classify(const std::string& filename, const std::string& body, Plan& out,
              std::string& error) {
    // パスの区切りより後ろだけ（ブラウザはファイル名だけを送るが、届く値は信じない）。
    std::string base = filename;
    const std::size_t slash = base.find_last_of("/\\");
    if (slash != std::string::npos) base = base.substr(slash + 1);
    const std::size_t dot = base.find_last_of('.');
    if (dot == std::string::npos || dot == 0) {
        error = "拡張子の無いファイルは取り込めません: " + base;
        return false;
    }
    const std::string ext = toLowerAscii(base.substr(dot));
    const std::string stem = sanitizeSafeName(base.substr(0, dot));
    if (body.empty()) {
        error = "空のファイルです: " + base;
        return false;
    }

    Plan p;
    p.ext = ext;
    p.stem = stem;
    auto set = [&](const char* kind, const char* dir) {
        p.kind = kind;
        p.dir = dir;
        p.fallback = kind;
    };
    if (ext == ".glb") {
        if (!startsWith(body, "glTF")) {
            error = base + " は glb の形式ではありません";
            return false;
        }
        set("model", "models");
    } else if (ext == ".gltf") {
        if (!gltfSelfContained(body, error)) return false;
        set("model", "models");
    } else if (ext == ".ply") {
        // ガウシアンスプラッティング（3DGS）の PLY だけ。ただの点群・メッシュの PLY は
        // 読めないので、置く前に見出しで断る。
        std::string reason;
        if (!splat::looksLikeSplatPly(reinterpret_cast<const std::uint8_t*>(body.data()),
                                      body.size(), reason)) {
            LOGW("upload", "'%s': %s", base.c_str(), reason.c_str());
            error = base + " はガウシアンスプラッティング（3DGS）の PLY ではありません"
                           "（ただの点群・メッシュの PLY は取り込めません）";
            return false;
        }
        set("model", "models");
    } else if (ext == ".png") {
        if (!startsWith(body, "\x89PNG")) {
            error = base + " は PNG の形式ではありません";
            return false;
        }
        set("texture", "textures");
    } else if (ext == ".jpg" || ext == ".jpeg") {
        if (!startsWith(body, "\xFF\xD8")) {
            error = base + " は JPEG の形式ではありません";
            return false;
        }
        set("texture", "textures");
    } else if (ext == ".hdr") {
        if (!startsWith(body, "#?") && !startsWith(body, "\xEF\xBB\xBF#?")) {
            error = base + " は Radiance HDR の形式ではありません（.exr は使えません）";
            return false;
        }
        set("hdr", "env");
    } else if (ext == ".wav" || ext == ".ogg" || ext == ".mp3" || ext == ".flac" ||
               ext == ".m4a" || ext == ".aac" || ext == ".opus" || ext == ".webm") {
        if (ext == ".wav" && !startsWith(body, "RIFF")) {
            error = base + " は WAV の形式ではありません";
            return false;
        }
        set("audio", "audio");
    } else if (ext == ".ttf" || ext == ".otf") {
        set("font", "fonts");
    } else if (ext == ".urdf" || ext == ".osim" || ext == ".adm") {
        set("robot", "robots");
    } else if (ext == ".csv" || ext == ".tsv") {
        // 時系列の表（<control><table file="data/...">）。テキストかだけ見る。
        if (body.substr(0, 4096).find('\0') != std::string::npos) {
            error = base + " はテキストの表（CSV）ではありません";
            return false;
        }
        set("table", "data");
    } else if (ext == ".xml") {
        const std::string root = xmlRootName(body);
        if (root == "wizengine") set("scene", "scenes");
        else if (root == "event") set("event", "events");
        else if (root == "formula") set("formula", "formulas");
        else if (root == "prefab") set("prefab", "prefabs");
        else if (root == "ui") set("ui", "ui");
        else if (root == "robot") {
            set("robot", "robots");
            p.ext = ".urdf";  // 取込（Chrono::Parsers）は拡張子で形式を見分ける
        } else {
            error = base + ": この XML（<" + (root.empty() ? std::string("?") : root) +
                    ">）は取り込めません（シーン・イベント・計算式・プレハブ・UI・URDF の XML だけ）";
            return false;
        }
    } else {
        error = "この種類のファイルは取り込めません: " + base +
                "（.glb .gltf .ply .png .jpg .hdr .wav .ogg .mp3 .ttf .otf .urdf .osim .adm .csv .xml）";
        return false;
    }
    out = std::move(p);
    return true;
}

Result store(const std::string& filename, const std::string& body, bool overwrite) {
    Result r;
    Plan p;
    if (!classify(filename, body, p, r.error)) return r;
    r.kind = p.kind;
    if (body.size() > kMaxUploadBytes) {
        r.error = "大きすぎます（上限 " + std::to_string(kMaxUploadBytes >> 20) + " MB）";
        return r;
    }

    // 名前で引く種類（シーン・イベント・計算式・プレハブ・UI など）は、サブフォルダに置いた
    // 同じ名前の物があればそれを指す（上書きの確かめ・上書きの置き場。core/AssetFind）。
    const bool byName = p.dir == "scenes" || p.dir == "events" || p.dir == "formulas" ||
                        p.dir == "prefabs" || p.dir == "nodebeams" || p.dir == "ui" ||
                        p.dir == "transmissions";
    auto fileFor = [&](const std::string& stem) {
        const std::string found = byName ? findAssetByStem(p.dir, stem, p.ext) : std::string();
        return found.empty() ? p.dir + "/" + stem + p.ext : found;
    };
    auto taken = [&](const std::string& stem) {
        std::error_code ec;
        return std::filesystem::exists(utf8Path(assetPath(fileFor(stem))), ec);
    };
    std::string stem = p.stem;
    if (stem.empty()) {
        // 英数字が 1 文字も無い名前（日本語だけ等）: 種類の名前から空きを採る。
        stem = firstFreeName(p.fallback, kSafeNameMaxLength, taken);
        if (stem.empty()) {
            r.error = "空いている名前が見つかりません";
            return r;
        }
    } else if (taken(stem) && !overwrite) {
        r.exists = true;
        r.name = stem;
        r.file = fileFor(stem);
        r.error = "同じ名前のファイルがあります: assets/" + r.file;
        return r;
    }
    r.name = stem;
    r.file = fileFor(stem);

    std::vector<std::uint8_t> bytes(body.begin(), body.end());
    std::string reason;
    if (!writeFileBytes(utf8Path(assetPath(r.file)), bytes, reason)) {
        LOGW("editor", "upload '%s': %s", r.file.c_str(), reason.c_str());
        r.error = "書き込めません: assets/" + r.file;
        return r;
    }
    LOGI("editor", "uploaded %s (%zu bytes)", r.file.c_str(), body.size());
    r.ok = true;
    return r;
}

}  // namespace assetupload
}  // namespace wizengine
