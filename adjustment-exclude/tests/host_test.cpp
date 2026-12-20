// Stub After Effects host that drives the real plug-in code through
// GLOBAL_SETUP -> PARAMS_SETUP -> SMART_PRE_RENDER -> SMART_RENDER and checks the result
// against an independent forward mapping of the excluded layer.
#include "AEConfig.h"
#include "AE_Effect.h"
#include "AE_EffectCB.h"
#include "AE_EffectCBSuites.h"
#include "AE_EffectSuites.h"
#include "AE_GeneralPlug.h"
#include "AE_Macros.h"
#include "SPBasic.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

extern "C" PF_Err EffectMain(PF_Cmd, PF_InData*, PF_OutData*, PF_ParamDef*[], PF_LayerDef*, void*);

// ---------------------------------------------------------------- scenario
struct Scenario {
    std::string name;
    int bpc = 8;
    int ds = 1;                     // downsample divisor (1, 2, 4)
    double self[4][4];              // adjustment layer -> world
    double ex[4][4];                // excluded layer -> world
    bool ex3D = false;
    bool exHidden = false;
    A_long selfIndex = 1, exIndex = 3;
    double opacity = 100;
    bool useOpacity = true;
    double amount = 100;
    int view = 1;
    int exW = 160, exH = 100;       // excluded layer full-res size
    int exPadL = 12, exPadT = 7;    // effect-expanded border around the excluded layer (full res)
    bool expectRestore = true;
    bool hasCover = false;          // "Covering Layer 1": an opaque rectangle
    double cover[4][4];
    A_long coverIndex = 2;
    int covW = 120, covH = 400;
};
static Scenario S;
static const int CW = 640, CH = 400;  // comp / adjustment layer size
static const float IN_COL[4] = {0.1f, 0.6f, 0.9f, 1.0f};
static const double ZOOM = 1200;

static void ident(double m[4][4]) {
    memset(m, 0, sizeof(double) * 16);
    for (int i = 0; i < 4; i++) m[i][i] = 1;
}
// row-vector 2D transform: scale, rotate (deg), anchor, position
static void xform2D(double m[4][4], double sx, double sy, double rotDeg, double ax, double ay, double px, double py) {
    ident(m);
    double r = rotDeg * M_PI / 180, c = cos(r), s = sin(r);
    // p' = R*S*(p - a) + pos  -> rows of the row-vector matrix
    m[0][0] = sx * c; m[0][1] = sx * s;
    m[1][0] = -sy * s; m[1][1] = sy * c;
    m[3][0] = px - (ax * m[0][0] + ay * m[1][0]);
    m[3][1] = py - (ax * m[0][1] + ay * m[1][1]);
}

static void layerColor(double u, double v, float o[4]) {
    if (u < 0 || v < 0 || u >= S.exW || v >= S.exH) { o[0] = o[1] = o[2] = o[3] = 0; return; }
    o[0] = (float)(u / S.exW); o[1] = (float)(v / S.exH); o[2] = 0.25f; o[3] = 1;
}

// ---------------------------------------------------------------- params
static std::vector<PF_ParamDef> g_params;
static PF_Err checkout_param(PF_ProgPtr, PF_ParamIndex idx, A_long, A_long, A_u_long, PF_ParamDef* p) {
    if (idx <= 0 || idx >= (int)g_params.size()) return PF_Err_BAD_CALLBACK_PARAM;
    *p = g_params[idx];
    if (idx == 6) p->u.fs_d.value = S.amount;
    if (idx == 7) p->u.bd.value = S.useOpacity;
    if (idx == 8) p->u.pd.value = S.view;
    return PF_Err_NONE;
}
static PF_Err checkin_param(PF_ProgPtr, PF_ParamDef*) { return PF_Err_NONE; }
static PF_Err add_param(PF_ProgPtr, PF_ParamIndex, PF_ParamDefPtr def) { g_params.push_back(*def); return PF_Err_NONE; }
static PF_Err abort_cb(PF_ProgPtr) { return PF_Err_NONE; }

// ---------------------------------------------------------------- worlds
static PF_EffectWorld g_in, g_out, g_ex;
static std::vector<char> g_inBuf, g_outBuf, g_exBuf;
static void makeWorld(PF_EffectWorld& w, std::vector<char>& buf, int W, int H) {
    memset(&w, 0, sizeof w);
    int bpp = S.bpc == 32 ? 16 : (S.bpc == 16 ? 8 : 4);
    w.width = W; w.height = H;
    w.rowbytes = W * bpp + 32;
    buf.assign((size_t)w.rowbytes * H, 0);
    w.data = (PF_PixelPtr)buf.data();
    w.world_flags = S.bpc == 8 ? 0 : PF_WorldFlag_DEEP;
}
static void setPx(PF_EffectWorld& w, int x, int y, const float c[4]) {
    char* row = (char*)w.data + (size_t)y * w.rowbytes;
    if (S.bpc == 32) { PF_PixelFloat* p = (PF_PixelFloat*)row + x; p->red = c[0]; p->green = c[1]; p->blue = c[2]; p->alpha = c[3]; }
    else if (S.bpc == 16) { PF_Pixel16* p = (PF_Pixel16*)row + x; p->red = (A_u_short)(c[0] * 32768); p->green = (A_u_short)(c[1] * 32768); p->blue = (A_u_short)(c[2] * 32768); p->alpha = (A_u_short)(c[3] * 32768); }
    else { PF_Pixel8* p = (PF_Pixel8*)row + x; p->red = (A_u_char)(c[0] * 255 + .5f); p->green = (A_u_char)(c[1] * 255 + .5f); p->blue = (A_u_char)(c[2] * 255 + .5f); p->alpha = (A_u_char)(c[3] * 255 + .5f); }
}
static void getPx(const PF_EffectWorld& w, int x, int y, float c[4]) {
    const char* row = (const char*)w.data + (size_t)y * w.rowbytes;
    if (S.bpc == 32) { const PF_PixelFloat* p = (const PF_PixelFloat*)row + x; c[0] = p->red; c[1] = p->green; c[2] = p->blue; c[3] = p->alpha; }
    else if (S.bpc == 16) { const PF_Pixel16* p = (const PF_Pixel16*)row + x; c[0] = p->red / 32768.f; c[1] = p->green / 32768.f; c[2] = p->blue / 32768.f; c[3] = p->alpha / 32768.f; }
    else { const PF_Pixel8* p = (const PF_Pixel8*)row + x; c[0] = p->red / 255.f; c[1] = p->green / 255.f; c[2] = p->blue / 255.f; c[3] = p->alpha / 255.f; }
}

static PF_LRect g_inRect, g_exRect, g_covRect;
static PF_EffectWorld g_cov;
static std::vector<char> g_covBuf;
static PF_Err GetPixelFormat(const PF_EffectWorld*, PF_PixelFormat* f) {
    *f = S.bpc == 32 ? PF_PixelFormat_ARGB128 : (S.bpc == 16 ? PF_PixelFormat_ARGB64 : PF_PixelFormat_ARGB32);
    return PF_Err_NONE;
}
static PF_Err checkout_layer(PF_ProgPtr, PF_ParamIndex index, A_long, const PF_RenderRequest* req, A_long, A_long,
                             A_u_long, PF_CheckoutResult* r) {
    memset(r, 0, sizeof *r);
    PF_LRect full;
    if (index == 0) full = g_inRect;
    else if (index == 1) full = g_exRect;
    else if (index == 11 && S.hasCover) full = g_covRect;
    else return PF_Err_NONE;  // empty layer params: empty rect
    r->max_result_rect = full;
    r->result_rect.left = std::max(full.left, req->rect.left);
    r->result_rect.top = std::max(full.top, req->rect.top);
    r->result_rect.right = std::min(full.right, req->rect.right);
    r->result_rect.bottom = std::min(full.bottom, req->rect.bottom);
    if (index == 0 && (r->result_rect.left != full.left || r->result_rect.right != full.right)) {
        fprintf(stderr, "test host only supports full input requests\n");
        exit(9);
    }
    return PF_Err_NONE;
}
static PF_Err checkout_layer_pixels(PF_ProgPtr, A_long id, PF_EffectWorld** w) {
    if (id == 0) { *w = &g_in; return PF_Err_NONE; }
    if (id == 1) { *w = &g_ex; return PF_Err_NONE; }
    if (id == 6 && S.hasCover) { *w = &g_cov; return PF_Err_NONE; }
    return PF_Err_BAD_CALLBACK_PARAM;
}
static PF_Err checkin_layer_pixels(PF_ProgPtr, A_long) { return PF_Err_NONE; }
static PF_Err checkout_output(PF_ProgPtr, PF_EffectWorld** w) { *w = &g_out; return PF_Err_NONE; }

// ---------------------------------------------------------------- AEGP stubs
#define SELF ((AEGP_LayerH)0x11)
#define EXL ((AEGP_LayerH)0x22)
#define COMP ((AEGP_CompH)0x33)
#define COV ((AEGP_LayerH)0x55)
static void toA(const double m[4][4], A_Matrix4* o) { for (int i = 0; i < 16; i++) o->mat[i / 4][i % 4] = m[i / 4][i % 4]; }
static A_Err GetEffectLayer(PF_ProgPtr, AEGP_LayerH* l) { *l = SELF; return 0; }
static A_Err ConvertEffectToCompTime(PF_ProgPtr, A_long t, A_u_long s, A_Time* ct) { ct->value = t; ct->scale = s; return 0; }
static A_Err GetEffectCameraMatrix(PF_ProgPtr, const A_Time*, A_Matrix4* m, A_FpLong* d, A_short* w, A_short* h) {
    double c[4][4];
    ident(c);
    c[3][0] = CW * 0.5; c[3][1] = CH * 0.5; c[3][2] = -ZOOM;
    toA(c, m);
    *d = ZOOM; *w = CW; *h = CH;
    return 0;
}
static A_Err GetNewEffectForEffect(AEGP_PluginID, PF_ProgPtr, AEGP_EffectRefH* e) { *e = (AEGP_EffectRefH)0x44; return 0; }
static A_Err DisposeEffect(AEGP_EffectRefH) { return 0; }
static A_Err RegisterWithAEGP(AEGP_GlobalRefcon, const A_char*, AEGP_PluginID* id) { *id = 7; return 0; }
static A_Err GetLayerToWorldXform(AEGP_LayerH l, const A_Time*, A_Matrix4* m) { toA(l == SELF ? S.self : (l == COV ? S.cover : S.ex), m); return 0; }
static A_Err GetLayerParentComp(AEGP_LayerH, AEGP_CompH* c) { *c = COMP; return 0; }
static A_Err GetLayerIndex(AEGP_LayerH l, A_long* i) { *i = l == SELF ? S.selfIndex : (l == COV ? S.coverIndex : S.exIndex); return 0; }
static A_Err GetLayerFromLayerID(AEGP_CompH, AEGP_LayerIDVal id, AEGP_LayerH* l) {
    *l = id == 42 ? EXL : (id == 43 ? COV : nullptr);
    return *l ? 0 : 1;
}
static A_Err IsLayerVideoReallyOn(AEGP_LayerH l, A_Boolean* on) { *on = l == COV ? TRUE : !S.exHidden; return 0; }
static A_Err IsVideoActive(AEGP_LayerH, AEGP_LTimeMode, const A_Time*, A_Boolean* a) { *a = TRUE; return 0; }
static A_Err GetLayerFlags(AEGP_LayerH l, AEGP_LayerFlags* f) { *f = (l == EXL && S.ex3D) ? AEGP_LayerFlag_LAYER_IS_3D : 0; return 0; }
static int g_streams = 0;
static A_Err GetNewEffectStreamByIndex(AEGP_PluginID, AEGP_EffectRefH, PF_ParamIndex i, AEGP_StreamRefH* s) {
    *s = (AEGP_StreamRefH)(intptr_t)(0x100 + i);
    g_streams++;
    return 0;
}
static A_Err DisposeStream(AEGP_StreamRefH) { g_streams--; return 0; }
static A_Err GetNewStreamValue(AEGP_PluginID, AEGP_StreamRefH s, AEGP_LTimeMode, const A_Time*, A_Boolean, AEGP_StreamValue2* v) {
    v->streamH = s;
    // only Exclude Layer 1 (param 1) and Covering Layer 1 (param 11) are set
    v->val.layer_id = ((intptr_t)s == 0x101) ? 42 : (((intptr_t)s == 0x10B && S.hasCover) ? 43 : 0);
    return 0;
}
static A_Err DisposeStreamValue(AEGP_StreamValue2*) { return 0; }
static A_Err GetLayerStreamValue(AEGP_LayerH lh, AEGP_LayerStream which, AEGP_LTimeMode, const A_Time*, A_Boolean,
                                 AEGP_StreamVal2* v, AEGP_StreamType*) {
    if (which != AEGP_LayerStream_OPACITY) return 1;
    v->one_d = lh == COV ? 100 : S.opacity;
    return 0;
}

// auto-cover stubs: comp layers 1..6, adjustment is layer 1; layer 4 is a camera
static std::vector<std::pair<int, AEGP_LayerIDVal>> g_setValues;
static A_Err GetCompNumLayers(AEGP_CompH, A_long* n) { *n = 6; return 0; }
static A_Err GetCompLayerByIndex(AEGP_CompH, A_long i, AEGP_LayerH* l) { *l = (AEGP_LayerH)(intptr_t)(0x1000 + i); return 0; }
static A_Err GetLayerObjectType(AEGP_LayerH l, AEGP_ObjectType* t) { *t = ((intptr_t)l == 0x1000 + 3) ? AEGP_ObjectType_CAMERA : AEGP_ObjectType_AV; return 0; }
static A_Err GetLayerID(AEGP_LayerH l, AEGP_LayerIDVal* id) { *id = (AEGP_LayerIDVal)((intptr_t)l - 0x1000 + 100); return 0; }
static A_Err SetStreamValue(AEGP_PluginID, AEGP_StreamRefH s, AEGP_StreamValue2* v) {
    g_setValues.push_back({(int)((intptr_t)s - 0x100), v->val.layer_id});
    return 0;
}
static A_Err StartUndoGroup(const A_char*) { return 0; }
static A_Err EndUndoGroup() { return 0; }

static PF_WorldSuite2 g_world;
static AEGP_PFInterfaceSuite1 g_pfi;
static AEGP_LayerSuite8 g_ls;
static AEGP_StreamSuite5 g_ss;
static AEGP_EffectSuite4 g_es;
static AEGP_UtilitySuite6 g_us;
static SPErr AcquireSuite(const char* name, int32 version, const void** suite) {
    if (!strcmp(name, kPFWorldSuite)) { *suite = &g_world; return 0; }
    if (!strcmp(name, kAEGPPFInterfaceSuite)) { *suite = &g_pfi; return 0; }
    if (!strcmp(name, kAEGPLayerSuite) && version == kAEGPLayerSuiteVersion8) { *suite = &g_ls; return 0; }
    if (!strcmp(name, kAEGPStreamSuite) && version == kAEGPStreamSuiteVersion5) { *suite = &g_ss; return 0; }
    if (!strcmp(name, kAEGPEffectSuite) && version == kAEGPEffectSuiteVersion4) { *suite = &g_es; return 0; }
    if (!strcmp(name, kAEGPUtilitySuite) && version == kAEGPUtilitySuiteVersion6) { *suite = &g_us; return 0; }
    fprintf(stderr, "  (suite not provided: %s v%d)\n", name, (int)version);
    return kSPSuiteNotFoundError;
}
static SPErr ReleaseSuite(const char*, int32) { return 0; }
static SPBoolean IsEqual(const char* a, const char* b) { return strcmp(a, b) == 0; }
static SPBasicSuite g_basic;

// ---------------------------------------------------------------- forward reference mapping
static bool applyRow(const double m[4][4], double x, double y, double z, double o[3]) {
    for (int j = 0; j < 3; j++) o[j] = x * m[0][j] + y * m[1][j] + z * m[2][j] + m[3][j];
    return true;
}
// excluded layer full-res (u,v) -> comp px
static bool exToComp(double u, double v, double& cx, double& cy) {
    double w[3];
    applyRow(S.ex, u, v, 0, w);
    if (!S.ex3D) { cx = w[0]; cy = w[1]; return true; }
    // default camera at (CW/2, CH/2, -ZOOM) looking +z
    double xc = w[0] - CW * 0.5, yc = w[1] - CH * 0.5, zc = w[2] + ZOOM;
    if (zc <= 1) return false;
    cx = ZOOM * xc / zc + CW * 0.5;
    cy = ZOOM * yc / zc + CH * 0.5;
    return true;
}
// comp px -> adjustment layer full-res px (2D affine inverse)
static void compToSelf(double cx, double cy, double& x, double& y) {
    double a = S.self[0][0], b = S.self[1][0], c = S.self[0][1], d = S.self[1][1];
    double tx = cx - S.self[3][0], ty = cy - S.self[3][1];
    double det = a * d - b * c;
    x = (d * tx - b * ty) / det;
    y = (-c * tx + a * ty) / det;
}

static int g_fail = 0;
static bool near(const float a[4], const float b[4], float tol) {
    for (int i = 0; i < 4; i++) if (std::fabs(a[i] - b[i]) > tol) return false;
    return true;
}

static void run(const Scenario& sc) {
    S = sc;
    g_params.clear();
    PF_InData in;
    memset(&in, 0, sizeof in);
    in.inter.checkout_param = checkout_param;
    in.inter.checkin_param = checkin_param;
    in.inter.add_param = add_param;
    in.inter.abort = abort_cb;
    in.pica_basicP = &g_basic;
    in.effect_ref = (PF_ProgPtr)0x1234;
    in.width = CW; in.height = CH;
    in.downsample_x.num = in.downsample_y.num = 1;
    in.downsample_x.den = in.downsample_y.den = S.ds;
    in.time_scale = 30; in.time_step = 1; in.current_time = 15;
    PF_OutData out;
    memset(&out, 0, sizeof out);
    PF_ParamDef dummy;
    memset(&dummy, 0, sizeof dummy);
    g_params.push_back(dummy);
    if (EffectMain(PF_Cmd_GLOBAL_SETUP, &in, &out, nullptr, nullptr, nullptr)) { printf("GLOBAL_SETUP failed\n"); g_fail++; return; }
    if (EffectMain(PF_Cmd_PARAMS_SETUP, &in, &out, nullptr, nullptr, nullptr) || (size_t)out.num_params != g_params.size()) {
        printf("PARAMS_SETUP failed\n"); g_fail++; return;
    }

    // input: the "adjusted" image, adjustment-layer space at downsampled res
    int IW = CW / S.ds, IH = CH / S.ds;
    g_inRect = {0, 0, IW, IH};
    makeWorld(g_in, g_inBuf, IW, IH);
    for (int y = 0; y < IH; y++) for (int x = 0; x < IW; x++) setPx(g_in, x, y, IN_COL);
    // excluded layer: its own layer space at downsampled res, with an expanded border
    g_exRect.left = -S.exPadL / S.ds; g_exRect.top = -S.exPadT / S.ds;
    g_exRect.right = (S.exW + S.exPadL) / S.ds; g_exRect.bottom = (S.exH + S.exPadT) / S.ds;
    int EW = g_exRect.right - g_exRect.left, EH = g_exRect.bottom - g_exRect.top;
    makeWorld(g_ex, g_exBuf, EW, EH);
    for (int j = 0; j < EH; j++)
        for (int i = 0; i < EW; i++) {
            float c[4];
            layerColor((i + g_exRect.left + 0.5) * S.ds, (j + g_exRect.top + 0.5) * S.ds, c);
            setPx(g_ex, i, j, c);
        }

    if (S.hasCover) {
        g_covRect = {0, 0, S.covW / S.ds, S.covH / S.ds};
        makeWorld(g_cov, g_covBuf, g_covRect.right, g_covRect.bottom);
        const float white[4] = {1, 1, 1, 1};
        for (int j = 0; j < g_covRect.bottom; j++) for (int i = 0; i < g_covRect.right; i++) setPx(g_cov, i, j, white);
    }

    PF_PreRenderInput pri;
    memset(&pri, 0, sizeof pri);
    pri.output_request.rect = g_inRect;
    pri.output_request.channel_mask = PF_ChannelMask_ARGB;
    pri.bitdepth = (short)S.bpc;
    PF_PreRenderOutput pro;
    memset(&pro, 0, sizeof pro);
    PF_PreRenderCallbacks prc;
    memset(&prc, 0, sizeof prc);
    prc.checkout_layer = checkout_layer;
    PF_PreRenderExtra pre = {&pri, &pro, &prc};
    PF_Err err = EffectMain(PF_Cmd_SMART_PRE_RENDER, &in, &out, nullptr, nullptr, &pre);
    if (err) { printf("[%s] PRE_RENDER err=%d\n", S.name.c_str(), err); g_fail++; return; }
    int OW = pro.result_rect.right - pro.result_rect.left, OH = pro.result_rect.bottom - pro.result_rect.top;
    makeWorld(g_out, g_outBuf, OW, OH);
    PF_SmartRenderInput sri;
    memset(&sri, 0, sizeof sri);
    sri.output_request = pri.output_request;
    sri.bitdepth = (short)S.bpc;
    sri.pre_render_data = pro.pre_render_data;
    PF_SmartRenderCallbacks src;
    memset(&src, 0, sizeof src);
    src.checkout_layer_pixels = checkout_layer_pixels;
    src.checkin_layer_pixels = checkin_layer_pixels;
    src.checkout_output = checkout_output;
    PF_SmartRenderExtra sre = {&sri, &src};
    err = EffectMain(PF_Cmd_SMART_RENDER, &in, &out, nullptr, nullptr, &sre);
    if (pro.delete_pre_render_data_func) pro.delete_pre_render_data_func(pro.pre_render_data);
    if (err) { printf("[%s] SMART_RENDER err=%d\n", S.name.c_str(), err); g_fail++; return; }
    if (g_streams != 0) { printf("[%s] leaked %d streams\n", S.name.c_str(), g_streams); g_fail++; }

    // check interior points of the excluded layer
    int bad = 0, checked = 0;
    double k = (S.useOpacity ? S.opacity / 100.0 : 1.0) * S.amount / 100.0;
    float tol = S.bpc == 8 ? 0.035f : 0.03f;
    for (int gy = 1; gy < 10; gy++)
        for (int gx = 1; gx < 10; gx++) {
            double u = S.exW * (0.08 + 0.84 * gx / 10.0), v = S.exH * (0.08 + 0.84 * gy / 10.0);
            double cx, cy, sx, sy;
            if (!exToComp(u, v, cx, cy)) continue;
            compToSelf(cx, cy, sx, sy);
            int ox = (int)std::floor(sx / S.ds) - pro.result_rect.left, oy = (int)std::floor(sy / S.ds) - pro.result_rect.top;
            if (ox < 1 || oy < 1 || ox >= OW - 1 || oy >= OH - 1) continue;
            float got[4], lc[4], want[4];
            getPx(g_out, ox, oy, got);
            layerColor(u, v, lc);
            bool covered = false;
            if (S.hasCover && S.coverIndex > S.selfIndex && S.coverIndex < S.exIndex) {
                // cover is an axis-aligned translation-only 2D layer in these tests
                double qx = cx - S.cover[3][0], qy = cy - S.cover[3][1];
                double m = 3;
                if (qx > -m && qy > -m && qx < S.covW + m && qy < S.covH + m) {
                    if (qx < m || qy < m || qx > S.covW - m || qy > S.covH - m) continue;  // edge: skip
                    covered = true;
                }
            }
            for (int c = 0; c < 4; c++) {
                float rest = (S.expectRestore && !covered) ? (float)k : 0.f;
                if (S.view == 2) want[c] = c == 3 ? 1.f : rest;
                else if (S.view == 3) want[c] = lc[c] * rest;
                else want[c] = lc[c] * rest + IN_COL[c] * (1 - lc[3] * rest);
            }
            // the layer colour gradient changes across one output pixel; allow for it
            float slack = (float)(S.ds * std::max(1.0, std::fabs(S.ex[0][0]) + std::fabs(S.ex[1][1])) / std::min(S.exW, S.exH));
            checked++;
            if (!near(got, want, tol + slack)) {
                if (bad < 3)
                    printf("   [%s] at layer(%.1f,%.1f) out(%d,%d): got %.3f %.3f %.3f %.3f want %.3f %.3f %.3f %.3f\n", S.name.c_str(),
                           u, v, ox, oy, got[0], got[1], got[2], got[3], want[0], want[1], want[2], want[3]);
                bad++;
            }
        }
    // a point far away from the layer must be untouched input
    float corner[4];
    getPx(g_out, 0, 0, corner);
    float wantCorner[4] = {IN_COL[0], IN_COL[1], IN_COL[2], IN_COL[3]};
    if (S.view == 2) { wantCorner[0] = wantCorner[1] = wantCorner[2] = 0; wantCorner[3] = 1; }
    if (S.view == 3) wantCorner[0] = wantCorner[1] = wantCorner[2] = wantCorner[3] = 0;
    bool cornerOk = near(corner, wantCorner, 0.01f);
    bool ok = bad == 0 && checked >= 20 && cornerOk;
    printf("%s %-34s bpc=%2d ds=1/%d checked=%d bad=%d corner=%s\n", ok ? "PASS" : "FAIL", S.name.c_str(), S.bpc, S.ds,
           checked, bad, cornerOk ? "ok" : "BAD");
    if (!ok) g_fail++;
}

int main() {
    g_world.PF_GetPixelFormat = GetPixelFormat;
    memset(&g_pfi, 0, sizeof g_pfi); memset(&g_ls, 0, sizeof g_ls); memset(&g_ss, 0, sizeof g_ss);
    memset(&g_es, 0, sizeof g_es); memset(&g_us, 0, sizeof g_us);
    g_pfi.AEGP_GetEffectLayer = GetEffectLayer;
    g_pfi.AEGP_ConvertEffectToCompTime = ConvertEffectToCompTime;
    g_pfi.AEGP_GetEffectCameraMatrix = GetEffectCameraMatrix;
    g_pfi.AEGP_GetNewEffectForEffect = GetNewEffectForEffect;
    g_es.AEGP_DisposeEffect = DisposeEffect;
    g_us.AEGP_RegisterWithAEGP = RegisterWithAEGP;
    g_ls.AEGP_GetLayerToWorldXform = GetLayerToWorldXform;
    g_ls.AEGP_GetLayerParentComp = GetLayerParentComp;
    g_ls.AEGP_GetLayerIndex = GetLayerIndex;
    g_ls.AEGP_GetLayerFromLayerID = GetLayerFromLayerID;
    g_ls.AEGP_IsLayerVideoReallyOn = IsLayerVideoReallyOn;
    g_ls.AEGP_IsVideoActive = IsVideoActive;
    g_ls.AEGP_GetLayerFlags = GetLayerFlags;
    g_ss.AEGP_GetNewEffectStreamByIndex = GetNewEffectStreamByIndex;
    g_ss.AEGP_DisposeStream = DisposeStream;
    g_ss.AEGP_GetNewStreamValue = GetNewStreamValue;
    g_ss.AEGP_DisposeStreamValue = DisposeStreamValue;
    g_ss.AEGP_GetLayerStreamValue = GetLayerStreamValue;
    g_ls.AEGP_GetCompNumLayers = GetCompNumLayers;
    g_ls.AEGP_GetCompLayerByIndex = GetCompLayerByIndex;
    g_ls.AEGP_GetLayerObjectType = GetLayerObjectType;
    g_ls.AEGP_GetLayerID = GetLayerID;
    g_ss.AEGP_SetStreamValue = SetStreamValue;
    g_us.AEGP_StartUndoGroup = StartUndoGroup;
    g_us.AEGP_EndUndoGroup = EndUndoGroup;
    g_basic.AcquireSuite = AcquireSuite; g_basic.ReleaseSuite = ReleaseSuite; g_basic.IsEqual = IsEqual;

    for (int bpc : {8, 16, 32}) {
        Scenario a;
        a.bpc = bpc;
        a.name = "2D rotated+scaled layer";
        ident(a.self);
        xform2D(a.ex, 1.5, 1.2, 30, 80, 50, 320, 210);
        run(a);
    }
    {
        Scenario b;
        b.name = "moved adjustment layer, half res";
        b.ds = 2;
        xform2D(b.self, 1.25, 1.25, -10, 0, 0, -40, 30);
        xform2D(b.ex, 0.8, 0.8, 15, 80, 50, 300, 200);
        run(b);
    }
    {
        Scenario c;
        c.name = "minified layer (supersampling)";
        ident(c.self);
        xform2D(c.ex, 0.3, 0.3, 0, 80, 50, 320, 200);
        c.exW = 1600; c.exH = 1000;
        run(c);
    }
    {
        Scenario d;
        d.name = "50% layer opacity";
        ident(d.self);
        xform2D(d.ex, 1, 1, 0, 80, 50, 320, 200);
        d.opacity = 50;
        run(d);
        d.name = "opacity ignored when unchecked";
        d.useOpacity = false;
        run(d);
        d.name = "amount 40%";
        d.useOpacity = true; d.opacity = 100; d.amount = 40;
        run(d);
    }
    {
        Scenario e;
        e.name = "layer above adjustment is skipped";
        ident(e.self);
        xform2D(e.ex, 1, 1, 0, 80, 50, 320, 200);
        e.selfIndex = 4; e.exIndex = 2;
        e.expectRestore = false;
        run(e);
        e.name = "hidden layer is skipped";
        e.selfIndex = 1; e.exIndex = 3; e.exHidden = true;
        run(e);
    }
    for (int bpc : {8, 32}) {
        Scenario f;
        f.bpc = bpc;
        f.name = "3D layer through comp camera";
        ident(f.self);
        // rotate 40 deg around Y, pushed back in z
        ident(f.ex);
        double r = 40 * M_PI / 180;
        f.ex[0][0] = cos(r); f.ex[0][2] = -sin(r);
        f.ex[2][0] = sin(r); f.ex[2][2] = cos(r);
        f.ex[3][0] = 320 - 80 * cos(r); f.ex[3][1] = 150; f.ex[3][2] = 300 + 80 * sin(r);
        f.ex3D = true;
        run(f);
    }
    {
        Scenario h;
        h.name = "covering layer stays in front";
        ident(h.self);
        xform2D(h.ex, 1.5, 1.5, 0, 80, 50, 320, 200);
        h.hasCover = true;
        xform2D(h.cover, 1, 1, 0, 0, 0, 230, 0);
        run(h);
        h.name = "covering layer below is ignored";
        h.coverIndex = 5;
        run(h);
        h.name = "covering layer, half res, 32bpc";
        h.coverIndex = 2; h.ds = 2; h.bpc = 32;
        run(h);
    }
    {
        Scenario g;
        g.name = "view: exclusion matte";
        ident(g.self);
        xform2D(g.ex, 1, 1, 20, 80, 50, 320, 200);
        g.view = 2;
        run(g);
        g.name = "view: excluded layers only";
        g.view = 3;
        g.bpc = 32;
        run(g);
    }
    {
        // picking an Exclude Layer fills the covering slots with the layers below the adjustment layer
        PF_InData in;
        memset(&in, 0, sizeof in);
        in.inter.checkout_param = checkout_param;
        in.inter.checkin_param = checkin_param;
        in.inter.add_param = add_param;
        in.pica_basicP = &g_basic;
        in.effect_ref = (PF_ProgPtr)0x1234;
        in.time_scale = 30; in.time_step = 1;
        PF_OutData out;
        memset(&out, 0, sizeof out);
        std::vector<PF_ParamDef> defs = g_params;  // from the last run
        std::vector<PF_ParamDef*> ptrs;
        for (auto& d : defs) ptrs.push_back(&d);
        defs[10].u.bd.value = TRUE;  // Auto
        S.selfIndex = 0;  // AEGP layer indices are 0-based: the adjustment layer is the top layer
        S.hasCover = false;
        g_setValues.clear();
        PF_UserChangedParamExtra ex;
        ex.param_index = 1;
        PF_Err e = EffectMain(PF_Cmd_USER_CHANGED_PARAM, &in, &out, ptrs.data(), nullptr, &ex);
        // layers 2,3,5,6 (0-based 1,2,4,5; 0-based 3 is a camera) -> ids 101,102,104,105, rest none
        // slots already holding the wanted value are not rewritten (all start empty here)
        bool ok = !e && g_setValues.size() == 4 && g_setValues[0] == std::make_pair(11, (AEGP_LayerIDVal)101) &&
                  g_setValues[1] == std::make_pair(12, (AEGP_LayerIDVal)102) &&
                  g_setValues[2] == std::make_pair(13, (AEGP_LayerIDVal)104) &&
                  g_setValues[3] == std::make_pair(14, (AEGP_LayerIDVal)105) && g_streams == 0;
        printf("%s auto covering fills slots (set %zu values)\n", ok ? "PASS" : "FAIL", g_setValues.size());
        if (!ok) g_fail++;
    }
    printf(g_fail ? "\n%d FAILED\n" : "\nall passed\n", g_fail);
    return g_fail ? 1 : 0;
}
