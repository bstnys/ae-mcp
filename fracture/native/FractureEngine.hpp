// Fracture - irregular shard destruction effect.
// Pure C++ engine (no After Effects dependency) so it can be tested offline.
//
// Coordinate systems
//   layer   : full-resolution layer pixels, x in [0,W], y in [0,H], z away from viewer.
//   grid    : a pixel buffer at downsampled resolution; pixel (i,j) covers the
//             downsampled layer area [i+ox, i+ox+1) x [j+oy, j+oy+1).
//             A layer point p maps to grid coordinate p*ds - o.
//   output  : the destination grid (may be larger than the layer: extended bounds).
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <thread>
#include <vector>

namespace frac {

static const double kPi = 3.14159265358979323846;

// ---------------------------------------------------------------- math
struct V2 {
    double x = 0, y = 0;
    V2() {}
    V2(double a, double b) : x(a), y(b) {}
    V2 operator+(const V2& o) const { return V2(x + o.x, y + o.y); }
    V2 operator-(const V2& o) const { return V2(x - o.x, y - o.y); }
    V2 operator*(double s) const { return V2(x * s, y * s); }
};
inline double dot(V2 a, V2 b) { return a.x * b.x + a.y * b.y; }
inline double cross(V2 a, V2 b) { return a.x * b.y - a.y * b.x; }
inline double len(V2 a) { return std::sqrt(dot(a, a)); }

struct V3 {
    double x = 0, y = 0, z = 0;
    V3() {}
    V3(double a, double b, double c) : x(a), y(b), z(c) {}
    V3 operator+(const V3& o) const { return V3(x + o.x, y + o.y, z + o.z); }
    V3 operator-(const V3& o) const { return V3(x - o.x, y - o.y, z - o.z); }
    V3 operator*(double s) const { return V3(x * s, y * s, z * s); }
};
inline double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(V3 a, V3 b) { return V3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
inline double len(V3 a) { return std::sqrt(dot(a, a)); }
inline V3 normalize(V3 a) {
    double l = len(a);
    return l > 1e-12 ? a * (1.0 / l) : V3(0, 0, -1);
}

struct M3 {
    double m[3][3];
    static M3 identity() {
        M3 r;
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++) r.m[i][j] = (i == j) ? 1.0 : 0.0;
        return r;
    }
    V3 operator*(const V3& v) const {
        return V3(m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z, m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
                  m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z);
    }
    M3 operator*(const M3& o) const {
        M3 r;
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++) {
                double s = 0;
                for (int k = 0; k < 3; k++) s += m[i][k] * o.m[k][j];
                r.m[i][j] = s;
            }
        return r;
    }
    bool invert(M3& out) const {
        const double(*a)[3] = m;
        double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                     a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
        if (std::fabs(det) < 1e-300) return false;
        double id = 1.0 / det;
        out.m[0][0] = (a[1][1] * a[2][2] - a[1][2] * a[2][1]) * id;
        out.m[0][1] = (a[0][2] * a[2][1] - a[0][1] * a[2][2]) * id;
        out.m[0][2] = (a[0][1] * a[1][2] - a[0][2] * a[1][1]) * id;
        out.m[1][0] = (a[1][2] * a[2][0] - a[1][0] * a[2][2]) * id;
        out.m[1][1] = (a[0][0] * a[2][2] - a[0][2] * a[2][0]) * id;
        out.m[1][2] = (a[0][2] * a[1][0] - a[0][0] * a[1][2]) * id;
        out.m[2][0] = (a[1][0] * a[2][1] - a[1][1] * a[2][0]) * id;
        out.m[2][1] = (a[0][1] * a[2][0] - a[0][0] * a[2][1]) * id;
        out.m[2][2] = (a[0][0] * a[1][1] - a[0][1] * a[1][0]) * id;
        return true;
    }
};

inline M3 axisAngle(V3 axis, double ang) {
    axis = normalize(axis);
    double c = std::cos(ang), s = std::sin(ang), t = 1 - c;
    double x = axis.x, y = axis.y, z = axis.z;
    M3 r;
    r.m[0][0] = t * x * x + c;
    r.m[0][1] = t * x * y - s * z;
    r.m[0][2] = t * x * z + s * y;
    r.m[1][0] = t * x * y + s * z;
    r.m[1][1] = t * y * y + c;
    r.m[1][2] = t * y * z - s * x;
    r.m[2][0] = t * x * z - s * y;
    r.m[2][1] = t * y * z + s * x;
    r.m[2][2] = t * z * z + c;
    return r;
}

// 3x4 projection: homogeneous layer point (x,y,z,1) -> homogeneous output pixel.
struct P34 {
    double m[3][4];
    static P34 builtinPerspective(double W, double H, double focal, double dsx, double dsy, double ox, double oy) {
        // eye at (W/2, H/2, -f); s = (f*x + cx*z)/(f+z)
        double cx = W * 0.5, cy = H * 0.5;
        P34 p;
        double r0[4] = {focal, 0, cx, 0}, r1[4] = {0, focal, cy, 0}, r2[4] = {0, 0, 1, focal};
        for (int j = 0; j < 4; j++) {
            p.m[0][j] = dsx * r0[j] - ox * r2[j];
            p.m[1][j] = dsy * r1[j] - oy * r2[j];
            p.m[2][j] = r2[j];
        }
        return p;
    }
    static P34 orthographic(double dsx, double dsy, double ox, double oy) {
        P34 p;
        double r[3][4] = {{dsx, 0, 0, -ox}, {0, dsy, 0, -oy}, {0, 0, 0, 1}};
        std::memcpy(p.m, r, sizeof r);
        return p;
    }
    bool project(const V3& X, V2& out, double* w = nullptr) const {
        double a = m[0][0] * X.x + m[0][1] * X.y + m[0][2] * X.z + m[0][3];
        double b = m[1][0] * X.x + m[1][1] * X.y + m[1][2] * X.z + m[1][3];
        double c = m[2][0] * X.x + m[2][1] * X.y + m[2][2] * X.z + m[2][3];
        if (w) *w = c;
        if (c <= 1e-6) return false;
        out = V2(a / c, b / c);
        return true;
    }
    // Homography from plane coords (u,v) where X = P0 + u*U + v*V.
    M3 planeHomography(const V3& P0, const V3& U, const V3& V) const {
        M3 h;
        for (int i = 0; i < 3; i++) {
            h.m[i][0] = m[i][0] * U.x + m[i][1] * U.y + m[i][2] * U.z;
            h.m[i][1] = m[i][0] * V.x + m[i][1] * V.y + m[i][2] * V.z;
            h.m[i][2] = m[i][0] * P0.x + m[i][1] * P0.y + m[i][2] * P0.z + m[i][3];
        }
        return h;
    }
};

// ---------------------------------------------------------------- random
inline uint64_t mix64(uint64_t z) {
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
inline double hashU(uint64_t seed, uint64_t a, uint64_t b) {
    uint64_t h = mix64(seed * 0x632BE59BD9B4E019ull ^ mix64(a * 0x8CB92BA72F3D8DD7ull ^ mix64(b + 0x1234567ull)));
    return (double)(h >> 11) * (1.0 / 9007199254740992.0);
}
struct Rng {
    uint64_t s;
    explicit Rng(uint64_t seed) : s(mix64(seed + 0xA5A5A5A5ull)) {}
    uint64_t next() {
        s += 0x9E3779B97F4A7C15ull;
        return mix64(s);
    }
    double uni() { return (double)(next() >> 11) * (1.0 / 9007199254740992.0); }
};

inline double clamp01(double v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }
inline double smoothstep(double a, double b, double x) {
    if (b <= a) return x >= b ? 1.0 : 0.0;
    double t = clamp01((x - a) / (b - a));
    return t * t * (3 - 2 * t);
}
inline double lerp(double a, double b, double t) { return a + (b - a) * t; }

// smooth value noise in [0,1]
inline double valueNoise(uint64_t seed, double x, double y) {
    double fx = std::floor(x), fy = std::floor(y);
    int64_t ix = (int64_t)fx, iy = (int64_t)fy;
    double tx = x - fx, ty = y - fy;
    tx = tx * tx * (3 - 2 * tx);
    ty = ty * ty * (3 - 2 * ty);
    double a = hashU(seed, (uint64_t)ix, (uint64_t)iy), b = hashU(seed, (uint64_t)(ix + 1), (uint64_t)iy);
    double c = hashU(seed, (uint64_t)ix, (uint64_t)(iy + 1)), d = hashU(seed, (uint64_t)(ix + 1), (uint64_t)(iy + 1));
    return lerp(lerp(a, b, tx), lerp(c, d, tx), ty);
}

// ---------------------------------------------------------------- polygons
typedef std::vector<V2> Poly;

// keep the part where dot(n,p) <= c
inline Poly clipHalf(const Poly& in, V2 n, double c) {
    Poly out;
    size_t N = in.size();
    if (!N) return out;
    out.reserve(N + 2);
    for (size_t i = 0; i < N; i++) {
        const V2& a = in[i];
        const V2& b = in[(i + 1) % N];
        double da = dot(n, a) - c, db = dot(n, b) - c;
        if (da <= 0) out.push_back(a);
        if ((da < 0 && db > 0) || (da > 0 && db < 0)) {
            double t = da / (da - db);
            out.push_back(a + (b - a) * t);
        }
    }
    return out;
}
inline Poly clipRect(Poly p, double x0, double y0, double x1, double y1) {
    p = clipHalf(p, V2(-1, 0), -x0);
    p = clipHalf(p, V2(1, 0), x1);
    p = clipHalf(p, V2(0, -1), -y0);
    p = clipHalf(p, V2(0, 1), y1);
    return p;
}
inline double signedArea(const Poly& p) {
    double a = 0;
    for (size_t i = 0, n = p.size(); i < n; i++) a += cross(p[i], p[(i + 1) % n]);
    return a * 0.5;
}
inline V2 centroid(const Poly& p) {
    double a = 0, cx = 0, cy = 0;
    for (size_t i = 0, n = p.size(); i < n; i++) {
        double c = cross(p[i], p[(i + 1) % n]);
        a += c;
        cx += (p[i].x + p[(i + 1) % n].x) * c;
        cy += (p[i].y + p[(i + 1) % n].y) * c;
    }
    if (std::fabs(a) < 1e-12) {
        V2 s;
        for (auto& v : p) s = s + v;
        return p.empty() ? s : s * (1.0 / p.size());
    }
    return V2(cx / (3 * a), cy / (3 * a));
}
inline Poly convexHull(Poly pts) {
    if (pts.size() < 3) return pts;
    std::sort(pts.begin(), pts.end(), [](const V2& a, const V2& b) { return a.x < b.x || (a.x == b.x && a.y < b.y); });
    Poly h(pts.size() * 2);
    size_t k = 0;
    for (size_t i = 0; i < pts.size(); i++) {
        while (k >= 2 && cross(h[k - 1] - h[k - 2], pts[i] - h[k - 2]) <= 0) k--;
        h[k++] = pts[i];
    }
    for (size_t i = pts.size() - 1, t = k + 1; i > 0; i--) {
        while (k >= t && cross(h[k - 1] - h[k - 2], pts[i - 1] - h[k - 2]) <= 0) k--;
        h[k++] = pts[i - 1];
    }
    h.resize(k - 1);
    return h;
}
// make counter-clockwise (positive signed area in y-down coords means clockwise on screen; we only need consistency)
inline void makePositive(Poly& p) {
    if (signedArea(p) < 0) std::reverse(p.begin(), p.end());
}
inline Poly dedupe(const Poly& p) {
    Poly o;
    for (size_t i = 0; i < p.size(); i++) {
        if (o.empty() || len(p[i] - o.back()) > 1e-6) o.push_back(p[i]);
    }
    while (o.size() > 1 && len(o.front() - o.back()) <= 1e-6) o.pop_back();
    return o;
}

// ---------------------------------------------------------------- settings
enum Pattern { PAT_VORONOI = 0, PAT_GLASS, PAT_TRIANGLES, PAT_BRICKS };
enum Propagation { PROP_POINT = 0, PROP_SWEEP, PROP_RANDOM, PROP_LAYER };
enum TimeMode { TIME_REAL = 0, TIME_DRIVEN };
enum SideMode { SIDE_SHARD_COLOR = 0, SIDE_CUSTOM };
enum BackMode { BACK_SOURCE = 0, BACK_SIDE_COLOR };
enum FadeMode { FADE_NONE = 0, FADE_OPACITY, FADE_SHRINK, FADE_BOTH, FADE_BURN };
enum OutputMode { OUT_ALL = 0, OUT_SHARDS, OUT_REMAINING };

struct Settings {
    // shatter
    double destruction = 0;  // 0..1
    int pattern = PAT_VORONOI;
    double shardSize = 60;   // px
    double sizeVariation = 0.5;
    double impactDetail = 0.5;
    int seed = 0;
    // propagation
    int propagation = PROP_POINT;
    V2 impact;               // layer px
    double sweepAngleDeg = 90;
    double randomness = 0.25;
    bool invertTiming = false;
    // cracks
    bool cracks = true;
    double crackLead = 0.1;  // fraction of destruction
    double crackWidth = 1.5; // px
    float crackColor[3] = {0.05f, 0.05f, 0.05f};
    double crackOpacity = 0.8;
    // physics
    int timeMode = TIME_REAL;
    double driveDuration = 3.0; // seconds of motion per 100 % in driven mode
    double timeScale = 1.0;
    double gravityAngleDeg = 180;
    double gravity = 1200;      // px/s^2
    double gravityDepth = 0;    // px/s^2, positive = toward viewer
    double force = 350;         // px/s
    double forceRandom = 0.35;
    double depthForce = 250;    // px/s toward viewer
    double spin = 300;          // deg/s
    double spinRandom = 0.6;
    double drag = 0.4;          // 1/s
    // floor
    bool floor = false;
    V2 floorPoint;
    double bounce = 0.35;
    double friction = 0.3;
    // look
    double thickness = 6;
    int sideMode = SIDE_SHARD_COLOR;
    float sideColor[3] = {0.55f, 0.55f, 0.55f};
    int backMode = BACK_SOURCE;
    double faceShading = 0.6;
    bool compLights = false;
    double lightAngleDeg = 315;
    double lightElevationDeg = 45;
    double lightIntensity = 1.0;
    double ambient = 0.35;
    // life
    int fadeMode = FADE_NONE;
    double fadeStart = 1.5;
    double fadeDuration = 1.0;
    // burn (fadeMode == FADE_BURN): pieces burn away from an edge with a glowing rim
    double burnEdge = 4;     // glowing ember band, layer px
    double burnChar = 12;    // charred band behind the ember, layer px
    float emberColor[3] = {1.0f, 0.42f, 0.06f};   // at the burning edge
    float emberColor2[3] = {0.7f, 0.08f, 0.0f};   // inner end of the ember band
    double emberGlow = 1.5;  // ember brightness (above 1 only shows in 32 bpc)
    float charColor[3] = {0.06f, 0.035f, 0.02f};
    double burnScale = 30;   // size of the noise in the burn front, layer px
    double burnNoise = 0.4;
    bool burnScreen = true;  // burn pattern laid out flat on screen (follows the piece, ignores its tilt/spin)  // 0 = smooth front from one edge point, 1 = pure noise
    // render
    int output = OUT_ALL;
    // roughen edges of broken-off pieces (layer px; 0 = off)
    double roughAmount = 0;
    double roughScale = 12;
    int roughDetail = 3;
};

// Jagged crack lines: every rest-space point is pushed by a smooth fractal vector
// field before deciding which shard owns it. All shards use the same field, so they
// still tile the layer exactly (no gaps, no leftover slivers) and a broken-off piece
// matches the hole it leaves.
inline double roughFbm(const Settings& s, uint64_t seed, double u, double v) {
    double sc = 1.0 / std::max(0.5, s.roughScale), amp = 1, sum = 0, norm = 0;
    int oct = std::min(8, std::max(1, s.roughDetail));
    for (int o = 0; o < oct; o++) {
        sum += amp * valueNoise(seed + (uint64_t)o * 7919ull, u * sc + o * 17.3, v * sc - o * 9.1);
        norm += amp;
        amp *= 0.5;
        sc *= 2.0;
    }
    return sum / norm * 2.0 - 1.0;  // roughly [-1,1]
}
inline V2 roughWarp(const Settings& s, double u, double v) {
    if (s.roughAmount <= 0) return V2(u, v);
    uint64_t seed = (uint64_t)(uint32_t)s.seed * 2246822519ull + 0xE0;
    double k = s.roughAmount * 1.6;
    double dx = std::max(-1.0, std::min(1.0, roughFbm(s, seed, u, v) * 1.6));
    double dy = std::max(-1.0, std::min(1.0, roughFbm(s, seed ^ 0xABCDEFull, u, v) * 1.6));
    return V2(u + dx * k / 1.6, v + dy * k / 1.6);
}
// signed distance (inside positive) from q to a convex positive-orientation polygon
inline double polyInsideDist(const Poly& p, V2 q) {
    double d = 1e9;
    for (size_t i = 0, n = p.size(); i < n; i++) {
        V2 a = p[i], e = p[(i + 1) % n] - a;
        double l = len(e);
        if (l < 1e-9) continue;
        d = std::min(d, cross(e, q - a) / l);
    }
    return d;
}
// Same, but edges lying on the layer border don't count. Used with border clamping for the holes
// a broken piece leaves: a warped point pushed onto the border then counts as fully inside its
// cell instead of half covered, so no sliver of layer stays along the border.
inline double polyInsideDistOpen(const Poly& p, V2 q, double W, double H) {
    const double eps = 1e-3;
    double d = 1e9;
    for (size_t i = 0, n = p.size(); i < n; i++) {
        V2 a = p[i], b = p[(i + 1) % n], e = b - a;
        double l = len(e);
        if (l < 1e-9) continue;
        bool border = (std::fabs(a.x) < eps && std::fabs(b.x) < eps) || (std::fabs(a.y) < eps && std::fabs(b.y) < eps) ||
                      (std::fabs(a.x - W) < eps && std::fabs(b.x - W) < eps) ||
                      (std::fabs(a.y - H) < eps && std::fabs(b.y - H) < eps);
        if (border) continue;
        d = std::min(d, cross(e, q - a) / l);
    }
    return d;
}
// Distance (layer px) from rest point (u,v) to the jagged boundary of `poly`, using a
// first-order correction for how much the warp stretches or squeezes space there.
// With clampBorder the layer border stays straight (used for the holes left in the layer, so
// no sliver of layer is left along the border); without it a broken-off piece's outer edge on
// the layer border is jagged too.
template <class In, class DistFn>
inline double warpedDist(const Settings& s, const In& in, double u, double v, DistFn dist, bool clampBorder = true) {
    auto D = [&](double a, double b) {
        V2 q = roughWarp(s, a, b);
        if (clampBorder) {
            q.x = std::min(std::max(q.x, 0.0), (double)in.W);
            q.y = std::min(std::max(q.y, 0.0), (double)in.H);
        }
        return dist(q);
    };
    const double h = 0.35;
    double d0 = D(u, v);
    double gx = (D(u + h, v) - d0) / h, gy = (D(u, v + h) - d0) / h;
    double g = std::sqrt(gx * gx + gy * gy);
    if (g < 0.05) g = 0.05;
    return d0 / g;
}

struct Light {
    int type = 1;  // 0 ambient, 1 directional (dir = toward light), 2 point
    V3 dir, pos;
    double r = 1, g = 1, b = 1;  // color * intensity
};

struct Grid {  // float RGBA premultiplied
    float* data = nullptr;
    int w = 0, h = 0;
    long stride = 0;  // floats per row
    int ox = 0, oy = 0;
    float* px(int x, int y) const { return data + (long)y * stride + (long)x * 4; }
};

struct FrameInput {
    int W = 0, H = 0;          // full-res layer size
    double dsx = 1, dsy = 1;   // downsample factors
    Grid src;                  // input layer
    const float* mask = nullptr;  // src.w*src.h, aligned with src, or null (= everything breaks)
    const float* timing = nullptr; int tw = 0, th = 0;  // luma, sampled by normalized coordinates
    // destruction history (real time mode): P(t0 + k*dt), last sample = current time
    std::vector<double> hist;
    double histT0 = 0, histDt = 1.0 / 30;
    double now = 0;
    double dPdt = 0;           // destruction speed at now (for motion blur in driven mode)
    // camera
    P34 cam;
    bool camIdentityOnPlane = true;  // z=0 plane maps 1:1 to the layer (built-in/ortho)
    std::vector<Light> lights;       // used when Settings::compLights
    // motion blur
    bool motionBlur = false;
    double shutterAngle = 0.5;  // fraction of a frame
    double shutterPhase = -0.25;
    double frameDur = 1.0 / 30;
    int mbSamples = 8;
    int threads = 0;
    std::atomic<bool>* abortFlag = nullptr;
    // frozen pieces: layer frames taken when destruction first reached freezeLevel[i]
    // (ascending). A broken piece shows the latest frame whose level <= its release value.
    std::vector<Grid> freeze;
    std::vector<double> freezeLevel;
};

// ---------------------------------------------------------------- shards
struct Shard {
    Poly poly;        // layer px, positive orientation
    V2 c;             // centroid
    double area = 0;
    double radius = 0;   // max vertex distance from centroid
    double maskCov = 1;  // average mask coverage
    float mean[4] = {0, 0, 0, 0};  // mean un-premultiplied color + mean alpha
    double release = 1;  // destruction value at which it breaks off
    // runtime
    bool released = false;
    double tau = 0;      // seconds since release
    double crack = 0;    // crack visibility 0..1
    int srcIdx = -1;     // index into FrameInput::freeze, -1 = live layer
};

namespace detail {

inline double localSizeFactor(const Settings& s, V2 p, double sigma) {
    double d = len(p - s.impact);
    double f = 1.0 - 0.7 * s.impactDetail * std::exp(-(d * d) / (2 * sigma * sigma));
    return f;
}

inline std::vector<V2> voronoiSites(const Settings& s, int W, int H) {
    double size = std::max(3.0, s.shardSize);
    double sMin = size * (1.0 - 0.7 * s.impactDetail);
    // keep site count bounded
    double maxSites = 60000;
    if ((double)W * H / (sMin * sMin) > maxSites) sMin = std::sqrt((double)W * H / maxSites);
    sMin = std::max(sMin, 2.0);
    double sigma = 0.3 * std::max(W, H);
    double jit = 0.35 + 0.65 * s.sizeVariation;
    uint64_t seed = (uint64_t)(uint32_t)s.seed * 7919ull + 17;
    std::vector<V2> sites;
    int nx = (int)std::ceil(W / sMin), ny = (int)std::ceil(H / sMin);
    for (int j = 0; j < ny; j++)
        for (int i = 0; i < nx; i++) {
            double ux = hashU(seed, i, j * 2 + 0), uy = hashU(seed, i, j * 2 + 1), ua = hashU(seed ^ 0x55, i, j);
            V2 p((i + 0.5 + (ux - 0.5) * jit) * sMin, (j + 0.5 + (uy - 0.5) * jit) * sMin);
            p.x = std::min(std::max(p.x, 0.0), (double)W);
            p.y = std::min(std::max(p.y, 0.0), (double)H);
            double local = size * localSizeFactor(s, p, sigma);
            double n = valueNoise(seed ^ 0x77, p.x / (size * 4), p.y / (size * 4));
            local *= 1.0 + s.sizeVariation * 0.9 * (n - 0.5) * 2.0;
            local = std::max(local, sMin);
            double accept = (sMin * sMin) / (local * local);
            if (ua < accept) sites.push_back(p);
        }
    if (sites.size() < 2) {
        sites.push_back(V2(W * 0.3, H * 0.4));
        sites.push_back(V2(W * 0.7, H * 0.6));
    }
    return sites;
}

inline std::vector<Poly> voronoiCells(const std::vector<V2>& sites, int W, int H) {
    std::vector<Poly> cells(sites.size());
    double minX = 0, minY = 0;
    double area = (double)W * H;
    double g = std::max(4.0, std::sqrt(area / sites.size()));
    int gw = (int)std::ceil(W / g) + 1, gh = (int)std::ceil(H / g) + 1;
    std::vector<std::vector<int>> grid((size_t)gw * gh);
    auto cellOf = [&](V2 p, int& cx, int& cy) {
        cx = std::min(gw - 1, std::max(0, (int)((p.x - minX) / g)));
        cy = std::min(gh - 1, std::max(0, (int)((p.y - minY) / g)));
    };
    for (size_t i = 0; i < sites.size(); i++) {
        int cx, cy;
        cellOf(sites[i], cx, cy);
        grid[(size_t)cy * gw + cx].push_back((int)i);
    }
    Poly rect = {V2(0, 0), V2(W, 0), V2(W, H), V2(0, H)};
    for (size_t i = 0; i < sites.size(); i++) {
        V2 si = sites[i];
        Poly poly = rect;
        auto maxR = [&]() {
            double r = 0;
            for (auto& v : poly) r = std::max(r, len(v - si));
            return r;
        };
        double R = maxR();
        int cx, cy;
        cellOf(si, cx, cy);
        int maxRing = std::max(gw, gh);
        for (int ring = 0; ring <= maxRing; ring++) {
            if (ring > 1 && (ring - 1) * g > 2 * R) break;
            for (int yy = cy - ring; yy <= cy + ring; yy++) {
                if (yy < 0 || yy >= gh) continue;
                for (int xx = cx - ring; xx <= cx + ring; xx++) {
                    if (xx < 0 || xx >= gw) continue;
                    if (std::max(std::abs(xx - cx), std::abs(yy - cy)) != ring) continue;
                    for (int j : grid[(size_t)yy * gw + xx]) {
                        if ((size_t)j == i) continue;
                        V2 sj = sites[j];
                        V2 d = sj - si;
                        double dl = len(d);
                        if (dl < 1e-9 || dl > 2 * R) continue;
                        V2 mid = (si + sj) * 0.5;
                        poly = clipHalf(poly, d, dot(d, mid));
                        if (poly.size() < 3) break;
                    }
                    if (poly.size() < 3) break;
                }
                if (poly.size() < 3) break;
            }
            if (poly.size() < 3) break;
            R = maxR();
        }
        cells[i] = poly;
    }
    return cells;
}

inline V2 warpTowardImpact(const Settings& s, V2 p, double sigma) {
    V2 d = p - s.impact;
    double r = len(d);
    if (r < 1e-9) return p;
    double a = 0.6 * s.impactDetail;
    double u = r / sigma;
    double nr = r * (1.0 - a * std::exp(-u * u));
    return s.impact + d * (nr / r);
}

inline std::vector<Poly> triangleCells(const Settings& s, int W, int H) {
    double size = std::max(4.0, s.shardSize) * 1.25;
    int nx = std::max(1, (int)std::round(W / size)), ny = std::max(1, (int)std::round(H / (size * 0.9)));
    while ((double)nx * ny > 40000) {
        nx = std::max(1, nx * 3 / 4);
        ny = std::max(1, ny * 3 / 4);
    }
    uint64_t seed = (uint64_t)(uint32_t)s.seed * 104729ull + 3;
    double jit = 0.15 + 0.6 * s.sizeVariation;
    double sigma = 0.3 * std::max(W, H);
    std::vector<V2> P((size_t)(nx + 1) * (ny + 1));
    for (int j = 0; j <= ny; j++)
        for (int i = 0; i <= nx; i++) {
            double cw = (double)W / nx, ch = (double)H / ny;
            double x = i * cw + ((j & 1) ? 0.5 * cw * (i > 0 && i < nx) : 0.0);
            double y = j * ch;
            bool bx = (i == 0 || i == nx), by = (j == 0 || j == ny);
            if (!bx) x += (hashU(seed, i, j * 2) - 0.5) * jit * cw;
            if (!by) y += (hashU(seed, i, j * 2 + 1) - 0.5) * jit * ch;
            V2 p = warpTowardImpact(s, V2(x, y), sigma);
            if (bx) p.x = (i == 0) ? 0 : W;
            if (by) p.y = (j == 0) ? 0 : H;
            P[(size_t)j * (nx + 1) + i] = p;
        }
    std::vector<Poly> cells;
    for (int j = 0; j < ny; j++)
        for (int i = 0; i < nx; i++) {
            V2 a = P[(size_t)j * (nx + 1) + i], b = P[(size_t)j * (nx + 1) + i + 1];
            V2 c = P[(size_t)(j + 1) * (nx + 1) + i + 1], d = P[(size_t)(j + 1) * (nx + 1) + i];
            if (hashU(seed ^ 0x99, i, j) < 0.5) {
                cells.push_back({a, b, c});
                cells.push_back({a, c, d});
            } else {
                cells.push_back({a, b, d});
                cells.push_back({b, c, d});
            }
        }
    return cells;
}

inline std::vector<Poly> brickCells(const Settings& s, int W, int H) {
    double size = std::max(4.0, s.shardSize);
    double rowH = size * 0.6, bw0 = size * 1.4;
    int rows = std::max(1, (int)std::round(H / rowH));
    while ((double)rows * (W / bw0) > 40000) {
        bw0 *= 1.3;
        rows = std::max(1, rows * 3 / 4);
    }
    uint64_t seed = (uint64_t)(uint32_t)s.seed * 15485863ull + 11;
    std::vector<double> Y(rows + 1);
    for (int j = 0; j <= rows; j++) {
        Y[j] = (double)H * j / rows;
        if (j > 0 && j < rows) Y[j] += (hashU(seed, 0, j) - 0.5) * 0.3 * s.sizeVariation * (double)H / rows;
    }
    std::vector<Poly> cells;
    for (int j = 0; j < rows; j++) {
        double x = -((j & 1) ? 0.5 : 0.0) * bw0 - hashU(seed, 1, j) * 0.2 * bw0;
        int k = 0;
        while (x < W) {
            double w = bw0 * (1.0 + s.sizeVariation * (hashU(seed, 2 + k, j) - 0.5));
            w = std::max(w, bw0 * 0.3);
            double x0 = std::max(0.0, x), x1 = std::min((double)W, x + w);
            if (x1 - x0 > 0.5) cells.push_back({V2(x0, Y[j]), V2(x1, Y[j]), V2(x1, Y[j + 1]), V2(x0, Y[j + 1])});
            x += w;
            k++;
        }
    }
    return cells;
}

inline std::vector<Poly> glassCells(const Settings& s, int W, int H) {
    double size = std::max(4.0, s.shardSize);
    V2 c = s.impact;
    c.x = std::min(std::max(c.x, -size), W + size);
    c.y = std::min(std::max(c.y, -size), H + size);
    double maxD = 0;
    V2 corners[4] = {V2(0, 0), V2(W, 0), V2(W, H), V2(0, H)};
    for (auto& k : corners) maxD = std::max(maxD, len(k - c));
    uint64_t seed = (uint64_t)(uint32_t)s.seed * 2654435761ull + 5;
    Rng rng(seed);

    struct RV { double ang; V2 pos; };
    auto ringPos = [&](double ang, double r) { return c + V2(std::cos(ang), std::sin(ang)) * r; };

    // initial rays
    int M0 = 7 + (int)(rng.uni() * 6);
    std::vector<double> angles;
    double base = rng.uni() * 2 * kPi;
    for (int i = 0; i < M0; i++) {
        double a = base + (i + (rng.uni() - 0.5) * 0.6) * 2 * kPi / M0;
        a = std::fmod(a, 2 * kPi);
        if (a < 0) a += 2 * kPi;
        angles.push_back(a);
    }
    std::sort(angles.begin(), angles.end());

    double r = size * (0.3 + 0.2 * (1 - s.impactDetail));
    std::vector<RV> inner;
    int ringIdx = 0;
    auto jitterR = [&](double rr, double step, uint64_t a) {
        return rr + (hashU(seed, (uint64_t)(a * 1000003ull), ringIdx) - 0.5) * 0.5 * step * s.sizeVariation;
    };
    double step0 = size * 0.35;
    for (double a : angles) inner.push_back({a, ringPos(a, jitterR(r, step0, (uint64_t)(a * 1e6)))});

    std::vector<Poly> cells;
    for (size_t i = 0; i < inner.size(); i++) cells.push_back({c, inner[i].pos, inner[(i + 1) % inner.size()].pos});

    int guard = 0;
    while (r < maxD + size && guard++ < 4000) {
        double grow = clamp01(r / (3.0 * size));
        double step = size * lerp(0.3, 1.0, grow) * (1.0 - 0.5 * s.impactDetail * std::exp(-r / (3.0 * size)));
        step = std::max(step, 2.0);
        double r2 = r + step;
        ringIdx++;
        // branch
        std::vector<double> next;
        size_t n = inner.size();
        for (size_t i = 0; i < n; i++) {
            double a = inner[i].ang, b = inner[(i + 1) % n].ang;
            if (i + 1 == n) b += 2 * kPi;
            next.push_back(a);
            double arc = (b - a) * r2;
            int ins = (int)(arc / (1.7 * size));
            for (int k = 0; k < ins; k++) {
                double f = (k + 0.5 + (rng.uni() - 0.5) * 0.5) / (ins + 0.0);
                if (ins == 1) f = 0.35 + 0.3 * rng.uni();
                double na = a + (b - a) * f;
                next.push_back(std::fmod(na, 2 * kPi));
            }
        }
        std::sort(next.begin(), next.end());
        // outer ring vertices
        std::vector<RV> outer;
        for (double a : next) outer.push_back({a, ringPos(a, jitterR(r2, step, (uint64_t)(a * 1e6)))});
        // inner point at angle a: on inner polyline
        auto innerAt = [&](double a) -> V2 {
            size_t m = inner.size();
            for (size_t k = 0; k < m; k++) {
                double a0 = inner[k].ang, a1 = inner[(k + 1) % m].ang;
                if (k + 1 == m) a1 += 2 * kPi;
                double aa = a;
                if (aa < a0) aa += 2 * kPi;
                if (aa >= a0 - 1e-12 && aa <= a1 + 1e-12) {
                    double t = (a1 - a0) > 1e-12 ? (aa - a0) / (a1 - a0) : 0;
                    return inner[k].pos + (inner[(k + 1) % m].pos - inner[k].pos) * t;
                }
            }
            return inner[0].pos;
        };
        size_t m = outer.size();
        for (size_t k = 0; k < m; k++) {
            const RV& A = outer[k];
            const RV& B = outer[(k + 1) % m];
            Poly q = {innerAt(A.ang), innerAt(B.ang), B.pos, A.pos};
            cells.push_back(q);
        }
        inner = outer;
        r = r2;
    }
    // clip + convexify
    std::vector<Poly> out;
    for (auto& q : cells) {
        Poly p = clipRect(q, 0, 0, W, H);
        p = dedupe(p);
        if (p.size() < 3) continue;
        p = convexHull(p);
        if (p.size() >= 3) out.push_back(p);
    }
    return out;
}

}  // namespace detail

inline std::vector<Poly> generateCells(const Settings& s, int W, int H) {
    std::vector<Poly> cells;
    switch (s.pattern) {
        case PAT_GLASS: cells = detail::glassCells(s, W, H); break;
        case PAT_TRIANGLES: cells = detail::triangleCells(s, W, H); break;
        case PAT_BRICKS: cells = detail::brickCells(s, W, H); break;
        default: cells = detail::voronoiCells(detail::voronoiSites(s, W, H), W, H); break;
    }
    std::vector<Poly> out;
    out.reserve(cells.size());
    for (auto& p : cells) {
        Poly q = dedupe(p);
        if (q.size() < 3) continue;
        makePositive(q);
        if (signedArea(q) < 0.05) continue;
        out.push_back(q);
    }
    return out;
}

// ---------------------------------------------------------------- utilities
inline void parallelFor(int n, int threads, const std::function<void(int, int)>& fn) {
    if (threads <= 1 || n < 2) {
        fn(0, n);
        return;
    }
    threads = std::min(threads, n);
    std::vector<std::thread> th;
    int chunk = (n + threads - 1) / threads;
    for (int t = 0; t < threads; t++) {
        int a = t * chunk, b = std::min(n, a + chunk);
        if (a >= b) break;
        th.emplace_back([=, &fn]() { fn(a, b); });
    }
    for (auto& t : th) t.join();
}

inline void sampleBilinear(const Grid& g, double x, double y, float out[4]) {
    // x,y in grid pixel coordinates (pixel centers at i+0.5)
    x -= 0.5;
    y -= 0.5;
    int x0 = (int)std::floor(x), y0 = (int)std::floor(y);
    double fx = x - x0, fy = y - y0;
    out[0] = out[1] = out[2] = out[3] = 0;
    for (int k = 0; k < 4; k++) {
        int xi = x0 + (k & 1), yi = y0 + (k >> 1);
        if (xi < 0 || yi < 0 || xi >= g.w || yi >= g.h) continue;
        double wgt = ((k & 1) ? fx : 1 - fx) * ((k >> 1) ? fy : 1 - fy);
        const float* p = g.px(xi, yi);
        out[0] += (float)(p[0] * wgt);
        out[1] += (float)(p[1] * wgt);
        out[2] += (float)(p[2] * wgt);
        out[3] += (float)(p[3] * wgt);
    }
}
inline float sampleScalar(const float* m, int w, int h, double x, double y) {
    x -= 0.5;
    y -= 0.5;
    int x0 = (int)std::floor(x), y0 = (int)std::floor(y);
    double fx = x - x0, fy = y - y0;
    double s = 0;
    for (int k = 0; k < 4; k++) {
        int xi = std::min(w - 1, std::max(0, x0 + (k & 1))), yi = std::min(h - 1, std::max(0, y0 + (k >> 1)));
        double wgt = ((k & 1) ? fx : 1 - fx) * ((k >> 1) ? fy : 1 - fy);
        s += m[(long)yi * w + xi] * wgt;
    }
    return (float)s;
}

// Rasterize polygons (layer px) into a coverage buffer aligned with a grid, using
// 4 sub-scanlines per row and exact horizontal span coverage. Even-odd fill.
inline void rasterizeCoverage(const std::vector<Poly>& polys, int w, int h, double dsx, double dsy, double ox,
                              double oy, float* out) {
    std::fill(out, out + (long)w * h, 0.0f);
    std::vector<std::pair<V2, V2>> edges;
    for (auto& p : polys)
        for (size_t i = 0, n = p.size(); i < n; i++) {
            V2 a(p[i].x * dsx - ox, p[i].y * dsy - oy), b(p[(i + 1) % n].x * dsx - ox, p[(i + 1) % n].y * dsy - oy);
            if (a.y != b.y) edges.push_back({a, b});
        }
    const int SUB = 4;
    std::vector<double> xs;
    std::vector<float> row(w + 2);
    for (int y = 0; y < h; y++) {
        std::fill(row.begin(), row.end(), 0.0f);
        bool any = false;
        for (int s = 0; s < SUB; s++) {
            double sy = y + (s + 0.5) / SUB;
            xs.clear();
            for (auto& e : edges) {
                double y0 = e.first.y, y1 = e.second.y;
                if ((sy >= y0 && sy < y1) || (sy >= y1 && sy < y0)) {
                    double t = (sy - y0) / (y1 - y0);
                    xs.push_back(e.first.x + (e.second.x - e.first.x) * t);
                }
            }
            if (xs.size() < 2) continue;
            std::sort(xs.begin(), xs.end());
            for (size_t k = 0; k + 1 < xs.size(); k += 2) {
                double xa = std::max(0.0, xs[k]), xb = std::min((double)w, xs[k + 1]);
                if (xb <= xa) continue;
                any = true;
                int ia = (int)xa, ib = (int)xb;
                if (ia == ib) {
                    row[ia] += (float)((xb - xa) / SUB);
                } else {
                    row[ia] += (float)((ia + 1 - xa) / SUB);
                    for (int i = ia + 1; i < ib; i++) row[i] += 1.0f / SUB;
                    if (ib < w) row[ib] += (float)((xb - ib) / SUB);
                }
            }
        }
        if (any)
            for (int x = 0; x < w; x++) out[(long)y * w + x] = std::min(1.0f, row[x]);
    }
}

inline void boxBlur(float* m, int w, int h, double radius) {
    int r = (int)std::round(radius);
    if (r <= 0) return;
    std::vector<float> tmp((size_t)w * h);
    for (int pass = 0; pass < 3; pass++) {
        for (int y = 0; y < h; y++) {
            double acc = 0;
            float* row = m + (long)y * w;
            for (int x = -r; x <= r; x++) acc += row[std::min(w - 1, std::max(0, x))];
            for (int x = 0; x < w; x++) {
                tmp[(size_t)y * w + x] = (float)(acc / (2 * r + 1));
                acc += row[std::min(w - 1, x + r + 1)] - row[std::max(0, x - r)];
            }
        }
        for (int x = 0; x < w; x++) {
            double acc = 0;
            for (int y = -r; y <= r; y++) acc += tmp[(size_t)std::min(h - 1, std::max(0, y)) * w + x];
            for (int y = 0; y < h; y++) {
                m[(long)y * w + x] = (float)(acc / (2 * r + 1));
                acc += tmp[(size_t)std::min(h - 1, y + r + 1) * w + x] - tmp[(size_t)std::max(0, y - r) * w + x];
            }
        }
    }
}

// ---------------------------------------------------------------- physics
struct ShardState {
    V3 pos;   // centroid position (layer px)
    M3 rot;   // orientation
    double scale = 1, alpha = 1;
    double burn = 0;  // 0..1 burn progress (FADE_BURN)
};

struct ShardMotion {
    V3 v0;
    V3 axis;
    double omega = 0;  // rad/s
    double rEff = 1;
};

inline ShardMotion initialMotion(const Settings& s, const Shard& sh, size_t idx, double maxD) {
    uint64_t seed = (uint64_t)(uint32_t)s.seed * 31337ull + 99;
    auto U = [&](int k) { return hashU(seed, idx, (uint64_t)k); };
    ShardMotion m;
    V2 dir;
    double dn = 0;
    if (s.propagation == PROP_SWEEP) {
        double a = s.sweepAngleDeg * kPi / 180.0;
        dir = V2(std::sin(a), -std::cos(a));
    } else {
        V2 d = sh.c - s.impact;
        double l = len(d);
        dir = l > 1e-6 ? d * (1.0 / l) : V2(0, -1);
        dn = clamp01(l / std::max(1.0, maxD));
    }
    double ra = U(1) * 2 * kPi;
    V2 rnd(std::cos(ra), std::sin(ra));
    V2 d2 = dir * (1 - s.forceRandom) + rnd * s.forceRandom;
    double l2 = len(d2);
    d2 = l2 > 1e-6 ? d2 * (1.0 / l2) : rnd;
    double mag = s.force * (0.6 + 0.8 * U(2)) * (1.25 - 0.5 * dn);
    double vz = -s.depthForce * (0.25 + 0.75 * U(3)) + s.depthForce * s.forceRandom * (U(4) - 0.5);
    m.v0 = V3(d2.x * mag, d2.y * mag, vz);
    // tumbling axis biased toward the layer plane so pieces visibly flip
    double aa = U(5) * 2 * kPi;
    m.axis = normalize(V3(std::cos(aa), std::sin(aa), (U(6) - 0.5) * 0.8));
    double sp = s.spin * kPi / 180.0;
    m.omega = sp * (1.0 + s.spinRandom * (2 * U(7) - 1)) * (U(8) < 0.5 ? -1 : 1);
    m.rEff = 0.35 * std::sqrt(std::max(1.0, sh.area)) + 0.5 * s.thickness;
    return m;
}

inline ShardState simulate(const Settings& s, const Shard& sh, const ShardMotion& m, double tau) {
    ShardState st;
    double ga = s.gravityAngleDeg * kPi / 180.0;
    V3 g(s.gravity * std::sin(ga), -s.gravity * std::cos(ga), -s.gravityDepth);
    double k = std::max(0.0, s.drag);
    V3 x0(sh.c.x, sh.c.y, 0);
    tau = std::max(0.0, tau);
    if (!s.floor) {
        V3 x;
        double ang;
        if (k < 1e-6) {
            x = x0 + m.v0 * tau + g * (0.5 * tau * tau);
            ang = m.omega * tau;
        } else {
            double e = std::exp(-k * tau);
            V3 vt = g * (1.0 / k);
            x = x0 + vt * tau + (m.v0 - vt) * ((1 - e) / k);
            ang = m.omega * (1 - e) / k;
        }
        st.pos = x;
        st.rot = axisAngle(m.axis, ang);
    } else {
        V2 gd(g.x, g.y);
        double gl = len(gd);
        V2 n = gl > 1e-9 ? gd * (1.0 / gl) : V2(0, 1);
        double floorD = dot(s.floorPoint, n);
        V3 x = x0, v = m.v0;
        double omega = m.omega, ang = 0;
        int steps = (int)std::ceil(tau * 240.0);
        steps = std::min(std::max(steps, 1), 6000);
        double dt = tau / steps;
        double e = std::exp(-k * dt);
        bool resting = false;
        for (int i = 0; i < steps && tau > 0; i++) {
            if (!resting) {
                if (k < 1e-6) {
                    x = x + v * dt + g * (0.5 * dt * dt);
                    v = v + g * dt;
                } else {
                    V3 vt = g * (1.0 / k);
                    x = x + vt * dt + (v - vt) * ((1 - e) / k);
                    v = vt + (v - vt) * e;
                }
                ang += omega * dt;
                omega *= e;
                double sd = x.x * n.x + x.y * n.y - (floorD - m.rEff);
                if (sd > 0) {
                    x.x -= n.x * sd;
                    x.y -= n.y * sd;
                    double vn = v.x * n.x + v.y * n.y;
                    if (vn > 0) {
                        V3 vN(n.x * vn, n.y * vn, 0);
                        V3 vT = v - vN;
                        v = vT * (1 - s.friction) - vN * s.bounce;
                        omega *= (1 - 0.6 * s.friction);
                        if (vn * s.bounce < 0.02 * gl + 5.0 && len(vT) < 10.0) resting = true;
                    }
                }
            }
        }
        st.pos = x;
        st.rot = axisAngle(m.axis, ang);
    }
    double life = 0;
    if (s.fadeMode != FADE_NONE) life = smoothstep(s.fadeStart, s.fadeStart + std::max(1e-3, s.fadeDuration), tau);
    st.alpha = (s.fadeMode == FADE_OPACITY || s.fadeMode == FADE_BOTH) ? 1 - life : 1;
    st.scale = (s.fadeMode == FADE_SHRINK || s.fadeMode == FADE_BOTH) ? 1 - life : 1;
    st.burn = s.fadeMode == FADE_BURN ? life : 0;
    return st;
}

// ---------------------------------------------------------------- shading
struct Shade {
    double r, g, b;
};

inline Shade lightAt(const Settings& s, const FrameInput& in, V3 n, V3 p) {
    if (!s.compLights) {
        double a = s.lightAngleDeg * kPi / 180.0, e = s.lightElevationDeg * kPi / 180.0;
        V3 L(std::sin(a) * std::cos(e), -std::cos(a) * std::cos(e), -std::sin(e));
        double lam = std::max(0.0, dot(n, L)) * s.lightIntensity;
        return {lam, lam, lam};
    }
    Shade sh = {0, 0, 0};
    for (auto& l : in.lights) {
        if (l.type == 0) continue;
        V3 L = l.type == 1 ? normalize(l.dir) : normalize(l.pos - p);
        double lam = std::max(0.0, dot(n, L));
        sh.r += lam * l.r;
        sh.g += lam * l.g;
        sh.b += lam * l.b;
    }
    return sh;
}
inline Shade ambientOf(const Settings& s, const FrameInput& in) {
    if (!s.compLights) return {s.ambient, s.ambient, s.ambient};
    Shade a = {0, 0, 0};
    bool any = false;
    for (auto& l : in.lights)
        if (l.type == 0) {
            a.r += l.r;
            a.g += l.g;
            a.b += l.b;
            any = true;
        }
    if (!any && in.lights.empty()) return {s.ambient, s.ambient, s.ambient};
    return a;
}

// ---------------------------------------------------------------- faces
struct Face {
    Poly scr;       // output pixel coords, positive orientation
    bool textured = false;
    M3 inv;         // output pixel -> plane (u,v) homogeneous (layer px)
    float color[4]; // flat premultiplied color (if !textured)
    float mul[3];   // texture multiplier
    float alpha = 1;
    bool behind = false;
    double roughPx = 0;          // screen px per layer px, for edge roughening (0 = off)
    const Poly* rest = nullptr;  // rest polygon (layer px) when roughening
    const Grid* src = nullptr;   // texture source when not the live layer (frozen pieces)
    // burn: 0 = off, 1 = inv maps to rest (layer px) coords, 2 = inv maps to (t, depth) along rest edge bA->bB,
    // 3 = screen space: q = (pixel - burnScr) / burnK + burnO
    int burnKind = 0;
    V2 bA, bB, burnO, burnScr;
    double burnD = 1, burnT = 0, burnG = 1, burnK = 1;
};

// Burn field in rest space: distance from a start point on the shard's edge mixed with
// fractal noise, so the front eats in from one side with ragged fingers. Range ~[0,1].
inline double burnField(const Settings& s, V2 q, V2 O, double D) {
    double d = clamp01(len(q - O) / D);
    if (s.burnNoise <= 0) return d;
    uint64_t seed = (uint64_t)(uint32_t)s.seed * 0x9E3779B1ull + 0xB0;
    double sc = 1.0 / std::max(1.0, s.burnScale), amp = 1, sum = 0, norm = 0;
    for (int o = 0; o < 4; o++) {
        sum += amp * valueNoise(seed + (uint64_t)o * 131ull, q.x * sc + o * 5.7, q.y * sc - o * 3.3);
        norm += amp;
        amp *= 0.5;
        sc *= 2.0;
    }
    double n = clamp01((sum / norm - 0.5) * 2.2 + 0.5);
    return lerp(d, n, clamp01(s.burnNoise));
}
// approximate field change per layer px (used to turn band widths into field units)
inline double burnGrad(const Settings& s, double D) {
    double nz = clamp01(s.burnNoise);
    return (1 - nz) / D + nz * 1.5 / std::max(1.0, s.burnScale);
}
// colors a premultiplied pixel at rest point q; returns coverage multiplier (0 = burned away)
inline float burnPixel(const Settings& s, const Face& f, V2 q, float col[4]) {
    double fv = burnField(s, q, f.burnO, f.burnD);
    double dpx = (fv - f.burnT) / f.burnG;  // layer px ahead of the burn front
    double c = clamp01(dpx * f.burnK + 0.5);
    if (c <= 0) return 0;
    double t = s.burnEdge > 0 ? clamp01(dpx / s.burnEdge) : 1;
    double e = s.burnEdge > 0 ? 1 - t * t : 0;  // ember strength across the band
    double g = t * t * (3 - 2 * t);              // gradient position: edge color -> color 2
    double band = std::max(1e-3, s.burnEdge + s.burnChar);
    double ch = 1 - clamp01(dpx / band);
    ch = ch * ch * (3 - 2 * ch);
    float a = col[3];
    for (int k = 0; k < 3; k++) {
        double v = col[k] * (1 - ch) + s.charColor[k] * a * ch;
        double ember = s.emberColor[k] + (s.emberColor2[k] - s.emberColor[k]) * g;
        v += (ember * s.emberGlow * a - v) * e;
        col[k] = (float)v;
    }
    return (float)c;
}

struct ShardFaces {
    double depth = 0;
    std::vector<Face> faces;
};

inline bool buildShardFaces(const Settings& s, const FrameInput& in, const Shard& sh, const ShardState& st,
                            double refSign, ShardFaces& out) {
    out.faces.clear();
    if (st.alpha <= 0.001 || st.scale <= 0.001 || st.burn >= 0.999) return false;
    const M3& R = st.rot;
    double sc = st.scale;
    V3 c3(sh.c.x, sh.c.y, 0);
    V3 U = R * V3(sc, 0, 0), V = R * V3(0, sc, 0);
    V3 P0 = st.pos - (U * sh.c.x + V * sh.c.y);
    V3 nrm = R * V3(0, 0, -1);  // front normal (toward viewer at rest)
    double T = s.thickness * sc;
    V3 back = R * V3(0, 0, T);
    size_t n = sh.poly.size();
    std::vector<V3> F(n), B(n);
    std::vector<V2> Fs(n), Bs(n);
    double wsum = 0;
    for (size_t i = 0; i < n; i++) {
        F[i] = P0 + U * sh.poly[i].x + V * sh.poly[i].y;
        B[i] = F[i] + back;
        double w1, w2;
        if (!in.cam.project(F[i], Fs[i], &w1)) return false;
        if (T > 0 && !in.cam.project(B[i], Bs[i], &w2)) return false;
        wsum += w1;
    }
    V2 cs;
    double wc;
    in.cam.project(st.pos, cs, &wc);
    out.depth = wc;
    if (std::fabs(in.cam.m[2][2]) < 1e-12 && std::fabs(in.cam.m[2][0]) < 1e-12) out.depth = st.pos.z;  // ortho

    Shade amb = ambientOf(s, in);
    float alpha = (float)st.alpha;
    double fA = signedArea(Fs) * refSign;
    // burn setup (per shard)
    bool burning = s.fadeMode == FADE_BURN && st.burn > 0;
    V2 bO, bScr;
    double bD = 1, bT = 0, bG = 1, bK = 1;
    bool screenBurn = burning && s.burnScreen;
    if (burning) {
        uint64_t bs = (uint64_t)(uint32_t)s.seed * 0xC2B2AE35ull + 0xB1;
        uint64_t ka = (uint64_t)(int64_t)std::llround(sh.c.x * 8), kb = (uint64_t)(int64_t)std::llround(sh.c.y * 8);
        size_t k = std::min(n - 1, (size_t)(hashU(bs, ka, kb) * n));
        bO = sh.poly[k] + (sh.poly[(k + 1) % n] - sh.poly[k]) * hashU(bs ^ 0x77, ka, kb);
        for (auto& v : sh.poly) bD = std::max(bD, len(v - bO));
        bG = burnGrad(s, bD);
        double wE = s.burnEdge * bG, wC = s.burnChar * bG;
        bT = -(wE + wC) + st.burn * (1 + wE + wC);
        V2 p0, p1;
        double w0, w1;
        if (in.cam.project(st.pos, p0, &w0) && in.cam.project(st.pos + R * V3(sc, 0, 0), p1, &w1))
            bK = std::max(0.05, len(p1 - p0));
        if (s.burnScreen) {
            // screen px per layer px without the piece's tilt: a camera-facing step at the piece's depth
            V2 q0, q1;
            if (in.cam.project(st.pos, q0) && in.cam.project(st.pos + V3(sc, 0, 0), q1)) bK = std::max(0.05, len(q1 - q0));
            V3 o3 = P0 + U * bO.x + V * bO.y;
            if (!in.cam.project(o3, bScr)) screenBurn = false;
        }
    }
    auto setBurn = [&](Face& f, int kind) {
        if (!burning) return;
        f.burnKind = screenBurn ? 3 : kind;
        f.burnScr = bScr;
        f.burnO = bO;
        f.burnD = bD;
        f.burnT = bT;
        f.burnG = bG;
        f.burnK = bK;
    };
    auto addFlat = [&](Poly scr, Shade base, Shade light, bool behind, int bKind = 0, V3 o = V3(), V3 ax = V3(),
                       V3 ay = V3(), V2 a = V2(), V2 b = V2()) {
        if (std::fabs(signedArea(scr)) < 0.02) return;
        makePositive(scr);
        Face f;
        if (burning && bKind) {
            M3 H = in.cam.planeHomography(o, ax, ay);
            if (!screenBurn && !H.invert(f.inv)) return;
            setBurn(f, bKind);
            f.bA = a;
            f.bB = b;
        }
        f.scr = scr;
        f.textured = false;
        f.color[0] = (float)std::min(1.0, base.r * (amb.r + light.r));
        f.color[1] = (float)std::min(1.0, base.g * (amb.g + light.g));
        f.color[2] = (float)std::min(1.0, base.b * (amb.b + light.b));
        f.color[3] = 1.0f;
        f.alpha = alpha;
        f.behind = behind;
        out.faces.push_back(f);
    };
    Shade sideBase;
    if (s.sideMode == SIDE_CUSTOM)
        sideBase = {s.sideColor[0], s.sideColor[1], s.sideColor[2]};
    else
        sideBase = {sh.mean[0] * 0.85, sh.mean[1] * 0.85, sh.mean[2] * 0.85};

    // sides (behind the front face, so draw first)
    if (T > 0.01) {
        for (size_t i = 0; i < n; i++) {
            size_t j = (i + 1) % n;
            Poly q = {Fs[i], Fs[j], Bs[j], Bs[i]};
            // outward normal of edge i in rest space: polygon positive orientation (y-down)
            V2 e = sh.poly[j] - sh.poly[i];
            V3 on = normalize(R * V3(e.y, -e.x, 0));
            // visible if it faces the camera: orientation of projected quad vs. front reference
            // winding normal of (Fi,Fj,Bj,Bi) equals the outward normal, the opposite of the
            // front face convention, so it is visible when its projected area is negative.
            double a = -signedArea(q) * refSign;
            if (a <= 0.02) continue;
            V3 mid = (F[i] + F[j] + B[i] + B[j]) * 0.25;
            Shade L = lightAt(s, in, on, mid);
            bool behind = mid.z > 0.5;
            addFlat(q, sideBase, L, behind, 2, F[i], F[j] - F[i], back, sh.poly[i], sh.poly[j]);
        }
    }
    // the side test above uses a winding where visible quads have positive area; if
    // the polygon is clockwise in screen space this flips, handled by refSign.

    bool frontVisible = fA > 0;
    if (frontVisible || T <= 0.01) {
        Face f;
        f.scr = Fs;
        makePositive(f.scr);
        M3 H = in.cam.planeHomography(P0, U, V);
        if (!H.invert(f.inv)) return !out.faces.empty();
        f.textured = true;
        if (s.roughAmount > 0) {
            f.roughPx = std::sqrt(std::fabs(signedArea(Fs)) / std::max(1e-6, sh.area * sc * sc)) * sc;
            f.rest = &sh.poly;
        }
        double fs = s.faceShading;
        Shade L = lightAt(s, in, frontVisible ? nrm : nrm * -1.0, st.pos);
        Shade L0 = lightAt(s, in, V3(0, 0, -1), c3);
        f.mul[0] = (float)std::max(0.0, 1.0 + fs * (L.r - L0.r));
        f.mul[1] = (float)std::max(0.0, 1.0 + fs * (L.g - L0.g));
        f.mul[2] = (float)std::max(0.0, 1.0 + fs * (L.b - L0.b));
        if (!frontVisible) {
            f.mul[0] *= 0.7f;
            f.mul[1] *= 0.7f;
            f.mul[2] *= 0.7f;
        }
        f.alpha = alpha;
        f.behind = st.pos.z > 0.5;
        setBurn(f, 1);
        if (sh.srcIdx >= 0) f.src = &in.freeze[sh.srcIdx];
        out.faces.push_back(f);
    } else {
        // back face visible
        Poly bs = Bs;
        Shade L = lightAt(s, in, nrm * -1.0, st.pos + back);
        if (s.backMode == BACK_SOURCE) {
            Face f;
            f.scr = bs;
            makePositive(f.scr);
            M3 H = in.cam.planeHomography(P0 + back, U, V);
            if (!H.invert(f.inv)) return !out.faces.empty();
            f.textured = true;
            if (s.roughAmount > 0) {
                f.roughPx = std::sqrt(std::fabs(signedArea(Bs)) / std::max(1e-6, sh.area * sc * sc)) * sc;
                f.rest = &sh.poly;
            }
            double k = 0.55;
            f.mul[0] = (float)(k * (amb.r + L.r));
            f.mul[1] = (float)(k * (amb.g + L.g));
            f.mul[2] = (float)(k * (amb.b + L.b));
            f.alpha = alpha;
            f.behind = (st.pos + back).z > 0.5;
            setBurn(f, 1);
            if (sh.srcIdx >= 0) f.src = &in.freeze[sh.srcIdx];
            out.faces.push_back(f);
        } else {
            addFlat(bs, sideBase, L, (st.pos + back).z > 0.5, 1, P0 + back, U, V);
        }
    }
    return !out.faces.empty();
}

// premultiplied "over" with coverage
inline void overPx(float* d, const float c[4], float cov) {
    float a = c[3] * cov;
    if (a <= 0) return;
    float k = 1 - a;
    d[0] = c[0] * cov + d[0] * k;
    d[1] = c[1] * cov + d[1] * k;
    d[2] = c[2] * cov + d[2] * k;
    d[3] = a + d[3] * k;
}

inline void rasterFace(const Settings& s, const Face& f, const FrameInput& in, const float* maskBuf, Grid& front,
                       Grid& behind, int y0, int y1) {
    const Poly& p = f.scr;
    size_t n = p.size();
    if (n < 3) return;
    double minx = 1e30, maxx = -1e30, miny = 1e30, maxy = -1e30;
    for (auto& v : p) {
        minx = std::min(minx, v.x);
        maxx = std::max(maxx, v.x);
        miny = std::min(miny, v.y);
        maxy = std::max(maxy, v.y);
    }
    Grid& dst = f.behind ? behind : front;
    double grow = f.rest ? s.roughAmount * 1.415 * f.roughPx : 0.0;
    int ix0 = std::max(0, (int)std::floor(minx - 1 - grow)), ix1 = std::min(dst.w - 1, (int)std::ceil(maxx + 1 + grow));
    int iy0 = std::max(y0, (int)std::floor(miny - 1 - grow)), iy1 = std::min(y1 - 1, (int)std::ceil(maxy + 1 + grow));
    if (ix0 > ix1 || iy0 > iy1) return;
    // edge equations: inside if cross(e, p - a) >= 0 for positive orientation (y-down: positive area)
    std::vector<double> ea(n), eb(n), ec(n);
    for (size_t i = 0; i < n; i++) {
        V2 a = p[i], b = p[(i + 1) % n];
        V2 e = b - a;
        double l = len(e);
        if (l < 1e-9) {
            ea[i] = eb[i] = 0;
            ec[i] = 1e9;
            continue;
        }
        // d = cross(e, q - a)/l
        ea[i] = -e.y / l;
        eb[i] = e.x / l;
        ec[i] = (e.y * a.x - e.x * a.y) / l;
    }
    const Grid& src = in.src;
    for (int y = iy0; y <= iy1; y++) {
        double py = y + 0.5;
        for (int x = ix0; x <= ix1; x++) {
            double px = x + 0.5;
            double dmin = 1e9;
            for (size_t i = 0; i < n; i++) {
                double d = ea[i] * px + eb[i] * py + ec[i];
                if (d < dmin) dmin = d;
                if (dmin < -0.5 - grow) break;
            }
            if (dmin <= -0.5 - grow) continue;
            float cov = (float)std::min(1.0, dmin + 0.5) * f.alpha;
            float col[4];
            if (f.textured) {
                const M3& h = f.inv;
                double U = h.m[0][0] * px + h.m[0][1] * py + h.m[0][2];
                double V = h.m[1][0] * px + h.m[1][1] * py + h.m[1][2];
                double Wh = h.m[2][0] * px + h.m[2][1] * py + h.m[2][2];
                if (std::fabs(Wh) < 1e-12) continue;
                U /= Wh;
                V /= Wh;
                if (f.rest && dmin < grow + 0.5) {
                    const Poly& rp = *f.rest;
                    double c = warpedDist(s, in, U, V, [&](V2 q) { return polyInsideDist(rp, q); }, false) * f.roughPx + 0.5;
                    if (c <= 0) continue;
                    cov = (float)std::min(1.0, c) * f.alpha;
                }
                double gx = U * in.dsx - src.ox, gy = V * in.dsy - src.oy;
                if (f.src)
                    sampleBilinear(*f.src, U * in.dsx - f.src->ox, V * in.dsy - f.src->oy, col);
                else
                    sampleBilinear(src, gx, gy, col);
                if (maskBuf) {
                    float m = sampleScalar(maskBuf, src.w, src.h, gx, gy);
                    col[0] *= m;
                    col[1] *= m;
                    col[2] *= m;
                    col[3] *= m;
                }
                col[0] = std::min(col[3], col[0] * f.mul[0]);
                col[1] = std::min(col[3], col[1] * f.mul[1]);
                col[2] = std::min(col[3], col[2] * f.mul[2]);
            } else {
                col[0] = f.color[0];
                col[1] = f.color[1];
                col[2] = f.color[2];
                col[3] = f.color[3];
            }
            if (f.burnKind == 3) {
                float bc = burnPixel(s, f, (V2(px, py) - f.burnScr) * (1.0 / f.burnK) + f.burnO, col);
                if (bc <= 0) continue;
                cov *= bc;
            } else if (f.burnKind) {
                const M3& h = f.inv;
                double U = h.m[0][0] * px + h.m[0][1] * py + h.m[0][2];
                double V = h.m[1][0] * px + h.m[1][1] * py + h.m[1][2];
                double Wh = h.m[2][0] * px + h.m[2][1] * py + h.m[2][2];
                if (std::fabs(Wh) < 1e-12) continue;
                U /= Wh;
                V /= Wh;
                V2 q = f.burnKind == 1 ? V2(U, V) : f.bA + (f.bB - f.bA) * clamp01(U);
                float bc = burnPixel(s, f, q, col);
                if (bc <= 0) continue;
                cov *= bc;
            }
            overPx(dst.px(x, y), col, cov);
        }
    }
}

// ---------------------------------------------------------------- the effect
class Engine {
public:
    // Build shards for the given layer size & settings (cache key: pattern settings + size)
    void buildShards(const Settings& s, const FrameInput& in) {
        std::vector<Poly> cells = generateCells(s, in.W, in.H);
        shards.clear();
        shards.resize(cells.size());
        double maxD = 0;
        V2 corners[4] = {V2(0, 0), V2(in.W, 0), V2(in.W, in.H), V2(0, in.H)};
        for (auto& k : corners) maxD = std::max(maxD, len(k - s.impact));
        maxDist = maxD;
        int threads = in.threads > 0 ? in.threads : (int)std::max(1u, std::thread::hardware_concurrency());
        parallelFor((int)cells.size(), threads, [&](int a, int b) {
            for (int i = a; i < b; i++) {
                Shard& sh = shards[i];
                sh.poly = cells[i];
                sh.c = centroid(sh.poly);
                sh.area = signedArea(sh.poly);
                sh.radius = 0;
                for (auto& v : sh.poly) sh.radius = std::max(sh.radius, len(v - sh.c));
                measure(sh, in);
            }
        });
        // release thresholds
        double sweepMin = 1e30, sweepMax = -1e30;
        double a = s.sweepAngleDeg * kPi / 180.0;
        V2 sd(std::sin(a), -std::cos(a));
        for (auto& k : corners) {
            sweepMin = std::min(sweepMin, dot(k, sd));
            sweepMax = std::max(sweepMax, dot(k, sd));
        }
        uint64_t seed = (uint64_t)(uint32_t)s.seed * 48271ull + 7;
        for (size_t i = 0; i < shards.size(); i++) {
            Shard& sh = shards[i];
            double t;
            double u = hashU(seed, i, 0);
            switch (s.propagation) {
                case PROP_SWEEP: t = (dot(sh.c, sd) - sweepMin) / std::max(1e-9, sweepMax - sweepMin); break;
                case PROP_RANDOM: t = u; break;
                case PROP_LAYER:
                    if (in.timing && in.tw > 0 && in.th > 0) {
                        double gx = sh.c.x / std::max(1, in.W) * in.tw, gy = sh.c.y / std::max(1, in.H) * in.th;
                        t = sampleScalar(in.timing, in.tw, in.th, gx, gy);
                    } else
                        t = u;
                    break;
                default: t = len(sh.c - s.impact) / std::max(1.0, maxD); break;
            }
            if (s.invertTiming) t = 1 - t;
            t = clamp01(t);
            if (s.propagation != PROP_RANDOM) t = clamp01(lerp(t, u, s.randomness * 0.5) + (u - 0.5) * s.randomness * 0.2);
            sh.release = 0.002 + 0.996 * t;
        }
    }

    void render(const Settings& s, const FrameInput& in, Grid& dst) {
        int threads = in.threads > 0 ? in.threads : (int)std::max(1u, std::thread::hardware_concurrency());
        threads = std::min(threads, 32);
        updateTiming(s, in);

        // ---- static layer (in src grid)
        const Grid& src = in.src;
        size_t sN = (size_t)src.w * src.h;
        std::vector<float> hole(sN, 0.0f), crack(sN, 0.0f);
        const float holeGain = s.roughAmount > 0 ? 1.35f : 1.0f;
        std::vector<int> rel, crk;
        for (size_t i = 0; i < shards.size(); i++) {
            if (shards[i].maskCov <= 0.0005) continue;
            if (shards[i].released) rel.push_back((int)i);
            else if (s.cracks && shards[i].crack > 0) crk.push_back((int)i);
        }
        parallelFor(src.h, threads, [&](int ya, int yb) {
            for (int idx : rel) rasterHoleRows(s, shards[idx].poly, in, hole.data(), ya, yb);
            for (int idx : crk) rasterCrackRows(s, shards[idx], in, crack.data(), ya, yb);
        });
        std::vector<float> stat(sN * 4);
        Grid S;
        S.data = stat.data();
        S.w = src.w;
        S.h = src.h;
        S.stride = (long)src.w * 4;
        S.ox = src.ox;
        S.oy = src.oy;
        bool showRemain = s.output != OUT_SHARDS;
        parallelFor(src.h, threads, [&](int ya, int yb) {
            for (int y = ya; y < yb; y++)
                for (int x = 0; x < src.w; x++) {
                    size_t k = (size_t)y * src.w + x;
                    const float* p = src.px(x, y);
                    float* o = S.px(x, y);
                    if (!showRemain) {
                        o[0] = o[1] = o[2] = o[3] = 0;
                        continue;
                    }
                    float m = in.mask ? in.mask[k] : 1.0f;
                    // jagged edges: anti-aliased coverage of neighbouring holes can add up to a bit
                    // under 1 where several meet, so nudge it up to leave no faint specks
                    float keep = 1.0f - m * std::min(1.0f, hole[k] * holeGain);
                    for (int c = 0; c < 4; c++) o[c] = p[c] * keep;
                    float ca = crack[k] * m;
                    if (ca > 0) {
                        o[0] = o[0] * (1 - ca) + s.crackColor[0] * o[3] * ca;
                        o[1] = o[1] * (1 - ca) + s.crackColor[1] * o[3] * ca;
                        o[2] = o[2] * (1 - ca) + s.crackColor[2] * o[3] * ca;
                    }
                }
        });

        // ---- moving shards
        size_t dN = (size_t)dst.w * dst.h;
        std::vector<float> accF, accB;
        bool showShards = s.output != OUT_REMAINING;
        if (showShards && !rel.empty()) {
            accF.assign(dN * 4, 0.0f);
            accB.assign(dN * 4, 0.0f);
            std::vector<float> smpF(dN * 4), smpB(dN * 4);
            Grid GF = dst, GB = dst;
            GF.data = smpF.data();
            GF.stride = (long)dst.w * 4;
            GB.data = smpB.data();
            GB.stride = (long)dst.w * 4;
            int N = in.motionBlur ? std::max(1, in.mbSamples) : 1;
            double refSign = referenceSign(in);
            std::vector<ShardMotion> motions(rel.size());
            for (size_t k = 0; k < rel.size(); k++) motions[k] = initialMotion(s, shards[rel[k]], rel[k], maxDist);
            for (int smp = 0; smp < N; smp++) {
                if (in.abortFlag && in.abortFlag->load()) return;
                double dtSec = 0;
                if (N > 1) {
                    double f = in.shutterPhase + in.shutterAngle * (smp + 0.5) / N;
                    dtSec = f * in.frameDur;
                }
                std::vector<ShardFaces> list(rel.size());
                std::vector<int> order;
                parallelFor((int)rel.size(), threads, [&](int a, int b) {
                    for (int k = a; k < b; k++) {
                        const Shard& sh = shards[rel[k]];
                        double tau = sh.tau;
                        if (s.timeMode == TIME_REAL)
                            tau += dtSec * s.timeScale;
                        else
                            tau += dtSec * in.dPdt * s.driveDuration;
                        ShardState st = simulate(s, sh, motions[k], tau);
                        buildShardFaces(s, in, sh, st, refSign, list[k]);
                    }
                });
                for (size_t k = 0; k < rel.size(); k++)
                    if (!list[k].faces.empty()) order.push_back((int)k);
                std::stable_sort(order.begin(), order.end(),
                                 [&](int a, int b) { return list[a].depth > list[b].depth; });
                std::fill(smpF.begin(), smpF.end(), 0.0f);
                std::fill(smpB.begin(), smpB.end(), 0.0f);
                parallelFor(dst.h, threads, [&](int ya, int yb) {
                    for (int k : order)
                        for (auto& f : list[k].faces) rasterFace(s, f, in, in.mask, GF, GB, ya, yb);
                });
                float w = 1.0f / N;
                for (size_t i = 0; i < dN * 4; i++) {
                    accF[i] += smpF[i] * w;
                    accB[i] += smpB[i] * w;
                }
            }
        }

        // ---- composite: front over (static over behind)
        M3 sinv;
        bool warp = !in.camIdentityOnPlane;
        if (warp) {
            M3 H = in.cam.planeHomography(V3(0, 0, 0), V3(1, 0, 0), V3(0, 1, 0));
            if (!H.invert(sinv)) warp = false;
        }
        parallelFor(dst.h, threads, [&](int ya, int yb) {
            for (int y = ya; y < yb; y++)
                for (int x = 0; x < dst.w; x++) {
                    float st[4] = {0, 0, 0, 0};
                    if (showRemain) {
                        if (!warp) {
                            int sx = x + dst.ox - S.ox, sy = y + dst.oy - S.oy;
                            if (sx >= 0 && sy >= 0 && sx < S.w && sy < S.h) std::memcpy(st, S.px(sx, sy), sizeof st);
                        } else {
                            double px = x + 0.5, py = y + 0.5;
                            double U = sinv.m[0][0] * px + sinv.m[0][1] * py + sinv.m[0][2];
                            double V = sinv.m[1][0] * px + sinv.m[1][1] * py + sinv.m[1][2];
                            double Wh = sinv.m[2][0] * px + sinv.m[2][1] * py + sinv.m[2][2];
                            if (Wh > 1e-12) sampleBilinear(S, U / Wh * in.dsx - S.ox, V / Wh * in.dsy - S.oy, st);
                        }
                    }
                    float* o = dst.px(x, y);
                    float r[4] = {0, 0, 0, 0};
                    if (!accB.empty()) std::memcpy(r, &accB[((size_t)y * dst.w + x) * 4], sizeof r);
                    overPx(r, st, 1.0f);
                    if (!accF.empty()) overPx(r, &accF[((size_t)y * dst.w + x) * 4], 1.0f);
                    std::memcpy(o, r, sizeof r);
                }
        });
    }

    std::vector<Shard> shards;
    double maxDist = 1;

private:
    void measure(Shard& sh, const FrameInput& in) {
        const Grid& src = in.src;
        double minx = 1e30, maxx = -1e30, miny = 1e30, maxy = -1e30;
        for (auto& v : sh.poly) {
            minx = std::min(minx, v.x * in.dsx - src.ox);
            maxx = std::max(maxx, v.x * in.dsx - src.ox);
            miny = std::min(miny, v.y * in.dsy - src.oy);
            maxy = std::max(maxy, v.y * in.dsy - src.oy);
        }
        int x0 = std::max(0, (int)std::floor(minx)), x1 = std::min(src.w - 1, (int)std::ceil(maxx));
        int y0 = std::max(0, (int)std::floor(miny)), y1 = std::min(src.h - 1, (int)std::ceil(maxy));
        size_t n = sh.poly.size();
        double acc[4] = {0, 0, 0, 0}, mcov = 0;
        long cnt = 0;
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++) {
                V2 q((x + 0.5 + src.ox) / in.dsx, (y + 0.5 + src.oy) / in.dsy);
                bool inside = true;
                for (size_t i = 0; i < n && inside; i++)
                    if (cross(sh.poly[(i + 1) % n] - sh.poly[i], q - sh.poly[i]) < 0) inside = false;
                if (!inside) continue;
                cnt++;
                float m = in.mask ? in.mask[(size_t)y * src.w + x] : 1.0f;
                mcov += m;
                const float* p = src.px(x, y);
                for (int c = 0; c < 4; c++) acc[c] += p[c] * m;
            }
        if (cnt == 0) {
            // tiny shard: sample centroid
            double gx = sh.c.x * in.dsx - src.ox, gy = sh.c.y * in.dsy - src.oy;
            float col[4];
            sampleBilinear(src, gx, gy, col);
            float m = in.mask ? sampleScalar(in.mask, src.w, src.h, gx, gy) : 1.0f;
            for (int c = 0; c < 4; c++) acc[c] = col[c] * m;
            mcov = m;
            cnt = 1;
        }
        sh.maskCov = mcov / cnt;
        double a = acc[3];
        if (a > 1e-6) {
            sh.mean[0] = (float)(acc[0] / a);
            sh.mean[1] = (float)(acc[1] / a);
            sh.mean[2] = (float)(acc[2] / a);
        } else {
            sh.mean[0] = sh.mean[1] = sh.mean[2] = 0.5f;
        }
        sh.mean[3] = (float)(a / cnt);
    }

    void updateTiming(const Settings& s, const FrameInput& in) {
        double P = s.destruction;
        // suffix minimum of history for "latest time below threshold" queries
        std::vector<double> sufMin(in.hist.size());
        for (int k = (int)in.hist.size() - 1; k >= 0; k--)
            sufMin[k] = (k + 1 < (int)in.hist.size()) ? std::min(in.hist[k], sufMin[k + 1]) : in.hist[k];
        for (auto& sh : shards) {
            sh.released = P >= sh.release && sh.maskCov > 0.0005;
            sh.crack = 0;
            sh.tau = 0;
            sh.srcIdx = -1;
            if (sh.released && !in.freeze.empty()) {
                sh.srcIdx = 0;
                for (size_t k = 1; k < in.freezeLevel.size() && k < in.freeze.size(); k++)
                    if (in.freezeLevel[k] <= sh.release) sh.srcIdx = (int)k;
            }
            if (sh.released) {
                if (s.timeMode == TIME_DRIVEN || in.hist.size() < 2) {
                    sh.tau = (P - sh.release) * s.driveDuration;
                } else {
                    // largest k with sufMin[k] < release
                    int lo = 0, hi = (int)sufMin.size() - 1, best = -1;
                    while (lo <= hi) {
                        int mid = (lo + hi) / 2;
                        if (sufMin[mid] < sh.release) {
                            best = mid;
                            lo = mid + 1;
                        } else
                            hi = mid - 1;
                    }
                    double tRel;
                    if (best < 0)
                        tRel = in.histT0;
                    else if (best + 1 < (int)in.hist.size()) {
                        double a = in.hist[best], b = in.hist[best + 1];
                        double f = (b - a) > 1e-12 ? (sh.release - a) / (b - a) : 1.0;
                        tRel = in.histT0 + (best + clamp01(f)) * in.histDt;
                    } else
                        tRel = in.now;
                    sh.tau = std::max(0.0, in.now - tRel) * s.timeScale;
                }
            } else if (s.cracks && s.crackLead > 0) {
                sh.crack = P > 0 ? smoothstep(std::max(0.0, sh.release - s.crackLead), sh.release, P) : 0.0;
            }
        }
    }

    double referenceSign(const FrameInput& in) {
        // orientation of a positive layer-space triangle after projection
        V2 a, b, c;
        double cx = in.W * 0.5, cy = in.H * 0.5;
        in.cam.project(V3(cx, cy, 0), a);
        in.cam.project(V3(cx + 10, cy, 0), b);
        in.cam.project(V3(cx + 10, cy + 10, 0), c);
        double ar = cross(b - a, c - a);
        return ar >= 0 ? 1.0 : -1.0;
    }

    void rasterHoleRows(const Settings& s, const Poly& poly, const FrameInput& in, float* hole, int ya, int yb) {
        const Grid& src = in.src;
        size_t n = poly.size();
        std::vector<V2> p(n);
        double miny = 1e30, maxy = -1e30, minx = 1e30, maxx = -1e30;
        for (size_t i = 0; i < n; i++) {
            p[i] = V2(poly[i].x * in.dsx - src.ox, poly[i].y * in.dsy - src.oy);
            miny = std::min(miny, p[i].y);
            maxy = std::max(maxy, p[i].y);
            minx = std::min(minx, p[i].x);
            maxx = std::max(maxx, p[i].x);
        }
        double grow = s.roughAmount > 0 ? s.roughAmount * 1.415 * in.dsx : 0.0;
        int y0 = std::max(ya, (int)std::floor(miny - 1 - grow)), y1 = std::min(yb - 1, (int)std::ceil(maxy + 1 + grow));
        int x0 = std::max(0, (int)std::floor(minx - 1 - grow)), x1 = std::min(src.w - 1, (int)std::ceil(maxx + 1 + grow));
        if (y0 > y1 || x0 > x1) return;
        std::vector<double> ea(n), eb(n), ec(n);
        for (size_t i = 0; i < n; i++) {
            V2 a = p[i], e = p[(i + 1) % n] - a;
            double l = len(e);
            if (l < 1e-9) {
                ea[i] = eb[i] = 0;
                ec[i] = 1e9;
                continue;
            }
            ea[i] = -e.y / l;
            eb[i] = e.x / l;
            ec[i] = (e.y * a.x - e.x * a.y) / l;
        }
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++) {
                double px = x + 0.5, py = y + 0.5, dmin = 1e9;
                for (size_t i = 0; i < n; i++) dmin = std::min(dmin, ea[i] * px + eb[i] * py + ec[i]);
                if (dmin <= -0.5 - grow) continue;
                double c = dmin + 0.5;
                if (grow > 0 && dmin < grow + 0.5) {
                    c = warpedDist(s, in, (px + src.ox) / in.dsx, (py + src.oy) / in.dsy,
                                   [&](V2 q) { return polyInsideDistOpen(poly, q, in.W, in.H); }, true) *
                            in.dsx + 0.5;
                }
                if (c <= 0) continue;
                hole[(size_t)y * src.w + x] += (float)std::min(1.0, c);
            }
    }

    void rasterCrackRows(const Settings& s, const Shard& sh, const FrameInput& in, float* crack, int ya, int yb) {
        const Grid& src = in.src;
        double hw = std::max(0.3, s.crackWidth * 0.5 * in.dsx);
        double grow = s.roughAmount > 0 ? s.roughAmount * 1.415 * in.dsx : 0.0;
        float strength = (float)(sh.crack * s.crackOpacity);
        size_t n = sh.poly.size();
        for (size_t i = 0; i < n; i++) {
            V2 A = sh.poly[i], B = sh.poly[(i + 1) % n];
            // skip edges lying on the layer border
            auto onB = [&](V2 v) { return v.x < 0.01 || v.y < 0.01 || v.x > in.W - 0.01 || v.y > in.H - 0.01; };
            if (onB(A) && onB(B) && (std::fabs(A.x - B.x) < 0.01 || std::fabs(A.y - B.y) < 0.01)) continue;
            V2 a(A.x * in.dsx - src.ox, A.y * in.dsy - src.oy), b(B.x * in.dsx - src.ox, B.y * in.dsy - src.oy);
            int x0 = std::max(0, (int)std::floor(std::min(a.x, b.x) - hw - 1 - grow));
            int x1 = std::min(src.w - 1, (int)std::ceil(std::max(a.x, b.x) + hw + 1 + grow));
            int y0 = std::max(ya, (int)std::floor(std::min(a.y, b.y) - hw - 1 - grow));
            int y1 = std::min(yb - 1, (int)std::ceil(std::max(a.y, b.y) + hw + 1 + grow));
            V2 e = b - a;
            double el2 = std::max(1e-12, dot(e, e));
            for (int y = y0; y <= y1; y++)
                for (int x = x0; x <= x1; x++) {
                    V2 q(x + 0.5, y + 0.5);
                    double d;
                    if (grow > 0) {
                        d = std::fabs(warpedDist(s, in, (q.x + src.ox) / in.dsx, (q.y + src.oy) / in.dsy, [&](V2 r) {
                                V2 rq(r.x * in.dsx - src.ox, r.y * in.dsy - src.oy);
                                double t = clamp01(dot(rq - a, e) / el2);
                                return len(rq - (a + e * t)) / in.dsx;
                            })) * in.dsx;
                    } else {
                        double t = clamp01(dot(q - a, e) / el2);
                        d = len(q - (a + e * t));
                    }
                    double cov = clamp01(hw + 0.5 - d);
                    if (cov <= 0) continue;
                    float v = (float)cov * strength;
                    float& c = crack[(size_t)y * src.w + x];
                    if (v > c) c = v;
                }
        }
    }
};

}  // namespace frac
