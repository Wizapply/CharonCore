#include "control/TableData.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace wizengine {
namespace control {

namespace {

using Field = std::pair<const char*, const char*>;  // [begin, end)

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v'; }

void trim(const char*& b, const char*& e) {
    while (b < e && isSpace(*b)) ++b;
    while (e > b && isSpace(e[-1])) --e;
}

// 1 行を欄に分ける。カンマ / セミコロン / タブのどれかがあればそれで、無ければ空白で。
void splitLine(const char* b, const char* e, std::vector<Field>& out) {
    out.clear();
    trim(b, e);
    if (b >= e) return;
    bool separators = false;
    for (const char* p = b; p < e; ++p) {
        if (*p == ',' || *p == ';' || *p == '\t') {
            separators = true;
            break;
        }
    }
    if (separators) {
        const char* start = b;
        for (const char* p = b;; ++p) {
            if (p == e || *p == ',' || *p == ';' || *p == '\t') {
                const char* fb = start;
                const char* fe = p;
                trim(fb, fe);
                out.emplace_back(fb, fe);
                if (p == e) break;
                start = p + 1;
            }
        }
        // 行末の余分な区切り（"1,2,3,"）は欄に数えない。
        if (out.size() > 1 && out.back().first == out.back().second) out.pop_back();
        return;
    }
    const char* p = b;
    while (p < e) {
        while (p < e && isSpace(*p)) ++p;
        if (p >= e) break;
        const char* start = p;
        while (p < e && !isSpace(*p)) ++p;
        out.emplace_back(start, p);
    }
}

// 欄がまるごと有限の数値か（"nan" "inf" "0x10" "100Hz" は数値にしない）。
bool parseNumber(const Field& f, double& out) {
    const char* b = f.first;
    const char* e = f.second;
    if (b >= e || e - b > 63) return false;
    const char c = *b;
    if (!((c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.')) return false;
    for (const char* p = b; p < e; ++p) {
        const char d = *p;
        const bool ok = (d >= '0' && d <= '9') || d == '+' || d == '-' || d == '.' || d == 'e' ||
                        d == 'E';
        if (!ok) return false;
    }
    char buf[64];
    const std::size_t n = std::size_t(e - b);
    std::copy(b, e, buf);
    buf[n] = '\0';
    char* end = nullptr;
    const double v = std::strtod(buf, &end);
    if (end != buf + n || !std::isfinite(v)) return false;
    out = v;
    return true;
}

std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// 列名: 前後の空白を落とし（splitLine が済ませている）、英数字と _ 以外を _ に。
std::string cleanName(const Field& f) {
    std::string s;
    for (const char* p = f.first; p < f.second && s.size() < 48; ++p) {
        const unsigned char c = static_cast<unsigned char>(*p);
        s.push_back(std::isalnum(c) || c == '_' ? char(c) : '_');
    }
    return s;
}

// "SAMPLING RATE= 100Hz" のような行からサンプリング周波数を読む。
bool samplingRate(const char* b, const char* e, double& out) {
    const std::string line = lower(std::string(b, e));
    const std::size_t key = line.find("sampling");
    if (key == std::string::npos) return false;
    const std::size_t hz = line.find("hz", key);
    if (hz == std::string::npos) return false;
    // "hz" の手前の数値。
    std::size_t end = hz;
    while (end > key && isSpace(line[end - 1])) --end;
    std::size_t start = end;
    while (start > key) {
        const char c = line[start - 1];
        if ((c >= '0' && c <= '9') || c == '.') --start;
        else break;
    }
    if (start == end) return false;
    const double v = std::strtod(line.substr(start, end - start).c_str(), nullptr);
    if (!std::isfinite(v) || v <= 0.0 || v > 1.0e6) return false;
    out = v;
    return true;
}

// 同じ種類の警告は最初の数件だけ文にして、残りは件数。
struct Limited {
    std::vector<std::string>& out;
    std::string what;
    std::size_t count = 0;
    void add(const std::string& text) {
        if (count++ < 3) out.push_back(text);
    }
    void finish() {
        if (count > 3) {
            out.push_back("... and " + std::to_string(count - 3) + " more " + what);
        }
    }
};

}  // namespace

bool TableData::parse(const char* data, std::size_t size, const TableOptions& options,
                      std::string& error, std::vector<std::string>& warnings) {
    names_.clear();
    cols_.clear();
    times_.clear();
    rows_ = 0;
    timeColumn_ = -1;
    duration_ = 0.0;
    rate_ = kDefaultRate;
    loop_ = options.loop;
    zeroOutside_ = options.zeroOutside;

    if (size > kMaxBytes) {
        error = "the file is larger than " + std::to_string(kMaxBytes / (1024 * 1024)) + " MB";
        return false;
    }
    const char* p = data;
    const char* end = data + size;
    // UTF-8 の BOM。
    if (size >= 3 && static_cast<unsigned char>(p[0]) == 0xEF &&
        static_cast<unsigned char>(p[1]) == 0xBB && static_cast<unsigned char>(p[2]) == 0xBF) {
        p += 3;
    }

    std::vector<Field> fields, headerFields;
    std::vector<double> row;
    const char* lastPreambleB = nullptr;
    const char* lastPreambleE = nullptr;
    double fileRate = 0.0;
    bool started = false;
    bool truncated = false;
    std::size_t lineNo = 0;
    std::size_t width = 0;
    Limited badRows{warnings, "rows that are not numeric or have a different column count"};

    while (p < end) {
        const char* lb = p;
        while (p < end && *p != '\n') ++p;
        const char* le = p;
        if (p < end) ++p;  // '\n'
        ++lineNo;
        const char* tb = lb;
        const char* te = le;
        trim(tb, te);
        if (tb >= te || *tb == '#') continue;

        splitLine(tb, te, fields);
        bool numeric = !fields.empty();
        row.clear();
        if (numeric) {
            for (const Field& f : fields) {
                double v = 0.0;
                if (!parseNumber(f, v)) {
                    numeric = false;
                    break;
                }
                row.push_back(v);
            }
        }

        if (!started) {
            if (!numeric) {
                // 前置き（見出しの候補とサンプリング周波数）。
                lastPreambleB = tb;
                lastPreambleE = te;
                double r = 0.0;
                if (samplingRate(tb, te, r)) fileRate = r;
                continue;
            }
            width = row.size();
            if (width > kMaxColumns) {
                error = "line " + std::to_string(lineNo) + " has " + std::to_string(width) +
                        " columns (max " + std::to_string(kMaxColumns) + ")";
                return false;
            }
            // 直前の行が同じ列数なら見出し。
            headerFields.clear();
            if (lastPreambleB) splitLine(lastPreambleB, lastPreambleE, headerFields);
            names_.resize(width);
            const bool haveHeader = headerFields.size() == width;
            // 見出しの無いファイル: 文書が決めた列の名前（1 列多ければ先頭は時刻の列）。
            const std::size_t given = options.columns.size();
            const bool useGiven = !haveHeader && given > 0 && (given == width || given + 1 == width);
            const std::size_t lead = useGiven ? width - given : 0;
            for (std::size_t i = 0; i < width; ++i) {
                std::string name;
                if (haveHeader) {
                    name = cleanName(headerFields[i]);
                } else if (useGiven) {
                    if (i < lead) {
                        name = "time";
                    } else {
                        const std::string& g = options.columns[i - lead];
                        name = cleanName(Field{g.data(), g.data() + g.size()});
                    }
                }
                bool blank = true;
                for (const char c : name) blank = blank && c == '_';
                if (blank) name = "c" + std::to_string(i + 1);
                // 重なった名前には番号を付ける（大文字小文字を区別しない）。
                std::string unique = name;
                for (int n = 2;; ++n) {
                    bool dup = false;
                    for (std::size_t k = 0; k < i; ++k) dup = dup || lower(names_[k]) == lower(unique);
                    if (!dup) break;
                    unique = name + "_" + std::to_string(n);
                }
                names_[i] = unique;
            }
            cols_.assign(width, std::vector<double>());
            started = true;
        } else if (!numeric || row.size() != width) {
            badRows.add("line " + std::to_string(lineNo) + ": " +
                        (numeric ? "has " + std::to_string(row.size()) + " columns, expected " +
                                       std::to_string(width)
                                 : std::string("is not numeric")) +
                        " - skipped");
            continue;
        }
        if (rows_ >= kMaxRows) {
            truncated = true;
            break;
        }
        for (std::size_t i = 0; i < width; ++i) cols_[i].push_back(row[i]);
        ++rows_;
    }
    badRows.finish();
    if (truncated) {
        warnings.push_back("more than " + std::to_string(kMaxRows) +
                           " rows - the rest of the file is ignored");
    }
    if (!started || rows_ == 0) {
        error = "no numeric rows";
        return false;
    }

    // 時刻の列。
    int tc = -1;
    if (!options.timeColumn.empty()) {
        const Field f{options.timeColumn.data(),
                      options.timeColumn.data() + options.timeColumn.size()};
        tc = column(cleanName(f));
        if (tc < 0) {
            std::string list;
            for (const auto& n : names_) list += (list.empty() ? "" : " ") + n;
            warnings.push_back("time column \"" + options.timeColumn +
                               "\" does not exist (columns: " + list +
                               ") - using evenly spaced rows");
        }
    } else {
        for (const char* guess : {"time", "t", "sec", "s"}) {
            tc = column(guess);
            if (tc >= 0) break;
        }
    }
    if (tc >= 0) {
        const std::vector<double>& t = cols_[std::size_t(tc)];
        bool increasing = true;
        for (std::size_t i = 1; i < t.size() && increasing; ++i) increasing = t[i] > t[i - 1];
        if (!increasing) {
            warnings.push_back("time column \"" + names_[std::size_t(tc)] +
                               "\" is not strictly increasing - using evenly spaced rows");
            tc = -1;
        }
    }
    if (tc >= 0) {
        timeColumn_ = tc;
        const std::vector<double>& t = cols_[std::size_t(tc)];
        times_.resize(rows_);
        for (std::size_t i = 0; i < rows_; ++i) times_[i] = t[i] - t[0];
        duration_ = times_.back();
        rate_ = duration_ > 0.0 ? double(rows_ - 1) / duration_ : 0.0;
    } else {
        rate_ = options.rate > 0.0 ? options.rate : (fileRate > 0.0 ? fileRate : kDefaultRate);
        duration_ = double(rows_ - 1) / rate_;
    }
    return true;
}

int TableData::column(const std::string& name) const {
    const std::string want = lower(name);
    for (std::size_t i = 0; i < names_.size(); ++i) {
        if (lower(names_[i]) == want) return int(i);
    }
    return -1;
}

int TableData::findColumn(const std::string& name) const {
    const int exact = column(name);
    if (exact >= 0) return exact;
    std::string want;
    for (const char c : lower(name)) {
        if (c != '_') want.push_back(c);
    }
    // 1 文字の名前は語の並びでは探さない（"x" が "acc_x" にも "pos_x" にも当たる）。
    if (want.size() < 2) return -1;
    int found = -1;
    for (std::size_t i = 0; i < names_.size(); ++i) {
        std::vector<std::string> words(1);
        for (const char c : lower(names_[i])) {
            if (c == '_') {
                if (!words.back().empty()) words.emplace_back();
            } else {
                words.back().push_back(c);
            }
        }
        bool hit = false;
        for (std::size_t a = 0; a < words.size() && !hit; ++a) {
            std::string joined;
            for (std::size_t b = a; b < words.size() && joined.size() < want.size(); ++b) {
                joined += words[b];
                hit = hit || joined == want;
            }
        }
        if (!hit) continue;
        if (found >= 0) return -1;  // どちらか決められない
        found = int(i);
    }
    return found;
}

double TableData::sample(int column, double t) const {
    if (column < 0 || std::size_t(column) >= cols_.size() || rows_ == 0) return 0.0;
    const std::vector<double>& v = cols_[std::size_t(column)];
    if (!std::isfinite(t)) t = 0.0;
    if (loop_ && duration_ > 0.0) {
        t = std::fmod(t, duration_);
        if (t < 0.0) t += duration_;
    }
    if (t < 0.0) return zeroOutside_ ? 0.0 : v.front();
    if (t > duration_) return zeroOutside_ ? 0.0 : v.back();
    if (rows_ == 1) return v.front();
    if (times_.empty()) {
        const double x = t * rate_;
        std::size_t i = std::size_t(x);
        if (i >= rows_ - 1) return v.back();
        const double f = x - double(i);
        return v[i] + (v[i + 1] - v[i]) * f;
    }
    // 時刻の列: t を挟む 2 行を二分探索で。
    const auto it = std::upper_bound(times_.begin(), times_.end(), t);
    if (it == times_.begin()) return v.front();
    if (it == times_.end()) return v.back();
    const std::size_t hi = std::size_t(it - times_.begin());
    const std::size_t lo = hi - 1;
    const double span = times_[hi] - times_[lo];
    const double f = span > 0.0 ? (t - times_[lo]) / span : 0.0;
    return v[lo] + (v[hi] - v[lo]) * f;
}

}  // namespace control
}  // namespace wizengine
