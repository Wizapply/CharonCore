#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include <utils/Entity.h>

#include <math/mat4.h>
#include <math/quat.h>
#include <math/vec3.h>

namespace filament {
class Engine;
}  // namespace filament

namespace utils {
class NameComponentManager;
}  // namespace utils

namespace filament::gltfio {
class FilamentInstance;
}  // namespace filament::gltfio

namespace wizengine {

struct GltfClipFile;

// どのクリップを、いつから、どう流すか。
struct ClipMotion {
    int clip = -1;       // クリップの番号（-1 = 静止の形）
    double start = 0.0;  // クリップの時刻 0 にあたる時刻（秒。時計は呼び手が決める）
    bool loop = true;    // false = 1 回流して最後の姿勢で止まる
};

// glTF の実体 1 個のアニメーションの再生とつなぎ（GltfLoader が実体ごとに持つ。RENDER スレッド）。
//
// つなぎは「差を消す」方式（inertialization）。切り替える瞬間に、それまでの動きと新しい動きの
// 姿勢の差と速さの差を 1 回だけ測り、以後は新しい動きに「だんだん 0 になる差」を足して描く。
//   * 前のクリップを流し続けなくてよい = つなぎの途中の割り込みも、静止から / への切り替えも、
//     同じ計算で姿勢が跳ばない（途中の姿勢は「前の動き + その時の差」としてそのまま測れる）
//   * 位置と回転は速さも続ける = 動きの途中で切り替えても、一瞬止まったように見えない（前の
//     勢いは、行き過ぎが目立たない分まで）
//   * 差は切り替えの時刻で測る（描いたフレームの姿勢ではない）= fps によらず同じ動きになる
// 混ぜた結果は次のフレームの元にしない（毎回クリップから計算し直す）。
class GltfPlayback {
public:
    // 実体が静止の形のうちに作る（ここで静止の形を控える）。names はノードの名前の表。
    GltfPlayback(filament::Engine& engine, filament::gltfio::FilamentInstance& instance,
                 std::shared_ptr<const GltfClipFile> file,
                 const utils::NameComponentManager* names);

    // 前に流したクリップの跡を残さずに clip を流せるか（gltfio は位置・回転・大きさを別に覚えて
    // いて、次のクリップが一部しか動かさないと、残りが前のクリップの値になる。glTF のノードと
    // 実体の対応が取れていれば自分で静止の値へ直せるので、いつでも true）。
    bool covers(int clip) const;

    // 時刻 at から motion を流す。fade = つなぎの秒数（0 = すぐ）。
    void play(const ClipMotion& motion, double at, double fade);
    // 時刻 now の姿勢にする。実体の根の姿勢を入れた**後**に呼ぶ（骨の行列は今のワールド変換の
    // 逆行列を使う。スケール 0 のままでは作れない）。
    void update(double now);
    // 静止の形（ノード・骨・モーフの重み）へ戻す。実体を返すとき。
    void stop();

private:
    struct Trs {
        filament::math::float3 t{0.0f};
        filament::math::quatf r{1.0f};
        filament::math::float3 s{1.0f};
    };
    struct Node {
        utils::Entity entity;
        filament::math::mat4f rest;
        Trs restTrs;
        std::uint8_t touched = 0;  // 一度でも動かした成分（kT | kR | kS）
    };
    struct Morph {
        utils::Entity entity;
        std::uint32_t node = 0;  // glTF のノード番号
        std::vector<float> rest;
    };
    // nodes_ / morphs_ と同じ並び（動かしたことの無いノードの分は使わない）。
    struct Pose {
        std::vector<Trs> nodes;
        std::vector<std::vector<float>> weights;
    };
    // 切り替えの時刻での差（x）と、差の変わる速さ。速さは前の動きの勢い（out）と、新しい動きの
    // 立ち上がり（in）に分ける: in は打ち消しても 2 つの動きの間に収まるが、out は行き過ぎる
    // （着地して終わるジャンプなら床に沈む）ので、outSeconds を縮めて使う。回転は回転ベクトル。
    struct Track {
        filament::math::float3 x{0.0f}, out{0.0f}, in{0.0f};
        double outSeconds = 0.0;  // 勢いを使い切るまでの秒数
    };
    struct Offset {
        Track move, turn;
        filament::math::float3 scale{0.0f};
    };
    filament::math::float3 trackAt(const Track& track, double tau) const;
    void limitMomentum(Track& track, double maxSwing) const;

    bool mapNodes(const utils::NameComponentManager* names);
    std::vector<std::uint8_t> maskOf(int clip) const;
    double duration(const ClipMotion& m) const;
    double phase(const ClipMotion& m, double at) const;
    // クリップの時刻 u の姿勢（動かさない成分は静止の値）。実体のノードを書き換える。
    void evaluate(const ClipMotion& m, const std::vector<std::uint8_t>& mask, double u, Pose& out);
    void addOffset(double tau, Pose& pose) const;
    // 時刻 at の姿勢 now と、同じ速さで kStep 秒進んだ姿勢 next。offset = 今のつなぎの差も足す。
    void measure(const ClipMotion& m, const std::vector<std::uint8_t>& mask, double at, bool offset,
                 Pose& now, Pose& next);
    void write(const Pose& pose);
    Trs partialTrs(std::size_t node, std::uint8_t mask) const;
    void restoreRest(bool all);
    void setCulling(bool on);

    filament::Engine& engine_;
    filament::gltfio::FilamentInstance& instance_;
    std::shared_ptr<const GltfClipFile> file_;
    bool mapped_ = false;  // glTF のノード番号と実体の対応が取れた（取れなければつながずに流す）
    std::vector<Node> nodes_;
    std::vector<std::uint32_t> slotOf_;  // glTF のノード番号 → nodes_ の位置
    std::vector<Morph> morphs_;
    std::vector<std::uint32_t> playedTracks_;  // mapped_ でないときの、動かしたトラックの和

    ClipMotion motion_;
    std::vector<std::uint8_t> mask_;  // 今のクリップが動かす成分（nodes_ の並び）
    bool settled_ = true;             // つなぎが済み、動かさない成分も静止の値に戻してある
    bool culling_ = true;
    bool fading_ = false;
    double fadeAt_ = 0.0;
    double fade_ = 0.0;
    std::vector<Offset> offsets_;
    std::vector<std::vector<float>> weightOffsets_;
    Pose scratch_;
};

}  // namespace wizengine
