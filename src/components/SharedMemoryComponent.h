#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "scene/SceneComponent.h"
#include "shm/ShmTable.h"

// 共有メモリ（Windows / Linux）の係。並びと約束は shm/ShmLayout.h、読み書きの口は
// shm/ShmTable.h。
//
//   * 起動時（コンストラクタ）に config.json の sharedMemory 節で領域を作る。作れなければ
//     LOGW と /stats の shm.error に理由を出して、無い状態で続ける（止めない）。
//   * チャンネル（名前付きの値）の読み書きは制御器（ControlComponent）の shm:<名前>。
//     この係は table() を渡すだけ。
//   * フレーム（シーンの物の状態 = 名前・番号・位置・姿勢・速度・角速度）を PHYSICS スレッドが
//     書く: シミュレート中は物理の 1 パスの終わり（onPhysicsPassEnd = 描画が補間する姿勢と
//     同じ区切り）、エディタ中は毎パス（onEditorStep。置き直した物がすぐ見える）。
//     一時停止の間は書かない（heartbeat も止まる = 外のプログラムは「進んでいない」と分かる）。
//   * スナップショット（全チャンネルの値の組）を、シミュレート中は物理のステップごと
//     （onPhysicsStep。この係は制御器より後に登録するので、制御器がそのステップの出力を
//     書き終えた後）、エディタ中は毎パス写す。時刻はそのステップの始め（制御器のセンサを
//     読んだ時刻）。外のプログラムは時刻と値を同じステップの組として読める。
//   * 破棄すると ownerAlive = 0（Linux は名前も消す）。
//
// statsJson（/stats の shm）はどのスレッドからでも読める（mutex_ の下の写し）。
class SharedMemoryComponent : public SceneComponent {
public:
    explicit SharedMemoryComponent(const wizengine::shm::ShmOptions& options);
    ~SharedMemoryComponent() override;

    // 作れた表（無ければ null）。制御器が PHYSICS スレッドで読み書きする。
    wizengine::shm::ShmTable* table() const { return table_.get(); }

    void onPhysicsStep(Scene& scene, double dt) override;
    void onPhysicsPassEnd(Scene& scene) override;
    void onEditorStep(Scene& scene, double dt) override;

    nlohmann::json statsJson() const;

private:
    void publish(Scene& scene);
    void snapshot(Scene& scene);

    std::unique_ptr<wizengine::shm::ShmTable> table_;
    std::string error_;
    std::uint64_t frame_ = 0;
    std::atomic<std::uint64_t> step_{0};  // スナップショットの通し番号（/stats が別のスレッドから読む）
    std::vector<wizengine::shm::BodyRecord> bodies_;  // PHYSICS（毎回使い回す）
    std::atomic<std::uint32_t> published_{0};         // 最後に載せた物の数
};
