#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "nodebeam/NodeBeamTypes.h"

// flexbody: glTF のモデルの頂点を、ノード＆ビームの網に結び付けて一緒に変形させる
// （BeamNG の flexbody と同じ考え方）。網は粗い（数百ノード）ので、見た目は網とは別の
// 細かいメッシュにして、各頂点を網に「結び付けて」おく:
//
//   ノードに結ぶ（既定）… 近くのノード 3 つ（n0, n1, n2）の斜交座標で
//        p = n0 + a (n1 − n0) + b (n2 − n0) + c ê3,  ê3 = 正規化 ((n1 − n0) × (n2 − n0)) × 基準長
//        と表す（a, b, c は静止位置で解いて覚える）。網がへこめば頂点も同じだけ動く。
//        候補のノードは flexbody の groups の群（空 = 車輪以外の全ノード）。
//   車輪に結ぶ（wheels="true"）… 一番近い車輪の、ハブの軸の点 C（軸の上の位置 s）と、
//        トレッドの隣り合う 2 列の弦の上の点 P（角度方向の割合 t）の間を、半径の倍率 r で
//        結ぶ。半径はトレッドの節点の半径を補間するので、多角形にならず丸いまま回る。
//
// 純粋な計算（Chrono も Filament も知らない）。glTF を読むのは loadFlexMesh（cgltf）。
// 描画は components/NodeBeamComponent。
namespace wizengine {
namespace nodebeam {

struct FlexMaterial {
    std::string name;
    float color[3] = {0.8f, 0.8f, 0.8f};  // リニア
    float roughness = 0.75f;
    float metallic = 0.0f;
    float emissive = 0.0f;  // baseColor の何倍を自己発光として足すか
};

// glTF の 1 プリミティブ（座標はノードの変換を掛けたもの = 資産のローカル）。
struct FlexPrimitive {
    FlexMaterial material;
    std::vector<Vec3> positions;
    std::vector<std::uint32_t> indices;  // 3 個で 1 三角形
};
struct FlexMeshData {
    std::vector<FlexPrimitive> primitives;
};

// assets/ 相対の .glb / .gltf を読む（三角形のプリミティブだけ）。読めなければ false と理由。
bool loadFlexMesh(const std::string& file, FlexMeshData& out, std::string& reason);

// 頂点 1 つの結び付け。
//   kind 0 = ノード（n0..n2、斜交座標 a b c）
//   kind 1 = 車輪（車輪 n0、トレッドの列 k = n1、t = a（k → k+1 の割合）、
//            s = b（ハブの軸の上 0 = hubIn … 1 = hubOut。外へはみ出してもよい）、
//            r = c（半径の倍率。1 = トレッド、0 = 軸））
struct FlexBinding {
    std::uint8_t kind = 0;
    int n0 = 0, n1 = 0, n2 = 0;
    float a = 0.0f, b = 0.0f, c = 0.0f;
};

struct FlexPart {
    FlexMaterial material;
    bool tint = false;  // 置いた物の色・材質で塗る
    std::vector<FlexBinding> verts;
    std::vector<std::uint32_t> indices;
};

// 1 つの flexbody を網に結び付ける（プリミティブごとに 1 つの部品）。網に結び付ける
// 相手が無ければ空。
std::vector<FlexPart> bindFlexbody(const NodeBeamDesc& desc, const Flexbody& f,
                                   const FlexMeshData& mesh);

// ノードの位置（3 個で 1 ノード、ワールド）から部品の頂点と法線（滑らか = 隣の三角形の
// 面積の重み付き平均）を組む。
void evaluateFlexPart(const FlexPart& part, const NodeBeamDesc& desc, const float* nodes,
                      std::vector<float>& positions, std::vector<float>& normals);

}  // namespace nodebeam
}  // namespace wizengine
