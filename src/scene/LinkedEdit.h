#pragma once

#include <atomic>
#include <future>
#include <string>
#include <vector>

#include "document/SceneDocument.h"

// 外のプログラム（Charon Rocky）から頼まれた、**結果を待つ**配置。
//
// ブラウザの edit.* は積むだけで結果を返さないが、別のプログラムは「入ったか」を知らないと
// 次へ進めない。HTTP のスレッドがこれを作って Op に載せ、物理スレッドが適用して done に
// 答えを入れる（どちらの経路も EditorState のキューは 1 本のまま）。
//
// state は取り合い: 適用する側は Waiting → Running、待ちくたびれた側は Waiting → Cancelled。
// 先に書いた方だけが勝つので、「時間切れと答えたのに後から入った」は起きない。
struct LinkedEdit {
    enum State { Waiting, Running, Cancelled };

    struct Result {
        int status = 200;      // HTTP の状態コード
        std::string error;     // 断った理由（日本語。相手の画面に出る）
        std::string revision;  // 適用した後（断ったときは今）のシーンの版
        int added = 0;         // 足した（入れ替えた）ボディの数
    };

    wizengine::editor::SceneDocument doc;  // 足す物（読み取り済み）
    std::string baseRevision;              // 相手が見ていた版。今と違えば断る
    // 空 = 足すだけ。名前があれば、その仮の箱の形を doc の唯一のボディに入れ替える。
    std::vector<std::string> replace;
    std::atomic<int> state{Waiting};
    std::promise<Result> done;

    bool take(State to) {
        int expected = Waiting;
        return state.compare_exchange_strong(expected, to);
    }
};
