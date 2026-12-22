#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <string>
#include <thread>
#include <vector>

// OS のファイル選択ダイアログ（Window / OpenXR モードで、このマシンのファイルを選ぶ）。
//
// ダイアログは**自分のスレッド**で開く: 選んでいる間も描画・物理・HMD は止まらない。
// 選んだ後の仕事（onPicked）も同じスレッドで呼ぶので、ファイルを読む・確かめるといった
// 時間のかかることをしてよい（Scene に触るなら、どのスレッドからでも呼べる口だけ）。
// onPicked が空でない文字列を返したら、それを理由として見せてもう一度選ばせる。
//
// 実装があるのは Windows（IFileOpenDialog）だけ。他の OS の open は false を返す
// （制御盤 = ブラウザからは選べる）。
class FileDialog {
public:
    struct Options {
        std::string title;
        std::string filterLabel;           // 例 "表 (*.csv)"
        std::string filterPattern;         // 例 "*.csv;*.tsv"
        std::string folder;                // 初めて開くときのフォルダ（以後は OS が覚えている所）
        std::string choiceLabel;           // choices の見出し
        std::vector<std::string> choices;  // 2 つ以上あればダイアログに選択欄を出す
    };
    // path = 選んだファイル（UTF-8）、choice = choices の番号。
    using PickedFn = std::function<std::string(const std::string& path, std::size_t choice)>;

    FileDialog() = default;
    // 開いているダイアログを閉じて（取り消し扱い）、スレッドの終わりを待つ。
    ~FileDialog();
    FileDialog(const FileDialog&) = delete;
    FileDialog& operator=(const FileDialog&) = delete;

    // 開く（待たない）。もう開いている・この OS には無いときは false。1 つのスレッドから
    // 呼ばなくてもよいが、同時に呼ばれたら片方だけが開く。
    bool open(Options options, PickedFn onPicked);

private:
    std::thread thread_;
    std::atomic<bool> busy_{false};      // 開いている（スレッドが動いている）
    std::atomic<bool> abort_{false};     // 閉じて終わる頼み
    std::atomic<unsigned long> threadId_{0};
};
