#pragma once

#include "splat/SplatCloud.h"

#include <cstddef>
#include <cstdint>
#include <vector>

// ガウシアンスプラッティングの「視点ごとの仕事」: 描く順の並べ替えと、その視点から見た色。
// どちらも視点の**位置**だけで決まる（向きには依らない）ので、カメラを回すだけなら
// やり直さなくてよい。純粋な計算（描画の係 = render/SplatRenderer がワーカースレッドで呼ぶ）。
namespace wizengine::splat {

// 並べ替えの作業用の入れ物（使い回して確保をくり返さない）。
struct SortScratch {
    std::vector<std::uint32_t> keysA, idsA, keysB, idsB;
};

// 視点 eye（点群と同じ座標）からの距離で**奥から手前**へ並べ、order[席] = スプラットの
// 番号（float。2^24 まで正確）を書く。order は cloud.count 個ぶん。
// 距離（の 2 乗）の float のビット列を鍵にした 3 パス（11 / 11 / 10 ビット）の基数ソート =
// 比較ソートより速く、鍵を粗くしないので近い物どうしの前後も正しい。
void sortBackToFront(const SplatCloud& cloud, const float eye[3], float* order,
                     SortScratch& scratch);

// スプラット i を eye から見た色（球面調和を評価した表示値 = ガンマ空間。0 以上、
// 1 を超えることがある）。参照実装（diff-gaussian-rasterization の computeColorFromSH）と
// 同じ式。
void evaluateColor(const SplatCloud& cloud, std::size_t i, const float eye[3], float rgb[3]);

// 色を RGBA8 へ詰める。1 を超える色のために a に倍率を持つ: 元の色 = rgb × (1 + 3a)
// （a = 0 なら普通の 8 ビットの色。4 を超える色は 4 で頭打ち）。splat.mat が同じ式で戻す。
void encodeColor(const float rgb[3], std::uint8_t out[4]);

// 全スプラットの色を rgba（4 × cloud.count バイト）へ。threads = 使うスレッドの数
// （0 = 数に合わせて自動。1 = 呼んだスレッドだけ）。
void evaluateColors(const SplatCloud& cloud, const float eye[3], std::uint8_t* rgba,
                    int threads = 0);

}  // namespace wizengine::splat
