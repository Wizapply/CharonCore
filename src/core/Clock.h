#pragma once

#include <chrono>

// 計時の小さな関数（エンジン非依存）。経過時間の式をあちこちに書かない。
namespace wizengine {

// from から to までの秒。
inline double secondsBetween(std::chrono::steady_clock::time_point from,
                             std::chrono::steady_clock::time_point to) {
    return std::chrono::duration<double>(to - from).count();
}

// 単調な時計の今（秒）。「いつまで有効か」「どれだけ経ったか」をスレッドをまたいで
// 比べるための時刻で、起点に意味は無い（差と大小だけを使う）。XR の入力の期限・
// カメラへの注文の保持・描画の補間・音の指示がこれで揃う。
inline double steadyNowSeconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// from から今までのミリ秒（重い作業のログ用）。
inline double elapsedMs(std::chrono::steady_clock::time_point from) {
    return secondsBetween(from, std::chrono::steady_clock::now()) * 1000.0;
}

}  // namespace wizengine
