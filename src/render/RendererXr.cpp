// Renderer の OpenXR の目（XR モード。main の xr ループが使う）。
//
// 目ごとに専用のビュー・カメラ・スワップチェーンを 1 組持つ。
//   * スワップチェーンは openxr::Session が platform に渡す印（eyeSwapChainToken）から
//     作る = Filament の Vulkan バックエンドは OpenXR のスワップチェーンの画像へ直接描く
//     （読み戻し・エンコードは無い）。
//   * views_ に入れない: main はビュー番号 = カメラのページで扱っているので番号を
//     ずらさない。描画設定は同じ（applyViewSettings）で、HMD で使えない / 使いたくない
//     後処理（TAA・スクリーン空間反射・被写界深度・ビネット・ガードバンド）は切る。
//     TAA と SSR は前のフレームを使うので頭を振ると尾を引き、被写界深度とビネットは
//     目の焦点・視野と合わず酔いの元になる。
//   * 投影は OpenXR の視野（左右上下の角度。非対称）から組む。
#include "render/RendererInternal.h"
#include "render/SplatRenderer.h"

#include <cmath>

using namespace filament;
using namespace filament::math;
using utils::EntityManager;
using namespace render_detail;

namespace wizengine {

namespace {
// 目の near / far。HMD は手元を見るので near は小さく（深度は逆 Z の float なので
// 精度は落ちない）。
constexpr double kXrNear = 0.03;
}  // namespace

void Renderer::applyXrEyeSettings(ViewSlot& slot) {
    applyViewSettings(slot);
    View* v = slot.view;
    TemporalAntiAliasingOptions taa;
    taa.enabled = false;
    v->setTemporalAntiAliasingOptions(taa);
    ScreenSpaceReflectionsOptions ssr;
    ssr.enabled = false;
    v->setScreenSpaceReflectionsOptions(ssr);
    DepthOfFieldOptions dof;
    dof.enabled = false;
    v->setDepthOfFieldOptions(dof);
    VignetteOptions vignette;
    vignette.enabled = false;
    v->setVignetteOptions(vignette);
    GuardBandOptions guard;
    guard.enabled = false;
    v->setGuardBandOptions(guard);
}

std::size_t Renderer::addXrEye(void* nativeSwapChain, int width, int height) {
    ViewSlot slot;
    slot.width = width;
    slot.height = height;
    // 画面の大きさ・形式は platform（OpenXR の係）が知っている。
    slot.swapChain = engine_->createSwapChain(nativeSwapChain, 0);

    slot.cameraEntity = EntityManager::get().create();
    slot.camera = engine_->createCamera(slot.cameraEntity);
    slot.nearPlane = kXrNear;

    slot.view = engine_->createView();
    slot.view->setScene(scene_);
    slot.view->setCamera(slot.camera);
    slot.view->setViewport({0, 0, uint32_t(width), uint32_t(height)});
    // シーンのレイヤだけ（ギズモ = エディタ専用レイヤと隠した UI は見せない）。
    slot.view->setVisibleLayers(kLayerEditorOnly | kLayerUiHidden, 0);
    applyXrEyeSettings(slot);
    xrEyes_.push_back(std::move(slot));
    return xrEyes_.size() - 1;
}

bool Renderer::renderXrEye(std::size_t eye, const double worldFromEye[16],
                           double angleLeft, double angleRight, double angleUp,
                           double angleDown, bool honorSkip) {
    if (eye >= xrEyes_.size()) return false;
    ViewSlot& slot = xrEyes_[eye];

    // 目の姿勢（列優先 = mat4 のコンストラクタと同じ並び）。
    mat4 model;
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) model[c][r] = worldFromEye[c * 4 + r];
    }
    slot.camera->setModelMatrix(model);

    // 非対称の視野から投影（OpenGL の約束の行列。Filament が逆 Z へ直す）。
    const double tl = std::tan(angleLeft), tr = std::tan(angleRight);
    const double tu = std::tan(angleUp), td = std::tan(angleDown);
    const double w = tr - tl, h = tu - td;
    const double n = slot.nearPlane, f = kFarPlane;
    mat4 p(0.0);
    p[0][0] = 2.0 / w;
    p[1][1] = 2.0 / h;
    p[2][0] = (tr + tl) / w;
    p[2][1] = (tu + td) / h;
    p[2][2] = -(f + n) / (f - n);
    p[2][3] = -1.0;
    p[3][2] = -2.0 * f * n / (f - n);
    slot.camera->setCustomProjection(p, n, f);

    // UI の板（camera / world の Canvas）は主のシーンの物で、姿勢と可視はビューごとに当てる
    // （RendererUiViews.cpp の applyUiVisibility）。目は HMD で見ているカメラのビューの値を
    // 使う（setXrUiView）= ミラーの窓を描かないフレームでも、目に出す板と姿勢が決まる。
    if (xrUiView_ >= 0) applyUiVisibility(std::size_t(xrUiView_));

    // スプラット: 並べ替えと色は両目で 1 回ぶんを分け合う（鍵 = 目の一覧、視点 = 左目の
    // 位置。目ごとに別の視点で頼むと、並べ替えが左右の間を行き来し続ける）。深度の
    // 前パスと重ね描きは目ごと。材質のパラメータは beginFrame（飛ばせの合図のときは
    // 最初の render）で GPU へ送られるので、その前に入れる。
    if (eye == 0) xrSplatEye_ = slot.camera->getPosition();
    const bool splats =
        splat_ && splat_->prepareView(*slot.view, &xrEyes_, false, &xrSplatEye_);

    // beginFrame の false（「GPU が遅れているのでこのフレームは飛ばせ」の合図）は無視して
    // 必ず描く。間合いは xrWaitFrame が取っている。飛ばす判断に使う柵（2 つ前の endFrame）は
    // Renderer 全体で 1 組なので、ミラーの窓（読み戻し付き）を描いた直後の目は「遅れている」と
    // 見なされやすく、従うとそのフレームは HMD に絵を出せない（レイヤ 0 枚 = 黒）= 激しく
    // ちらついた（実機）。Filament は false を無視して描いてよいと約束している（スワップ
    // チェーンの acquire = xrAcquireSwapchainImage は beginFrame の中で済んでいて、飛ばすと
    // 返さないまま残る）。
    // 画面モード（honorSkip）は普通の窓と同じく合図に従う。
    if (!renderer_->beginFrame(slot.swapChain) && honorSkip) return false;
    if (splats) splat_->beforeView(*renderer_, *slot.view);
    renderer_->render(slot.view);
    if (splats) splat_->afterView(*slot.view);
    // シーンの切り替えの暗転（HMD でも暗くしてから切り替える。濃さ 0 なら何もしない）。
    renderFadeOver(slot);
    // 画面モードのテスト UI（仮想スティック）。暗転の中でも見えるように一番上。
    renderScreenDiscsOver(slot);
    renderer_->endFrame();
    return true;
}

void Renderer::finishXrFrame() {
    if (!engine_ || xrEyes_.empty()) return;
    // ドライバのスレッドが acquire（xrWaitSwapchainImage）→ 描画 → present
    // （xrReleaseSwapchainImage）を済ませるまで待つ。これで xrEndFrame に出せる。
    engine_->flushAndWait();
}

void Renderer::releaseXrEyes() {
    if (!engine_ || xrEyes_.empty()) return;
    for (auto& slot : xrEyes_) {
        if (splat_) splat_->releaseView(*slot.view, &xrEyes_);
        engine_->destroyCameraComponent(slot.cameraEntity);
        engine_->destroy(slot.cameraEntity);
        EntityManager::get().destroy(slot.cameraEntity);
        destroyFadeView(slot);  // 暗転を重ねたビュー（作っていれば）
        destroyDiscView(slot);  // 画面に重ねる円のビュー（作っていれば）
        engine_->destroy(slot.view);
        if (slot.swapChain) engine_->destroy(slot.swapChain);
    }
    xrEyes_.clear();
    engine_->flushAndWait();  // スワップチェーンの破棄（platform の destroy）まで済ませる
}

}  // namespace wizengine
