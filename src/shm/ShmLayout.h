#pragma once

// 共有メモリ（Windows / Linux）の中身の並び。**エンジンと外のプログラムの約束はこのヘッダが
// 唯一の定義**で、標準ライブラリ（<atomic> <cstdint>）しか使わない = 外の C++ のプログラムは
// このヘッダと ShmTable / SharedMemory の .cpp だけで読み書きできる（samples/shm/）。
// Python の見本（samples/shm/charon_shm.py）は下のオフセットの表を写してある - 並びを
// 変えたら kLayoutVersion を上げ、見本も直す。
//
// ---- 全体 -----------------------------------------------------------------------------
//   [0]                ShmHeader（256 B）
//   [channelOffset]    ShmChannel × channelCapacity（1 個 128 B）
//   [snapshotOffset]   ShmSnapshot（64 B）+ double × channelCapacity
//   [frameOffset]      ShmFrame（256 B）
//   [frameOffset+256]  ShmBody × bodyCapacity（1 個 176 B）
// すべてリトルエンディアン・自然な整列（オフセットは 64 の倍数）。数値の型は固定幅。
//
// ---- チャンネル（名前付きの値。エンジンと外のプログラムの両方が読み書きする）-------------
//   * 値は double 1 つ（bits = IEEE 754 のビット列を 64 bit の atomic で持つ = 読み書きは
//     途中で切れない）。writes は書くたびに 1 増える（変わったかの目印）。
//   * 作るのは誰でもよい（エンジンの制御器の shm:<名前>、外のプログラム）。作るときだけ
//     createLock を取る（同じ名前を 2 つ作らないため。持ったまま死んだ相手からは 200 ms で
//     奪う）。探すのはロック無しで state == kReady の席を channelCount まで見る。
//   * 消せない（席は前から詰めて使い、エンジンが領域を作り直すまで残る）。
//   * 1 つのチャンネルを書くのは 1 か所が望ましい（2 か所が書くと後の方が勝つだけで壊れは
//     しないが、writes の数は数え落とすことがある = 外の言語の書き手は atomic な加算を
//     持たないため）。
//
// ---- スナップショット（エンジンが物理のステップごとに書く: 全チャンネルの値の組）----------
//   チャンネルは 1 つずつ書かれるので、別々に読むと「時刻はこのステップ、値は次のステップ」の
//   ような組になりうる。エンジンは各ステップで制御器が出力を書き終えた後に、その時点の全
//   チャンネルの値を values[席の番号] へまとめて写す（seqlock はフレームと同じ）。読み手は
//   ShmTable::readSnapshot で一貫した組を読む（名前は席の番号で引く = 席の名前は変わらない）。
//   エディタ中も毎パス写す。一時停止の間は写さない（各チャンネルの今の値は直接読める）。
//
// ---- フレーム（エンジンが毎パス書く: シーンの物の状態）-----------------------------------
//   seqlock: エンジンは書く前に seq を奇数、書き終えたら偶数にする。読み手は seq（偶数）→
//   中身を写す → seq がもう一度同じ値なら有効、違えばやり直す（ShmTable::readFrame）。
//
// ---- 持ち主 -----------------------------------------------------------------------------
//   エンジンが作り（ownerPid・ownerAlive = 1）、閉じるときに ownerAlive = 0。作るたびに
//   epoch を変え、チャンネルの表は空から始まる。読み手は ownerAlive が 0 になった・epoch が
//   変わったら開き直して名前を引き直す（Linux はエンジンが閉じるときに名前を消すので、次の
//   エンジンは別の領域を作る。Windows は誰かが開いている限り同じ領域が残り、エンジンは
//   それを引き継いで作り直す）。
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace wizengine {
namespace shm {

inline constexpr char kMagic[8] = {'C', 'H', 'A', 'R', 'S', 'H', 'M', '1'};
inline constexpr std::uint32_t kLayoutVersion = 2;  // 2 = スナップショットを足した
inline constexpr std::size_t kNameBytes = 64;   // チャンネル・物の名前（終端の 0 を含む）
inline constexpr std::size_t kSceneBytes = 128; // シーン名（終端の 0 を含む）

// チャンネルの席の状態。
inline constexpr std::uint32_t kEmpty = 0;
inline constexpr std::uint32_t kReady = 2;

// ShmFrame::mode
inline constexpr std::uint32_t kModeEditor = 0;
inline constexpr std::uint32_t kModeSimulate = 1;

// ShmBody::flags
inline constexpr std::uint32_t kBodyFixed = 1u << 0;
inline constexpr std::uint32_t kBodyKinematic = 1u << 1;

static_assert(std::atomic<std::uint32_t>::is_always_lock_free, "needs lock-free 32-bit atomics");
static_assert(std::atomic<std::uint64_t>::is_always_lock_free, "needs lock-free 64-bit atomics");

struct ShmHeader {                              // オフセット
    char magic[8];                              //   0  "CHARSHM1"
    std::uint32_t layoutVersion;                //   8
    std::uint32_t headerSize;                   //  12  sizeof(ShmHeader)
    std::uint64_t totalSize;                    //  16  この領域の大きさ (B)
    std::uint64_t channelOffset;                //  24
    std::uint32_t channelCapacity;              //  32
    std::uint32_t channelSize;                  //  36  sizeof(ShmChannel)
    std::uint64_t frameOffset;                  //  40
    std::uint32_t bodyCapacity;                 //  48
    std::uint32_t bodySize;                     //  52  sizeof(ShmBody)
    std::uint64_t ownerPid;                     //  56  作ったエンジンのプロセス ID
    std::atomic<std::uint32_t> ownerAlive;      //  64  1 = エンジンが開いている
    std::atomic<std::uint32_t> epoch;           //  68  作り直すたびに変わる
    std::atomic<std::uint32_t> channelCount;    //  72  使っている席の数（前から詰める）
    std::atomic<std::uint32_t> createLock;      //  76  チャンネルを作る間だけ 1
    std::atomic<std::uint64_t> heartbeat;       //  80  エンジンがフレームを書くたびに +1
    char producer[32];                          //  88  "Charon 1.0.0" など
    std::uint64_t snapshotOffset;               // 120
    std::uint8_t reserved[256 - 128];           // 128
};

struct ShmChannel {                             // オフセット（席の先頭から）
    std::atomic<std::uint32_t> state;           //   0  kEmpty / kReady
    std::uint32_t reserved0;                    //   4
    std::atomic<std::uint64_t> bits;            //   8  double のビット列
    std::atomic<std::uint64_t> writes;          //  16  書いた回数
    std::uint64_t reserved1;                    //  24
    char name[kNameBytes];                      //  32
    std::uint8_t reserved2[128 - 96];           //  96
};

struct ShmSnapshot {                            // オフセット（snapshotOffset から）
    std::atomic<std::uint64_t> seq;             //   0  奇数 = 書いている途中
    std::uint64_t step;                         //   8  写した回数（エンジンのステップの通し番号）
    double simTime;                             //  16  そのステップの始めのシミュレーション時刻 (s)
    std::uint64_t generation;                   //  24  開始・停止・Reset で進む
    std::uint32_t count;                        //  32  values の有効な数（写したときの channelCount）
    std::uint32_t mode;                         //  36  kModeEditor / kModeSimulate
    std::uint8_t reserved[64 - 40];             //  40
    // この後に double values[channelCapacity]（席の番号の順）
};

struct ShmFrame {                               // オフセット（frameOffset から）
    std::atomic<std::uint64_t> seq;             //   0  奇数 = 書いている途中
    std::uint64_t frame;                        //   8  書いた回数
    double simTime;                             //  16  シミュレーション時刻 (s)
    std::uint64_t generation;                   //  24  開始・停止・Reset で進む
    std::uint32_t mode;                         //  32  kModeEditor / kModeSimulate
    std::uint32_t bodyCount;                    //  36  有効な ShmBody の数
    char scene[kSceneBytes];                    //  40  シーン名
    std::uint8_t reserved[256 - 168];           // 168
};

struct ShmBody {                                // オフセット（物の先頭から）
    char name[kNameBytes];                      //   0  オブジェクトの name（無ければ空）
    std::int32_t index;                         //  64  オブジェクト番号（シーンの中）
    std::uint32_t flags;                        //  68  kBodyFixed / kBodyKinematic
    double p[3];                                //  72  位置 (m、ワールド)
    double q[4];                                //  96  姿勢の四元数 w x y z
    double v[3];                                // 128  速度 (m/s、ワールド)
    double w[3];                                // 152  角速度 (rad/s、ワールド)
};

static_assert(sizeof(ShmHeader) == 256, "ShmHeader layout");
static_assert(offsetof(ShmHeader, ownerAlive) == 64, "ShmHeader layout");
static_assert(offsetof(ShmHeader, heartbeat) == 80, "ShmHeader layout");
static_assert(offsetof(ShmHeader, producer) == 88, "ShmHeader layout");
static_assert(sizeof(ShmChannel) == 128, "ShmChannel layout");
static_assert(offsetof(ShmChannel, bits) == 8, "ShmChannel layout");
static_assert(offsetof(ShmChannel, name) == 32, "ShmChannel layout");
static_assert(offsetof(ShmHeader, snapshotOffset) == 120, "ShmHeader layout");
static_assert(sizeof(ShmSnapshot) == 64, "ShmSnapshot layout");
static_assert(sizeof(ShmFrame) == 256, "ShmFrame layout");
static_assert(offsetof(ShmFrame, scene) == 40, "ShmFrame layout");
static_assert(sizeof(ShmBody) == 176, "ShmBody layout");
static_assert(offsetof(ShmBody, w) == 152, "ShmBody layout");

// 席の数から領域の大きさとオフセットを出す（作る側・開く側の両方が使う）。
struct ShmGeometry {
    std::uint64_t channelOffset = 0;
    std::uint64_t snapshotOffset = 0;
    std::uint64_t frameOffset = 0;
    std::uint64_t totalSize = 0;
};
inline ShmGeometry shmGeometry(std::uint32_t channels, std::uint32_t bodies) {
    auto align64 = [](std::uint64_t v) { return (v + 63u) & ~std::uint64_t(63u); };
    ShmGeometry g;
    g.channelOffset = align64(sizeof(ShmHeader));
    g.snapshotOffset = align64(g.channelOffset + std::uint64_t(channels) * sizeof(ShmChannel));
    g.frameOffset =
        align64(g.snapshotOffset + sizeof(ShmSnapshot) + std::uint64_t(channels) * sizeof(double));
    g.totalSize = align64(g.frameOffset + sizeof(ShmFrame) + std::uint64_t(bodies) * sizeof(ShmBody));
    return g;
}

}  // namespace shm
}  // namespace wizengine
