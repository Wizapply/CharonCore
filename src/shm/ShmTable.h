#pragma once

// 共有メモリの表（チャンネル = 名前付きの値と、フレーム = シーンの物の状態）。並びは
// ShmLayout.h が唯一の定義で、ここはそれを安全に読み書きする口。
//
//   エンジン（持ち主）: ShmTable::create … 領域を作って初期化する。閉じる（破棄）と
//                        ownerAlive = 0 にし、POSIX では名前も消す。
//   外のプログラム     : ShmTable::open   … 既にある領域を開く。ownerAlive が 0 になった・
//                        epoch が変わったら（stale()）開き直して名前を引き直す。
//
// どちらの口も同じ操作（チャンネルを引く / 作る / 読む / 書く、フレームを読む）を持つ。
// フレームを書くのはエンジンだけ（publishFrame）。スレッドについて: チャンネルの読み書きと
// 作成はどのスレッド・どのプロセスからでもよい（atomic と作成のロック）。publishFrame は
// 書き手が 1 つ（エンジンの物理スレッド）の前提。
//
// エンジンの他の部分には依存しない（外のプログラムが ShmLayout.h + この 2 ファイル +
// SharedMemory.{h,cpp} だけで使える）。
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "shm/SharedMemory.h"
#include "shm/ShmLayout.h"

namespace wizengine {
namespace shm {

// 作る側の大きさ（config.json の sharedMemory 節）。
struct ShmOptions {
    std::string name = "CharonCore";
    std::uint32_t channels = 256;   // チャンネルの席の数（1〜65536）
    std::uint32_t bodies = 1024;    // フレームに載せる物の最大数（0〜100000。0 = 載せない）
    std::string producer;           // ヘッダの producer（"Charon 1.0.0" など）
};

// チャンネル名の約束: 1〜63 バイト、英数字と _ - . : / だけ（制御器の信号名と同じ文字で
// 書けるように）。違えば false と理由（英語）。
bool validChannelName(const std::string& name, std::string* error = nullptr);

struct ChannelInfo {
    int index = -1;
    std::string name;
    double value = 0.0;
    std::uint64_t writes = 0;
};

struct FrameInfo {
    std::uint64_t frame = 0;
    double simTime = 0.0;
    std::uint64_t generation = 0;
    std::uint32_t mode = kModeEditor;
    std::string scene;
};

// スナップショット（全チャンネルの値の組）。values[i] はチャンネルの席 i（ChannelInfo::index）の値。
struct ChannelSnapshot {
    std::uint64_t step = 0;
    double simTime = 0.0;
    std::uint64_t generation = 0;
    std::uint32_t mode = kModeEditor;
    std::vector<double> values;
};

struct BodyRecord {
    std::string name;
    std::int32_t index = -1;
    std::uint32_t flags = 0;
    double p[3] = {0.0, 0.0, 0.0};
    double q[4] = {1.0, 0.0, 0.0, 0.0};  // w x y z
    double v[3] = {0.0, 0.0, 0.0};
    double w[3] = {0.0, 0.0, 0.0};
};

class ShmTable {
public:
    // エンジンの口。同じ名前の領域が生きたエンジンに使われていれば失敗する。
    static std::unique_ptr<ShmTable> create(const ShmOptions& opt, std::string& error);
    // 外のプログラムの口。
    static std::unique_ptr<ShmTable> open(const std::string& name, std::string& error);
    ~ShmTable();

    const std::string& name() const { return mem_.name(); }
    std::size_t bytes() const { return mem_.size(); }
    bool owner() const { return owner_; }
    std::uint32_t channelCapacity() const { return channelCap_; }
    std::uint32_t bodyCapacity() const { return bodyCap_; }
    std::uint32_t channelCount() const;
    // 開いた後にエンジンが閉じた・落ちた・作り直した（外の口で、開き直しが要る）。
    bool stale() const;
    // 持ち主が開いている（印が立っていて、そのプロセスが生きている）。
    bool ownerAlive() const;
    std::uint64_t heartbeat() const;

    // ---- チャンネル ------------------------------------------------------------------
    // 名前を引く。無ければ create = true なら作る。-1 = 無い / 作れない（error に理由）。
    int channel(const std::string& name, bool create, std::string* error = nullptr);
    double read(int ch) const;
    std::uint64_t writes(int ch) const;
    void write(int ch, double value);
    std::vector<ChannelInfo> channels() const;

    // ---- スナップショット ------------------------------------------------------------
    // エンジンだけ: 今の全チャンネルの値を 1 つの組として写す（info の step / simTime /
    // generation / mode を書き、info.values は見ない = 値はチャンネルから直接写す）。
    void publishSnapshot(const ChannelSnapshot& info);
    // 一貫した組を読む（書いている途中なら読み直す。retries 回で諦めて false）。
    bool readSnapshot(ChannelSnapshot& out, int retries = 1000) const;
    // 名前で引いた値の組（readSnapshot + 名前の引き当て）。無い名前は NaN。
    bool readSnapshot(const std::vector<std::string>& names, ChannelSnapshot& info,
                      std::vector<double>& values, int retries = 1000);

    // ---- フレーム ----------------------------------------------------------------------
    // エンジンだけ。bodies が席より多ければ先頭から席の数だけ載せる。
    void publishFrame(const FrameInfo& info, const std::vector<BodyRecord>& bodies);
    // 一貫した写しを読む（書いている途中なら読み直す。retries 回で諦めて false）。
    bool readFrame(FrameInfo& info, std::vector<BodyRecord>* bodies, int retries = 1000) const;

private:
    ShmTable() = default;
    ShmHeader* header() const { return static_cast<ShmHeader*>(mem_.data()); }
    ShmChannel* slot(int i) const;
    ShmFrame* frame() const;
    ShmSnapshot* snapshot() const;
    ShmBody* body(std::uint32_t i) const;
    bool lockCreate();
    void unlockCreate();
    int findLocked(const std::string& name, std::uint32_t count) const;

    SharedMemory mem_;
    bool owner_ = false;
    std::uint32_t epoch_ = 0;
    std::uint32_t channelCap_ = 0;
    std::uint32_t bodyCap_ = 0;
};

}  // namespace shm
}  // namespace wizengine
