#pragma once
// 頭の無いバッチ実行（CharonCore batch <シーン> ...）。描画も配信もブラウザも使わず、シーンを
// 最速で決まった時刻まで回して、制御器の記録（スコープの時系列）を CSV に書く。パラメータの
// 値を変えて何回も回す（掃引）ための口。
//
//   CharonCore batch <シーン名> [--until 秒] [--out フォルダ] [--set 名前=値]...
//                    [--sweep 名前=始め:終わり:個数 | 名前=値1,値2,...]... [--formula 名前]...
//                    [--every N]
//
//   * 回し方は物理のスレッドと同じ（Scene::stepPhysics をシーンのレート × サブステップで、
//     最後に endPhysicsPass）を、実時間を見ずにこのスレッドで回すだけ = 結果は web / window
//     モードで回したときと同じ（物理の刻みも制御器の時刻も同じ）。
//   * 走行ごとに --set と --sweep の値を制御盤のパラメータ（<control><param>）へ入れて Reset
//     （制御器・記録・物の姿勢を最初から）。--sweep を複数書けば全部の組み合わせ（1 万回まで）。
//     知らないパラメータの名前はエラー（一覧を出す）。値は範囲に丸められるので、結果の一覧には
//     実際に使った値を書く。
//   * 止まるのは --until（既定 10 秒、今の走行の始めから）、制御器の scene:pause / scene:stop /
//     assert:（一時停止を頼んだ = 結果の status に理由）、scene:reset、例外。
//   * 書くもの: <out>/run_0001/<計算式>.csv（time + 入力 + 出力。--every N で N 回に 1 行）と
//     <out>/summary.csv（走行ごとの値・終わった時刻・ステップ数・実時間・status・検証の失敗の
//     回数・各制御器の scope: の最後の値）。--out の既定は batch/<シーン名>。
//   * Renderer は作る（Scene が要る）が、描かない（64 x 64 のヘッドレス）。GPU は要る。
#include <string>

namespace wizengine {
struct AppConfig;
}

// argv をそのまま受けて batch の後ろを読む（main の --config などは読み飛ばす）。
// 戻り値は終了コード（0 = 全部の走行が終わった、1 = 例外で止まった走行があった、2 = 使い方の誤り・
// シーンが読めない）。
int runBatch(int argc, char** argv, wizengine::AppConfig& cfg, const std::string& materialPath);
