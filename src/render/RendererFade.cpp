// Renderer の画面のフェード（シーンの切り替えの暗転。Scene の SceneSwitch.cpp が暗さを決める）。
//
// 各ビューを描いた最後（主のビューと UI のビューの後）に、ビューいっぱいの 1 色の板を重ねる。
//   * 板 1 枚だけの専用のシーン（fadeScene_）を、ビューごとの小さなビュー（slot.fadeView）で
//     描く。ビューの作りは UI のビューと同じ（BlendMode::TRANSLUCENT = 消さずに上へ重ねる、
//     後処理なし = 書いた値がそのまま画素、影なし）。UI のビューより後に描くので UI も覆う
//     （Unity で一番手前の Canvas に黒い Image を置く、のと同じ見え方）。
//   * 板は -1..1 の四角、カメラは -1..1 の直交投影 = どの縦横比のビューでもいっぱいに映る
//     （カメラも全ビューで 1 つ）。
//   * 色は fade.mat のパラメータ（sRGB へ直して濃さを掛けた乗算済みの値）。濃さが変わる
//     たびにパラメータを入れ直すだけで、頂点は送り直さない。
//   * カメラのビュー（renderFrame = 映像・Window の窓）と OpenXR の目（renderXrEye）に重ねる。
//     スクリーンショットのビュー（AI の見直し）には重ねない（シーンを見せるためのもの）。
#include "render/RendererInternal.h"

#include <cmath>

using namespace filament;
using namespace filament::math;
using utils::EntityManager;
using namespace render_detail;

namespace wizengine {

namespace {

// これより薄い濃さは描かない（8 ビットの画素で 1 段に届かない = 見えない）。
constexpr float kFadeMinAlpha = 1.0f / 512.0f;

// 有限でない値は 0、それ以外は 0..1 に丸める。
float clamp01(float v) {
    if (!std::isfinite(v)) return 0.0f;
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

// リニア → sRGB（表示値。0..1 の値を受ける）。
float linearToSrgb(float c) {
    return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}

}  // namespace

void Renderer::loadFadeMaterial() {
    fadeMaterial_ = loadMaterialPackage(*engine_, "fade.filamat", "fade material");
}

void Renderer::setScreenFade(float r, float g, float b, float a) {
    const float c[4] = {clamp01(r), clamp01(g), clamp01(b), clamp01(a)};
    if (c[0] == fadeColor_[0] && c[1] == fadeColor_[1] && c[2] == fadeColor_[2] &&
        c[3] == fadeColor_[3]) {
        return;
    }
    for (int i = 0; i < 4; ++i) fadeColor_[i] = c[i];
    if (c[3] < kFadeMinAlpha) return;  // 重ねない（板もまだ作らない）

    if (!fadeScene_) {
        fadeScene_ = engine_->createScene();
        fadeCameraEntity_ = EntityManager::get().create();
        fadeCamera_ = engine_->createCamera(fadeCameraEntity_);
        // -1..1 の四角がビューいっぱいになる直交投影（縦横比に依らない）。カメラは既定の
        // 姿勢（原点から -Z を向く）、板は z = 0 = 近い面と遠い面（-1..1）の間。
        fadeCamera_->setProjection(Camera::Projection::ORTHO, -1.0, 1.0, -1.0, 1.0, -1.0,
                                   1.0);
        fadeMi_ = fadeMaterial_->createInstance();

        const float3 quad[4] = {
            {-1.0f, -1.0f, 0.0f}, {1.0f, -1.0f, 0.0f}, {1.0f, 1.0f, 0.0f}, {-1.0f, 1.0f, 0.0f}};
        const uint16_t indices[6] = {0, 1, 2, 0, 2, 3};
        fadeVb_ = VertexBuffer::Builder()
                      .vertexCount(4)
                      .bufferCount(1)
                      .attribute(VertexAttribute::POSITION, 0,
                                 VertexBuffer::AttributeType::FLOAT3, 0, sizeof(float3))
                      .build(*engine_);
        fadeVb_->setBufferAt(*engine_, 0, copyToDescriptor(quad, 4));
        fadeIb_ = IndexBuffer::Builder()
                      .indexCount(6)
                      .bufferType(IndexBuffer::IndexType::USHORT)
                      .build(*engine_);
        fadeIb_->setBuffer(*engine_, copyToDescriptor(indices, 6));
        fadeEntity_ = EntityManager::get().create();
        RenderableManager::Builder(1)
            .boundingBox({{-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f}})
            .geometry(0, RenderableManager::PrimitiveType::TRIANGLES, fadeVb_, fadeIb_, 0, 6)
            .material(0, fadeMi_)
            .culling(false)
            .castShadows(false)
            .receiveShadows(false)
            .build(*engine_, fadeEntity_);
        fadeScene_->addEntity(fadeEntity_);
    }
    const float k = c[3];
    fadeMi_->setParameter("color", float4{linearToSrgb(c[0]) * k, linearToSrgb(c[1]) * k,
                                          linearToSrgb(c[2]) * k, k});
}

void Renderer::renderFadeOver(ViewSlot& slot) {
    if (!fadeScene_ || fadeColor_[3] < kFadeMinAlpha) return;
    if (!slot.fadeView) {
        slot.fadeView = engine_->createView();
        slot.fadeView->setScene(fadeScene_);
        slot.fadeView->setCamera(fadeCamera_);
        slot.fadeView->setBlendMode(BlendMode::TRANSLUCENT);
        slot.fadeView->setPostProcessingEnabled(false);
        slot.fadeView->setShadowingEnabled(false);
    }
    // 大きさはビューに合わせて毎回（リサイズの後も追いかける。値を入れるだけで安い）。
    slot.fadeView->setViewport({0, 0, uint32_t(slot.width), uint32_t(slot.height)});
    renderer_->render(slot.fadeView);
}

void Renderer::destroyFadeView(ViewSlot& slot) {
    if (!slot.fadeView) return;
    engine_->destroy(slot.fadeView);
    slot.fadeView = nullptr;
}

void Renderer::destroyFade() {
    // 重ねるのはカメラのビューと OpenXR の目だけ（スクリーンショットのビューには作らない）。
    for (auto& slot : views_) destroyFadeView(slot);
    for (auto& slot : xrEyes_) destroyFadeView(slot);
    if (fadeScene_) {
        fadeScene_->remove(fadeEntity_);
        engine_->destroy(fadeEntity_);
        EntityManager::get().destroy(fadeEntity_);
        engine_->destroy(fadeVb_);
        engine_->destroy(fadeIb_);
        engine_->destroyCameraComponent(fadeCameraEntity_);
        EntityManager::get().destroy(fadeCameraEntity_);
        engine_->destroy(fadeScene_);
        fadeScene_ = nullptr;
        fadeCamera_ = nullptr;
        fadeVb_ = nullptr;
        fadeIb_ = nullptr;
    }
    if (fadeMi_) engine_->destroy(fadeMi_);
    fadeMi_ = nullptr;
    if (fadeMaterial_) engine_->destroy(fadeMaterial_);
    fadeMaterial_ = nullptr;
}

}  // namespace wizengine
