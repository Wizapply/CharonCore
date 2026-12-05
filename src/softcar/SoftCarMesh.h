#pragma once

#include <cstdint>
#include <vector>

#include "softcar/SoftCarStructure.h"
#include "softcar/SoftCarTypes.h"

// ソフトボディ車の見た目のメッシュ（BeamNG の flexbody に相当）。
//
// 物理の網（SoftCarStructure）は粗い（車体は 8 ノードの輪を前後に並べただけ）ので、
// そのまま三角形にすると箱に見える。そこで**網とは別に細かい見た目のメッシュ**を
// 寸法から作り、各頂点を網のノードに「結び付けて」おく:
//
//   車体の頂点 … 近くの車体ノード 3 つ（n0, n1, n2）の作る斜交座標で
//                p = n0 + a (n1 − n0) + b (n2 − n0) + c ê3,  ê3 = 正規化 ((n1 − n0) × (n2 − n0)) × 基準長
//                と表す（a, b, c は静止位置で解いて覚える）。網がへこめば、頂点も同じだけ動く。
//   タイヤの頂点 … 車輪のトレッドのノードの輪を角度で補間した点と、ハブの軸の間を
//                半径の倍率で結ぶ（トレッドが潰れればタイヤもホイールも一緒に潰れる）。
//
// 車体の形は寸法（SoftCarDesc）から決まる曲線: 鼻先・ボンネット・フロントガラスの傾斜・
// 屋根・リアガラス・トランク・尻、平面の角の丸み、ドアのふくらみと肩、窓の傾き
// （タンブルホーム）、ホイールアーチ（車輪の上の裾を円弧で持ち上げる）、バンパーと
// ライト。群（MeshGroup）ごとに色と材質を変えて描く。
//
// 純粋な計算（Chrono も Filament も知らない）。描画は SoftCarComponent。
namespace wizengine {
namespace softcar {

enum class MeshGroup : std::uint8_t {
    Paint,      // 塗装（BodyDesc::color と材質）
    Glass,      // 窓
    Trim,       // 樹脂の部品（バンパー・床下・グリル）
    HeadLight,  // 前照灯（白く光る）
    TailLight,  // 尾灯（赤く光る）
    Tire,       // タイヤ（tireColor）
    Rim,        // ホイール（金属）
    Count
};

// 頂点 1 つの結び付け。
struct MeshBinding {
    // 0 = 車体（n0..n2 は車体ノード、a b c は斜交座標）、
    // 1 = 車輪（wheel = n0、トレッドの番号 k = n1、t = a（k → k+1 の割合）、
    //          s = b（0 = 内側の列 … 1 = 外側の列。外へはみ出してもよい）、
    //          r = c（半径の倍率。1 = トレッド、0 = 軸））。
    std::uint8_t kind = 0;
    int n0 = 0, n1 = 0, n2 = 0;
    float a = 0.0f, b = 0.0f, c = 0.0f;
};

struct MeshPart {
    MeshGroup group = MeshGroup::Paint;
    std::vector<MeshBinding> verts;
    std::vector<std::uint32_t> indices;  // 3 個で 1 三角形、外から見て反時計回り
};

struct CarMesh {
    std::vector<MeshPart> parts;  // 群ごとに 1 つ（空の群は無い）
    std::size_t triangleCount() const {
        std::size_t n = 0;
        for (const MeshPart& p : parts) n += p.indices.size() / 3;
        return n;
    }
};

// 網（同じ desc から組んだもの）に結び付けた見た目のメッシュを作る。
CarMesh buildCarMesh(const SoftCarDesc& desc, const Structure& structure);

// ノードの位置（3 個で 1 ノード、ワールド）から 1 群の頂点と法線（滑らか = 隣の三角形の
// 面積の重み付き平均）を組む。
void evaluateMeshPart(const MeshPart& part, const Structure& structure, const float* nodes,
                      std::vector<float>& positions, std::vector<float>& normals);

}  // namespace softcar
}  // namespace wizengine
