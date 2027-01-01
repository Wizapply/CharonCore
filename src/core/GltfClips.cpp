#include "core/GltfClips.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>

#include <nlohmann/json.hpp>

#include "core/CgltfPrefix.h"
#include <cgltf.h>

#include "core/FileBytes.h"

namespace wizengine {

namespace {

// ASCII の大文字小文字だけを無視して比べる（日本語などはそのまま）。
bool equalIgnoringAsciiCase(const std::string& a, const std::string& b) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; };
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(),
                      [&](char x, char y) { return lower(x) == lower(y); });
}

// .gltf の外の .bin を読む口（cgltf の既定は fopen なので、日本語を含むパスを開けない）。
// 中身は cgltf_free が free で返す。
cgltf_result readFile(const cgltf_memory_options*, const cgltf_file_options*, const char* path,
                      cgltf_size* size, void** data) {
    std::vector<std::uint8_t> bytes;
    std::string reason;
    if (!readFileBytes(utf8Path(path), kNoByteLimit, bytes, reason)) {
        return cgltf_result_file_not_found;
    }
    if (size && *size > bytes.size()) return cgltf_result_data_too_short;
    void* copy = std::malloc(std::max<std::size_t>(bytes.size(), 1));
    if (!copy) return cgltf_result_out_of_memory;
    if (!bytes.empty()) std::memcpy(copy, bytes.data(), bytes.size());
    if (size) *size = bytes.size();
    *data = copy;
    return cgltf_result_success;
}

// サンプラーのキーの時刻を昇順で。order は元の並びでの位置。gltfio が無効にする物（読めない・
// 有限でない・同じ時刻が 2 つ）は空。
std::vector<float> keyTimes(const cgltf_accessor* input, std::vector<std::size_t>& order) {
    order.clear();
    std::vector<float> raw(input ? input->count : 0);
    if (raw.empty() ||
        cgltf_accessor_unpack_floats(input, raw.data(), raw.size()) != raw.size()) {
        return {};
    }
    for (const float t : raw) {
        if (!std::isfinite(t)) return {};
    }
    order.resize(raw.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(),
                     [&](std::size_t a, std::size_t b) { return raw[a] < raw[b]; });
    std::vector<float> times(raw.size());
    for (std::size_t i = 0; i < times.size(); ++i) {
        times[i] = raw[order[i]];
        if (i > 0 && times[i] == times[i - 1]) {
            order.clear();
            return {};
        }
    }
    return times;
}

void readWeights(const cgltf_animation_channel& ch, std::uint32_t node,
                 const std::vector<float>& times, const std::vector<std::size_t>& order,
                 GltfClip& clip) {
    const cgltf_accessor* output = ch.sampler->output;
    if (!output || output->type != cgltf_type_scalar || output->count % times.size() != 0) return;
    GltfWeightTrack w;
    w.node = node;
    w.step = ch.sampler->interpolation == cgltf_interpolation_type_step;
    w.cubic = ch.sampler->interpolation == cgltf_interpolation_type_cubic_spline;
    const std::size_t perKey = output->count / times.size();
    if (perKey == 0 || (w.cubic && perKey % 3 != 0)) return;
    w.targets = w.cubic ? perKey / 3 : perKey;
    std::vector<float> raw(output->count);
    if (cgltf_accessor_unpack_floats(output, raw.data(), raw.size()) != raw.size()) return;
    w.times = times;
    w.values.reserve(raw.size());
    for (const std::size_t k : order) {
        const auto first = raw.begin() + std::ptrdiff_t(k * perKey);
        w.values.insert(w.values.end(), first, first + std::ptrdiff_t(perKey));
    }
    clip.morphs.push_back(std::move(w));
}

// values = バッファの中身を読んでよい（読み込めて、範囲の確かめも通った）。
GltfClip readClip(const cgltf_animation& a, const cgltf_data& data, bool values) {
    GltfClip c;
    c.name = decodedGltfName(a.name);
    std::vector<std::vector<float>> times(a.samplers_count);
    std::vector<std::vector<std::size_t>> orders(a.samplers_count);
    std::vector<std::uint8_t> live(a.samplers_count, 0);  // gltfio が流すサンプラーか
    for (cgltf_size i = 0; i < a.samplers_count; ++i) {
        const cgltf_accessor* input = a.samplers[i].input;
        // gltfio はキーが 1 つのトラックを動かさず、長さにも数えない。
        if (!input || input->count < 2) continue;
        if (values) times[i] = keyTimes(input, orders[i]);
        if (!times[i].empty()) {
            live[i] = 1;
            c.duration = std::max(c.duration, double(times[i].back()));
        } else if ((!values || input->buffer_view == nullptr ||
                    input->buffer_view->has_meshopt_compression) &&
                   input->has_max) {
            // 値を読めない（外のファイルが無い・圧縮されている）ときは、glTF がアニメーションの
            // 時刻に必ず書く最大値を使う。
            live[i] = 1;
            c.duration = std::max(c.duration, double(input->max[0]));
        }
    }
    if (!std::isfinite(c.duration)) c.duration = 0.0;
    for (cgltf_size k = 0; k < a.channels_count; ++k) {
        const cgltf_animation_channel& ch = a.channels[k];
        if (!ch.target_node || !ch.sampler) continue;
        const auto si = std::size_t(ch.sampler - a.samplers);
        if (!live[si]) continue;
        const auto node = std::uint32_t(ch.target_node - data.nodes);
        int part = -1;
        switch (ch.target_path) {
            case cgltf_animation_path_type_translation: part = 0; break;
            case cgltf_animation_path_type_rotation: part = 1; break;
            case cgltf_animation_path_type_scale: part = 2; break;
            case cgltf_animation_path_type_weights:
                c.weights = true;
                if (!times[si].empty()) readWeights(ch, node, times[si], orders[si], c);
                break;
            default: break;
        }
        if (part < 0) continue;
        c.tracks.push_back(node * 3 + std::uint32_t(part));
        if (ch.sampler->interpolation == cgltf_interpolation_type_step) {
            c.steps.push_back(c.tracks.back());
        }
    }
    for (auto* list : {&c.tracks, &c.steps}) {
        std::sort(list->begin(), list->end());
        list->erase(std::unique(list->begin(), list->end()), list->end());
    }
    return c;
}

void readNodes(const cgltf_data& data, GltfClipFile& out) {
    out.nodes.resize(data.nodes_count);
    for (cgltf_size i = 0; i < data.nodes_count; ++i) {
        const cgltf_node& n = data.nodes[i];
        GltfNode& o = out.nodes[i];
        o.name = decodedGltfName(n.name);
        cgltf_node_transform_local(&n, o.local.data());
        if (n.mesh && n.mesh->primitives_count > 0) {
            // モーフの数は最初のプリミティブで決まり、ノードの値はメッシュの値に勝つ（glTF の決まり）。
            o.weights.assign(n.mesh->primitives[0].targets_count, 0.0f);
            const auto copy = [&](const float* from, cgltf_size count) {
                std::copy_n(from, std::min<std::size_t>(count, o.weights.size()),
                            o.weights.begin());
            };
            if (n.mesh->weights) copy(n.mesh->weights, n.mesh->weights_count);
            if (n.weights) copy(n.weights, n.weights_count);
        }
    }
    // 根 = シーンに並ぶノードと、どのシーンにも無くても親の無いノード（gltfio と同じ）。
    std::vector<std::uint8_t> root(data.nodes_count, 0);
    for (cgltf_size s = 0; s < data.scenes_count; ++s) {
        for (cgltf_size i = 0; i < data.scenes[s].nodes_count; ++i) {
            root[std::size_t(data.scenes[s].nodes[i] - data.nodes)] = 1;
        }
    }
    for (cgltf_size i = 0; i < data.nodes_count; ++i) {
        if (!root[i] && data.nodes[i].parent) continue;
        std::vector<std::uint32_t> order;
        std::vector<const cgltf_node*> stack{&data.nodes[i]};
        // 壊れたファイルの親子の輪で回り続けない（正しい木なら全ノードの数を超えない）。
        while (!stack.empty() && order.size() < data.nodes_count) {
            const cgltf_node* n = stack.back();
            stack.pop_back();
            order.push_back(std::uint32_t(n - data.nodes));
            for (cgltf_size k = n->children_count; k-- > 0;) stack.push_back(n->children[k]);
        }
        out.trees.push_back(std::move(order));
    }
}

// gltfio/math.h の cubicSpline と同じ式（接線にキーの間隔ではなく t を掛けるところまで同じ。
// 違う式にすると、つなぎの終わりで表情が跳ぶ）。
float cubicSpline(float v0, float m0, float v1, float m1, float t) {
    const float tt = t * t, ttt = tt * t;
    const float s2 = -2 * ttt + 3 * tt, s3 = ttt - tt;
    const float s0 = 1 - s2, s1 = s3 - tt + t;
    return s0 * v0 + s1 * m0 * t + s2 * v1 + s3 * m1 * t;
}

}  // namespace

std::string decodedGltfName(const char* raw) {
    const std::string s = raw ? raw : "";
    // \u の番号で書く書き出しツールの日本語の名前も、文書に書いた名前と比べられるようにする。
    if (s.find('\\') == std::string::npos) return s;
    const nlohmann::json j = nlohmann::json::parse('"' + s + '"', nullptr, false);
    return j.is_string() ? j.get<std::string>() : s;
}

bool readGltfClips(const std::string& path, GltfClipFile& out, std::string& reason) {
    out = GltfClipFile{};
    std::vector<std::uint8_t> bytes;
    if (!readFileBytes(utf8Path(path), kNoByteLimit, bytes, reason)) return false;
    cgltf_options options = {};
    options.file.read = &readFile;
    cgltf_data* raw = nullptr;
    if (cgltf_parse(&options, bytes.data(), bytes.size(), &raw) != cgltf_result_success) {
        reason = path + " is not a readable glTF/GLB file";
        return false;
    }
    const std::unique_ptr<cgltf_data, void (*)(cgltf_data*)> data(raw, &cgltf_free);
    if (data->animations_count == 0) return true;
    // 確かめ（cgltf_validate）を通らないファイルの値は読まない（範囲の外を読むため）。
    const bool values =
        cgltf_load_buffers(&options, data.get(), path.c_str()) == cgltf_result_success &&
        cgltf_validate(data.get()) == cgltf_result_success;
    for (cgltf_size i = 0; i < data->animations_count; ++i) {
        out.clips.push_back(readClip(data->animations[i], *data, values));
    }
    readNodes(*data, out);
    return true;
}

int findGltfClip(const std::vector<GltfClip>& clips, const std::string& name) {
    if (name.empty()) return -1;
    int found = -1;
    for (std::size_t i = 0; i < clips.size(); ++i) {
        if (clips[i].name == name) {
            found = int(i);
            break;
        }
        if (found < 0 && equalIgnoringAsciiCase(clips[i].name, name)) found = int(i);
    }
    // 長さ 0 は流せない（gltfio が長さで剰余を取り、時刻が NaN になる）。
    return found >= 0 && clips[std::size_t(found)].duration > 0.0 ? found : -1;
}

void sampleGltfWeights(const GltfWeightTrack& w, double seconds, std::vector<float>& out) {
    out.assign(w.targets, 0.0f);
    if (w.times.empty()) return;
    const float time = float(seconds);
    const auto it = std::lower_bound(w.times.begin(), w.times.end(), time);
    std::size_t next = 0, prev = 0;
    float t = 0.0f;
    if (it == w.times.end()) {
        next = prev = w.times.size() - 1;
    } else if (it != w.times.begin()) {
        next = std::size_t(it - w.times.begin());
        prev = next - 1;
        if (!w.step) t = (time - w.times[prev]) / (w.times[next] - w.times[prev]);
    }
    const std::size_t perKey = w.cubic ? w.targets * 3 : w.targets;
    const float* a = w.values.data() + prev * perKey;
    const float* b = w.values.data() + next * perKey;
    for (std::size_t i = 0; i < w.targets; ++i) {
        out[i] = w.cubic ? cubicSpline(a[w.targets + i], a[2 * w.targets + i], b[w.targets + i],
                                       b[i], t)
                         : (1.0f - t) * a[i] + t * b[i];
    }
}

}  // namespace wizengine
