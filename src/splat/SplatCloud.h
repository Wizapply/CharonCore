#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// ガウシアンスプラッティング（3D Gaussian Splatting = 3DGS）の点群と、その PLY の読み込み。
// Chrono も Filament も知らない純粋な部品（描画は render/SplatRenderer、当たり判定は
// physics/MeshCollision が使う）。
//
// 読めるファイル:
//   * 3DGS の標準の PLY（INRIA の参照実装が書く形。binary_little_endian / big_endian / ascii）
//       element vertex N
//         x y z                … 中心
//         f_dc_0..2            … 球面調和の次数 0 の係数（色 = 0.5 + 0.2820948 × f_dc）
//         f_rest_0..(3K-1)     … 次数 1 以上の係数。**チャンネルごと**に並ぶ
//                                （R の K 個・G の K 個・B の K 個。K = 3 / 8 / 15）
//         opacity              … 不透明度（sigmoid を掛ける前）
//         scale_0..2           … 3 軸の大きさ（log。exp を掛けて使う）
//         rot_0..3             … 向きの四元数（w x y z。正規化前）
//     属性の順・型（float 以外でも）・余計な属性（nx ny nz など）は問わない。scale_2 の無い
//     ファイル（2D ガウシアン）は 3 つ目の軸を薄くして読む。f_dc の代わりに red green blue
//     （uchar）を持つファイルはその色で読む。
//   * SuperSplat / PlayCanvas の圧縮 PLY（element chunk + packed_position / packed_rotation /
//     packed_scale / packed_color、任意の element sh）。256 個ごとの範囲に量子化した形。
// 3DGS でない PLY（ただの点群・メッシュ）は理由を付けて断る。
//
// 読んだ値は使う形へ直して持つ（大きさは exp 済み、不透明度は sigmoid 済み、四元数は
// 正規化して x y z w）。見えないスプラット（不透明度が 1/255 未満・値が有限でない）は
// 読み込みで捨てる。
namespace wizengine::splat {

// 次数 1 以上の球面調和の係数は 16 ビットの固定小数で持つ（値 = 整数 × kRestStep、
// ±8 まで。float のままだと 1 個 180 バイト = 300 万個で 540 MB になる）。
inline constexpr float kRestStep = 1.0f / 4096.0f;
// 球面調和の次数 0 の基底（色 = 0.5 + kShC0 × f_dc）。
inline constexpr float kShC0 = 0.28209479177387814f;
// 読める数の上限（描画は番号を float のテクスチャで持つ = 2^24 まで正確）。
inline constexpr std::size_t kMaxSplats = 16000000;
// これ未満の不透明度のスプラットは 8 ビットの画素に届かない = 読み込みで捨てる。
inline constexpr float kMinOpacity = 1.0f / 255.0f;

struct SplatCloud {
    std::size_t count = 0;
    int shDegree = 0;  // 球面調和の次数（0〜3）
    int shCoeffs = 0;  // 色 1 チャンネルあたりの次数 1 以上の係数の数（0 / 3 / 8 / 15）

    std::vector<float> positions;     // 3 × count（中心）
    std::vector<float> scales;        // 3 × count（軸ごとの標準偏差。exp 済み）
    std::vector<float> rotations;     // 4 × count（x y z w。正規化済み）
    std::vector<float> opacity;       // count（0..1。sigmoid 済み）
    std::vector<float> dc;            // 3 × count（f_dc の r g b）
    std::vector<std::int16_t> rest;   // count × shCoeffs × 3（係数ごとに r g b。値 × kRestStep）

    // 全部の中心を囲む箱と、外れ値（スキャンの周りに浮いた遠いスプラット）を除いた箱
    // （軸ごとの 1%〜99%）。大きさの目安と並べ替えのしきい値には後者を使う。
    float boundsMin[3] = {0.0f, 0.0f, 0.0f};
    float boundsMax[3] = {0.0f, 0.0f, 0.0f};
    float coreMin[3] = {0.0f, 0.0f, 0.0f};
    float coreMax[3] = {0.0f, 0.0f, 0.0f};

    bool compressed = false;  // 圧縮 PLY から読んだか（ログ用）
};

struct LoadOptions {
    // false = 色（f_dc・f_rest）を読まない（当たり判定用。位置・大きさ・向き・不透明度だけ）。
    bool colors = true;
    std::size_t maxSplats = kMaxSplats;
};

// path の PLY を読む。失敗は false と英語の理由（reason）。notes には読めたが知らせたい
// こと（捨てた数・2D ガウシアン・係数の数が半端、など。英語）が入る。
bool loadSplatPly(const std::filesystem::path& path, const LoadOptions& options, SplatCloud& out,
                  std::string& reason, std::vector<std::string>* notes = nullptr);

// ファイルの先頭（見出しが入りきる長さ。64 KB あれば足りる）だけを見て、3DGS の PLY かを
// 答える（アセットの取込の振り分け）。違えば false と理由。
bool looksLikeSplatPly(const std::uint8_t* head, std::size_t size, std::string& reason);

// 拡張子が .ply か（大文字小文字は問わない）。シーン文書の <mesh file> を glTF と
// 見分けるのはここだけ。
bool isSplatFileName(const std::string& path);

// 当たり判定用の点（スプラットの中心。3 個で 1 点）。不透明度が minOpacity 以上で、外れ値を
// 除いた箱（coreMin..coreMax を少し広げたもの）の中の点だけを返す。失敗は false と理由。
bool loadSplatCollisionPoints(const std::filesystem::path& path, float minOpacity,
                              std::vector<float>& xyz, std::string& reason);

}  // namespace wizengine::splat
