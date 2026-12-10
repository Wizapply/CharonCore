#include "splat/SplatCloud.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <istream>
#include <limits>
#include <new>
#include <sstream>

namespace wizengine::splat {

namespace {

// ---- PLY の見出し ------------------------------------------------------------

enum class Type { I8, U8, I16, U16, I32, U32, F32, F64 };

bool typeFromName(const std::string& s, Type& t) {
    if (s == "char" || s == "int8") t = Type::I8;
    else if (s == "uchar" || s == "uint8") t = Type::U8;
    else if (s == "short" || s == "int16") t = Type::I16;
    else if (s == "ushort" || s == "uint16") t = Type::U16;
    else if (s == "int" || s == "int32") t = Type::I32;
    else if (s == "uint" || s == "uint32") t = Type::U32;
    else if (s == "float" || s == "float32") t = Type::F32;
    else if (s == "double" || s == "float64") t = Type::F64;
    else return false;
    return true;
}

std::size_t typeSize(Type t) {
    switch (t) {
        case Type::I8:
        case Type::U8: return 1;
        case Type::I16:
        case Type::U16: return 2;
        case Type::I32:
        case Type::U32:
        case Type::F32: return 4;
        case Type::F64: return 8;
    }
    return 4;
}

struct Prop {
    std::string name;
    Type type = Type::F32;
    std::size_t offset = 0;  // 行の先頭からのバイト
};

struct Element {
    std::string name;
    std::size_t count = 0;
    std::vector<Prop> props;
    std::size_t stride = 0;  // 1 行のバイト数（list を持つ要素では意味が無い）
    bool hasList = false;
};

enum class Encoding { Ascii, Little, Big };

struct Header {
    Encoding encoding = Encoding::Little;
    bool hasFormat = false;
    std::vector<Element> elements;
};

constexpr std::size_t kMaxHeaderLine = 4096;
constexpr int kMaxHeaderLines = 4096;
constexpr std::size_t kMaxElementCount = 2000000000;  // 壊れた見出しの安全弁

// 1 行読む（\n まで。行末の \r は落とす）。長すぎる行・行の途中で終わったら false。
bool readLine(std::istream& in, std::string& line) {
    line.clear();
    char c = 0;
    while (in.get(c)) {
        if (c == '\n') {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            return true;
        }
        if (line.size() >= kMaxHeaderLine) return false;
        line.push_back(c);
    }
    return false;
}

bool parseHeader(std::istream& in, Header& h, std::string& reason) {
    std::string line;
    if (!readLine(in, line) || line != "ply") {
        reason = "is not a PLY file (it does not start with 'ply')";
        return false;
    }
    for (int n = 0; n < kMaxHeaderLines; ++n) {
        if (!readLine(in, line)) {
            reason = "PLY header is incomplete (no end_header line)";
            return false;
        }
        std::istringstream ss(line);
        std::string word;
        if (!(ss >> word)) continue;
        if (word == "end_header") {
            if (!h.hasFormat) {
                reason = "PLY header has no format line";
                return false;
            }
            return true;
        }
        if (word == "comment" || word == "obj_info") continue;
        if (word == "format") {
            std::string enc;
            ss >> enc;
            if (enc == "binary_little_endian") h.encoding = Encoding::Little;
            else if (enc == "binary_big_endian") h.encoding = Encoding::Big;
            else if (enc == "ascii") h.encoding = Encoding::Ascii;
            else {
                reason = "PLY format '" + enc + "' is not supported";
                return false;
            }
            h.hasFormat = true;
        } else if (word == "element") {
            Element e;
            unsigned long long count = 0;
            if (!(ss >> e.name >> count) || count > kMaxElementCount) {
                reason = "PLY header has a malformed element line: '" + line + "'";
                return false;
            }
            e.count = std::size_t(count);
            h.elements.push_back(std::move(e));
        } else if (word == "property") {
            if (h.elements.empty()) {
                reason = "PLY header has a property before any element";
                return false;
            }
            Element& e = h.elements.back();
            std::string type;
            ss >> type;
            if (type == "list") {
                e.hasList = true;  // 大きさが行ごとに違う = 読み飛ばせない
                continue;
            }
            Prop p;
            if (!typeFromName(type, p.type) || !(ss >> p.name)) {
                reason = "PLY header has a malformed property line: '" + line + "'";
                return false;
            }
            p.offset = e.stride;
            e.stride += typeSize(p.type);
            e.props.push_back(std::move(p));
        }
        // 知らない行は読み飛ばす。
    }
    reason = "PLY header is too long";
    return false;
}

const Prop* findProp(const Element& e, const char* name) {
    for (const Prop& p : e.props) {
        if (p.name == name) return &p;
    }
    return nullptr;
}

const Element* findElement(const Header& h, const char* name) {
    for (const Element& e : h.elements) {
        if (e.name == name) return &e;
    }
    return nullptr;
}

bool hostIsLittleEndian() {
    const std::uint16_t one = 1;
    std::uint8_t first = 0;
    std::memcpy(&first, &one, 1);
    return first == 1;
}

// ---- 値の取り出し ------------------------------------------------------------

double scalar(const std::uint8_t* p, Type t, bool swap) {
    std::uint8_t b[8];
    const std::size_t n = typeSize(t);
    if (swap) {
        for (std::size_t i = 0; i < n; ++i) b[i] = p[n - 1 - i];
        p = b;
    }
    switch (t) {
        case Type::I8: return double(static_cast<std::int8_t>(p[0]));
        case Type::U8: return double(p[0]);
        case Type::I16: { std::int16_t v; std::memcpy(&v, p, 2); return double(v); }
        case Type::U16: { std::uint16_t v; std::memcpy(&v, p, 2); return double(v); }
        case Type::I32: { std::int32_t v; std::memcpy(&v, p, 4); return double(v); }
        case Type::U32: { std::uint32_t v; std::memcpy(&v, p, 4); return double(v); }
        case Type::F32: { float v; std::memcpy(&v, p, 4); return double(v); }
        case Type::F64: { double v; std::memcpy(&v, p, 8); return v; }
    }
    return 0.0;
}

inline float f32(const std::uint8_t* row, const Prop* p, bool swap) {
    if (p->type == Type::F32 && !swap) {
        float v;
        std::memcpy(&v, row + p->offset, 4);
        return v;
    }
    return float(scalar(row + p->offset, p->type, swap));
}

// 32 ビットの詰めた値（圧縮 PLY）。uint / int はビットをそのまま読む。
inline std::uint32_t u32(const std::uint8_t* row, const Prop* p, bool swap) {
    if (p->type == Type::U32 || p->type == Type::I32) {
        std::uint8_t b[4];
        const std::uint8_t* s = row + p->offset;
        if (swap) {
            b[0] = s[3]; b[1] = s[2]; b[2] = s[1]; b[3] = s[0];
            s = b;
        }
        std::uint32_t v;
        std::memcpy(&v, s, 4);
        return v;
    }
    const double d = scalar(row + p->offset, p->type, swap);
    if (!(d > 0.0)) return 0;
    if (d >= 4294967295.0) return 0xFFFFFFFFu;
    return std::uint32_t(d);
}

template <class T>
T clampCast(double v) {
    if (!(v == v)) return T(0);
    const double lo = double(std::numeric_limits<T>::lowest());
    const double hi = double(std::numeric_limits<T>::max());
    return T(v < lo ? lo : (v > hi ? hi : v));
}

// ASCII の 1 語を、その属性の型でホストの並びのまま row へ書く（以後は binary と同じ
// 読み方 = swap なしで読める）。
void writeAscii(const std::string& tok, const Prop& p, std::uint8_t* row) {
    const double v = std::strtod(tok.c_str(), nullptr);
    std::uint8_t* dst = row + p.offset;
    switch (p.type) {
        case Type::I8: { const auto x = clampCast<std::int8_t>(v); std::memcpy(dst, &x, 1); break; }
        case Type::U8: { const auto x = clampCast<std::uint8_t>(v); std::memcpy(dst, &x, 1); break; }
        case Type::I16: { const auto x = clampCast<std::int16_t>(v); std::memcpy(dst, &x, 2); break; }
        case Type::U16: { const auto x = clampCast<std::uint16_t>(v); std::memcpy(dst, &x, 2); break; }
        case Type::I32: { const auto x = clampCast<std::int32_t>(v); std::memcpy(dst, &x, 4); break; }
        case Type::U32: { const auto x = clampCast<std::uint32_t>(v); std::memcpy(dst, &x, 4); break; }
        case Type::F32: { const float x = float(v); std::memcpy(dst, &x, 4); break; }
        case Type::F64: { std::memcpy(dst, &v, 8); break; }
    }
}

// 要素 e の行を順に fn(行, 行の番号) へ渡す。binary はファイルの並びのまま（fn が swap を
// 付けて読む）、ASCII はホストの並びに直した行（fn は swap なしで読む）。
template <class Fn>
bool forEachRow(std::istream& in, Encoding enc, const Element& e, Fn&& fn, std::string& reason) {
    if (e.count == 0 || e.stride == 0) return true;
    if (e.hasList) {
        reason = "element '" + e.name + "' has a list property (not supported)";
        return false;
    }
    if (enc == Encoding::Ascii) {
        std::vector<std::uint8_t> row(e.stride);
        std::string tok;
        for (std::size_t i = 0; i < e.count; ++i) {
            for (const Prop& p : e.props) {
                if (!(in >> tok)) {
                    reason = "file is truncated (element '" + e.name + "')";
                    return false;
                }
                writeAscii(tok, p, row.data());
            }
            fn(row.data(), i);
        }
        return true;
    }
    const std::size_t rowsPerBlock = std::max<std::size_t>(1, (std::size_t(4) << 20) / e.stride);
    std::vector<std::uint8_t> block(std::min(rowsPerBlock, e.count) * e.stride);
    std::size_t done = 0;
    while (done < e.count) {
        const std::size_t n = std::min(rowsPerBlock, e.count - done);
        in.read(reinterpret_cast<char*>(block.data()), std::streamsize(n * e.stride));
        if (std::size_t(in.gcount()) != n * e.stride) {
            reason = "file is truncated (element '" + e.name + "')";
            return false;
        }
        for (std::size_t j = 0; j < n; ++j) fn(block.data() + j * e.stride, done + j);
        done += n;
    }
    return true;
}

bool skipElement(std::istream& in, Encoding enc, const Element& e, std::string& reason) {
    if (e.count == 0) return true;
    if (e.hasList) {
        reason = "element '" + e.name + "' with a list property precedes the splats (not supported)";
        return false;
    }
    if (enc == Encoding::Ascii) {
        std::string tok;
        const std::size_t words = e.count * e.props.size();
        for (std::size_t i = 0; i < words; ++i) {
            if (!(in >> tok)) {
                reason = "file is truncated (element '" + e.name + "')";
                return false;
            }
        }
        return true;
    }
    in.seekg(std::streamoff(e.count * e.stride), std::ios::cur);
    if (!in) {
        reason = "file is truncated (element '" + e.name + "')";
        return false;
    }
    return true;
}

// ---- どの形のファイルか -------------------------------------------------------

enum class Kind { Standard, Compressed };

struct Layout {
    Kind kind = Kind::Standard;
    const Element* vertex = nullptr;
    const Element* chunk = nullptr;  // 圧縮: 256 個ごとの範囲
    const Element* sh = nullptr;     // 圧縮: 次数 1 以上の係数（任意）
};

bool classify(const Header& h, Layout& l, std::string& reason) {
    l.vertex = findElement(h, "vertex");
    if (!l.vertex) {
        reason = "PLY has no 'vertex' element";
        return false;
    }
    if (l.vertex->hasList) {
        reason = "the vertex element has a list property (not a Gaussian splat file)";
        return false;
    }
    const Element& v = *l.vertex;
    if (findProp(v, "packed_position")) {
        l.kind = Kind::Compressed;
        l.chunk = findElement(h, "chunk");
        l.sh = findElement(h, "sh");
        if (!findProp(v, "packed_rotation") || !findProp(v, "packed_scale") ||
            !findProp(v, "packed_color")) {
            reason = "compressed splat PLY is missing packed_rotation / packed_scale / packed_color";
            return false;
        }
        static const char* const kChunkProps[] = {
            "min_x", "min_y", "min_z", "max_x", "max_y", "max_z",
            "min_scale_x", "min_scale_y", "min_scale_z",
            "max_scale_x", "max_scale_y", "max_scale_z"};
        if (!l.chunk) {
            reason = "compressed splat PLY has no 'chunk' element";
            return false;
        }
        for (const char* name : kChunkProps) {
            if (!findProp(*l.chunk, name)) {
                reason = std::string("compressed splat PLY: the chunk element has no '") + name + "'";
                return false;
            }
        }
    } else {
        l.kind = Kind::Standard;
        if (!findProp(v, "x") || !findProp(v, "y") || !findProp(v, "z")) {
            reason = "the vertex element has no x / y / z";
            return false;
        }
        static const char* const kNeeded[] = {"scale_0", "scale_1", "rot_0", "rot_1",
                                              "rot_2", "rot_3", "opacity"};
        for (const char* name : kNeeded) {
            if (!findProp(v, name)) {
                reason = std::string("is not a 3D Gaussian Splatting file (a plain point cloud "
                                     "or mesh: the vertex element has no '") + name + "' property)";
                return false;
            }
        }
    }
    if (v.count == 0) {
        reason = "contains no splats";
        return false;
    }
    return true;
}

// ---- 値の直し方 ---------------------------------------------------------------

inline float sigmoid(float v) { return 1.0f / (1.0f + std::exp(-v)); }

// log の大きさ → 大きさ（暴れた値で無限大にならない範囲に丸める）。
inline float expScale(float v) {
    if (!(v == v)) return std::numeric_limits<float>::quiet_NaN();
    return std::exp(v < -20.0f ? -20.0f : (v > 12.0f ? 12.0f : v));
}

inline std::int16_t quantizeRest(float v) {
    if (!(v == v)) return 0;
    const float q = std::round(v / kRestStep);
    return std::int16_t(q < -32767.0f ? -32767.0f : (q > 32767.0f ? 32767.0f : q));
}

// 球面調和の係数の数（1 チャンネルあたり）→ 使う数と次数。半端な数は下の次数に丸める。
void pickDegree(std::size_t perChannel, int& coeffs, int& degree) {
    if (perChannel >= 15) { coeffs = 15; degree = 3; }
    else if (perChannel >= 8) { coeffs = 8; degree = 2; }
    else if (perChannel >= 3) { coeffs = 3; degree = 1; }
    else { coeffs = 0; degree = 0; }
}

// f_rest_0, f_rest_1, ... と続く属性を集める。
std::vector<const Prop*> restProps(const Element& e) {
    std::vector<const Prop*> out;
    for (int i = 0; i < 1024; ++i) {
        const std::string name = "f_rest_" + std::to_string(i);
        const Prop* p = findProp(e, name.c_str());
        if (!p) break;
        out.push_back(p);
    }
    return out;
}

void note(std::vector<std::string>* notes, std::string text) {
    if (notes) notes->push_back(std::move(text));
}

// 入れ物を n 個ぶんに確保する（読み込みは添字で書き、最後に実際の数へ縮める）。
void reserveCloud(SplatCloud& c, std::size_t n, bool colors) {
    c.positions.resize(n * 3);
    c.scales.resize(n * 3);
    c.rotations.resize(n * 4);
    c.opacity.resize(n);
    if (colors) {
        c.dc.resize(n * 3);
        c.rest.resize(n * std::size_t(c.shCoeffs) * 3);
    }
}

void shrinkCloud(SplatCloud& c, std::size_t n, bool colors) {
    c.count = n;
    c.positions.resize(n * 3);
    c.scales.resize(n * 3);
    c.rotations.resize(n * 4);
    c.opacity.resize(n);
    if (colors) {
        c.dc.resize(n * 3);
        c.rest.resize(n * std::size_t(c.shCoeffs) * 3);
    }
    c.positions.shrink_to_fit();
    c.scales.shrink_to_fit();
    c.rotations.shrink_to_fit();
    c.opacity.shrink_to_fit();
    c.dc.shrink_to_fit();
    c.rest.shrink_to_fit();
}

// 1 個ぶんを out の n 番目へ書く（見えない・壊れた値なら false = 捨てる）。四元数は
// w x y z で受けて x y z w で持つ。
inline bool putSplat(SplatCloud& out, std::size_t n, const float p[3], const float s[3],
                     float qw, float qx, float qy, float qz, float alpha) {
    if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) return false;
    if (!(alpha >= kMinOpacity)) return false;
    if (!std::isfinite(s[0]) || !std::isfinite(s[1]) || !std::isfinite(s[2])) return false;
    const float len = std::sqrt(qw * qw + qx * qx + qy * qy + qz * qz);
    if (!(len > 1e-12f) || !std::isfinite(len)) {
        qw = 1.0f;
        qx = qy = qz = 0.0f;
    } else {
        const float inv = 1.0f / len;
        qw *= inv; qx *= inv; qy *= inv; qz *= inv;
    }
    float* op = &out.positions[n * 3];
    op[0] = p[0]; op[1] = p[1]; op[2] = p[2];
    float* os = &out.scales[n * 3];
    os[0] = s[0]; os[1] = s[1]; os[2] = s[2];
    float* oq = &out.rotations[n * 4];
    oq[0] = qx; oq[1] = qy; oq[2] = qz; oq[3] = qw;
    out.opacity[n] = alpha > 1.0f ? 1.0f : alpha;
    return true;
}

// ---- 標準の 3DGS の PLY --------------------------------------------------------

bool loadStandard(std::istream& in, const Header& h, const Layout& l, bool swap,
                  const LoadOptions& opt, SplatCloud& out, std::string& reason,
                  std::vector<std::string>* notes) {
    const Element& v = *l.vertex;
    const Prop* px = findProp(v, "x");
    const Prop* py = findProp(v, "y");
    const Prop* pz = findProp(v, "z");
    const Prop* ps0 = findProp(v, "scale_0");
    const Prop* ps1 = findProp(v, "scale_1");
    const Prop* ps2 = findProp(v, "scale_2");
    const Prop* pr0 = findProp(v, "rot_0");
    const Prop* pr1 = findProp(v, "rot_1");
    const Prop* pr2 = findProp(v, "rot_2");
    const Prop* pr3 = findProp(v, "rot_3");
    const Prop* pop = findProp(v, "opacity");
    const Prop* pd0 = findProp(v, "f_dc_0");
    const Prop* pd1 = findProp(v, "f_dc_1");
    const Prop* pd2 = findProp(v, "f_dc_2");
    const Prop* pcr = findProp(v, "red");
    const Prop* pcg = findProp(v, "green");
    const Prop* pcb = findProp(v, "blue");
    const bool hasDc = pd0 && pd1 && pd2;
    const bool hasRgb = !hasDc && pcr && pcg && pcb;

    const std::vector<const Prop*> rest = restProps(v);
    const std::size_t perChannel = rest.size() / 3;
    if (opt.colors) {
        pickDegree(perChannel, out.shCoeffs, out.shDegree);
        if (rest.size() % 3 != 0 || std::size_t(out.shCoeffs) != perChannel) {
            note(notes, "unexpected number of f_rest properties (" + std::to_string(rest.size()) +
                            "): using spherical harmonics degree " + std::to_string(out.shDegree));
        }
        if (!hasDc && !hasRgb) note(notes, "no f_dc / colour properties: splats are drawn grey");
        if (hasRgb) note(notes, "no f_dc properties: using the red / green / blue properties");
    }
    if (!ps2) note(notes, "no scale_2 property (2D Gaussians): the third axis is made thin");

    // 見出しより前の要素（あれば）を読み飛ばして、vertex の行の先頭へ。
    for (const Element& e : h.elements) {
        if (&e == &v) break;
        if (!skipElement(in, h.encoding, e, reason)) return false;
    }

    reserveCloud(out, v.count, opt.colors);
    const int coeffs = out.shCoeffs;
    std::size_t n = 0;
    const bool ok = forEachRow(in, h.encoding, v, [&](const std::uint8_t* row, std::size_t) {
        const float p[3] = {f32(row, px, swap), f32(row, py, swap), f32(row, pz, swap)};
        const float s0 = expScale(f32(row, ps0, swap));
        const float s1 = expScale(f32(row, ps1, swap));
        // 2D ガウシアン: 3 つ目の軸は「面の厚み」= ほぼ 0。
        const float s[3] = {s0, s1, ps2 ? expScale(f32(row, ps2, swap)) : 1e-6f};
        const float alpha = sigmoid(f32(row, pop, swap));
        if (!putSplat(out, n, p, s, f32(row, pr0, swap), f32(row, pr1, swap),
                      f32(row, pr2, swap), f32(row, pr3, swap), alpha)) {
            return;
        }
        if (opt.colors) {
            float* dc = &out.dc[n * 3];
            if (hasDc) {
                dc[0] = f32(row, pd0, swap);
                dc[1] = f32(row, pd1, swap);
                dc[2] = f32(row, pd2, swap);
            } else if (hasRgb) {
                dc[0] = (f32(row, pcr, swap) / 255.0f - 0.5f) / kShC0;
                dc[1] = (f32(row, pcg, swap) / 255.0f - 0.5f) / kShC0;
                dc[2] = (f32(row, pcb, swap) / 255.0f - 0.5f) / kShC0;
            } else {
                dc[0] = dc[1] = dc[2] = 0.0f;
            }
            for (int c = 0; c < 3; ++c) {
                if (!std::isfinite(dc[c])) dc[c] = 0.0f;
            }
            // ファイルはチャンネルごと（R の全係数・G・B）、こちらは係数ごとに r g b。
            std::int16_t* dst = coeffs > 0 ? &out.rest[n * std::size_t(coeffs) * 3] : nullptr;
            for (int k = 0; k < coeffs; ++k) {
                for (int c = 0; c < 3; ++c) {
                    dst[k * 3 + c] =
                        quantizeRest(f32(row, rest[std::size_t(c) * perChannel + std::size_t(k)], swap));
                }
            }
        }
        ++n;
    }, reason);
    if (!ok) return false;
    if (n < v.count) {
        note(notes, "dropped " + std::to_string(v.count - n) + " of " + std::to_string(v.count) +
                        " splats (invisible or not finite)");
    }
    shrinkCloud(out, n, opt.colors);
    return true;
}

// ---- SuperSplat / PlayCanvas の圧縮 PLY ----------------------------------------
// 256 個ごとの chunk が位置・大きさ（・色）の範囲を持ち、vertex はその中の量子化した値:
//   packed_position / packed_scale … 11-10-11 ビット（x y z）
//   packed_rotation … 上位 2 ビット = [w x y z] のうち最大の成分の番号、残り 3 成分が
//                     10 ビットずつ（番号の小さい順。値 = (u/1023 - 0.5) × √2）
//   packed_color    … 8-8-8-8（r g b a。色は 0.5 + C0 × f_dc、a は sigmoid 済みの不透明度）
//   sh（任意）       … f_rest を 8 ビットに（値 = ((u + 0.5)/256 - 0.5) × 8、両端は -4 / +4）

struct Chunk {
    float min[3], max[3];
    float minScale[3], maxScale[3];
    float minColor[3], maxColor[3];
};

inline float lerp(float a, float b, float t) { return a + (b - a) * t; }

bool loadCompressed(std::istream& in, const Header& h, const Layout& l, bool swap,
                    const LoadOptions& opt, SplatCloud& out, std::string& reason,
                    std::vector<std::string>* notes) {
    const Element& v = *l.vertex;
    const Element& ce = *l.chunk;
    if (ce.count * 256 < v.count) {
        reason = "compressed splat PLY: the chunk element is too short for the vertex count";
        return false;
    }
    out.compressed = true;

    std::vector<const Prop*> shProps;
    std::size_t perChannel = 0;
    if (opt.colors && l.sh && l.sh->count == v.count) {
        shProps = restProps(*l.sh);
        perChannel = shProps.size() / 3;
        pickDegree(perChannel, out.shCoeffs, out.shDegree);
    }

    std::vector<Chunk> chunks;
    std::vector<std::uint32_t> outIndex;  // ファイルの番号 → 残した番号（sh の行を合わせる）
    std::size_t n = 0;
    bool sawChunk = false, sawVertex = false;

    for (const Element& e : h.elements) {
        if (&e == &ce) {
            const Prop* p[18] = {
                findProp(e, "min_x"), findProp(e, "min_y"), findProp(e, "min_z"),
                findProp(e, "max_x"), findProp(e, "max_y"), findProp(e, "max_z"),
                findProp(e, "min_scale_x"), findProp(e, "min_scale_y"), findProp(e, "min_scale_z"),
                findProp(e, "max_scale_x"), findProp(e, "max_scale_y"), findProp(e, "max_scale_z"),
                findProp(e, "min_r"), findProp(e, "min_g"), findProp(e, "min_b"),
                findProp(e, "max_r"), findProp(e, "max_g"), findProp(e, "max_b")};
            const bool colorRange = p[12] && p[13] && p[14] && p[15] && p[16] && p[17];
            chunks.resize(e.count);
            const bool ok = forEachRow(in, h.encoding, e, [&](const std::uint8_t* row, std::size_t i) {
                Chunk& c = chunks[i];
                for (int k = 0; k < 3; ++k) {
                    c.min[k] = f32(row, p[k], swap);
                    c.max[k] = f32(row, p[3 + k], swap);
                    c.minScale[k] = f32(row, p[6 + k], swap);
                    c.maxScale[k] = f32(row, p[9 + k], swap);
                    c.minColor[k] = colorRange ? f32(row, p[12 + k], swap) : 0.0f;
                    c.maxColor[k] = colorRange ? f32(row, p[15 + k], swap) : 1.0f;
                }
            }, reason);
            if (!ok) return false;
            sawChunk = true;
        } else if (&e == &v) {
            if (!sawChunk) {
                reason = "compressed splat PLY: the vertex element comes before the chunk element";
                return false;
            }
            const Prop* pp = findProp(e, "packed_position");
            const Prop* pr = findProp(e, "packed_rotation");
            const Prop* ps = findProp(e, "packed_scale");
            const Prop* pc = findProp(e, "packed_color");
            reserveCloud(out, e.count, opt.colors);
            if (out.shCoeffs > 0) outIndex.assign(e.count, 0xFFFFFFFFu);
            const float kNorm = std::sqrt(2.0f);
            const bool ok = forEachRow(in, h.encoding, e, [&](const std::uint8_t* row, std::size_t i) {
                const Chunk& c = chunks[i / 256];
                const std::uint32_t vp = u32(row, pp, swap);
                const std::uint32_t vr = u32(row, pr, swap);
                const std::uint32_t vs = u32(row, ps, swap);
                const std::uint32_t vc = u32(row, pc, swap);
                const float t3[3] = {float((vp >> 21) & 0x7FFu) / 2047.0f,
                                     float((vp >> 11) & 0x3FFu) / 1023.0f,
                                     float(vp & 0x7FFu) / 2047.0f};
                const float u3[3] = {float((vs >> 21) & 0x7FFu) / 2047.0f,
                                     float((vs >> 11) & 0x3FFu) / 1023.0f,
                                     float(vs & 0x7FFu) / 2047.0f};
                float p[3], s[3];
                for (int k = 0; k < 3; ++k) {
                    p[k] = lerp(c.min[k], c.max[k], t3[k]);
                    s[k] = expScale(lerp(c.minScale[k], c.maxScale[k], u3[k]));
                }
                // 向き: [w x y z] のうち最大の成分を除いた 3 つ（番号の小さい順）。
                const float a = (float((vr >> 20) & 0x3FFu) / 1023.0f - 0.5f) * kNorm;
                const float b = (float((vr >> 10) & 0x3FFu) / 1023.0f - 0.5f) * kNorm;
                const float d = (float(vr & 0x3FFu) / 1023.0f - 0.5f) * kNorm;
                const float m = std::sqrt(std::max(0.0f, 1.0f - (a * a + b * b + d * d)));
                float q[4];  // w x y z
                switch (vr >> 30) {
                    case 0: q[0] = m; q[1] = a; q[2] = b; q[3] = d; break;
                    case 1: q[0] = a; q[1] = m; q[2] = b; q[3] = d; break;
                    case 2: q[0] = a; q[1] = b; q[2] = m; q[3] = d; break;
                    default: q[0] = a; q[1] = b; q[2] = d; q[3] = m; break;
                }
                const float alpha = float(vc & 0xFFu) / 255.0f;
                if (!putSplat(out, n, p, s, q[0], q[1], q[2], q[3], alpha)) return;
                if (opt.colors) {
                    const float rgb[3] = {float((vc >> 24) & 0xFFu) / 255.0f,
                                          float((vc >> 16) & 0xFFu) / 255.0f,
                                          float((vc >> 8) & 0xFFu) / 255.0f};
                    for (int k = 0; k < 3; ++k) {
                        const float col = lerp(c.minColor[k], c.maxColor[k], rgb[k]);
                        out.dc[n * 3 + std::size_t(k)] = (col - 0.5f) / kShC0;
                    }
                    if (!outIndex.empty()) outIndex[i] = std::uint32_t(n);
                }
                ++n;
            }, reason);
            if (!ok) return false;
            sawVertex = true;
        } else if (l.sh && &e == l.sh && sawVertex && out.shCoeffs > 0) {
            const int coeffs = out.shCoeffs;
            const bool ok = forEachRow(in, h.encoding, e, [&](const std::uint8_t* row, std::size_t i) {
                const std::uint32_t oi = outIndex[i];
                if (oi == 0xFFFFFFFFu) return;
                std::int16_t* dst = &out.rest[std::size_t(oi) * std::size_t(coeffs) * 3];
                for (int k = 0; k < coeffs; ++k) {
                    for (int c = 0; c < 3; ++c) {
                        const Prop* p = shProps[std::size_t(c) * perChannel + std::size_t(k)];
                        const float u = float(scalar(row + p->offset, p->type, swap));
                        const float t = u <= 0.0f ? 0.0f : (u >= 255.0f ? 1.0f : (u + 0.5f) / 256.0f);
                        dst[k * 3 + c] = quantizeRest((t - 0.5f) * 8.0f);
                    }
                }
            }, reason);
            if (!ok) return false;
            break;  // もう読む物は無い
        } else {
            if (sawVertex && !(l.sh && out.shCoeffs > 0)) break;  // もう読む物は無い
            if (!skipElement(in, h.encoding, e, reason)) return false;
        }
    }
    if (!sawVertex) {
        reason = "compressed splat PLY: no vertex data";
        return false;
    }
    if (n < v.count) {
        note(notes, "dropped " + std::to_string(v.count - n) + " of " + std::to_string(v.count) +
                        " splats (invisible or not finite)");
    }
    // rest は「残した番号」で書いてあるので、末尾を切るだけでよい。
    shrinkCloud(out, n, opt.colors);
    return true;
}

// ---- 範囲 ---------------------------------------------------------------------

void computeBounds(SplatCloud& c) {
    if (c.count == 0) return;
    for (int k = 0; k < 3; ++k) {
        c.boundsMin[k] = std::numeric_limits<float>::max();
        c.boundsMax[k] = std::numeric_limits<float>::lowest();
    }
    for (std::size_t i = 0; i < c.count; ++i) {
        for (int k = 0; k < 3; ++k) {
            const float v = c.positions[i * 3 + std::size_t(k)];
            if (v < c.boundsMin[k]) c.boundsMin[k] = v;
            if (v > c.boundsMax[k]) c.boundsMax[k] = v;
        }
    }
    // 外れ値を除いた箱: 軸ごとの 1%〜99%（多ければ間引いた標本で）。
    const std::size_t step = std::max<std::size_t>(1, c.count / 200000);
    std::vector<float> sample;
    sample.reserve(c.count / step + 1);
    for (int k = 0; k < 3; ++k) {
        sample.clear();
        for (std::size_t i = 0; i < c.count; i += step) {
            sample.push_back(c.positions[i * 3 + std::size_t(k)]);
        }
        const std::size_t m = sample.size();
        const std::size_t lo = m / 100;
        const std::size_t hi = m - 1 - m / 100;
        std::nth_element(sample.begin(), sample.begin() + std::ptrdiff_t(lo), sample.end());
        c.coreMin[k] = sample[lo];
        std::nth_element(sample.begin(), sample.begin() + std::ptrdiff_t(hi), sample.end());
        c.coreMax[k] = sample[hi];
        if (!(c.coreMax[k] > c.coreMin[k])) {
            c.coreMin[k] = c.boundsMin[k];
            c.coreMax[k] = c.boundsMax[k];
        }
    }
}

bool loadFromStream(std::istream& in, const LoadOptions& opt, SplatCloud& out,
                    std::string& reason, std::vector<std::string>* notes) {
    Header h;
    if (!parseHeader(in, h, reason)) return false;
    Layout l;
    if (!classify(h, l, reason)) return false;
    if (l.vertex->count > opt.maxSplats) {
        reason = "has " + std::to_string(l.vertex->count) + " splats, more than the limit of " +
                 std::to_string(opt.maxSplats);
        return false;
    }
    const bool fileLittle = h.encoding == Encoding::Little;
    const bool swap = h.encoding != Encoding::Ascii && fileLittle != hostIsLittleEndian();
    const bool ok = l.kind == Kind::Compressed
                        ? loadCompressed(in, h, l, swap, opt, out, reason, notes)
                        : loadStandard(in, h, l, swap, opt, out, reason, notes);
    if (!ok) return false;
    if (out.count == 0) {
        reason = "contains no visible splats";
        return false;
    }
    computeBounds(out);
    return true;
}

}  // namespace

bool loadSplatPly(const std::filesystem::path& path, const LoadOptions& options, SplatCloud& out,
                  std::string& reason, std::vector<std::string>* notes) {
    out = SplatCloud{};
    try {
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            reason = "cannot open the file";
            return false;
        }
        if (loadFromStream(in, options, out, reason, notes)) return true;
    } catch (const std::bad_alloc&) {
        reason = "not enough memory to load the splats";
    }
    out = SplatCloud{};
    return false;
}

bool looksLikeSplatPly(const std::uint8_t* head, std::size_t size, std::string& reason) {
    if (!head || size == 0) {
        reason = "file is empty";
        return false;
    }
    std::istringstream in(std::string(reinterpret_cast<const char*>(head), size),
                          std::ios::binary);
    Header h;
    if (!parseHeader(in, h, reason)) return false;
    Layout l;
    return classify(h, l, reason);
}

bool isSplatFileName(const std::string& path) {
    const std::size_t dot = path.find_last_of('.');
    if (dot == std::string::npos) return false;
    const std::size_t slash = path.find_last_of("/\\");
    if (slash != std::string::npos && slash > dot) return false;
    std::string ext = path.substr(dot);
    for (char& c : ext) {
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    }
    return ext == ".ply";
}

bool loadSplatCollisionPoints(const std::filesystem::path& path, float minOpacity,
                              std::vector<float>& xyz, std::string& reason) {
    xyz.clear();
    SplatCloud cloud;
    LoadOptions opt;
    opt.colors = false;
    if (!loadSplatPly(path, opt, cloud, reason)) return false;
    // 外れ値を除いた箱を 5% 広げた中の、はっきり見えるスプラットだけ。
    float lo[3], hi[3];
    for (int k = 0; k < 3; ++k) {
        const float pad = 0.05f * (cloud.coreMax[k] - cloud.coreMin[k]);
        lo[k] = cloud.coreMin[k] - pad;
        hi[k] = cloud.coreMax[k] + pad;
    }
    try {
        for (std::size_t i = 0; i < cloud.count; ++i) {
            if (cloud.opacity[i] < minOpacity) continue;
            const float* p = &cloud.positions[i * 3];
            if (p[0] < lo[0] || p[0] > hi[0] || p[1] < lo[1] || p[1] > hi[1] || p[2] < lo[2] ||
                p[2] > hi[2]) {
                continue;
            }
            xyz.insert(xyz.end(), p, p + 3);
        }
        if (xyz.size() < 12) xyz = cloud.positions;  // 絞りすぎた = 全部で
    } catch (const std::bad_alloc&) {
        xyz.clear();
        reason = "not enough memory to load the splats";
        return false;
    }
    return true;
}

}  // namespace wizengine::splat
