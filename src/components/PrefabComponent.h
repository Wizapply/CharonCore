#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "document/EditorTypes.h"
#include "scene/SceneComponent.h"
#include "vehicle/SoftTire.h"

class VehicleComponent;

// プレハブ（見た目の部品の集合）を描く SceneComponent。RENDER スレッド専用。
//
// オブジェクトごとに「どのプレハブを描くか」を決め、部品ぶんの形状スロット
// （箱・球・円柱）と glTF 実体を持つ:
//   * BodyDesc::prefab が付いていればそのアセット
//   * 付いていない車両は車輪（タイヤの円柱、PrefabDefaults.h の vehicleWheelPrefab）を
//     暗黙のプレハブとして描く（保存には出ない）。車体の飾りはグローバルのプレハブ
//     資産（assets/prefabs/car.xml）を付けて出す
// 部品の姿勢は「描いている車体の姿勢（Scene::latestPose）× ソケット × 部品の
// ローカル」。ソケット（車輪）の姿勢は VehicleComponent が物理スレッドから
// 渡すスナップショット（シミュレート中は実際の縮み・舵・回転、エディタ中は
// 設計値）を使う。編集はプレハブ編集モード（EditorState::prefabEditObject）
// で、ギズモが部品を動かす（GizmoComponent）。
class PrefabComponent : public SceneComponent {
public:
    explicit PrefabComponent(VehicleComponent* vehicle) : vehicle_(vehicle) {}

    void onRender(Scene& scene) override;

private:
    struct Slot {
        std::size_t id = 0;
        bool model = false;  // glTF 実体（true）か形状スロット（false）か
        std::size_t modelId = 0;
        int clip = -1;       // 設計のモーションの番号（Renderer::modelClip。-1 = 静止）
        bool moves = false;  // 何かを流している（false = 一度も動かしていない静止の部品）
        bool fresh = true;   // 作ったばかり（流している最中の作り直しは、つながずに続きから）
        std::uint64_t motion = 0;  // 最後に当てた切り替え（GameObject::MotionSwitch::serial）
        // ソフトタイヤ（<tire soft> の車輪に付いた円柱の部品）: 形状スロット
        // だが自前の変形メッシュ（Renderer::addSoftShape）で、頂点は毎フレーム
        // VehicleComponent のスナップショット（WheelLocalPose::softMesh）から組む。
        bool soft = false;
        std::shared_ptr<const wizengine::vehicle::SoftTireTopology> topology;
        double softRadius = 0.0;
        // 描かない部品（<part visible="false">。当たり判定だけ）。レンダラの実体を
        // 持たないので、破棄と姿勢の更新で飛ばす。
        bool hidden = false;
    };
    // キー（文字列）を組んだときの入力の覚え。毎フレーム今の値と比べ、同じなら組み直さず
    // wantKey を使い回す（キーは入力だけで決まる。数値の文字列化と連結を毎フレームやらない）。
    // 今の値と直接比べるので、設計値の編集・番号の使い回しで古いキーが残ることは無い。
    struct KeyWheel {
        std::string name;
        double radius = 0.0;
        double width = 0.0;
        bool soft = false;
        int segments = 0;
        int rows = 0;
    };
    struct KeyMemo {
        int kind = 0;  // 0 = まだ組んでいない、1 = アセット、2 = 組み込みの車輪
        std::string prefab;
        std::uint64_t version = 0;
        bool hasVehicle = false;
        bool showHidden = false;
        std::vector<KeyWheel> wheels;
        // イベントの PlayAnim がこのオブジェクトで流すかもしれないクリップの名前と、それを調べた
        // ときの入力（graphVersion / events）。
        std::uint64_t graphVersion = ~std::uint64_t(0);
        std::vector<std::string> events;
        std::vector<std::string> clips;
    };
    struct Instance {
        std::string key;  // 何を描いているか（プレハブ名 + 版、または組み込みの寸法）
        std::vector<Slot> slots;
        KeyMemo memo;         // wantKey を組んだときの入力
        std::string wantKey;  // 今の設計値が求めるキー（key と違えばスロットを作り直す）
    };
    // memo が今の入力と同じか（同じなら wantKey はそのまま使える）。
    static bool keyInputsMatch(const KeyMemo& memo, int kind,
                               const wizengine::editor::BodyDesc& desc, std::uint64_t version,
                               bool showHidden);
    void release(Scene& scene, Instance& inst);
    // memo.clips を今のイベントから求め直す。変わったら true。
    bool refreshClips(Scene& scene, std::size_t object,
                      const wizengine::editor::BodyDesc& desc, KeyMemo& memo);
    // glTF の部品 1 個を、描く時刻の姿勢にする（切り替えも当てる）。
    void playSlot(Scene& scene, std::size_t object, Slot& slot);

    VehicleComponent* vehicle_;
    std::map<std::size_t, Instance> instances_;  // キーはオブジェクト番号
    std::uint64_t objectsEpoch_ = 0;  // Scene::objectsEpoch（変わったら instances_ を全部捨てる）
    // プレハブアセットのキャッシュ（版が変わったときだけ取り直す）。
    std::uint64_t cachedVersion_ = ~std::uint64_t(0);
    std::vector<wizengine::editor::PrefabDesc> cache_;
    // 「流せるクリップが無い」と警告済みの組（メッシュ名 + クリップ名）。プレハブを編集するたびに
    // 実体を作り直すので、同じ警告を繰り返さない。シーンの読込で忘れる。
    std::set<std::pair<std::string, std::string>> warnedClips_;
    // PlayAnim のノードを持つイベントアセットだけの写し（graphVersion が変わったら取り直す）。
    std::uint64_t graphVersion_ = ~std::uint64_t(0);
    std::vector<wizengine::editor::EventAssetDesc> animEvents_;
    std::vector<std::string> worldEvents_;
    // ソフトタイヤの頂点を組む作業領域（毎フレームの再確保を避ける）。
    std::vector<float> softVerts_, softNormals_, softRest_;
};
