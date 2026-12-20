// Adjustment Exclude - pixel engine (no After Effects dependencies).
//
// The effect sits on an adjustment layer. For every chosen "excluded" layer we get that
// layer's own pixels (in its layer space) plus a projective map from our output pixels to
// that layer's pixels. Drawing those pixels back over the adjusted image makes the layer
// look as if the adjustment never touched it.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <thread>
#include <vector>

namespace axl {

// 3x3 matrix acting on column vectors (x, y, 1).
struct H3 {
    double m[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};

    static H3 identity() { return H3(); }
    static H3 scale(double sx, double sy) {
        H3 h;
        h.m[0][0] = sx;
        h.m[1][1] = sy;
        return h;
    }
    static H3 translate(double tx, double ty) {
        H3 h;
        h.m[0][2] = tx;
        h.m[1][2] = ty;
        return h;
    }
    H3 operator*(const H3& b) const {
        H3 r;
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++) {
                double s = 0;
                for (int k = 0; k < 3; k++) s += m[i][k] * b.m[k][j];
                r.m[i][j] = s;
            }
        return r;
    }
    bool invert(H3& out) const {
        const double(*a)[3] = m;
        double c00 = a[1][1] * a[2][2] - a[1][2] * a[2][1];
        double c01 = a[1][2] * a[2][0] - a[1][0] * a[2][2];
        double c02 = a[1][0] * a[2][1] - a[1][1] * a[2][0];
        double det = a[0][0] * c00 + a[0][1] * c01 + a[0][2] * c02;
        if (!std::isfinite(det) || std::fabs(det) < 1e-12) return false;
        double id = 1.0 / det;
        out.m[0][0] = c00 * id;
        out.m[0][1] = (a[0][2] * a[2][1] - a[0][1] * a[2][2]) * id;
        out.m[0][2] = (a[0][1] * a[1][2] - a[0][2] * a[1][1]) * id;
        out.m[1][0] = c01 * id;
        out.m[1][1] = (a[0][0] * a[2][2] - a[0][2] * a[2][0]) * id;
        out.m[1][2] = (a[0][2] * a[1][0] - a[0][0] * a[1][2]) * id;
        out.m[2][0] = c02 * id;
        out.m[2][1] = (a[0][1] * a[2][0] - a[0][0] * a[2][1]) * id;
        out.m[2][2] = (a[0][0] * a[1][1] - a[0][1] * a[1][0]) * id;
        return true;
    }
    // returns false when the point maps behind the projection plane (w <= 0)
    bool apply(double x, double y, double& ox, double& oy) const {
        double w = m[2][0] * x + m[2][1] * y + m[2][2];
        if (!(w > 1e-9)) return false;
        ox = (m[0][0] * x + m[0][1] * y + m[0][2]) / w;
        oy = (m[1][0] * x + m[1][1] * y + m[1][2]) / w;
        return std::isfinite(ox) && std::isfinite(oy);
    }
};

// Premultiplied RGBA float image. Pixel (0,0) sits at layer coordinate (ox, oy).
struct Img {
    float* data = nullptr;
    int w = 0, h = 0;
    long stride = 0;  // floats per row
    int ox = 0, oy = 0;
};

struct Source {
    Img img;
    H3 outToSrc;         // output layer coords (continuous) -> source layer coords (continuous)
    float amount = 1.f;  // opacity * effect amount
    long stack = 0;      // AE layer index (1 = top of the comp); smaller = higher up
};

enum View { VIEW_RESULT = 0, VIEW_MATTE = 1, VIEW_EXCLUDED_ONLY = 2 };

// Bilinear sample with transparent outside. x, y are continuous coordinates in buffer
// pixel units where pixel centers are at +0.5.
inline void sampleBilinear(const Img& s, double x, double y, float out[4]) {
    x -= 0.5;
    y -= 0.5;
    double fx = std::floor(x), fy = std::floor(y);
    int x0 = (int)fx, y0 = (int)fy;
    float tx = (float)(x - fx), ty = (float)(y - fy);
    out[0] = out[1] = out[2] = out[3] = 0.f;
    if (x0 < -1 || y0 < -1 || x0 >= s.w || y0 >= s.h) return;
    const float wts[4] = {(1 - tx) * (1 - ty), tx * (1 - ty), (1 - tx) * ty, tx * ty};
    const int xs[4] = {x0, x0 + 1, x0, x0 + 1};
    const int ys[4] = {y0, y0, y0 + 1, y0 + 1};
    for (int k = 0; k < 4; k++) {
        if (xs[k] < 0 || ys[k] < 0 || xs[k] >= s.w || ys[k] >= s.h || wts[k] == 0.f) continue;
        const float* p = s.data + (size_t)ys[k] * s.stride + (size_t)xs[k] * 4;
        out[0] += p[0] * wts[k];
        out[1] += p[1] * wts[k];
        out[2] += p[2] * wts[k];
        out[3] += p[3] * wts[k];
    }
}

// Sample one source at the output pixel (px, py) (integer pixel in output buffer units,
// output buffer origin given by dstOx/dstOy). Supersamples when the source is minified.
inline bool sampleSource(const Source& src, int px, int py, int dstOx, int dstOy, float out[4]) {
    double cx = px + dstOx + 0.5, cy = py + dstOy + 0.5;
    double sx, sy;
    if (!src.outToSrc.apply(cx, cy, sx, sy)) {
        out[0] = out[1] = out[2] = out[3] = 0.f;
        return false;
    }
    // footprint of one output pixel in source pixels
    double ax, ay, bx, by;
    int n = 1;
    if (src.outToSrc.apply(cx + 1, cy, ax, ay) && src.outToSrc.apply(cx, cy + 1, bx, by)) {
        double fu = std::max(std::hypot(ax - sx, ay - sy), std::hypot(bx - sx, by - sy));
        if (fu > 1.25) n = std::min(4, (int)std::ceil(fu));
    }
    const double bx0 = -src.img.ox, by0 = -src.img.oy;
    if (n == 1) {
        sampleBilinear(src.img, sx + bx0, sy + by0, out);
        return true;
    }
    float acc[4] = {0, 0, 0, 0}, t[4];
    int cnt = 0;
    for (int j = 0; j < n; j++)
        for (int i = 0; i < n; i++) {
            double qx, qy;
            if (!src.outToSrc.apply(px + dstOx + (i + 0.5) / n, py + dstOy + (j + 0.5) / n, qx, qy)) continue;
            sampleBilinear(src.img, qx + bx0, qy + by0, t);
            acc[0] += t[0];
            acc[1] += t[1];
            acc[2] += t[2];
            acc[3] += t[3];
            cnt++;
        }
    float k = cnt ? 1.f / (n * n) : 0.f;
    for (int c = 0; c < 4; c++) out[c] = acc[c] * k;
    return true;
}

// Composite every source (ordered bottom to top) over dst in place.
// dst is premultiplied RGBA float, w*h, pixel (0,0) at layer coordinate (dstOx, dstOy).
// occluders: layers that sit above some of the sources (but below the adjustment layer). Where they
// cover a source, that source is not restored, so the occluder keeps its place in front of it.
inline void composite(Img dst, const std::vector<Source>& sources, int view,
                      const std::vector<Source>& occluders = std::vector<Source>(), int threads = 0) {
    if (dst.w <= 0 || dst.h <= 0) return;
    if (threads <= 0) threads = (int)std::max(1u, std::min(16u, std::thread::hardware_concurrency()));
    threads = std::max(1, std::min(threads, dst.h));
    auto work = [&](int y0, int y1) {
        float s[4];
        std::vector<float> occA(occluders.size());
        for (int y = y0; y < y1; y++) {
            float* row = dst.data + (size_t)y * dst.stride;
            for (int x = 0; x < dst.w; x++) {
                float* d = row + (size_t)x * 4;
                // ex = the restored layers composited on their own; m = combined coverage
                float ex[4] = {0, 0, 0, 0};
                bool occSampled = false;
                for (const Source& src : sources) {
                    if (src.amount <= 0.f) continue;
                    if (!sampleSource(src, x, y, dst.ox, dst.oy, s)) continue;
                    if (s[3] <= 0.f) continue;
                    float k = src.amount;
                    if (!occluders.empty()) {
                        if (!occSampled) {
                            float t[4];
                            for (size_t i = 0; i < occluders.size(); i++) {
                                occA[i] = 0.f;
                                if (sampleSource(occluders[i], x, y, dst.ox, dst.oy, t))
                                    occA[i] = std::min(1.f, std::max(0.f, t[3] * occluders[i].amount));
                            }
                            occSampled = true;
                        }
                        float vis = 1.f;
                        for (size_t i = 0; i < occluders.size(); i++)
                            if (occluders[i].stack < src.stack) vis *= 1.f - occA[i];
                        k *= vis;
                    }
                    float a = std::min(1.f, std::max(0.f, s[3] * k));
                    if (a <= 0.f) continue;
                    for (int c = 0; c < 4; c++) ex[c] = s[c] * k + ex[c] * (1.f - a);  // premultiplied "over"
                }
                float ea = std::min(1.f, std::max(0.f, ex[3]));
                if (view == VIEW_MATTE) {
                    d[0] = d[1] = d[2] = ea;
                    d[3] = 1.f;
                } else if (view == VIEW_EXCLUDED_ONLY) {
                    for (int c = 0; c < 4; c++) d[c] = ex[c];
                } else if (ea > 0.f) {
                    for (int c = 0; c < 4; c++) d[c] = ex[c] + d[c] * (1.f - ea);
                }
            }
        }
    };
    if (threads == 1) {
        work(0, dst.h);
        return;
    }
    std::vector<std::thread> pool;
    int chunk = (dst.h + threads - 1) / threads;
    for (int t = 0; t < threads; t++) {
        int a = t * chunk, b = std::min(dst.h, a + chunk);
        if (a >= b) break;
        pool.emplace_back(work, a, b);
    }
    for (auto& th : pool) th.join();
}

// Axis-aligned bounds, in source coordinates, of an output rectangle mapped through h.
// Returns false if any corner maps behind the camera (caller should request everything).
inline bool mappedBounds(const H3& h, double l, double t, double r, double b, double& ol, double& ot, double& orr,
                         double& ob) {
    const double xs[4] = {l, r, l, r}, ys[4] = {t, t, b, b};
    ol = ot = 1e300;
    orr = ob = -1e300;
    for (int i = 0; i < 4; i++) {
        double x, y;
        if (!h.apply(xs[i], ys[i], x, y)) return false;
        ol = std::min(ol, x);
        ot = std::min(ot, y);
        orr = std::max(orr, x);
        ob = std::max(ob, y);
    }
    return true;
}

// Layer (u, v) -> comp pixel homography for a 2D layer from AE's row-vector 4x4 layer-to-world matrix.
inline H3 layer2D(const double L[4][4]) {
    H3 h;
    h.m[0][0] = L[0][0]; h.m[0][1] = L[1][0]; h.m[0][2] = L[3][0];
    h.m[1][0] = L[0][1]; h.m[1][1] = L[1][1]; h.m[1][2] = L[3][1];
    h.m[2][0] = 0;       h.m[2][1] = 0;       h.m[2][2] = 1;
    return h;
}

// Layer (u, v) -> comp pixel homography for a 3D layer seen through a camera.
// L: layer-to-world, camInv: world-to-camera (both row-vector 4x4), dist = camera zoom,
// (cw, ch) = comp size. Screen = (dist*xc/zc + cw/2, dist*yc/zc + ch/2).
inline H3 layer3D(const double L[4][4], const double camInv[4][4], double dist, double cw, double ch) {
    double LC[4][4];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            double s = 0;
            for (int k = 0; k < 4; k++) s += L[i][k] * camInv[k][j];
            LC[i][j] = s;
        }
    H3 A;  // camera coords from (u, v, 1)
    for (int r = 0; r < 3; r++) {
        A.m[r][0] = LC[0][r];
        A.m[r][1] = LC[1][r];
        A.m[r][2] = LC[3][r];
    }
    H3 K;
    K.m[0][0] = dist; K.m[0][1] = 0;    K.m[0][2] = cw * 0.5;
    K.m[1][0] = 0;    K.m[1][1] = dist; K.m[1][2] = ch * 0.5;
    K.m[2][0] = 0;    K.m[2][1] = 0;    K.m[2][2] = 1;
    return K * A;
}

inline bool invert4(const double a[4][4], double out[4][4]) {
    double m[16], inv[16];
    for (int i = 0; i < 16; i++) m[i] = a[i / 4][i % 4];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    double det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (!std::isfinite(det) || std::fabs(det) < 1e-300) return false;
    det = 1.0 / det;
    for (int i = 0; i < 16; i++) out[i / 4][i % 4] = inv[i] * det;
    return true;
}

}  // namespace axl
