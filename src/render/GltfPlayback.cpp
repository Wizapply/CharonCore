#include "render/GltfPlayback.h"

#ifdef WIZ_HAVE_GLTFIO

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <utility>

#include <filament/Engine.h>
#include <filament/RenderableManager.h>
#include <filament/TransformManager.h>
#include <gltfio/Animator.h>
#include <gltfio/FilamentInstance.h>
#include <gltfio/math.h>
#include <utils/NameComponentManager.h>

#include "core/GltfClips.h"

namespace wizengine {

using filament::math::float3;
using filament::math::mat3f;
using filament::math::mat4f;
using filament::math::quatf;

namespace {

// maskOf のビット（GltfClip::tracks の「位置 0 / 回転 1 / 大きさ 2」の順）。kStepShift だけ
// 上げたビットは、補間が STEP の成分。
constexpr std::uint8_t kT = 1, kR = 2, kS = 4, kAll = kT | kR | kS;
constexpr int kStepShift = 3;

// 速さを測る時間の幅（秒）。
constexpr double kStep = 1.0 / 240.0;
// 切り替えるときの勢い（それまでの速さ）を使い切る時間の上限。長くつなぐときも、行き過ぎが
// つなぎの長さに比例して大きくならないようにする。
constexpr double kMomentumSeconds = 0.25;
// 前の動きの勢いで行き過ぎる量の上限。位置は姿勢の差に対する割合（差が無ければ勢いも使わない
// = 着地したところで止まる）、回転は角度（rad）。速い動きほど短い時間で使い切る。
constexpr double kMaxMoveSwing = 0.5;
constexpr double kMaxTurnSwing = 0.2;
// swing の最大値。
constexpr double kSwingPeak = 0.2;
// 1 回流すクリップが終わってからこの秒数の間は、終わり際の速さを持っているとみなす（物理が
// 終わりに気付くのは次のステップなので、その間に切り替えると勢いが途切れる）。
constexpr double kEndGrace = 1.0 / 30.0;

// 差の減り方（u = 0〜1）。どちらも両端の加速度が 0 の 5 次式。
double decay(double u) {  // 1 → 0、両端の速さ 0
    return u >= 1.0 ? 0.0 : 1.0 - u * u * u * (10.0 + u * (-15.0 + 6.0 * u));
}
double swing(double u) {  // 0 → 0、始まりの速さ 1・終わりの速さ 0（最大は約 0.2）
    return u >= 1.0 ? 0.0 : u * (1.0 + u * u * (-6.0 + u * (8.0 - 3.0 * u)));
}

// 単位四元数 ⇄ 回転ベクトル（rad）。
float3 rotationVector(const quatf& q) {
    const float s = length(q.xyz);
    if (s < 1e-7f) return q.xyz * 2.0f;
    return q.xyz * (2.0f * std::atan2(s, q.w) / s);
}
quatf fromRotationVector(const float3& v) {
    const float angle = length(v);
    const float k = angle < 1e-7f ? 0.5f : std::sin(angle * 0.5f) / angle;
    return quatf{std::cos(angle * 0.5f), v.x * k, v.y * k, v.z * k};
}

bool finite(const float3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

}  // namespace

GltfPlayback::GltfPlayback(filament::Engine& engine, filament::gltfio::FilamentInstance& instance,
                           std::shared_ptr<const GltfClipFile> file,
                           const utils::NameComponentManager* names)
    : engine_(engine), instance_(instance), file_(std::move(file)) {
    auto& tcm = engine_.getTransformManager();
    auto& rcm = engine_.getRenderableManager();
    const utils::Entity* entities = instance_.getEntities();
    nodes_.resize(instance_.getEntityCount());
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
        Node& n = nodes_[i];
        n.entity = entities[i];
        const auto ti = tcm.getInstance(n.entity);
        if (ti) n.rest = tcm.getTransform(ti);
        n.restTrs = partialTrs(i, kAll);
    }
    mapped_ = mapNodes(names);
    mask_.assign(nodes_.size(), 0);

    const auto addMorph = [&](std::size_t slot, std::uint32_t node, const std::vector<float>& rest) {
        const auto ri = rcm.getInstance(nodes_[slot].entity);
        const std::size_t count = ri ? rcm.getMorphTargetCount(ri) : 0;
        if (count == 0) return;
        morphs_.push_back({nodes_[slot].entity, node, rest});
        morphs_.back().rest.resize(count, 0.0f);
    };
    if (mapped_) {
        for (std::size_t n = 0; n < slotOf_.size(); ++n) {
            addMorph(slotOf_[n], std::uint32_t(n), file_->nodes[n].weights);
        }
    } else {
        for (std::size_t i = 0; i < nodes_.size(); ++i) {
            addMorph(i, std::numeric_limits<std::uint32_t>::max(), {});
        }
    }
}

// glTF のノード番号と実体の対応。gltfio は根ごとに、木を深さ優先でたどった順に実体を作る
// （AssetLoader の traverseEntities）。根どうしの順はポインタの並びで決まり分からないので、
// 大きさ・名前・静止の変換が合う木を探す。
bool GltfPlayback::mapNodes(const utils::NameComponentManager* names) {
    if (!file_ || file_->nodes.empty()) return false;
    auto& tcm = engine_.getTransformManager();
    std::vector<std::size_t> starts;
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
        const auto ti = tcm.getInstance(nodes_[i].entity);
        if (!ti) return false;
        if (tcm.getParent(ti) == instance_.getRoot()) starts.push_back(i);
    }
    if (starts.size() != file_->trees.size() || starts.empty() || starts.front() != 0) return false;
    starts.push_back(nodes_.size());

    constexpr auto kNone = std::numeric_limits<std::uint32_t>::max();
    slotOf_.assign(file_->nodes.size(), kNone);
    std::vector<std::uint8_t> used(starts.size(), 0);
    for (const auto& tree : file_->trees) {
        std::size_t best = starts.size();
        double bestError = std::numeric_limits<double>::max();
        for (std::size_t b = 0; b + 1 < starts.size(); ++b) {
            if (used[b] || starts[b + 1] - starts[b] != tree.size()) continue;
            double error = 0.0;
            bool same = true;
            for (std::size_t k = 0; k < tree.size() && same; ++k) {
                const Node& have = nodes_[starts[b] + k];
                const GltfNode& want = file_->nodes[tree[k]];
                if (names && !want.name.empty()) {
                    const auto ni = names->getInstance(have.entity);
                    same = ni && decodedGltfName(names->getName(ni)) == want.name;
                }
                for (std::size_t c = 0; c < 16; ++c) {
                    error += std::abs(double(have.rest[c / 4][c % 4]) - double(want.local[c]));
                }
            }
            if (same && error < bestError) {
                best = b;
                bestError = error;
            }
        }
        if (best == starts.size()) return false;
        used[best] = 1;
        for (std::size_t k = 0; k < tree.size(); ++k) {
            slotOf_[tree[k]] = std::uint32_t(starts[best] + k);
        }
    }
    return std::find(slotOf_.begin(), slotOf_.end(), kNone) == slotOf_.end();
}

std::vector<std::uint8_t> GltfPlayback::maskOf(int clip) const {
    std::vector<std::uint8_t> mask(nodes_.size(), 0);
    if (!mapped_ || clip < 0) return mask;
    const GltfClip& c = file_->clips[std::size_t(clip)];
    for (const std::uint32_t t : c.tracks) mask[slotOf_[t / 3]] |= std::uint8_t(1u << (t % 3));
    for (const std::uint32_t t : c.steps) {
        mask[slotOf_[t / 3]] |= std::uint8_t(1u << (t % 3 + kStepShift));
    }
    return mask;
}

bool GltfPlayback::covers(int clip) const {
    if (mapped_ || clip < 0) return true;
    const auto& t = file_->clips[std::size_t(clip)].tracks;
    return std::includes(t.begin(), t.end(), playedTracks_.begin(), playedTracks_.end());
}

double GltfPlayback::duration(const ClipMotion& m) const {
    return m.clip < 0 ? 0.0 : file_->clips[std::size_t(m.clip)].duration;
}

double GltfPlayback::phase(const ClipMotion& m, double at) const {
    const double length = duration(m);
    const double t = at - m.start;
    if (!m.loop) return std::clamp(t, 0.0, length);
    if (!(length > 0.0)) return 0.0;
    // 剰余は double のまま取る（長く動かすと float の時刻は粗くなる）。
    const double u = std::fmod(t, length);
    return u < 0.0 ? u + length : u;
}

// 今のノードの変換を分ける。mask に無い成分は静止の値（作るときは mask = 全部）。
GltfPlayback::Trs GltfPlayback::partialTrs(std::size_t i, std::uint8_t mask) const {
    const Node& n = nodes_[i];
    auto& tcm = engine_.getTransformManager();
    const auto ti = tcm.getInstance(n.entity);
    Trs out = n.restTrs;
    if (!ti) return out;
    const mat4f m = tcm.getTransform(ti);
    if (mask & kT) out.t = m[3].xyz;
    if (!(mask & (kR | kS))) return out;
    mat3f axes{m[0].xyz, m[1].xyz, m[2].xyz};
    float3 scale{length(axes[0]), length(axes[1]), length(axes[2])};
    // gltfio の decomposeMatrix と同じく、鏡映は 3 軸とも負の大きさとして扱う。ただし体積が小さい
    // だけの変換（大きさ 0.004 など）の回転は捨てない。
    if (dot(cross(axes[0], axes[1]), axes[2]) < 0.0f) scale = -scale;
    if (mask & kS) out.s = scale;
    if ((mask & kR) && std::min({std::abs(scale.x), std::abs(scale.y), std::abs(scale.z)}) > 1e-9f) {
        for (int c = 0; c < 3; ++c) axes[c] /= scale[c];
        out.r = normalize(axes.toQuaternion());
    }
    return out;
}

void GltfPlayback::evaluate(const ClipMotion& m, const std::vector<std::uint8_t>& mask, double u,
                            Pose& out) {
    if (m.clip >= 0) {
        instance_.getAnimator()->applyAnimation(std::size_t(m.clip), float(u));
    }
    out.nodes.resize(nodes_.size());
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
        if (!nodes_[i].touched) continue;
        const std::uint8_t part = mask[i] & kAll;
        out.nodes[i] = part ? partialTrs(i, part) : nodes_[i].restTrs;
    }
    out.weights.resize(morphs_.size());
    for (std::size_t i = 0; i < morphs_.size(); ++i) {
        out.weights[i] = morphs_[i].rest;
        if (m.clip < 0) continue;
        for (const GltfWeightTrack& w : file_->clips[std::size_t(m.clip)].morphs) {
            if (w.node != morphs_[i].node) continue;
            sampleGltfWeights(w, u, out.weights[i]);
            out.weights[i].resize(morphs_[i].rest.size(), 0.0f);
        }
    }
}

float3 GltfPlayback::trackAt(const Track& k, double tau) const {
    const double in = std::min(fade_, kMomentumSeconds);
    float3 v = k.x * float(decay(tau / fade_)) + k.in * float(in * swing(tau / in));
    if (k.outSeconds > 0.0) v += k.out * float(k.outSeconds * swing(tau / k.outSeconds));
    return v;
}

void GltfPlayback::limitMomentum(Track& k, double maxSwing) const {
    if (!finite(k.x) || !finite(k.out) || !finite(k.in)) k = Track{};
    const double speed = length(k.out);
    k.outSeconds = std::min(fade_, kMomentumSeconds);
    if (speed * k.outSeconds * kSwingPeak > maxSwing) k.outSeconds = maxSwing / (speed * kSwingPeak);
}

void GltfPlayback::addOffset(double tau, Pose& pose) const {
    tau = std::max(tau, 0.0);
    const float x = float(decay(tau / fade_));
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
        if (!nodes_[i].touched) continue;
        const Offset& o = offsets_[i];
        Trs& p = pose.nodes[i];
        p.t += trackAt(o.move, tau);
        p.r = normalize(fromRotationVector(trackAt(o.turn, tau)) * p.r);
        p.s += o.scale * x;
    }
    for (std::size_t i = 0; i < morphs_.size(); ++i) {
        for (std::size_t k = 0; k < pose.weights[i].size(); ++k) {
            pose.weights[i][k] += weightOffsets_[i][k] * x;
        }
    }
}

void GltfPlayback::measure(const ClipMotion& m, const std::vector<std::uint8_t>& mask, double at,
                           bool offset, Pose& now, Pose& next) {
    const double length = duration(m);
    const double t = at - m.start;
    const bool still = m.clip < 0 || (!m.loop && (t < 0.0 || t > length + kEndGrace));
    const double u = phase(m, at);
    // クリップの継ぎ目をまたいで測らない（頭のうちは先の方で測る）。
    const bool back = still || u >= kStep;
    Pose a, b;
    evaluate(m, mask, still ? u : back ? u - kStep : u, a);
    evaluate(m, mask, back ? u : std::min(u + kStep, length), b);
    if (offset) {
        addOffset(at - fadeAt_ - (back ? kStep : 0.0), a);
        addOffset(at - fadeAt_ + (back ? 0.0 : kStep), b);
    }
    now = back ? b : a;
    next = b;
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
        if (!nodes_[i].touched) continue;
        if (back) {  // 測った速さのまま進める
            next.nodes[i].t = b.nodes[i].t * 2.0f - a.nodes[i].t;
            next.nodes[i].r = normalize(b.nodes[i].r * conj(a.nodes[i].r) * b.nodes[i].r);
        }
        if (mask[i] & (kT << kStepShift)) next.nodes[i].t = now.nodes[i].t;
        if (mask[i] & (kR << kStepShift)) next.nodes[i].r = now.nodes[i].r;
    }
}

void GltfPlayback::play(const ClipMotion& motion, double at, double fade) {
    const std::vector<std::uint8_t> mask = maskOf(motion.clip);
    for (std::size_t i = 0; i < nodes_.size(); ++i) nodes_[i].touched |= mask[i] & kAll;

    const bool blend = mapped_ && fade > 0.0;
    std::vector<Offset> offsets;
    std::vector<std::vector<float>> weightOffsets;
    if (blend) {
        Pose from, fromNext, to, toNext;
        // 前のつなぎが切り替えの時刻までに終わっていれば、差はもう無い。
        const bool active = fading_ && at - fadeAt_ < fade_;
        measure(motion_, mask_, at, active, from, fromNext);
        measure(motion, mask, at, false, to, toNext);
        fade_ = fade;
        offsets.resize(nodes_.size());
        for (std::size_t i = 0; i < nodes_.size(); ++i) {
            if (!nodes_[i].touched) continue;
            const Trs &a = from.nodes[i], &an = fromNext.nodes[i];
            const Trs &b = to.nodes[i], &bn = toNext.nodes[i];
            Offset& o = offsets[i];
            const float rate = float(1.0 / kStep);
            o.move.x = a.t - b.t;
            o.move.out = (an.t - a.t) * rate;
            o.move.in = (b.t - bn.t) * rate;
            limitMomentum(o.move, length(o.move.x) * kMaxMoveSwing);
            quatf q = a.r * conj(b.r);
            if (q.w < 0.0f) q = -q;  // 近い側
            o.turn.x = rotationVector(q);
            // 片方だけを進めたときの、差の変わり方。
            const auto turned = [&](const quatf& to) {
                return (rotationVector(dot(q, to) < 0.0f ? -to : to) - o.turn.x) * rate;
            };
            o.turn.out = turned(an.r * conj(b.r));
            o.turn.in = turned(a.r * conj(bn.r));
            limitMomentum(o.turn, kMaxTurnSwing);
            o.scale = a.s - b.s;
            if (!finite(o.scale)) o.scale = float3{0.0f};
        }
        weightOffsets.resize(morphs_.size());
        for (std::size_t i = 0; i < morphs_.size(); ++i) {
            weightOffsets[i].resize(morphs_[i].rest.size());
            for (std::size_t k = 0; k < weightOffsets[i].size(); ++k) {
                weightOffsets[i][k] = from.weights[i][k] - to.weights[i][k];
            }
        }
    }
    offsets_ = std::move(offsets);
    weightOffsets_ = std::move(weightOffsets);
    fading_ = blend;
    fadeAt_ = at;
    fade_ = fade;
    motion_ = motion;
    mask_ = mask;
    settled_ = false;
    if (!mapped_ && motion.clip >= 0) {
        const auto& t = file_->clips[std::size_t(motion.clip)].tracks;
        std::vector<std::uint32_t> all;
        std::set_union(playedTracks_.begin(), playedTracks_.end(), t.begin(), t.end(),
                       std::back_inserter(all));
        playedTracks_ = std::move(all);
    }
    // 視錐台の判定は静止の形の箱で行われるので、動きで箱の外へ出た体が画面の端で消える。
    if (motion.clip >= 0 || blend) setCulling(false);
}

void GltfPlayback::write(const Pose& pose) {
    auto& tcm = engine_.getTransformManager();
    auto& rcm = engine_.getRenderableManager();
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
        if (!nodes_[i].touched) continue;
        const auto ti = tcm.getInstance(nodes_[i].entity);
        const Trs& p = pose.nodes[i];
        if (ti) tcm.setTransform(ti, filament::gltfio::composeMatrix(p.t, p.r, p.s));
    }
    // 重みの中身を読めなかったクリップは、gltfio が入れた値のままにする。
    if (motion_.clip >= 0) {
        const GltfClip& c = file_->clips[std::size_t(motion_.clip)];
        if (c.weights && c.morphs.empty()) return;
    }
    for (std::size_t i = 0; i < morphs_.size(); ++i) {
        const auto ri = rcm.getInstance(morphs_[i].entity);
        if (ri) rcm.setMorphWeights(ri, pose.weights[i].data(), pose.weights[i].size());
    }
}

// 今のクリップが動かさないノードとモーフ（all なら全部）を静止の値へ戻す。
void GltfPlayback::restoreRest(bool all) {
    auto& tcm = engine_.getTransformManager();
    auto& rcm = engine_.getRenderableManager();
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
        // 対応が取れていなければどのノードを動かしたか分からないので、全部戻す。
        if (mapped_ && (!nodes_[i].touched || (!all && (mask_[i] & kAll)))) continue;
        if (const auto ti = tcm.getInstance(nodes_[i].entity)) tcm.setTransform(ti, nodes_[i].rest);
    }
    for (const Morph& m : morphs_) {
        const auto ri = rcm.getInstance(m.entity);
        if (ri) rcm.setMorphWeights(ri, m.rest.data(), m.rest.size());
    }
}

void GltfPlayback::setCulling(bool on) {
    if (culling_ == on) return;
    culling_ = on;
    auto& rcm = engine_.getRenderableManager();
    for (const Node& n : nodes_) {
        if (const auto ri = rcm.getInstance(n.entity)) rcm.setCulling(ri, on);
    }
}

void GltfPlayback::update(double now) {
    auto* animator = instance_.getAnimator();
    if (fading_ && now - fadeAt_ >= fade_) fading_ = false;
    if (fading_) {
        evaluate(motion_, mask_, phase(motion_, now), scratch_);
        addOffset(now - fadeAt_, scratch_);
        write(scratch_);
        animator->updateBoneMatrices();
        return;
    }
    if (!settled_) restoreRest(motion_.clip < 0);
    if (motion_.clip >= 0) {
        animator->applyAnimation(std::size_t(motion_.clip), float(phase(motion_, now)));
        // 一部の成分だけ動かすノードの残りは、前に流したクリップの値になっている。
        auto& tcm = engine_.getTransformManager();
        for (std::size_t i = 0; i < nodes_.size(); ++i) {
            const std::uint8_t part = mask_[i] & kAll;
            if (!part || part == nodes_[i].touched) continue;
            const Trs p = partialTrs(i, part);
            tcm.setTransform(tcm.getInstance(nodes_[i].entity),
                             filament::gltfio::composeMatrix(p.t, p.r, p.s));
        }
    } else if (settled_) {
        return;  // 静止のまま
    } else {
        setCulling(true);
    }
    animator->updateBoneMatrices();
    settled_ = true;
}

void GltfPlayback::stop() {
    motion_ = ClipMotion{};
    std::fill(mask_.begin(), mask_.end(), std::uint8_t(0));
    fading_ = false;
    settled_ = true;
    restoreRest(true);
    instance_.getAnimator()->resetBoneMatrices();
    setCulling(true);
}

}  // namespace wizengine

#endif  // WIZ_HAVE_GLTFIO
