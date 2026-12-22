#pragma once

#include <cstddef>
#include <string>
#include <vector>

// 時系列の表（CSV）の読み手。文書の <control><table> が指すファイルを数値の列に
// 直し、再生時刻で線形補間した値を返す（制御器のセンサ table:<名前>.<列名>）。
// Chrono も Filament も知らない純粋な部品で、ファイルも読まない（呼ぶ側が中身を渡す）。
//
// 受ける書式:
//   * UTF-8（BOM 可）。区切りはカンマ / セミコロン / タブ（どれかが行にあればそれで
//     分ける。前後の空白は落とし、行末の余分な区切り 1 個は許す）。どれも無い行は
//     空白で分ける。空行と # で始まる行は無視。
//   * 先頭の「数値だけでない行」は前置き。最初の数値の行の直前の行が同じ列数なら
//     見出し（列名）。無ければ TableOptions::columns（列数が合うとき。1 列多ければ先頭は
//     時刻の列）、それも無ければ c1, c2, …。列名は前後の空白を落とし、英数字と _ 以外を
//     _ にする（重なれば _2, _3 …）。引くときは大文字小文字を区別しない。
//   * findColumn は名前がぴったりの列が無いとき、_ で区切った語の並びが一致する列を探す
//     （"N-S" "NS(gal)" "加速度NS" はどれも NS）。2 つ以上当てはまれば選ばない。
//   * 前置きに "SAMPLING RATE= 100Hz" のような行（"SAMPLING" と 数値 + Hz）があれば
//     サンプリング周波数として読む（気象庁の強震波形の CSV）。
//   * 時刻の列（TableOptions::timeColumn、空なら time / t / sec / s という名前の列）が
//     あれば行の時刻はその値。単調増加でなければ警告して等間隔に落とす。無ければ
//     行番号 / サンプリング周波数（TableOptions::rate > 0 > 前置き > 100 Hz）。
//
// 再生時刻 t は「最初の行からの秒」（時刻の列が 0 から始まらないファイルでも頭から
// 再生する）。範囲の外は端の値（zeroOutside なら 0）、loop なら長さで折り返す。
namespace wizengine {
namespace control {

struct TableOptions {
    double rate = 0.0;        // Hz。0 = 自動
    std::string timeColumn;   // 空 = 自動
    std::vector<std::string> columns;  // 見出しの無いファイルの列の名前（左から。時刻の列は除く）
    bool loop = false;
    bool zeroOutside = false;
};

class TableData {
   public:
    // 上限（これを超えるファイルは読まない / 途中で打ち切る）。
    static constexpr std::size_t kMaxBytes = 64ull * 1024 * 1024;
    static constexpr std::size_t kMaxRows = 2000000;
    static constexpr std::size_t kMaxColumns = 64;
    // 既定のサンプリング周波数（どこにも書かれていないとき）。
    static constexpr double kDefaultRate = 100.0;

    // 読む。数値の行が 1 つも無い・大きすぎる・列が多すぎるは false と error（英語）。
    // 読み飛ばした行などは warnings（英語。同じ種類は最初の数件 + 件数）。
    bool parse(const char* data, std::size_t size, const TableOptions& options,
               std::string& error, std::vector<std::string>& warnings);
    bool parse(const std::string& text, const TableOptions& options, std::string& error,
               std::vector<std::string>& warnings) {
        return parse(text.data(), text.size(), options, error, warnings);
    }

    std::size_t rows() const { return rows_; }
    const std::vector<std::string>& columns() const { return names_; }
    // 列の番号（大文字小文字を区別しない）。無ければ -1。
    int column(const std::string& name) const;
    // 書き方のゆれも許して探す（冒頭の説明）。ぴったりの列が先。無い・決められないは -1。
    int findColumn(const std::string& name) const;
    // 時刻に使っている列（-1 = 等間隔）。
    int timeColumn() const { return timeColumn_; }
    // 長さ（最後の行の時刻 − 最初の行の時刻、秒）。
    double duration() const { return duration_; }
    // サンプリング周波数 (Hz)。時刻の列を使うときは平均（行数 − 1）/ 長さ。
    double rate() const { return rate_; }
    // 再生時刻 t（最初の行からの秒）での値。列の番号が範囲の外・行が無ければ 0。
    double sample(int column, double t) const;

   private:
    std::vector<std::string> names_;
    std::vector<std::vector<double>> cols_;  // 列ごとの値
    std::vector<double> times_;              // 行の時刻（最初の行 = 0）。空 = 等間隔
    std::size_t rows_ = 0;
    int timeColumn_ = -1;
    double duration_ = 0.0;
    double rate_ = kDefaultRate;
    bool loop_ = false;
    bool zeroOutside_ = false;
};

}  // namespace control
}  // namespace wizengine
