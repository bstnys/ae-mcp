// Offline renderer for the Fracture engine.
// usage: render_test in.rgba W H out.rgba [key=value ...]
// in/out are raw 8-bit straight RGBA. Output is the layer extended by `extend` px.
#include "../native/FractureEngine.hpp"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>

using namespace frac;

int main(int argc, char** argv) {
    if (argc < 5) {
        fprintf(stderr, "usage: render_test in.rgba W H out.rgba [k=v...]\n");
        return 1;
    }
    int W = atoi(argv[2]), H = atoi(argv[3]);
    std::map<std::string, std::string> kv;
    for (int i = 5; i < argc; i++) {
        std::string a = argv[i];
        size_t e = a.find('=');
        if (e != std::string::npos) kv[a.substr(0, e)] = a.substr(e + 1);
    }
    auto D = [&](const char* k, double d) { return kv.count(k) ? atof(kv[k].c_str()) : d; };
    std::vector<unsigned char> in8((size_t)W * H * 4);
    FILE* f = fopen(argv[1], "rb");
    if (!f || fread(in8.data(), 1, in8.size(), f) != in8.size()) {
        fprintf(stderr, "read fail\n");
        return 1;
    }
    fclose(f);
    std::vector<float> src((size_t)W * H * 4);
    for (size_t i = 0; i < (size_t)W * H; i++) {
        float a = in8[i * 4 + 3] / 255.f;
        for (int c = 0; c < 3; c++) src[i * 4 + c] = in8[i * 4 + c] / 255.f * a;
        src[i * 4 + 3] = a;
    }
    Settings s;
    s.destruction = D("destruction", 50) / 100.0;
    s.pattern = (int)D("pattern", 0);
    s.shardSize = D("size", 60);
    s.sizeVariation = D("sizevar", 50) / 100;
    s.impactDetail = D("detail", 50) / 100;
    s.seed = (int)D("seed", 0);
    s.propagation = (int)D("prop", 0);
    s.impact = V2(D("ix", 50) / 100 * W, D("iy", 50) / 100 * H);
    s.sweepAngleDeg = D("sweep", 90);
    s.randomness = D("random", 25) / 100;
    s.cracks = D("cracks", 1) != 0;
    s.crackLead = D("lead", 10) / 100;
    s.crackWidth = D("crackw", 1.5);
    s.timeMode = (int)D("timemode", 1);
    s.driveDuration = D("drive", 3);
    s.gravityAngleDeg = D("gangle", 180);
    s.gravity = D("gravity", 1200);
    s.gravityDepth = D("gdepth", 0);
    s.force = D("force", 350);
    s.forceRandom = D("frand", 35) / 100;
    s.depthForce = D("dforce", 250);
    s.spin = D("spin", 300);
    s.drag = D("drag", 0.4);
    s.floor = D("floor", 0) != 0;
    s.floorPoint = V2(D("fx", 50) / 100 * W, D("fy", 100) / 100 * H);
    s.bounce = D("bounce", 35) / 100;
    s.friction = D("friction", 30) / 100;
    s.thickness = D("thick", 6);
    s.faceShading = D("shading", 60) / 100;
    s.fadeMode = (int)D("fade", 0);
    s.fadeStart = D("fstart", 1.5);
    s.fadeDuration = D("fdur", 1.0);
    s.burnEdge = D("bedge", 4);
    s.burnChar = D("bchar", 12);
    s.emberGlow = D("glow", 150) / 100;
    s.burnScale = D("bscale", 30);
    s.burnNoise = D("bnoise", 40) / 100;
    s.burnScreen = D("bscreen", 1) != 0;
    s.output = (int)D("output", 0);
    s.roughAmount = D("rough", 0);
    s.roughScale = D("rscale", 12);
    s.roughDetail = (int)D("rdetail", 3);
    int extend = (int)D("extend", 200);
    double focal = D("focal", 1800);
    int cammode = (int)D("cam", 0);

    // optional mask: ellipse
    std::vector<float> mask;
    if (D("mask", 0) != 0) {
        Poly e;
        for (int i = 0; i < 96; i++) {
            double a = i * 2 * kPi / 96;
            e.push_back(V2(W * (0.5 + 0.3 * std::cos(a)), H * (0.5 + 0.32 * std::sin(a))));
        }
        mask.resize((size_t)W * H);
        rasterizeCoverage({e}, W, H, 1, 1, 0, 0, mask.data());
    }

    FrameInput in;
    in.W = W;
    in.H = H;
    in.src.data = src.data();
    in.src.w = W;
    in.src.h = H;
    in.src.stride = (long)W * 4;
    in.mask = mask.empty() ? nullptr : mask.data();
    int OW = W + 2 * extend, OH = H + 2 * extend;
    in.cam = cammode == 1 ? P34::orthographic(1, 1, -extend, -extend)
                          : P34::builtinPerspective(W, H, focal, 1, 1, -extend, -extend);
    in.motionBlur = D("mb", 0) != 0;
    in.mbSamples = (int)D("mbs", 8);
    in.shutterAngle = 0.5;
    in.shutterPhase = -0.25;
    in.frameDur = 1.0 / 30;
    in.dPdt = D("dpdt", 0.5);
    // real-time history: linear ramp 0..destruction over `ramp` seconds then hold
    double now = D("now", 2.0), ramp = D("ramp", 1.0);
    if (s.timeMode == TIME_REAL) {
        in.histDt = 1.0 / 30;
        in.histT0 = 0;
        int K = (int)std::round(now / in.histDt);
        for (int k = 0; k <= K; k++) in.hist.push_back(s.destruction * std::min(1.0, k * in.histDt / ramp));
        in.now = K * in.histDt;
    }
    std::vector<float> out((size_t)OW * OH * 4, 0.0f);
    Grid dst;
    dst.data = out.data();
    dst.w = OW;
    dst.h = OH;
    dst.stride = (long)OW * 4;
    dst.ox = -extend;
    dst.oy = -extend;
    Engine eng;
    eng.buildShards(s, in);
    eng.render(s, in, dst);
    fprintf(stderr, "shards=%zu\n", eng.shards.size());
    std::vector<unsigned char> o8(out.size());
    for (size_t i = 0; i < (size_t)OW * OH; i++) {
        float a = out[i * 4 + 3];
        for (int c = 0; c < 3; c++) {
            float v = a > 1e-6f ? out[i * 4 + c] / a : 0;
            o8[i * 4 + c] = (unsigned char)std::min(255.f, std::max(0.f, v * 255.f + 0.5f));
        }
        o8[i * 4 + 3] = (unsigned char)std::min(255.f, std::max(0.f, a * 255.f + 0.5f));
    }
    f = fopen(argv[4], "wb");
    fwrite(o8.data(), 1, o8.size(), f);
    fclose(f);
    printf("%d %d\n", OW, OH);
    return 0;
}
