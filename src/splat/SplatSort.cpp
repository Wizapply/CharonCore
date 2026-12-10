#include "splat/SplatSort.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>

namespace wizengine::splat {

void sortBackToFront(const SplatCloud& cloud, const float eye[3], float* order,
                     SortScratch& s) {
    const std::size_t n = cloud.count;
    if (n == 0) return;
    s.keysA.resize(n);
    s.idsA.resize(n);
    s.keysB.resize(n);
    s.idsB.resize(n);

    // 鍵 = 距離の 2 乗（0 以上の float はビット列の大小 = 値の大小）。奥から手前 = 大きい順
    // なので、ビットを反転して小さい順に並べる。
    std::uint32_t h0[2048] = {0}, h1[2048] = {0}, h2[1024] = {0};
    const float* p = cloud.positions.data();
    const float ex = eye[0], ey = eye[1], ez = eye[2];
    for (std::size_t i = 0; i < n; ++i) {
        const float dx = p[i * 3] - ex, dy = p[i * 3 + 1] - ey, dz = p[i * 3 + 2] - ez;
        const float d2 = dx * dx + dy * dy + dz * dz;
        std::uint32_t bits;
        std::memcpy(&bits, &d2, 4);
        const std::uint32_t key = ~bits;
        s.keysA[i] = key;
        s.idsA[i] = std::uint32_t(i);
        ++h0[key & 0x7FFu];
        ++h1[(key >> 11) & 0x7FFu];
        ++h2[key >> 22];
    }
    // 度数 → 先頭の位置。
    std::uint32_t sum = 0;
    for (std::uint32_t& c : h0) { const std::uint32_t t = c; c = sum; sum += t; }
    sum = 0;
    for (std::uint32_t& c : h1) { const std::uint32_t t = c; c = sum; sum += t; }
    sum = 0;
    for (std::uint32_t& c : h2) { const std::uint32_t t = c; c = sum; sum += t; }

    for (std::size_t i = 0; i < n; ++i) {
        const std::uint32_t key = s.keysA[i];
        const std::uint32_t dst = h0[key & 0x7FFu]++;
        s.keysB[dst] = key;
        s.idsB[dst] = s.idsA[i];
    }
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint32_t key = s.keysB[i];
        const std::uint32_t dst = h1[(key >> 11) & 0x7FFu]++;
        s.keysA[dst] = key;
        s.idsA[dst] = s.idsB[i];
    }
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint32_t dst = h2[s.keysA[i] >> 22]++;
        order[dst] = float(s.idsA[i]);
    }
}

namespace {

// 球面調和の基底の係数（参照実装と同じ値）。
constexpr float kC1 = 0.4886025119029199f;
constexpr float kC2[5] = {1.0925484305920792f, -1.0925484305920792f, 0.31539156525252005f,
                          -1.0925484305920792f, 0.5462742152960396f};
constexpr float kC3[7] = {-0.5900435899266435f, 2.890611442640554f, -0.4570457994644658f,
                          0.3731763325901154f,  -0.4570457994644658f, 1.445305721320277f,
                          -0.5900435899266435f};

}  // namespace

void evaluateColor(const SplatCloud& cloud, std::size_t i, const float eye[3], float rgb[3]) {
    const float* dc = &cloud.dc[i * 3];
    float r = kShC0 * dc[0], g = kShC0 * dc[1], b = kShC0 * dc[2];
    const int coeffs = cloud.shCoeffs;
    if (coeffs >= 3) {
        const float* p = &cloud.positions[i * 3];
        float x = p[0] - eye[0], y = p[1] - eye[1], z = p[2] - eye[2];
        const float len = std::sqrt(x * x + y * y + z * z);
        if (len > 1e-12f) {
            const float inv = 1.0f / len;
            x *= inv; y *= inv; z *= inv;
        } else {
            x = 0.0f; y = 0.0f; z = 1.0f;
        }
        // 基底の重み（係数 1..15 の順）。
        float w[15];
        w[0] = -kC1 * y;
        w[1] = kC1 * z;
        w[2] = -kC1 * x;
        if (coeffs >= 8) {
            const float xx = x * x, yy = y * y, zz = z * z;
            const float xy = x * y, yz = y * z, xz = x * z;
            w[3] = kC2[0] * xy;
            w[4] = kC2[1] * yz;
            w[5] = kC2[2] * (2.0f * zz - xx - yy);
            w[6] = kC2[3] * xz;
            w[7] = kC2[4] * (xx - yy);
            if (coeffs >= 15) {
                w[8] = kC3[0] * y * (3.0f * xx - yy);
                w[9] = kC3[1] * xy * z;
                w[10] = kC3[2] * y * (4.0f * zz - xx - yy);
                w[11] = kC3[3] * z * (2.0f * zz - 3.0f * xx - 3.0f * yy);
                w[12] = kC3[4] * x * (4.0f * zz - xx - yy);
                w[13] = kC3[5] * z * (xx - yy);
                w[14] = kC3[6] * x * (xx - 3.0f * yy);
            }
        }
        const std::int16_t* q = &cloud.rest[i * std::size_t(coeffs) * 3];
        float sr = 0.0f, sg = 0.0f, sb = 0.0f;
        for (int k = 0; k < coeffs; ++k) {
            sr += w[k] * float(q[k * 3]);
            sg += w[k] * float(q[k * 3 + 1]);
            sb += w[k] * float(q[k * 3 + 2]);
        }
        r += sr * kRestStep;
        g += sg * kRestStep;
        b += sb * kRestStep;
    }
    rgb[0] = std::max(r + 0.5f, 0.0f);
    rgb[1] = std::max(g + 0.5f, 0.0f);
    rgb[2] = std::max(b + 0.5f, 0.0f);
}

void encodeColor(const float rgb[3], std::uint8_t out[4]) {
    float r = rgb[0], g = rgb[1], b = rgb[2];
    if (!(r == r)) r = 0.0f;
    if (!(g == g)) g = 0.0f;
    if (!(b == b)) b = 0.0f;
    r = std::min(std::max(r, 0.0f), 4.0f);
    g = std::min(std::max(g, 0.0f), 4.0f);
    b = std::min(std::max(b, 0.0f), 4.0f);
    const float m = std::max(r, std::max(g, b));
    int a = 0;
    float scale = 255.0f;
    if (m > 1.0f) {
        a = std::min(255, int(std::ceil((m - 1.0f) / 3.0f * 255.0f)));
        scale = 255.0f / (1.0f + 3.0f * float(a) / 255.0f);
    }
    out[0] = std::uint8_t(std::min(255.0f, r * scale + 0.5f));
    out[1] = std::uint8_t(std::min(255.0f, g * scale + 0.5f));
    out[2] = std::uint8_t(std::min(255.0f, b * scale + 0.5f));
    out[3] = std::uint8_t(a);
}

void evaluateColors(const SplatCloud& cloud, const float eye[3], std::uint8_t* rgba,
                    int threads) {
    const std::size_t n = cloud.count;
    if (n == 0) return;
    const auto range = [&cloud, eye, rgba](std::size_t from, std::size_t to) {
        float rgb[3];
        for (std::size_t i = from; i < to; ++i) {
            evaluateColor(cloud, i, eye, rgb);
            encodeColor(rgb, rgba + i * 4);
        }
    };
    if (threads <= 0) {
        // 少ない数は 1 スレッドで足りる。多い数は数本に分ける（物理と描画のコアを
        // 食い潰さない程度に）。
        const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
        threads = n < 200000 ? 1 : int(std::min<unsigned>(4, std::max(1u, hw / 4)));
    }
    if (threads == 1) {
        range(0, n);
        return;
    }
    std::vector<std::thread> pool;
    pool.reserve(std::size_t(threads) - 1);
    const std::size_t per = (n + std::size_t(threads) - 1) / std::size_t(threads);
    for (int t = 1; t < threads; ++t) {
        const std::size_t from = std::min(n, per * std::size_t(t));
        const std::size_t to = std::min(n, from + per);
        if (from < to) pool.emplace_back(range, from, to);
    }
    range(0, std::min(n, per));
    for (std::thread& th : pool) th.join();
}

}  // namespace wizengine::splat
