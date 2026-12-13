// Renderer の画面に重ねる円（XR ビューアの画面モードのテスト UI = 仮想スティック）。
//
// OpenXR の目のビュー（renderXrEye）を描いた最後に、窓の画素の座標で円・輪を重ねる。
//   * 円だけの専用のシーン（discScene_）を、目ごとの小さなビュー（slot.discView）で描く。
//     ビューの作りは暗転（RendererFade.cpp）と同じ（BlendMode::TRANSLUCENT = 消さずに上へ
//     重ねる、後処理なし = 書いた値がそのまま画素、影なし）。
//   * カメラは窓の px の直交投影（左上が原点・下へ +）。ビューの大きさが替わっても追える
//     ように、重ねるたびに入れ直す（値を入れるだけで安い）。
//   * 円 1 つ = レンダラブル 1 つ（輪の三角形の帯。内の半径 0 なら塗りつぶし）と fade.mat の
//     材質インスタンス 1 つ（1 色、sRGB へ直して不透明度を掛けた乗算済みの値）。前と同じ円は
//     頂点も色も送り直さない。使わない席はシーンから外す。
#include "render/RendererInternal.h"

#include <cmath>

using namespace filament;
using namespace filament::math;
using utils::EntityManager;
using namespace render_detail;

namespace wizengine {

namespace {

constexpr int kDiscSegments = 48;  // 円周の分割（半径 100 px 程度までなら角が見えない）

float clamp01(float v) {
    if (!std::isfinite(v)) return 0.0f;
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

float linearToSrgb(float c) {
    return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}

bool sameDisc(const Renderer::ScreenDisc& a, const Renderer::ScreenDisc& b) {
    return a.x == b.x && a.y == b.y && a.radius == b.radius && a.inner == b.inner &&
           a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

}  // namespace

void Renderer::setScreenDiscs(const std::vector<ScreenDisc>& discs) {
    const std::size_t n = std::min(discs.size(), kMaxScreenDiscs);
    if (n == 0 && !discScene_) return;  // まだ何も作っていない = 何もしない
    if (!fadeMaterial_) return;

    if (!discScene_) {
        discScene_ = engine_->createScene();
        discCameraEntity_ = EntityManager::get().create();
        discCamera_ = engine_->createCamera(discCameraEntity_);
        // 輪の三角形の並び（外の点 0..S-1、内の点 S..2S-1）。全部の円で共有。
        std::vector<uint16_t> idx;
        idx.reserve(kDiscSegments * 6);
        for (int i = 0; i < kDiscSegments; ++i) {
            const uint16_t o0 = uint16_t(i);
            const uint16_t o1 = uint16_t((i + 1) % kDiscSegments);
            const uint16_t i0 = uint16_t(kDiscSegments + i);
            const uint16_t i1 = uint16_t(kDiscSegments + (i + 1) % kDiscSegments);
            idx.insert(idx.end(), {o0, o1, i0, i0, o1, i1});
        }
        discIb_ = IndexBuffer::Builder()
                      .indexCount(uint32_t(idx.size()))
                      .bufferType(IndexBuffer::IndexType::USHORT)
                      .build(*engine_);
        discIb_->setBuffer(*engine_, copyToDescriptor(idx.data(), idx.size()));
    }

    // 席を足す（減らさない。使わない席はシーンから外すだけ）。
    while (discSlots_.size() < n) {
        DiscSlot d;
        d.vb = VertexBuffer::Builder()
                   .vertexCount(kDiscSegments * 2)
                   .bufferCount(1)
                   .attribute(VertexAttribute::POSITION, 0, VertexBuffer::AttributeType::FLOAT3,
                              0, sizeof(float3))
                   .build(*engine_);
        d.mi = fadeMaterial_->createInstance();
        d.entity = EntityManager::get().create();
        // 後の円ほど手前（深さは全部 0 なので距離では並ばない。並びは描く順の番号で決める）。
        const uint16_t order = uint16_t(discSlots_.size());
        RenderableManager::Builder(1)
            .boundingBox({{-1.0e5f, -1.0e5f, -1.0f}, {1.0e5f, 1.0e5f, 1.0f}})
            .geometry(0, RenderableManager::PrimitiveType::TRIANGLES, d.vb, discIb_, 0,
                      kDiscSegments * 6)
            .material(0, d.mi)
            .blendOrder(0, order)
            .globalBlendOrderEnabled(0, true)
            .culling(false)
            .castShadows(false)
            .receiveShadows(false)
            .build(*engine_, d.entity);
        discSlots_.push_back(d);
    }

    for (std::size_t i = 0; i < discSlots_.size(); ++i) {
        DiscSlot& d = discSlots_[i];
        if (i >= n) {
            if (d.shown) {
                discScene_->remove(d.entity);
                d.shown = false;
            }
            continue;
        }
        const ScreenDisc& c = discs[i];
        if (!d.valid || !sameDisc(d.last, c)) {
            const float ro = std::isfinite(c.radius) ? std::max(0.0f, c.radius) : 0.0f;
            const float ri = std::isfinite(c.inner) ? std::clamp(c.inner, 0.0f, ro) : 0.0f;
            const float cx = std::isfinite(c.x) ? c.x : 0.0f;
            const float cy = std::isfinite(c.y) ? c.y : 0.0f;
            std::vector<float3> v(kDiscSegments * 2);
            for (int k = 0; k < kDiscSegments; ++k) {
                const float t = float(k) * 6.2831853f / float(kDiscSegments);
                const float cs = std::cos(t), sn = std::sin(t);
                v[k] = float3{cx + ro * cs, cy + ro * sn, 0.0f};
                v[kDiscSegments + k] = float3{cx + ri * cs, cy + ri * sn, 0.0f};
            }
            d.vb->setBufferAt(*engine_, 0, copyToDescriptor(v.data(), v.size()));
            const float k = clamp01(c.a);
            d.mi->setParameter("color",
                               float4{linearToSrgb(clamp01(c.r)) * k, linearToSrgb(clamp01(c.g)) * k,
                                      linearToSrgb(clamp01(c.b)) * k, k});
            d.last = c;
            d.valid = true;
        }
        if (!d.shown) {
            discScene_->addEntity(d.entity);
            d.shown = true;
        }
    }
    discCount_ = n;
}

void Renderer::renderScreenDiscsOver(ViewSlot& slot) {
    if (!discScene_ || discCount_ == 0 || slot.width <= 0 || slot.height <= 0) return;
    if (!slot.discView) {
        slot.discView = engine_->createView();
        slot.discView->setScene(discScene_);
        slot.discView->setCamera(discCamera_);
        slot.discView->setBlendMode(BlendMode::TRANSLUCENT);
        slot.discView->setPostProcessingEnabled(false);
        slot.discView->setShadowingEnabled(false);
    }
    // 窓の px（左上が原点・下へ +）がそのまま映る直交投影。
    discCamera_->setProjection(Camera::Projection::ORTHO, 0.0, double(slot.width),
                               double(slot.height), 0.0, -1.0, 1.0);
    slot.discView->setViewport({0, 0, uint32_t(slot.width), uint32_t(slot.height)});
    renderer_->render(slot.discView);
}

void Renderer::destroyDiscView(ViewSlot& slot) {
    if (!slot.discView) return;
    engine_->destroy(slot.discView);
    slot.discView = nullptr;
}

void Renderer::destroyScreenDiscs() {
    for (auto& slot : xrEyes_) destroyDiscView(slot);
    for (auto& d : discSlots_) {
        if (discScene_ && d.shown) discScene_->remove(d.entity);
        engine_->destroy(d.entity);
        EntityManager::get().destroy(d.entity);
        if (d.vb) engine_->destroy(d.vb);
        if (d.mi) engine_->destroy(d.mi);
    }
    discSlots_.clear();
    discCount_ = 0;
    if (discIb_) engine_->destroy(discIb_);
    discIb_ = nullptr;
    if (discScene_) {
        engine_->destroyCameraComponent(discCameraEntity_);
        EntityManager::get().destroy(discCameraEntity_);
        engine_->destroy(discScene_);
        discScene_ = nullptr;
        discCamera_ = nullptr;
    }
}

}  // namespace wizengine
