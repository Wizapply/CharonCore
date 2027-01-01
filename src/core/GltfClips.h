#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// glTF のアニメーション（クリップ）のうち、描画を通さずに要る情報を読む（純粋 = Filament も
// Chrono も知らない。cgltf の実装は physics/MeshCollision.cpp の 1 か所）。使い手は 2 つ:
//   * PHYSICS（SceneAnimation.cpp）… クリップの長さ。playAnim の終わりを描画に頼らず決める
//   * RENDER（render/GltfLoader）… 動かすトラックとモーフの重み。gltfio は取り出す口を持たない
// 長さ・無効にする条件・補間は gltfio 1.81 の Animator.cpp に合わせる（食い違うと、物理が決めた
// 終わりと見えている終わりがずれる）。
namespace wizengine {

// モーフの重みのトラック 1 本。
struct GltfWeightTrack {
    std::uint32_t node = 0;  // glTF のノード番号
    std::size_t targets = 0;
    bool step = false;
    bool cubic = false;  // values は 1 つの時刻につき「入りの接線・値・出の接線」× targets
    std::vector<float> times;  // 昇順
    std::vector<float> values;
};

struct GltfClip {
    std::string name;       // UTF-8
    double duration = 0.0;  // 秒。0 は流せない
    // 動かす「ノード番号 × 3 + 位置 0 / 回転 1 / 大きさ 2」（昇順・重複なし）。steps はそのうち
    // 補間が STEP の物（値が跳ぶので、速さを測っても意味が無い）。
    std::vector<std::uint32_t> tracks;
    std::vector<std::uint32_t> steps;
    bool weights = false;  // モーフの重みを動かす
    std::vector<GltfWeightTrack> morphs;  // その中身（値を読めなければ空）
};

struct GltfNode {
    std::string name;  // ノードに書いた名前（無ければ空）
    std::array<float, 16> local{};  // 列優先
    std::vector<float> weights;  // モーフの重みの初めの値（モーフの無いノードは空）
};

struct GltfClipFile {
    std::vector<GltfClip> clips;
    std::vector<GltfNode> nodes;
    // 根のノードごとの「親 → 子」の深さ優先の並び（gltfio がノードの実体を作る順）。
    std::vector<std::vector<std::uint32_t>> trees;
};

// path（UTF-8、assetPath で解決済み）を読む。読めなければ false と英語の理由。
// アニメーションの無いモデルは成功で、clips が空（ほかの欄も空のまま）。
bool readGltfClips(const std::string& path, GltfClipFile& out, std::string& reason);

// 名前で引く。同じつづりを優先し、無ければ ASCII の大文字小文字だけの違いを一致とみなす。
// 無い・長さ 0 なら -1。
int findGltfClip(const std::vector<GltfClip>& clips, const std::string& name);

// glTF の名前（cgltf / gltfio は JSON の文字列を復号しないまま渡す）→ UTF-8。
std::string decodedGltfName(const char* raw);

// 時刻 seconds（0〜長さ）の重み。out は track.targets 個。
void sampleGltfWeights(const GltfWeightTrack& track, double seconds, std::vector<float>& out);

}  // namespace wizengine
