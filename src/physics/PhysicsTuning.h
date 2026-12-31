#pragma once

#include <atomic>

// 物理エンジンの実行中の調整値。ブラウザのコマンドの側（PhysicsControlComponent、
// INPUT スレッド）と、PhysicsWorld を持ちステップの境目で値を当てる main.cpp の
// 物理ループとで共有する。
//
// 欄は 2 種類:
//   - 直接の値（paused, substeps, physicsHz）: ループが毎パス読むので、書けば
//     次のステップから効く。ただし substeps と physicsHz は、ループが毎パス
//     シーン設定（scene.substeps() / scene.physicsHz() = SimSettings）から写す
//     ので、ここへ直接書いても次のパスで上書きされる（変えるなら SimSettings）。
//   - 保留の値（pendingIterations, pendingEnvelope, pendingRecovery）:
//     当てるには Chrono を呼ぶ必要があり、それは物理スレッドでステップの間に
//     行う - ループが exchange() で取り出す（エディタ中も）。0 は「当てるものが
//     無い」。当てる値はシーン設定から読み直すので、書く側は SimSettings を先に
//     書いてからここに合図を立てる。envelope / recovery はシーン設定の写しも持つ
//     （計測の表示用）。
struct PhysicsTuning {
    std::atomic<bool> reset{false};       // 1 回だけ: 置いた姿勢（設計値）へ戻す
    std::atomic<bool> paused{false};
    // 時間の速さ（実時間 1 秒あたりのシミュレーション秒、0.01〜64。1 未満 = スロー
    // モーション）。物理ループが経過した実時間にこれを掛けて積む。シーン
    // 文書には入れない（見る側の操作。Pause と同じ扱い）。
    std::atomic<double> timeScale{1.0};
    // 速送り（2026-12-18）: timeScale は 64 まで（1 より大きい = 実時間より速く。間に合わなければ
    // 間に合うぶんだけ）。turbo = 最速（実時間を見ずに 1 パス 30 ms ずつ回せるだけ回す）。
    std::atomic<bool> turbo{false};
    // 一時停止中の 1 ステップ実行の残り（step コマンドが足す。ループが取り出して回す）。
    std::atomic<int> stepRequests{0};
    // この時刻（今の走行の始めからのシミュレーション秒）まで最速で回して一時停止する。負 = 無し。
    std::atomic<double> runUntil{-1.0};
    std::atomic<int> substeps{1};
    std::atomic<int> physicsHz{60};
    std::atomic<int> pendingIterations{0};   // 0 = 当てるものが無い
    std::atomic<double> pendingEnvelope{0.0};
    std::atomic<double> envelope{0.0};       // シーン設定の写し（表示用）
    std::atomic<double> pendingRecovery{0.0};
    std::atomic<double> recovery{0.0};       // シーン設定の写し（表示用）
};
