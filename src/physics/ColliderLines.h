#pragma once

// 当たり判定の形の輪郭（画面に重ねる目印用）。Chrono の衝突モデルに実際に入っている形
// （箱・球・円柱・凸包・三角メッシュ）を、ボディのローカルの線分にする。線分は形が
// 変わったときだけ作り直し、同じ中身を shared_ptr で使い回す。物理スレッド専用。
// 計算には関わらない（読むだけ）。

#include <cstddef>
#include <memory>
#include <vector>

#include <chrono/core/ChFrame.h>

#include "physics/PhysicsPart.h"
#include "physics/PhysicsTypes.h"

namespace chrono {
class ChBody;
class ChCollisionShape;
}

namespace wizengine {
namespace physics {

class BodyRegistry;

class ColliderLines : public PhysicsPart {
public:
    explicit ColliderLines(const BodyRegistry& bodies) : bodies_(bodies) {}

    // 当たり判定が有効な全部のボディ（プレハブの部品・粒子も）。合計が上限を超えたら
    // そこで打ち切り、1 度だけ警告する。
    void collect(std::vector<ColliderBody>& out);

    void onBodiesCleared() override { cache_.clear(); }

private:
    struct Entry {
        // 前に線分を作ったときの形。shared_ptr で持つ = 消えた形と同じアドレスに別の形が
        // できても取り違えない。
        std::vector<std::shared_ptr<chrono::ChCollisionShape>> shapes;
        std::shared_ptr<const std::vector<float>> lines;
    };
    const BodyRegistry& bodies_;
    std::vector<Entry> cache_;  // 名簿の番号と並ぶ
    bool warned_ = false;
};

}  // namespace physics
}  // namespace wizengine
