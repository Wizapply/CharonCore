#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include <math/mat4.h>
#include <math/vec3.h>

namespace filament {
class Engine;
class Renderer;
class Scene;
class View;
}  // namespace filament

// ガウシアンスプラッティング（3DGS の .ply）の描画。GltfLoader と同じ「原型 + 実体」の
// 形で、Filament の型は Renderer*.cpp と同じくこの .cpp の外へ出さない。
//
// 描き方（カメラのビュー 1 つにつき 3 段。beforeView が前の 2 段を描く）:
//   1. 深度の前パス … 主のシーンを同じカメラで、深度のテクスチャ付きの描画先へ描く
//      （後処理なし・影なし）。スプラットを不透明な物の後ろで隠すための深度。
//   2. スプラット … スプラットだけのシーンを同じカメラで RGBA16F の描画先へ、奥から
//      手前の順に**表示値（ガンマ空間）のまま**乗算済みアルファで重ねる（学習がその
//      空間で重ねているので、参照ビューアと同じ絵になる）。1 の深度を引いて、物の
//      後ろの画素は捨てる（splat.mat）。
//   3. 合成 … 主のシーンに置いたビューいっぱいの四角（半透明の物のいちばん最初に
//      描かれる）が 2 の絵を引き、主のビューのトーンマップを逆に解いた表でシーンの値へ
//      直して重ねる（splat_composite.mat）= 後処理（ブルーム・ビネット・色調整）は
//      メッシュとスプラットに同じように掛かり、粒子や UI の板はその上に描かれる。
//
// 描く順（並べ替え）と視点ごとの色（球面調和）は**ワーカースレッド**が作る
// （splat/SplatSort）。どちらも視点の位置だけで決まるので、カメラが動いたときだけ
// 頼み、できた結果を次のフレームでテクスチャへ送る（描画スレッドは待たない。
// スクリーンショットだけは待つ）。
//
// すべて RENDER スレッドから呼ぶ。
namespace wizengine {

struct RenderSettings;

class SplatRenderer {
public:
    static constexpr std::size_t kInvalid = static_cast<std::size_t>(-1);

    // compositeLayer: 合成の四角を置くレイヤのビット（どのビューも普段は見せない。
    // beforeView がそのビューで見せ、afterView が隠す）。
    // THROWS AssetError（splat.filamat / splat_composite.filamat が無い・壊れている）。
    SplatRenderer(filament::Engine& engine, filament::Scene& mainScene, uint8_t compositeLayer);
    ~SplatRenderer();

    SplatRenderer(const SplatRenderer&) = delete;
    SplatRenderer& operator=(const SplatRenderer&) = delete;

    // このファイルはスプラットとして読むか（拡張子が .ply）。
    static bool handles(const std::string& path);

    // 同じパスは 1 回だけ読む。THROWS AssetError（無い・3DGS の PLY でない・多すぎる）。
    std::size_t loadModel(const std::string& path);
    // 外れ値を除いた範囲の最長辺（モデルの単位）。
    float modelSize(std::size_t modelId) const;
    std::size_t createInstance(std::size_t modelId);
    void releaseInstance(std::size_t index);
    // 姿勢を受けるまでは描かない。拡縮 0 の行列は「隠す」。
    void setInstanceTransform(std::size_t index, const filament::math::mat4f& transform);
    void setInstanceTint(std::size_t index, const filament::math::float3& color, float amount);

    // 主のビューのトーンマップと後処理の有無（合成で逆に解く）。変わったら表を作り直す。
    void setRenderSettings(const RenderSettings& settings);

    // 主のビュー view を描く準備。**そのビューの beginFrame の前に**呼ぶ（カメラは
    // 当て終えてから）: Filament は材質インスタンスのパラメータを beginFrame で GPU へ
    // 送るので、その後に入れた値は次のフレームまで効かない。実体の材質インスタンスは
    // 全ビューで 1 つを使い回し、ビューごとの値（描く順・色・深度のテクスチャ）をここで
    // 差し替える = 主のビューごとに beginFrame〜endFrame が 1 組、という前提。
    // 見えるスプラットがあれば true（そのときだけ beforeView / afterView を呼ぶ）。
    // sortKey は並べ替えの状態の鍵（ふつうはそのビュー。OpenXR の両目は同じ鍵 = 1 回の
    // 並べ替えを分け合う）。wait = 並べ替えができるまで待つ（スクリーンショット）。
    // sortEye = 並べ替えに使う視点（null = そのビューのカメラの位置）。
    bool prepareView(filament::View& view, const void* sortKey, bool wait,
                     const filament::math::double3* sortEye = nullptr);
    // beginFrame の後・主のビューを描く直前に呼ぶ。前の 2 段（深度の前パスとスプラット）を
    // 描き、合成の四角をそのビューに見せる。
    void beforeView(filament::Renderer& renderer, filament::View& view);
    // 主のビューを描いた直後に呼ぶ（合成の四角を隠す）。
    void afterView(filament::View& view);
    // ビューを壊す前に呼ぶ（そのビューの描画先と並べ替えの状態を捨てる）。
    void releaseView(filament::View& view, const void* sortKey);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace wizengine
