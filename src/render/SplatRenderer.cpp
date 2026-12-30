// ガウシアンスプラッティングの描画（全体像は SplatRenderer.h の冒頭）。
//
// データの置き場:
//   モデル（.ply 1 個）… 中心・大きさと不透明度・向きのテクスチャ（実体で共有）と、
//                        並べ替えと色に使う CPU 側の点群（ワーカーと共有）
//   実体（シーンの物 1 個）… スプラットだけのシーンのレンダラブル 1 個（四角 kQuads 枚の
//                        メッシュを「インスタンス」として必要な数だけ描く）と材質インスタンス
//   並べ替えの状態（実体 × 視点）… 描く順（R32F）と色（RGBA8）のテクスチャ。ワーカーが
//                        作った結果を描画スレッドが次のフレームで送る
//   ビューの状態（主のビュー 1 つ）… 深度の前パスとスプラットの描画先、合成の材質インスタンス
#include "render/SplatRenderer.h"

#include "render/RendererInternal.h"
#include "splat/SplatCloud.h"
#include "splat/SplatSort.h"

#include <filament/RenderTarget.h>
#include <math/half.h>
#include <math/mat3.h>
#include <math/mat4.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

using namespace filament;
using namespace filament::math;
using utils::Entity;
using utils::EntityManager;
using namespace render_detail;

namespace wizengine {

namespace {

// 1 インスタンスに入れる四角の数（Filament のインスタンスは 32767 個まで =
// 3300 万個まで描ける。点群の上限 splat::kMaxSplats はその内）。
constexpr uint32_t kQuadsPerInstance = 1024;
// 逆トーンマップの表の 1 辺。
constexpr int kLutSize = 32;
// 表に入れる値の指数（シーンの値の 1 / kLutGamma 乗。暗部の補間の誤差を減らす）。
constexpr float kLutGamma = 2.2f;
// 逆に解いたシーンの値の上限。表示値 1.0 = 白は、曲線によっては無限に明るい光に
// なる（pbrneutral は 255 に 16、253 に 4、250 に 2 が要る）。ブルームは 1 を超えた分を
// 拾うので、上限が高いと白い面のまわりが強く光る（16 のとき、白の隣の灰色が 6 段
// 明るくなった = 実機）。4 で止める = 白は pbrneutral で 253、aces で 240 前後になる。
constexpr float kSceneMax = 4.0f;
// どのビューにも映さないレイヤ（まだ並べ替えのできていない実体の置き場）。
constexpr uint8_t kHiddenLayer = 0x80;

// 配列をそのまま記述子へ移す（転送の完了コールバックで解放する）。
template <class T>
Texture::PixelBufferDescriptor ownedPixels(std::unique_ptr<T[]> data, std::size_t count,
                                           Texture::Format format, Texture::Type type) {
    T* raw = data.release();
    return Texture::PixelBufferDescriptor(
        raw, count * sizeof(T), format, type,
        [](void* p, size_t, void*) { delete[] static_cast<T*>(p); });
}

Texture* makeTexture(Engine& engine, uint32_t w, uint32_t h, Texture::InternalFormat format,
                     Texture::Usage usage = Texture::Usage::DEFAULT) {
    return Texture::Builder()
        .width(w)
        .height(h)
        .levels(1)
        .sampler(Texture::Sampler::SAMPLER_2D)
        .format(format)
        .usage(usage)
        .build(engine);
}

// データのテクスチャの幅（番号 → テクセルは (番号 % 幅, 番号 / 幅)）。
uint32_t textureWidthFor(std::size_t count) {
    return count <= std::size_t(2048) * 2048 ? 2048u : 4096u;
}

TextureSampler nearestSampler() {
    return TextureSampler(TextureSampler::MinFilter::NEAREST, TextureSampler::MagFilter::NEAREST);
}

TextureSampler linearSampler() {
    return TextureSampler(TextureSampler::MinFilter::LINEAR, TextureSampler::MagFilter::LINEAR);
}

// ---- 逆トーンマップの表 --------------------------------------------------------
// Filament の色作り（ColorGrading）は、シーンのリニア値 v（sRGB の原色）を
//   Rec.2020 へ → トーンマッパー → sRGB の原色へ → 0..1 に丸めて sRGB の符号化
// の順に通す。合成で書きたいのは「これを通すと表示値 c になる v」なので、
// D(v) = OETF(M_out · TM(M_in · v)) を数値で逆に解いて、表示値の格子ごとに表にする。
// コントラスト・彩度・色温度は逆にしない（= 画面全体の色作りとしてスプラットにも掛かる）。
//
// トーンマッパーには出せない色がある（ACES は明るく鮮やかな色を白へ寄せる、など）。
// そういう表示値は「表示値の誤差がいちばん小さい色」にする。出発点が悪いと白へ飛ぶ
// ので、同じ明るさの灰色から彩度を上げていって届く限界の色（色相を保つ）から探す。

constexpr float kRec709To2020[3][3] = {{0.627403896f, 0.329283038f, 0.043313066f},
                                       {0.069097289f, 0.919540395f, 0.011362316f},
                                       {0.016391439f, 0.088013308f, 0.895595253f}};
constexpr float kRec2020To709[3][3] = {{1.660491002f, -0.587641138f, -0.072849864f},
                                       {-0.124550475f, 1.132899897f, -0.008349422f},
                                       {-0.018150763f, -0.100578898f, 1.118729661f}};

inline float3 mul3(const float m[3][3], const float3& v) {
    return float3{m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z,
                  m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
                  m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z};
}

inline float srgbToLinear(float c) {
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}
// sRGB の符号化。0..1 の外へもそのまま延ばす（解く途中の誤差を滑らかにするため。
// 負は直線部分の延長、1 より上は曲線の延長）。
inline float linearToSrgbExt(float x) {
    return x <= 0.0031308f ? x * 12.92f : 1.055f * std::pow(x, 1.0f / 2.4f) - 0.055f;
}

// シーンの値 → 表示値（丸める前）。
struct Display {
    const ToneMapper* tm;
    float3 operator()(const float3& v) const {
        const float3 d = mul3(kRec2020To709, (*tm)(mul3(kRec709To2020, v)));
        return float3{linearToSrgbExt(d.x), linearToSrgbExt(d.y), linearToSrgbExt(d.z)};
    }
};

// 無彩色の曲線の逆（表示値の灰色 t → シーンの値）。解く出発点に使う。
struct GrayInverse {
    static constexpr int kN = 512;
    float table[kN];
    explicit GrayInverse(const Display& f) {
        for (int i = 0; i < kN; ++i) {
            const float t = float(i) / float(kN - 1);
            float lo = 0.0f, hi = kSceneMax;
            for (int it = 0; it < 36; ++it) {
                const float mid = 0.5f * (lo + hi);
                const float3 y = f(float3{mid, mid, mid});
                if ((y.x + y.y + y.z) / 3.0f < t) lo = mid;
                else hi = mid;
            }
            table[i] = 0.5f * (lo + hi);
        }
    }
    float operator()(float t) const {
        t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
        const float x = t * float(kN - 1);
        const int i = std::min(int(x), kN - 2);
        return table[i] + (table[i + 1] - table[i]) * (x - float(i));
    }
};

inline float3 clampScene(const float3& v) {
    return float3{std::min(std::max(v.x, 0.0f), kSceneMax), std::min(std::max(v.y, 0.0f), kSceneMax),
                  std::min(std::max(v.z, 0.0f), kSceneMax)};
}

// 表示値の誤差 |D(v) − c|² を v について小さくする（減衰つきのガウス・ニュートン法。
// 良くなる一歩だけを採るので、出発点より悪くはならない）。戻り値は残った誤差。
double refine(const Display& f, const float3& c, float3& v) {
    float3 r = f(v) - c;
    double err = double(dot(r, r));
    double lambda = 1e-3;
    for (int it = 0; it < 16 && err > 1e-9; ++it) {
        // ヤコビアン（列 = v の各成分を少し動かしたときの D の変化）。
        float3 col[3];
        const float3 base = r + c;
        for (int k = 0; k < 3; ++k) {
            const float h = std::max(1e-4f, 1e-3f * v[k]);
            float3 vp = v;
            vp[k] += h;
            col[k] = (f(vp) - base) / h;
        }
        double a[3][3], b[3];
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) a[i][j] = double(dot(col[i], col[j]));
            b[i] = -double(dot(col[i], r));
        }
        bool improved = false;
        for (int tries = 0; tries < 6 && !improved; ++tries) {
            double m[3][3];
            for (int i = 0; i < 3; ++i) {
                for (int j = 0; j < 3; ++j) m[i][j] = a[i][j];
                m[i][i] += lambda * (a[i][i] + 1e-12);
            }
            const double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
                               m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                               m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
            if (std::abs(det) > 1e-30) {
                const double dx = (b[0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
                                   m[0][1] * (b[1] * m[2][2] - m[1][2] * b[2]) +
                                   m[0][2] * (b[1] * m[2][1] - m[1][1] * b[2])) / det;
                const double dy = (m[0][0] * (b[1] * m[2][2] - m[1][2] * b[2]) -
                                   b[0] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                                   m[0][2] * (m[1][0] * b[2] - b[1] * m[2][0])) / det;
                const double dz = (m[0][0] * (m[1][1] * b[2] - b[1] * m[2][1]) -
                                   m[0][1] * (m[1][0] * b[2] - b[1] * m[2][0]) +
                                   b[0] * (m[1][0] * m[2][1] - m[1][1] * m[2][0])) / det;
                const float3 vn = clampScene(v + float3{float(dx), float(dy), float(dz)});
                const float3 rn = f(vn) - c;
                const double en = double(dot(rn, rn));
                if (en < err) {
                    const bool small = err - en < 1e-10;
                    v = vn;
                    r = rn;
                    err = en;
                    lambda = std::max(lambda * 0.3, 1e-9);
                    improved = !small;
                    if (small) return err;  // もう動かない
                    break;
                }
            }
            lambda *= 10.0;
        }
        if (!improved) break;
    }
    return err;
}

// 表示値 c になるシーンの値。出せない色は、表示値の誤差がいちばん小さい色。
float3 solveInverse(const Display& f, const float3& c, const GrayInverse& gray) {
    // 「届いた」と見なす誤差（表示値で 0.3 / 255）。
    constexpr double kReached = (0.3 / 255.0) * (0.3 / 255.0);
    // 1. そのまま解く（出せる色はここで終わる）。
    float3 v{gray(c.x), gray(c.y), gray(c.z)};
    const double err = refine(f, c, v);
    if (err <= kReached) return v;

    // 2. 出せない色: 同じ明るさの灰色から、色を c へ寄せていって届く限界まで進む
    //    （前の解から続けて解くので、色相を保ったまま滑らかにたどれる）。
    const float luma = 0.2126f * srgbToLinear(c.x) + 0.7152f * srgbToLinear(c.y) +
                       0.0722f * srgbToLinear(c.z);
    const float g0 = linearToSrgbExt(luma);
    const float3 grayC{g0, g0, g0};
    float3 vlo{gray(g0)};
    refine(f, grayC, vlo);
    float lo = 0.0f, hi = 1.0f;
    for (int i = 1; i <= 4; ++i) {
        const float sgm = float(i) * 0.25f;
        float3 vt = vlo;
        if (refine(f, grayC + (c - grayC) * sgm, vt) <= kReached) {
            lo = sgm;
            vlo = vt;
        } else {
            hi = sgm;
            break;
        }
    }
    for (int i = 0; i < 4 && lo < 1.0f; ++i) {
        const float sgm = 0.5f * (lo + hi);
        float3 vt = vlo;
        if (refine(f, grayC + (c - grayC) * sgm, vt) <= kReached) {
            lo = sgm;
            vlo = vt;
        } else {
            hi = sgm;
        }
    }
    // 3. そこから c そのものへ寄せる（明るさと彩度の釣り合いを誤差で決める）。
    float3 v2 = vlo;
    const double err2 = refine(f, c, v2);
    return err2 <= err ? v2 : v;
}

// 表示値（ガンマ）の格子 → シーンの値の 1/kLutGamma 乗（RGBA の half、r が最も内側）。
std::unique_ptr<half[]> buildInverseLut(RenderSettings::Tonemap tonemap) {
    const int n = kLutSize;
    std::unique_ptr<half[]> out(new half[std::size_t(n) * n * n * 4]);
    // rebuildColorGrading（RendererSettings.cpp）と同じ対応。
    LinearToneMapper linear;
    ACESToneMapper aces;
    ACESLegacyToneMapper acesLegacy;
    FilmicToneMapper filmic;
    PBRNeutralToneMapper pbrNeutral;
    AgxToneMapper agx(AgxToneMapper::AgxLook::NONE);
    const ToneMapper* tm = &acesLegacy;
    switch (tonemap) {
        case RenderSettings::Tonemap::Aces: tm = &aces; break;
        case RenderSettings::Tonemap::Filmic: tm = &filmic; break;
        case RenderSettings::Tonemap::Agx: tm = &agx; break;
        case RenderSettings::Tonemap::PbrNeutral: tm = &pbrNeutral; break;
        case RenderSettings::Tonemap::Linear: tm = &linear; break;
        case RenderSettings::Tonemap::AcesLegacy: break;
    }
    // リニアのトーンマップは 0..1 で恒等（合成の材質が表を引かずに sRGB の式で直す。
    // 表にも同じ値を入れておく）。
    const bool identity = tonemap == RenderSettings::Tonemap::Linear;
    const Display f{tm};
    std::unique_ptr<GrayInverse> gray;
    if (!identity) gray = std::make_unique<GrayInverse>(f);
    const float invGamma = 1.0f / kLutGamma;
    half* table = out.get();
    const GrayInverse* grayPtr = gray.get();
    // 格子の点どうしは独立なので、b の層ごとに分けて解く（トーンマッパーは状態を持たない）。
    const auto solveLayers = [=](int kb0, int kb1) {
        for (int kb = kb0; kb < kb1; ++kb) {
            std::size_t at = std::size_t(kb) * std::size_t(n) * std::size_t(n) * 4;
            for (int kg = 0; kg < n; ++kg) {
                for (int kr = 0; kr < n; ++kr) {
                    const float3 c{float(kr) / float(n - 1), float(kg) / float(n - 1),
                                   float(kb) / float(n - 1)};
                    const float3 v = identity ? float3{srgbToLinear(c.x), srgbToLinear(c.y),
                                                       srgbToLinear(c.z)}
                                              : solveInverse(f, c, *grayPtr);
                    table[at++] = half(std::pow(std::max(v.x, 0.0f), invGamma));
                    table[at++] = half(std::pow(std::max(v.y, 0.0f), invGamma));
                    table[at++] = half(std::pow(std::max(v.z, 0.0f), invGamma));
                    table[at++] = half(1.0f);
                }
            }
        }
    };
    const unsigned hw = std::thread::hardware_concurrency();
    const int threads = identity ? 1 : int(std::min(std::max(hw, 1u), 8u));
    if (threads <= 1) {
        solveLayers(0, n);
    } else {
        std::vector<std::thread> pool;
        pool.reserve(std::size_t(threads));
        for (int t = 0; t < threads; ++t) {
            pool.emplace_back(solveLayers, n * t / threads, n * (t + 1) / threads);
        }
        for (std::thread& th : pool) th.join();
    }
    return out;
}

// ---- 並べ替えの状態（実体 × 視点。ワーカーと共有）-----------------------------

struct Stream {
    // ワーカーが書き、描画スレッドが受け取る（Impl::mutex の下）。
    std::unique_ptr<float[]> orderResult;
    std::unique_ptr<uint8_t[]> colorResult;
    bool resultReady = false;

    // 以下は描画スレッドだけ。
    Texture* order = nullptr;   // 描く順（R32F）
    Texture* colors = nullptr;  // その視点の色（RGBA8。次数 0 の点群はモデルの物を使う）
    bool hasOrder = false;
    bool inFlight = false;
    bool requested = false;
    float3 requestedEye{0.0f, 0.0f, 0.0f};
};

struct Job {
    std::shared_ptr<Stream> stream;
    std::shared_ptr<const splat::SplatCloud> cloud;
    float eye[3] = {0.0f, 0.0f, 0.0f};
    bool colors = false;
    std::size_t texels = 0;
};

struct Model {
    std::string path;
    std::shared_ptr<splat::SplatCloud> cloud;  // 位置と色（並べ替え・球面調和に使う）
    Texture* centers = nullptr;
    Texture* scales = nullptr;
    Texture* quats = nullptr;
    Texture* staticColors = nullptr;  // 次数 0 の点群の色（視点に依らない）
    uint32_t texW = 0, texH = 0;
    uint32_t instanceCount = 1;
    float size = 0.0f;
    float sortThreshold = 0.0f;  // 視点がこれだけ動いたら並べ替え直す（モデルの単位）
    std::vector<std::size_t> freeInstances;
};

struct Instance {
    std::size_t model = 0;
    Entity entity;
    MaterialInstance* mi = nullptr;
    mat4f inverse;         // ワールド → モデル
    bool used = false;
    bool visible = false;  // 姿勢を受けていて、拡縮が 0 でない
    bool inScene = false;
    std::map<const void*, std::shared_ptr<Stream>> streams;  // 視点の鍵ごと
};

struct ViewState {
    uint32_t width = 0, height = 0;
    Texture* depth = nullptr;       // 深度の前パスの深度（スプラットが引く）
    Texture* depthColor = nullptr;  // 同じ描画先の色（使わない。描画先に色が要る）
    Texture* accum = nullptr;       // 重ねたスプラット（表示値の乗算済みの色 + 覆った割合）
    Texture* accumDepth = nullptr;  // 同じ描画先の深度（使わない）
    RenderTarget* depthTarget = nullptr;
    RenderTarget* accumTarget = nullptr;
    View* depthView = nullptr;
    View* accumView = nullptr;
    MaterialInstance* compositeMi = nullptr;
    // 最後に prepareView がこのビューの描画先を使った時刻（releaseIdleViews が見る）。
    std::chrono::steady_clock::time_point lastUsed{};
};

// 描画先を使わないままこの時間が経ったビューは、描画先ごと返す（1080p で 1 ビュー約 41 MB。
// スプラットを消した・隠した後や、誰も見なくなったカメラのぶんが残り続けないように）。
// また使うときは ensureView が作り直す（中身は毎フレーム描き直すので絵は変わらない）。
constexpr std::chrono::seconds kViewIdleRelease{10};

}  // namespace

struct SplatRenderer::Impl {
    Engine& engine;
    Scene& mainScene;
    uint8_t compositeLayer;

    Material* splatMaterial = nullptr;
    Material* compositeMaterial = nullptr;
    Scene* splatScene = nullptr;
    VertexBuffer* quadVb = nullptr;
    IndexBuffer* quadIb = nullptr;
    // まだ中身の無いサンプラへ付けておく 1×1 のテクスチャ。
    Texture* dummyOrder = nullptr;
    Texture* dummyColors = nullptr;

    // 合成の四角（主のシーン。最初にスプラットを描くときに作る）。
    Entity compositeEntity;
    VertexBuffer* compositeVb = nullptr;
    IndexBuffer* compositeIb = nullptr;
    MaterialInstance* compositeCurrent = nullptr;  // いま四角に付いている材質インスタンス
    bool compositeBuilt = false;

    // 逆トーンマップの表。最初の 1 回だけその場で作り、以後の切り替えは別スレッドで作って
    // できたら送る（作るのに最大 0.2 秒かかる。描画スレッドを止めると、その直後のフレームが
    // 間を空けずに続き、Filament の readPixels の後始末と次の readPixels が重なりやすくなる）。
    // 一度作った表は覚えておく（トーンマップは 6 種類）。
    static constexpr int kTonemapCount = 6;
    Texture* lut = nullptr;
    int lutShown = -1;  // いまテクスチャに入っている表のトーンマップ（-1 = まだ無い）
    std::unique_ptr<half[]> lutCache[kTonemapCount];  // 描画スレッドだけ
    std::thread lutThread;
    std::mutex lutMutex;  // 以下 4 つ
    std::unique_ptr<half[]> lutDone;
    int lutDoneFor = -1;
    double lutDoneMs = 0.0;
    bool lutBusy = false;
    RenderSettings::Tonemap tonemap = RenderSettings::Tonemap::AcesLegacy;
    bool postProcess = true;

    std::vector<Model> models;
    std::vector<Instance> instances;
    std::unordered_map<const View*, ViewState> views;

    // ワーカー。
    std::thread worker;
    std::mutex mutex;
    std::condition_variable wake;
    std::condition_variable done;
    std::deque<Job> jobs;
    bool quit = false;

    Impl(Engine& e, Scene& scene, uint8_t layer)
        : engine(e), mainScene(scene), compositeLayer(layer) {}

    void workerLoop();
    void buildQuadMesh();
    void ensureLut();
    void uploadLut(int which, double ms);
    ViewState& ensureView(const View& view, uint32_t w, uint32_t h);
    void destroyViewTargets(ViewState& vs);
    void destroyView(ViewState& vs);
    void releaseIdleViews();
    void showComposite(MaterialInstance* mi);
    void destroyComposite();
    void destroyStream(Instance& inst, Stream& st);
    void takeResult(const Model& m, Stream& st);
    void submit(const Model& m, const std::shared_ptr<Stream>& st, const float3& eye);
    void waitFor(Stream& st);
    void pump(const Model& m, const std::shared_ptr<Stream>& st, const float3& eye, bool wait);
    bool anyVisible() const;
};

// ---- ワーカー（並べ替えと色）----------------------------------------------------

void SplatRenderer::Impl::workerLoop() {
    splat::SortScratch scratch;
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(mutex);
            wake.wait(lock, [this] { return quit || !jobs.empty(); });
            if (quit) return;
            job = std::move(jobs.front());
            jobs.pop_front();
        }
        std::unique_ptr<float[]> order;
        std::unique_ptr<uint8_t[]> colors;
        try {
            const std::size_t count = job.cloud->count;
            // テクスチャ全体ぶん（余りは 0）= そのまま 1 回で送れる。
            order.reset(new float[job.texels]);
            splat::sortBackToFront(*job.cloud, job.eye, order.get(), scratch);
            std::fill(order.get() + count, order.get() + job.texels, 0.0f);
            if (job.colors) {
                colors.reset(new uint8_t[job.texels * 4]);
                splat::evaluateColors(*job.cloud, job.eye, colors.get());
                std::fill(colors.get() + count * 4, colors.get() + job.texels * 4, uint8_t(0));
            }
        } catch (...) {
            // メモリ不足のほか、色の計算のスレッドを起こせないとき（system_error）も
            // ここで受ける。受けないとワーカーの外へ抜けてプロセスごと落ちる。
            order.reset();  // 結果なし（前の並びのまま描く）
            colors.reset();
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            job.stream->orderResult = std::move(order);
            job.stream->colorResult = std::move(colors);
            job.stream->resultReady = true;
        }
        done.notify_all();
    }
}

void SplatRenderer::Impl::takeResult(const Model& m, Stream& st) {
    std::unique_ptr<float[]> order;
    std::unique_ptr<uint8_t[]> colors;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!st.resultReady) return;
        st.resultReady = false;
        order = std::move(st.orderResult);
        colors = std::move(st.colorResult);
    }
    st.inFlight = false;
    if (!order) return;  // メモリ不足で作れなかった
    const std::size_t texels = std::size_t(m.texW) * m.texH;
    if (!st.order) st.order = makeTexture(engine, m.texW, m.texH, Texture::InternalFormat::R32F);
    st.order->setImage(engine, 0,
                       ownedPixels(std::move(order), texels, Texture::Format::R, Texture::Type::FLOAT));
    if (colors) {
        if (!st.colors) {
            st.colors = makeTexture(engine, m.texW, m.texH, Texture::InternalFormat::RGBA8);
        }
        st.colors->setImage(engine, 0,
                            ownedPixels(std::move(colors), texels * 4, Texture::Format::RGBA,
                                        Texture::Type::UBYTE));
    }
    st.hasOrder = true;
}

void SplatRenderer::Impl::submit(const Model& m, const std::shared_ptr<Stream>& st,
                                 const float3& eye) {
    Job job;
    job.stream = st;
    job.cloud = m.cloud;
    job.eye[0] = eye.x;
    job.eye[1] = eye.y;
    job.eye[2] = eye.z;
    job.colors = m.cloud->shCoeffs > 0;
    job.texels = std::size_t(m.texW) * m.texH;
    st->inFlight = true;
    st->requested = true;
    st->requestedEye = eye;
    {
        std::lock_guard<std::mutex> lock(mutex);
        jobs.push_back(std::move(job));
    }
    wake.notify_one();
}

void SplatRenderer::Impl::waitFor(Stream& st) {
    std::unique_lock<std::mutex> lock(mutex);
    done.wait(lock, [&st] { return st.resultReady; });
}

// できた結果を受け取り、視点が動いていれば次を頼む。wait = 今の視点の結果ができるまで待つ。
void SplatRenderer::Impl::pump(const Model& m, const std::shared_ptr<Stream>& sp,
                               const float3& eye, bool wait) {
    Stream& st = *sp;
    takeResult(m, st);
    const auto moved = [&] {
        return !st.requested || length(eye - st.requestedEye) > m.sortThreshold;
    };
    if (wait) {
        if (st.inFlight) {
            waitFor(st);
            takeResult(m, st);
        }
        if (moved()) {
            submit(m, sp, eye);
            waitFor(st);
            takeResult(m, st);
        }
    } else if (!st.inFlight && moved()) {
        submit(m, sp, eye);
    }
}

// ---- 入れ物 --------------------------------------------------------------------

void SplatRenderer::Impl::buildQuadMesh() {
    std::vector<float3> verts(std::size_t(kQuadsPerInstance) * 4);
    std::vector<uint16_t> indices(std::size_t(kQuadsPerInstance) * 6);
    for (uint32_t q = 0; q < kQuadsPerInstance; ++q) {
        const float z = float(q);
        const std::size_t v = std::size_t(q) * 4;
        verts[v + 0] = {-1.0f, -1.0f, z};
        verts[v + 1] = {1.0f, -1.0f, z};
        verts[v + 2] = {1.0f, 1.0f, z};
        verts[v + 3] = {-1.0f, 1.0f, z};
        const std::size_t i = std::size_t(q) * 6;
        const uint16_t b = uint16_t(v);
        indices[i + 0] = b;
        indices[i + 1] = uint16_t(b + 1);
        indices[i + 2] = uint16_t(b + 2);
        indices[i + 3] = b;
        indices[i + 4] = uint16_t(b + 2);
        indices[i + 5] = uint16_t(b + 3);
    }
    quadVb = VertexBuffer::Builder()
                 .vertexCount(uint32_t(verts.size()))
                 .bufferCount(1)
                 .attribute(VertexAttribute::POSITION, 0, VertexBuffer::AttributeType::FLOAT3, 0,
                            sizeof(float3))
                 .build(engine);
    quadVb->setBufferAt(engine, 0, copyToDescriptor(verts.data(), verts.size()));
    quadIb = IndexBuffer::Builder()
                 .indexCount(uint32_t(indices.size()))
                 .bufferType(IndexBuffer::IndexType::USHORT)
                 .build(engine);
    quadIb->setBuffer(engine, copyToDescriptor(indices.data(), indices.size()));
}

void SplatRenderer::Impl::uploadLut(int which, double ms) {
    const uint32_t n = uint32_t(kLutSize);
    const std::size_t count = std::size_t(n) * n * n * 4;
    if (!lut) {
        lut = Texture::Builder()
                  .width(n)
                  .height(n)
                  .depth(n)
                  .levels(1)
                  .sampler(Texture::Sampler::SAMPLER_3D)
                  .format(Texture::InternalFormat::RGBA16F)
                  .build(engine);
    }
    // 覚えている表は残し、写しを送る（送った配列は Filament が使い終えたら解放する）。
    std::unique_ptr<half[]> copy(new half[count]);
    std::copy(lutCache[which].get(), lutCache[which].get() + count, copy.get());
    lut->setImage(engine, 0, 0, 0, 0, n, n, n,
                  ownedPixels(std::move(copy), count, Texture::Format::RGBA, Texture::Type::HALF));
    lutShown = which;
    if (ms >= 0.0) LOGI("splat", "inverse tone-map table rebuilt (%.0f ms)", ms);
}

void SplatRenderer::Impl::ensureLut() {
    // 別スレッドでできた表を受け取る。
    {
        std::unique_lock<std::mutex> lock(lutMutex);
        if (lutDone) {
            const int which = lutDoneFor;
            const double ms = lutDoneMs;
            lutCache[which] = std::move(lutDone);
            lutBusy = false;
            lock.unlock();
            if (lutThread.joinable()) lutThread.join();
            if (which == int(tonemap)) uploadLut(which, ms);
        }
    }
    const int want = int(tonemap);
    if (lutShown == want) return;
    if (lutCache[want]) {
        uploadLut(want, -1.0);
        return;
    }
    if (lutShown < 0) {
        // 最初の 1 回（中身の無いテクスチャで描かない）。
        const auto t0 = std::chrono::steady_clock::now();
        lutCache[want] = buildInverseLut(tonemap);
        uploadLut(want, std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - t0).count());
        return;
    }
    // 切り替え: できるまでは前の表のまま描く（その間だけスプラットの色が少しずれる）。
    {
        std::lock_guard<std::mutex> lock(lutMutex);
        if (lutBusy) return;  // 前の頼みが終わってから（終わったら上で受け取って頼み直す）
        lutBusy = true;
    }
    if (lutThread.joinable()) lutThread.join();
    const RenderSettings::Tonemap which = tonemap;
    try {
        lutThread = std::thread([this, which] {
            const auto t0 = std::chrono::steady_clock::now();
            std::unique_ptr<half[]> data;
            try {
                data = buildInverseLut(which);
            } catch (...) {
                // 作れなかった（メモリ不足・スレッドを起こせない）: 前の表のまま。
            }
            const double ms = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - t0).count();
            std::lock_guard<std::mutex> lock(lutMutex);
            if (data) {
                lutDone = std::move(data);
                lutDoneFor = int(which);
                lutDoneMs = ms;
            } else {
                lutBusy = false;
            }
        });
    } catch (...) {
        // スレッドを起こせなかった: 頼みを取り下げる（立てたままだと二度と作り直さない）。
        // 前の表のまま描く。
        std::lock_guard<std::mutex> lock(lutMutex);
        lutBusy = false;
    }
}

void SplatRenderer::Impl::destroyViewTargets(ViewState& vs) {
    if (vs.depthView) vs.depthView->setRenderTarget(nullptr);
    if (vs.accumView) vs.accumView->setRenderTarget(nullptr);
    if (vs.depthTarget) engine.destroy(vs.depthTarget);
    if (vs.accumTarget) engine.destroy(vs.accumTarget);
    vs.depthTarget = vs.accumTarget = nullptr;
    if (vs.depth) engine.destroy(vs.depth);
    if (vs.depthColor) engine.destroy(vs.depthColor);
    if (vs.accum) engine.destroy(vs.accum);
    if (vs.accumDepth) engine.destroy(vs.accumDepth);
    vs.depth = vs.depthColor = vs.accum = vs.accumDepth = nullptr;
}

void SplatRenderer::Impl::destroyView(ViewState& vs) {
    // 合成の四角がこのビューの材質インスタンスを使っていたら、四角ごと作り直す。
    if (compositeBuilt && compositeCurrent == vs.compositeMi) destroyComposite();
    // 実体の材質インスタンスが深度のテクスチャを指したままにしない。
    for (Instance& inst : instances) {
        if (inst.mi) inst.mi->setParameter("sceneDepth", dummyOrder, nearestSampler());
    }
    if (vs.compositeMi) engine.destroy(vs.compositeMi);
    vs.compositeMi = nullptr;
    if (vs.depthView) engine.destroy(vs.depthView);
    if (vs.accumView) engine.destroy(vs.accumView);
    vs.depthView = vs.accumView = nullptr;
    destroyViewTargets(vs);
}

// しばらく描画先を使っていないビューの状態を捨てる。prepareView の頭（そのビューの
// beginFrame の前 = どのビューのフレームの中でもない所。RENDER スレッド）で呼ぶ。捨て方は
// releaseView と同じ destroyView（合成の四角と実体の材質がこのビューのテクスチャを指した
// ままにしない → ビューから描画先を外す → 描画先とテクスチャを壊す、の順）。並べ替えの
// 状態（Instance::streams）は残す（視点の鍵ごとで、描画先とは別の持ち物）。
void SplatRenderer::Impl::releaseIdleViews() {
    if (views.empty()) return;
    const auto now = std::chrono::steady_clock::now();
    for (auto it = views.begin(); it != views.end();) {
        if (now - it->second.lastUsed <= kViewIdleRelease) {
            ++it;
            continue;
        }
        LOGI("splat", "released the render targets of an idle view (%ux%u)", it->second.width,
             it->second.height);
        destroyView(it->second);
        it = views.erase(it);
    }
}

ViewState& SplatRenderer::Impl::ensureView(const View& view, uint32_t w, uint32_t h) {
    ViewState& vs = views[&view];
    if (vs.depthView && vs.width == w && vs.height == h) return vs;

    if (!vs.depthView) {
        vs.depthView = engine.createView();
        vs.depthView->setScene(&mainScene);
        // 深度を描画先に残すには後処理を切る（Filament の RenderTarget の約束）。影と
        // 画面空間の屈折は深度に関係しないので切る（速くする）。
        vs.depthView->setPostProcessingEnabled(false);
        vs.depthView->setShadowingEnabled(false);
        vs.depthView->setScreenSpaceRefractionEnabled(false);

        vs.accumView = engine.createView();
        vs.accumView->setScene(splatScene);
        vs.accumView->setPostProcessingEnabled(false);
        vs.accumView->setShadowingEnabled(false);
        vs.accumView->setScreenSpaceRefractionEnabled(false);

        vs.compositeMi = compositeMaterial->createInstance();
    } else {
        for (Instance& inst : instances) {
            if (inst.mi) inst.mi->setParameter("sceneDepth", dummyOrder, nearestSampler());
        }
        destroyViewTargets(vs);
    }
    vs.width = w;
    vs.height = h;

    using Usage = Texture::Usage;
    vs.depth = makeTexture(engine, w, h, Texture::InternalFormat::DEPTH32F,
                           Usage::DEPTH_ATTACHMENT | Usage::SAMPLEABLE);
    vs.depthColor = makeTexture(engine, w, h, Texture::InternalFormat::RGBA8,
                                Usage::COLOR_ATTACHMENT | Usage::SAMPLEABLE);
    vs.accum = makeTexture(engine, w, h, Texture::InternalFormat::RGBA16F,
                           Usage::COLOR_ATTACHMENT | Usage::SAMPLEABLE);
    vs.accumDepth = makeTexture(engine, w, h, Texture::InternalFormat::DEPTH32F,
                                Usage::DEPTH_ATTACHMENT);
    vs.depthTarget = RenderTarget::Builder()
                         .texture(RenderTarget::AttachmentPoint::COLOR, vs.depthColor)
                         .texture(RenderTarget::AttachmentPoint::DEPTH, vs.depth)
                         .build(engine);
    vs.accumTarget = RenderTarget::Builder()
                         .texture(RenderTarget::AttachmentPoint::COLOR, vs.accum)
                         .texture(RenderTarget::AttachmentPoint::DEPTH, vs.accumDepth)
                         .build(engine);
    vs.depthView->setRenderTarget(vs.depthTarget);
    vs.depthView->setViewport({0, 0, w, h});
    vs.accumView->setRenderTarget(vs.accumTarget);
    vs.accumView->setViewport({0, 0, w, h});
    vs.compositeMi->setParameter("accum", vs.accum, linearSampler());
    vs.compositeMi->setParameter("inverse", lut, linearSampler());
    return vs;
}

void SplatRenderer::Impl::showComposite(MaterialInstance* mi) {
    auto& rm = engine.getRenderableManager();
    if (!compositeBuilt) {
        // 画面の座標そのものの四角（vertexDomain : device。z = 0 = 奥行きの真ん中）。
        const float3 quad[4] = {
            {-1.0f, -1.0f, 0.0f}, {1.0f, -1.0f, 0.0f}, {1.0f, 1.0f, 0.0f}, {-1.0f, 1.0f, 0.0f}};
        const uint16_t indices[6] = {0, 1, 2, 0, 2, 3};
        compositeVb = VertexBuffer::Builder()
                          .vertexCount(4)
                          .bufferCount(1)
                          .attribute(VertexAttribute::POSITION, 0,
                                     VertexBuffer::AttributeType::FLOAT3, 0, sizeof(float3))
                          .build(engine);
        compositeVb->setBufferAt(engine, 0, copyToDescriptor(quad, 4));
        compositeIb = IndexBuffer::Builder()
                          .indexCount(6)
                          .bufferType(IndexBuffer::IndexType::USHORT)
                          .build(engine);
        compositeIb->setBuffer(engine, copyToDescriptor(indices, 6));
        compositeEntity = EntityManager::get().create();
        // priority 0 = 半透明の物のいちばん最初（既定は 4）。粒子・水・UI の板は
        // この上に描かれる。
        RenderableManager::Builder(1)
            .boundingBox({{0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}})
            .geometry(0, RenderableManager::PrimitiveType::TRIANGLES, compositeVb, compositeIb, 0, 6)
            .material(0, mi)
            .culling(false)
            .castShadows(false)
            .receiveShadows(false)
            .priority(0)
            .build(engine, compositeEntity);
        rm.setLayerMask(rm.getInstance(compositeEntity), 0xFF, compositeLayer);
        mainScene.addEntity(compositeEntity);
        compositeBuilt = true;
        compositeCurrent = mi;
        return;
    }
    if (compositeCurrent != mi) {
        rm.setMaterialInstanceAt(rm.getInstance(compositeEntity), 0, mi);
        compositeCurrent = mi;
    }
}

void SplatRenderer::Impl::destroyComposite() {
    if (!compositeBuilt) return;
    mainScene.remove(compositeEntity);
    engine.destroy(compositeEntity);
    EntityManager::get().destroy(compositeEntity);
    compositeEntity = {};
    engine.destroy(compositeVb);
    engine.destroy(compositeIb);
    compositeVb = nullptr;
    compositeIb = nullptr;
    compositeCurrent = nullptr;
    compositeBuilt = false;
}

void SplatRenderer::Impl::destroyStream(Instance& inst, Stream& st) {
    // 材質インスタンスが壊すテクスチャを指したままにしない。
    if (inst.mi) {
        const Model& m = models[inst.model];
        inst.mi->setParameter("order", dummyOrder, nearestSampler());
        inst.mi->setParameter("colors", m.staticColors ? m.staticColors : dummyColors,
                              nearestSampler());
    }
    if (st.order) engine.destroy(st.order);
    if (st.colors) engine.destroy(st.colors);
    st.order = st.colors = nullptr;
    st.hasOrder = false;
}

bool SplatRenderer::Impl::anyVisible() const {
    for (const Instance& inst : instances) {
        if (inst.used && inst.visible) return true;
    }
    return false;
}

// ---- 公開 API -------------------------------------------------------------------

SplatRenderer::SplatRenderer(Engine& engine, Scene& mainScene, uint8_t compositeLayer)
    : impl_(std::make_unique<Impl>(engine, mainScene, compositeLayer)) {
    Impl& d = *impl_;
    d.splatMaterial = loadMaterialPackage(engine, "splat.filamat", "splat material");
    try {
        d.compositeMaterial =
            loadMaterialPackage(engine, "splat_composite.filamat", "splat composite material");
    } catch (...) {
        engine.destroy(d.splatMaterial);
        throw;
    }
    d.splatScene = engine.createScene();
    d.buildQuadMesh();
    d.dummyOrder = makeTexture(engine, 1, 1, Texture::InternalFormat::R32F);
    {
        std::unique_ptr<float[]> zero(new float[1]{0.0f});
        d.dummyOrder->setImage(
            engine, 0, ownedPixels(std::move(zero), 1, Texture::Format::R, Texture::Type::FLOAT));
    }
    d.dummyColors = makeTexture(engine, 1, 1, Texture::InternalFormat::RGBA8);
    {
        std::unique_ptr<uint8_t[]> zero(new uint8_t[4]{0, 0, 0, 0});
        d.dummyColors->setImage(
            engine, 0, ownedPixels(std::move(zero), 4, Texture::Format::RGBA, Texture::Type::UBYTE));
    }
    d.worker = std::thread([&d] { d.workerLoop(); });
}

SplatRenderer::~SplatRenderer() {
    Impl& d = *impl_;
    {
        std::lock_guard<std::mutex> lock(d.mutex);
        d.quit = true;
        d.jobs.clear();
    }
    d.wake.notify_all();
    if (d.worker.joinable()) d.worker.join();
    if (d.lutThread.joinable()) d.lutThread.join();

    Engine& engine = d.engine;
    for (auto& entry : d.views) d.destroyView(entry.second);
    d.views.clear();
    d.destroyComposite();
    for (Instance& inst : d.instances) {
        for (auto& entry : inst.streams) d.destroyStream(inst, *entry.second);
        inst.streams.clear();
        if (inst.inScene) d.splatScene->remove(inst.entity);
        engine.destroy(inst.entity);
        EntityManager::get().destroy(inst.entity);
        if (inst.mi) engine.destroy(inst.mi);
    }
    d.instances.clear();
    for (Model& m : d.models) {
        if (m.centers) engine.destroy(m.centers);
        if (m.scales) engine.destroy(m.scales);
        if (m.quats) engine.destroy(m.quats);
        if (m.staticColors) engine.destroy(m.staticColors);
    }
    d.models.clear();
    if (d.lut) engine.destroy(d.lut);
    if (d.dummyOrder) engine.destroy(d.dummyOrder);
    if (d.dummyColors) engine.destroy(d.dummyColors);
    if (d.quadVb) engine.destroy(d.quadVb);
    if (d.quadIb) engine.destroy(d.quadIb);
    if (d.splatScene) engine.destroy(d.splatScene);
    if (d.compositeMaterial) engine.destroy(d.compositeMaterial);
    if (d.splatMaterial) engine.destroy(d.splatMaterial);
}

bool SplatRenderer::handles(const std::string& path) { return splat::isSplatFileName(path); }

std::size_t SplatRenderer::loadModel(const std::string& pathIn) {
    Impl& d = *impl_;
    const std::string path = wizengine::assetPath(pathIn);
    for (std::size_t i = 0; i < d.models.size(); ++i) {
        if (d.models[i].path == path) return i;  // 同じファイルは 1 回だけ
    }

    const auto t0 = std::chrono::steady_clock::now();
    auto cloud = std::make_shared<splat::SplatCloud>();
    std::string reason;
    std::vector<std::string> notes;
    if (!splat::loadSplatPly(utf8Path(path), splat::LoadOptions{}, *cloud, reason, &notes)) {
        throw wizengine::AssetError(path, reason);
    }
    for (const std::string& n : notes) LOGW("splat", "'%s': %s", path.c_str(), n.c_str());

    Model m;
    m.path = path;
    const std::size_t count = cloud->count;
    m.texW = textureWidthFor(count);
    m.texH = uint32_t((count + m.texW - 1) / m.texW);
    m.instanceCount = uint32_t((count + kQuadsPerInstance - 1) / kQuadsPerInstance);
    const std::size_t texels = std::size_t(m.texW) * m.texH;

    try {
        // 中心（RGBA32F）・大きさと不透明度（RGBA16F）・向き（RGBA16F）。余りのテクセルは 0。
        std::unique_ptr<float[]> centers(new float[texels * 4]());
        std::unique_ptr<half[]> scales(new half[texels * 4]());
        std::unique_ptr<half[]> quats(new half[texels * 4]());
        for (std::size_t i = 0; i < count; ++i) {
            centers[i * 4 + 0] = cloud->positions[i * 3 + 0];
            centers[i * 4 + 1] = cloud->positions[i * 3 + 1];
            centers[i * 4 + 2] = cloud->positions[i * 3 + 2];
            centers[i * 4 + 3] = 1.0f;
            scales[i * 4 + 0] = half(cloud->scales[i * 3 + 0]);
            scales[i * 4 + 1] = half(cloud->scales[i * 3 + 1]);
            scales[i * 4 + 2] = half(cloud->scales[i * 3 + 2]);
            scales[i * 4 + 3] = half(cloud->opacity[i]);
            quats[i * 4 + 0] = half(cloud->rotations[i * 4 + 0]);
            quats[i * 4 + 1] = half(cloud->rotations[i * 4 + 1]);
            quats[i * 4 + 2] = half(cloud->rotations[i * 4 + 2]);
            quats[i * 4 + 3] = half(cloud->rotations[i * 4 + 3]);
        }
        std::unique_ptr<uint8_t[]> staticColors;
        if (cloud->shCoeffs == 0) {
            // 次数 0 = 色は視点に依らない。1 回だけ作って全部の視点で使う。
            staticColors.reset(new uint8_t[texels * 4]());
            const float eye[3] = {0.0f, 0.0f, 0.0f};
            splat::evaluateColors(*cloud, eye, staticColors.get());
        }

        m.centers = makeTexture(d.engine, m.texW, m.texH, Texture::InternalFormat::RGBA32F);
        m.centers->setImage(d.engine, 0,
                            ownedPixels(std::move(centers), texels * 4, Texture::Format::RGBA,
                                        Texture::Type::FLOAT));
        m.scales = makeTexture(d.engine, m.texW, m.texH, Texture::InternalFormat::RGBA16F);
        m.scales->setImage(d.engine, 0,
                           ownedPixels(std::move(scales), texels * 4, Texture::Format::RGBA,
                                       Texture::Type::HALF));
        m.quats = makeTexture(d.engine, m.texW, m.texH, Texture::InternalFormat::RGBA16F);
        m.quats->setImage(d.engine, 0,
                          ownedPixels(std::move(quats), texels * 4, Texture::Format::RGBA,
                                      Texture::Type::HALF));
        if (staticColors) {
            m.staticColors = makeTexture(d.engine, m.texW, m.texH, Texture::InternalFormat::RGBA8);
            m.staticColors->setImage(d.engine, 0,
                                     ownedPixels(std::move(staticColors), texels * 4,
                                                 Texture::Format::RGBA, Texture::Type::UBYTE));
        }
    } catch (const std::bad_alloc&) {
        if (m.centers) d.engine.destroy(m.centers);
        if (m.scales) d.engine.destroy(m.scales);
        if (m.quats) d.engine.destroy(m.quats);
        if (m.staticColors) d.engine.destroy(m.staticColors);
        throw wizengine::AssetError(path, "not enough memory to load the splats");
    }

    // GPU へ送った後は CPU 側に要らない物を手放す（位置と色の係数だけ残す）。
    std::vector<float>().swap(cloud->scales);
    std::vector<float>().swap(cloud->rotations);
    std::vector<float>().swap(cloud->opacity);
    if (cloud->shCoeffs == 0) std::vector<float>().swap(cloud->dc);

    float extent[3];
    float diag2 = 0.0f;
    for (int k = 0; k < 3; ++k) {
        extent[k] = cloud->coreMax[k] - cloud->coreMin[k];
        diag2 += extent[k] * extent[k];
    }
    m.size = std::max(extent[0], std::max(extent[1], extent[2]));
    // 視点が「外れ値を除いた範囲の半径の 0.4%」動いたら並べ替え直す（5 m の部屋で 1 cm）。
    m.sortThreshold = std::max(0.5f * std::sqrt(diag2) * 0.004f, 1e-6f);
    m.cloud = std::move(cloud);

    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    LOGI("splat", "loaded '%s': %zu splats, SH degree %d%s, size %.4f (%.0f ms)", path.c_str(),
         count, m.cloud->shDegree, m.cloud->compressed ? ", compressed" : "", m.size, ms);
    d.models.push_back(std::move(m));
    return d.models.size() - 1;
}

float SplatRenderer::modelSize(std::size_t modelId) const {
    return modelId < impl_->models.size() ? impl_->models[modelId].size : 0.0f;
}

std::size_t SplatRenderer::createInstance(std::size_t modelId) {
    Impl& d = *impl_;
    if (modelId >= d.models.size()) return kInvalid;
    Model& m = d.models[modelId];
    std::size_t index = 0;
    if (!m.freeInstances.empty()) {
        index = m.freeInstances.back();
        m.freeInstances.pop_back();
    } else {
        index = d.instances.size();
        d.instances.emplace_back();
        Instance& inst = d.instances[index];
        inst.model = modelId;
        inst.mi = d.splatMaterial->createInstance();
        const TextureSampler nearest = nearestSampler();
        inst.mi->setParameter("centers", m.centers, nearest);
        inst.mi->setParameter("scales", m.scales, nearest);
        inst.mi->setParameter("quats", m.quats, nearest);
        inst.mi->setParameter("colors", m.staticColors ? m.staticColors : d.dummyColors, nearest);
        inst.mi->setParameter("order", d.dummyOrder, nearest);
        inst.mi->setParameter("sceneDepth", d.dummyOrder, nearest);
        // 並べ替えができるまでは数 0 = 何も描かない。
        inst.mi->setParameter("info",
                              float4{0.0f, float(m.texW), float(kQuadsPerInstance), 0.05f});
        inst.mi->setParameter("tint", float4{0.0f, 0.0f, 0.0f, 0.0f});
        inst.mi->setParameter("options", float4{1.0f, 1.0f, 0.0f, 0.0f});
        inst.entity = EntityManager::get().create();
        // 頂点はシェーダが動かすので、境界の箱では切らない（culling(false)）。
        RenderableManager::Builder(1)
            .boundingBox({{0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}})
            .geometry(0, RenderableManager::PrimitiveType::TRIANGLES, d.quadVb, d.quadIb, 0,
                      kQuadsPerInstance * 6)
            .material(0, inst.mi)
            .culling(false)
            .castShadows(false)
            .receiveShadows(false)
            .instances(m.instanceCount)
            .build(d.engine, inst.entity);
        setEntityTransform(d.engine, inst.entity, mat4f::scaling(float3{0.0f}));
    }
    Instance& inst = d.instances[index];
    inst.used = true;
    inst.visible = false;
    auto& rm = d.engine.getRenderableManager();
    rm.setLayerMask(rm.getInstance(inst.entity), 0xFF, kHiddenLayer);
    if (!inst.inScene) {
        d.splatScene->addEntity(inst.entity);
        inst.inScene = true;
    }
    return index;
}

void SplatRenderer::releaseInstance(std::size_t index) {
    Impl& d = *impl_;
    if (index >= d.instances.size()) return;
    Instance& inst = d.instances[index];
    if (!inst.used) return;  // 二重に返さない
    inst.used = false;
    inst.visible = false;
    for (auto& entry : inst.streams) d.destroyStream(inst, *entry.second);
    inst.streams.clear();
    if (inst.inScene) {
        d.splatScene->remove(inst.entity);
        inst.inScene = false;
    }
    inst.mi->setParameter("tint", float4{0.0f, 0.0f, 0.0f, 0.0f});
    d.models[inst.model].freeInstances.push_back(index);
}

void SplatRenderer::setInstanceTransform(std::size_t index, const mat4f& transform) {
    Impl& d = *impl_;
    if (index >= d.instances.size()) return;
    Instance& inst = d.instances[index];
    if (!inst.used) return;
    setEntityTransform(d.engine, inst.entity, transform);
    const float3 a = transform[0].xyz, b = transform[1].xyz, c = transform[2].xyz;
    const float det = dot(a, cross(b, c));
    inst.visible = std::isfinite(det) && std::abs(det) > 1e-18f;
    if (inst.visible) inst.inverse = inverse(transform);
}

void SplatRenderer::setInstanceTint(std::size_t index, const float3& color, float amount) {
    Impl& d = *impl_;
    if (index >= d.instances.size()) return;
    Instance& inst = d.instances[index];
    if (!inst.mi) return;
    const float a = amount < 0.0f ? 0.0f : (amount > 1.0f ? 1.0f : amount);
    // 掴んだ / 選んだ物の目印。色を 3 割ほどハイライトの色へ寄せる。
    inst.mi->setParameter("tint", float4{color.x, color.y, color.z, a * 0.3f});
}

void SplatRenderer::setRenderSettings(const RenderSettings& settings) {
    Impl& d = *impl_;
    d.tonemap = settings.tonemap;  // 表は次の prepareView（ensureLut）が合わせる
    d.postProcess = settings.postProcess;
}

bool SplatRenderer::prepareView(View& view, const void* sortKey, bool wait,
                                const double3* sortEye) {
    Impl& d = *impl_;
    // 使われなくなったビューの描画先を返す（見えるスプラットが無いときも通る所で）。
    d.releaseIdleViews();
    if (!d.anyVisible()) return false;
    const Viewport& vp = view.getViewport();
    if (vp.width == 0 || vp.height == 0) return false;

    d.ensureLut();
    ViewState& vs = d.ensureView(view, vp.width, vp.height);
    vs.lastUsed = std::chrono::steady_clock::now();
    Camera& camera = view.getCamera();
    const double3 eyeWorld = sortEye ? *sortEye : camera.getPosition();
    // 視点のすぐ手前のスプラットは描かない（画面いっぱいの四角になって重いだけ）。
    const float nearClip = std::max(float(camera.getNear()) * 2.0f, 0.02f);

    auto& rm = d.engine.getRenderableManager();
    const TextureSampler nearest = nearestSampler();
    bool any = false;
    for (Instance& inst : d.instances) {
        if (!inst.used) continue;
        bool ready = false;
        if (inst.visible) {
            const Model& m = d.models[inst.model];
            const float4 e = inst.inverse * float4{float(eyeWorld.x), float(eyeWorld.y),
                                                   float(eyeWorld.z), 1.0f};
            std::shared_ptr<Stream>& sp = inst.streams[sortKey];
            if (!sp) sp = std::make_shared<Stream>();
            d.pump(m, sp, float3{e.x, e.y, e.z}, wait);
            ready = sp->hasOrder && (m.staticColors || sp->colors);
            if (ready) {
                inst.mi->setParameter("order", sp->order, nearest);
                inst.mi->setParameter("colors", m.staticColors ? m.staticColors : sp->colors,
                                      nearest);
                inst.mi->setParameter("sceneDepth", vs.depth, nearest);
                inst.mi->setParameter("info", float4{float(m.cloud->count), float(m.texW),
                                                     float(kQuadsPerInstance), nearClip});
            }
        }
        rm.setLayerMask(rm.getInstance(inst.entity), 0xFF, ready ? uint8_t(0x01) : kHiddenLayer);
        any = any || ready;
    }
    if (!any) return false;
    vs.compositeMi->setParameter(
        "info", float4{float(kLutSize), d.postProcess ? 0.0f : 1.0f, 0.0f,
                       d.tonemap == RenderSettings::Tonemap::Linear ? 1.0f : 0.0f});
    return true;
}

void SplatRenderer::beforeView(filament::Renderer& renderer, View& view) {
    Impl& d = *impl_;
    const auto found = d.views.find(&view);
    if (found == d.views.end()) return;
    ViewState& vs = found->second;
    Camera& camera = view.getCamera();

    // 1. 深度の前パス（主のビューと同じレイヤ。合成の四角だけは外す）。
    vs.depthView->setCamera(&camera);
    vs.depthView->setVisibleLayers(0xFF, uint8_t(view.getVisibleLayers() & ~d.compositeLayer));
    renderer.render(vs.depthView);

    // 2. スプラット。描画先は (0, 0, 0, 0) から始める（消去の色はレンダラの設定を使う
    //    ので、この 1 回だけ差し替えて戻す）。
    const filament::Renderer::ClearOptions saved = renderer.getClearOptions();
    filament::Renderer::ClearOptions zero = saved;
    zero.clearColor = {0.0f, 0.0f, 0.0f, 0.0f};
    zero.clear = true;
    renderer.setClearOptions(zero);
    vs.accumView->setCamera(&camera);
    renderer.render(vs.accumView);
    renderer.setClearOptions(saved);

    // 3. 合成の四角をこのビューの絵に向けて見せる（描くのは呼び手の render(view)）。
    d.showComposite(vs.compositeMi);
    view.setVisibleLayers(d.compositeLayer, d.compositeLayer);
}

void SplatRenderer::afterView(View& view) {
    view.setVisibleLayers(impl_->compositeLayer, 0);
}

void SplatRenderer::releaseView(View& view, const void* sortKey) {
    Impl& d = *impl_;
    const auto it = d.views.find(&view);
    if (it != d.views.end()) {
        d.destroyView(it->second);
        d.views.erase(it);
    }
    for (Instance& inst : d.instances) {
        const auto st = inst.streams.find(sortKey);
        if (st == inst.streams.end()) continue;
        d.destroyStream(inst, *st->second);
        inst.streams.erase(st);
    }
}

}  // namespace wizengine
