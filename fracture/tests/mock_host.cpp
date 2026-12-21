// Minimal After Effects host stand-in: loads Fracture.aex and drives
// GLOBAL_SETUP -> PARAMS_SETUP -> QUERY_DYNAMIC_FLAGS -> SMART_PRE_RENDER -> SMART_RENDER.
// Built with MinGW and run under Wine to catch crashes/ABI mistakes before shipping.
// usage: mock_host Fracture.aex in.rgba W H out.rgba bpc(8|16|32) [idx=value ...]
#ifndef MOCK_DIRECT
#include <windows.h>
#endif

#include "AEConfig.h"
#include "AE_Effect.h"
#include "AE_EffectCB.h"
#include "AE_EffectCBSuites.h"
#include "AE_EffectSuites.h"
#include "AE_Macros.h"
#include "AE_GeneralPlug.h"
#include "SPBasic.h"

#include <cmath>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#ifdef MOCK_DIRECT
extern "C" PF_Err EffectMain(PF_Cmd, PF_InData*, PF_OutData*, PF_ParamDef*[], PF_LayerDef*, void*);
#endif
typedef PF_Err (*EffectMainFn)(PF_Cmd, PF_InData*, PF_OutData*, PF_ParamDef*[], PF_LayerDef*, void*);

static std::vector<PF_ParamDef> g_params;
static std::map<int, double> g_overrides;
static double g_destructionRampSec = 1.0;  // Destruction animates 0 -> value over this time
static double g_movePxPerSec = 0;          // layer content scrolls right by this much per second
static double g_now = 2.0;
static std::vector<unsigned char> g_raw;   // input image, RGBA8 straight
static std::map<A_long, A_long> g_ckTime;  // checkout id -> layer time (1/30 s)
static std::map<A_long, std::pair<PF_EffectWorld, std::vector<char>>> g_frozen;
static int g_bpc = 8;
static int g_W = 0, g_H = 0;
static PF_EffectWorld g_in, g_out;
static std::vector<char> g_inBuf, g_outBuf;
static PF_LRect g_outRect;
static int g_checkouts = 0;

// ---- interact callbacks
static PF_Err checkout_param(PF_ProgPtr, PF_ParamIndex idx, A_long t, A_long, A_u_long scale, PF_ParamDef* p) {
    g_checkouts++;
    if (idx <= 0 || idx >= (int)g_params.size()) return PF_Err_BAD_CALLBACK_PARAM;
    *p = g_params[idx];
    auto it = g_overrides.find(idx);
    double sec = (double)t / scale;
    if (p->param_type == PF_Param_FLOAT_SLIDER) {
        if (it != g_overrides.end()) p->u.fs_d.value = it->second;
        if (idx == 2) {  // Destruction: ramp
            double k = g_destructionRampSec > 0 ? std::min(1.0, std::max(0.0, sec / g_destructionRampSec)) : 1.0;
            p->u.fs_d.value *= k;
        }
    } else if (p->param_type == PF_Param_POPUP) {
        if (it != g_overrides.end()) p->u.pd.value = (A_long)it->second;
    } else if (p->param_type == PF_Param_CHECKBOX) {
        if (it != g_overrides.end()) p->u.bd.value = (PF_Boolean)it->second;
    } else if (p->param_type == PF_Param_SLIDER) {
        if (it != g_overrides.end()) p->u.sd.value = (A_long)it->second;
    } else if (p->param_type == PF_Param_POINT) {
        // defaults are percentages at setup time: convert to layer px
        p->u.td.x_value = (PF_Fixed)(FIX_2_FLOAT(p->u.td.x_dephault) / 100.0 * g_W * 65536.0);
        p->u.td.y_value = (PF_Fixed)(FIX_2_FLOAT(p->u.td.y_dephault) / 100.0 * g_H * 65536.0);
    } else if (p->param_type == PF_Param_PATH) {
        p->u.path_d.path_id = 1;
    }
    return PF_Err_NONE;
}
static PF_Err checkin_param(PF_ProgPtr, PF_ParamDef*) { return PF_Err_NONE; }
static PF_Err add_param(PF_ProgPtr, PF_ParamIndex, PF_ParamDefPtr def) {
    g_params.push_back(*def);
    return PF_Err_NONE;
}
static PF_Err abort_cb(PF_ProgPtr) { return PF_Err_NONE; }
static PF_Err progress_cb(PF_ProgPtr, A_long, A_long) { return PF_Err_NONE; }

// ---- suites
static PF_Err GetPixelFormat(const PF_EffectWorld*, PF_PixelFormat* f) {
    *f = g_bpc == 32 ? PF_PixelFormat_ARGB128 : (g_bpc == 16 ? PF_PixelFormat_ARGB64 : PF_PixelFormat_ARGB32);
    return PF_Err_NONE;
}
static PF_WorldSuite2 g_world;

struct FakePath { int dummy; } g_path;
static PF_Err NumPaths(PF_ProgPtr, A_long* n) { *n = 1; return PF_Err_NONE; }
static PF_Err PathInfo(PF_ProgPtr, A_long, PF_PathID* id) { *id = 1; return PF_Err_NONE; }
static PF_Err CheckoutPath(PF_ProgPtr, PF_PathID, A_long, A_long, A_u_long, PF_PathOutlinePtr* p) {
    *p = (PF_PathOutlinePtr)&g_path;
    return PF_Err_NONE;
}
static PF_Err CheckinPath(PF_ProgPtr, PF_PathID, PF_Boolean, PF_PathOutlinePtr) { return PF_Err_NONE; }
static PF_PathQuerySuite1 g_pq;
static PF_Err PathIsOpen(PF_ProgPtr, PF_PathOutlinePtr, PF_Boolean* o) { *o = FALSE; return PF_Err_NONE; }
static PF_Err PathNumSegments(PF_ProgPtr, PF_PathOutlinePtr, A_long* n) { *n = 4; return PF_Err_NONE; }
static PF_Err PathVertexInfo(PF_ProgPtr, PF_PathOutlinePtr, A_long i, PF_PathVertex* v) {
    // ellipse with 4 bezier segments
    const double k = 0.5523;
    double cx = g_W * 0.5, cy = g_H * 0.5, rx = g_W * 0.3, ry = g_H * 0.32;
    int j = i % 4;
    double ang = j * 3.14159265358979 / 2;
    double c = std::cos(ang), s = std::sin(ang);
    v->x = cx + rx * c;
    v->y = cy + ry * s;
    // tangent direction (counter clockwise in y-down = increasing angle)
    double tx = -rx * s * k, ty = ry * c * k;
    v->tan_out_x = tx; v->tan_out_y = ty;
    v->tan_in_x = -tx; v->tan_in_y = -ty;
    return PF_Err_NONE;
}
static PF_Err PathIsInverted(PF_ProgPtr, PF_PathID, PF_Boolean* b) { *b = FALSE; return PF_Err_NONE; }
static PF_Err PathGetMaskMode(PF_ProgPtr, PF_PathID, PF_MaskMode* m) { *m = PF_MaskMode_NONE; return PF_Err_NONE; }
static PF_PathDataSuite1 g_pd;

// ---- AEGP stubs: default comp camera (zoom = 1800) and an identity 2D layer
static double g_zoom = 1800;
static A_Err GetEffectLayer(PF_ProgPtr, AEGP_LayerH* l) { *l = (AEGP_LayerH)0x77; return 0; }
static A_Err ConvertEffectToCompTime(PF_ProgPtr, A_long t, A_u_long s, A_Time* ct) { ct->value = t; ct->scale = s; return 0; }
static A_Err GetEffectCameraMatrix(PF_ProgPtr, const A_Time*, A_Matrix4* m, A_FpLong* d, A_short* w, A_short* h) {
    memset(m, 0, sizeof *m);
    m->mat[0][0] = m->mat[1][1] = m->mat[2][2] = m->mat[3][3] = 1;
    m->mat[3][0] = g_W * 0.5; m->mat[3][1] = g_H * 0.5; m->mat[3][2] = -g_zoom;
    *d = g_zoom; *w = (A_short)g_W; *h = (A_short)g_H;
    return 0;
}
static A_Err GetLayerToWorldXform(AEGP_LayerH, const A_Time*, A_Matrix4* m) {
    memset(m, 0, sizeof *m);
    m->mat[0][0] = m->mat[1][1] = m->mat[2][2] = m->mat[3][3] = 1;
    return 0;
}
static A_Err GetLayerParentComp(AEGP_LayerH, AEGP_CompH*) { return 1; }
static AEGP_PFInterfaceSuite1 g_pfi;
static AEGP_LayerSuite8 g_ls;

static SPErr AcquireSuite(const char* name, int32 version, const void** suite) {
    if (!strcmp(name, kPFWorldSuite) && version == kPFWorldSuiteVersion2) { *suite = &g_world; return 0; }
    if (!strcmp(name, kPFPathQuerySuite)) { *suite = &g_pq; return 0; }
    if (!strcmp(name, kPFPathDataSuite)) { *suite = &g_pd; return 0; }
    if (!strcmp(name, kAEGPPFInterfaceSuite)) { *suite = &g_pfi; return 0; }
    if (!strcmp(name, kAEGPLayerSuite) && version == kAEGPLayerSuiteVersion8) { *suite = &g_ls; return 0; }
    fprintf(stderr, "  (suite not provided: %s v%d)\n", name, (int)version);
    return kSPSuiteNotFoundError;
}
static SPErr ReleaseSuite(const char*, int32) { return 0; }
static SPBoolean IsEqual(const char* a, const char* b) { return strcmp(a, b) == 0; }
static SPBasicSuite g_basic;

// ---- smart callbacks
static PF_Err checkout_layer(PF_ProgPtr, PF_ParamIndex index, A_long id, const PF_RenderRequest* req, A_long t, A_long,
                             A_u_long, PF_CheckoutResult* r) {
    memset(r, 0, sizeof *r);
    if (index != 0) return PF_Err_BAD_CALLBACK_PARAM;
    g_ckTime[id] = t;
    if (id >= 2) printf("  freeze checkout id=%d t=%.3fs\n", (int)id, t / 30.0);
    r->result_rect.left = 0; r->result_rect.top = 0; r->result_rect.right = g_W; r->result_rect.bottom = g_H;
    r->max_result_rect = r->result_rect;
    r->ref_width = g_W; r->ref_height = g_H;
    return PF_Err_NONE;
}
static void makeWorld(PF_EffectWorld& w, std::vector<char>& buf, int W, int H, int ox, int oy);
static void fillWorld(PF_EffectWorld& w, std::vector<char>& buf, double sec);
static PF_Err checkout_layer_pixels(PF_ProgPtr, A_long id, PF_EffectWorld** w) {
    if (id == 0) {
        *w = &g_in;
        return PF_Err_NONE;
    }
    if (id < 2 || !g_ckTime.count(id)) return PF_Err_BAD_CALLBACK_PARAM;
    auto& fz = g_frozen[id];
    makeWorld(fz.first, fz.second, g_W, g_H, 0, 0);
    fillWorld(fz.first, fz.second, g_ckTime[id] / 30.0);
    *w = &fz.first;
    return PF_Err_NONE;
}
static PF_Err checkin_layer_pixels(PF_ProgPtr, A_long) { return PF_Err_NONE; }
static PF_Err checkout_output(PF_ProgPtr, PF_EffectWorld** w) {
    *w = &g_out;
    return PF_Err_NONE;
}

static void makeWorld(PF_EffectWorld& w, std::vector<char>& buf, int W, int H, int ox, int oy) {
    memset(&w, 0, sizeof w);
    int bpp = g_bpc == 32 ? 16 : (g_bpc == 16 ? 8 : 4);
    w.width = W; w.height = H;
    w.rowbytes = W * bpp + 16;  // padded rows to catch stride bugs
    buf.assign((size_t)w.rowbytes * H, 0);
    w.data = (PF_PixelPtr)buf.data();
    w.world_flags = g_bpc == 8 ? 0 : PF_WorldFlag_DEEP;
    w.origin_x = ox; w.origin_y = oy;
}

static void fillWorld(PF_EffectWorld& w, std::vector<char>& buf, double sec) {
    int shift = (int)std::lround(sec * g_movePxPerSec);
    for (int y = 0; y < g_H; y++)
        for (int x = 0; x < g_W; x++) {
            int sx = ((x - shift) % g_W + g_W) % g_W;
            const unsigned char* s = &g_raw[((size_t)y * g_W + sx) * 4];
            float a = s[3] / 255.f;
            float r = s[0] / 255.f * a, g = s[1] / 255.f * a, b = s[2] / 255.f * a;
            char* row = buf.data() + (size_t)y * w.rowbytes;
            if (g_bpc == 32) { PF_PixelFloat* p = (PF_PixelFloat*)row + x; p->alpha = a; p->red = r; p->green = g; p->blue = b; }
            else if (g_bpc == 16) { PF_Pixel16* p = (PF_Pixel16*)row + x; p->alpha = (A_u_short)(a * 32768); p->red = (A_u_short)(r * 32768); p->green = (A_u_short)(g * 32768); p->blue = (A_u_short)(b * 32768); }
            else { PF_Pixel8* p = (PF_Pixel8*)row + x; p->alpha = (A_u_char)(a * 255 + .5f); p->red = (A_u_char)(r * 255 + .5f); p->green = (A_u_char)(g * 255 + .5f); p->blue = (A_u_char)(b * 255 + .5f); }
        }
}

int main(int argc, char** argv) {
    if (argc < 7) { fprintf(stderr, "usage\n"); return 1; }
#ifdef MOCK_DIRECT
    EffectMainFn fn = EffectMain;
#else
    HMODULE h = LoadLibraryA(argv[1]);
    if (!h) { fprintf(stderr, "LoadLibrary failed %lu\n", GetLastError()); return 1; }
    EffectMainFn fn = (EffectMainFn)GetProcAddress(h, "EffectMain");
    if (!fn) { fprintf(stderr, "no EffectMain\n"); return 1; }
    if (!GetProcAddress(h, "PluginDataEntryFunction2")) { fprintf(stderr, "no PluginDataEntryFunction2\n"); return 1; }
#endif
    g_W = atoi(argv[3]); g_H = atoi(argv[4]);
    g_bpc = atoi(argv[6]);
    double now = 2.0;
    for (int i = 7; i < argc; i++) {
        std::string a = argv[i];
        size_t e = a.find('=');
        std::string k = a.substr(0, e);
        double v = atof(a.substr(e + 1).c_str());
        if (k == "now") now = v;
        else if (k == "move") g_movePxPerSec = v;
        else if (k == "ramp") g_destructionRampSec = v;
        else g_overrides[atoi(k.c_str())] = v;
    }
    g_world.PF_GetPixelFormat = GetPixelFormat;
    g_pq.PF_NumPaths = NumPaths; g_pq.PF_PathInfo = PathInfo; g_pq.PF_CheckoutPath = CheckoutPath; g_pq.PF_CheckinPath = CheckinPath;
    g_pd.PF_PathIsOpen = PathIsOpen; g_pd.PF_PathNumSegments = PathNumSegments; g_pd.PF_PathVertexInfo = PathVertexInfo;
    g_pd.PF_PathIsInverted = PathIsInverted; g_pd.PF_PathGetMaskMode = PathGetMaskMode;
    memset(&g_pfi, 0, sizeof g_pfi);
    memset(&g_ls, 0, sizeof g_ls);
    g_pfi.AEGP_GetEffectLayer = GetEffectLayer;
    g_pfi.AEGP_ConvertEffectToCompTime = ConvertEffectToCompTime;
    g_pfi.AEGP_GetEffectCameraMatrix = GetEffectCameraMatrix;
    g_ls.AEGP_GetLayerToWorldXform = GetLayerToWorldXform;
    g_ls.AEGP_GetLayerParentComp = GetLayerParentComp;
    g_basic.AcquireSuite = AcquireSuite; g_basic.ReleaseSuite = ReleaseSuite; g_basic.IsEqual = IsEqual;

    PF_InData in;
    memset(&in, 0, sizeof in);
    in.inter.checkout_param = checkout_param;
    in.inter.checkin_param = checkin_param;
    in.inter.add_param = add_param;
    in.inter.abort = abort_cb;
    in.inter.progress = progress_cb;
    in.pica_basicP = &g_basic;
    in.effect_ref = (PF_ProgPtr)0x1234;
    in.width = g_W; in.height = g_H;
    in.downsample_x.num = in.downsample_x.den = 1;
    in.downsample_y.num = in.downsample_y.den = 1;
    in.time_scale = 30;
    in.time_step = 1;
    in.current_time = (A_long)std::lround(now * 30);
    in.shutter_angle = 0;
    PF_OutData out;
    memset(&out, 0, sizeof out);

    PF_ParamDef dummy;
    memset(&dummy, 0, sizeof dummy);
    g_params.push_back(dummy);  // input layer slot

    PF_Err err = fn(PF_Cmd_GLOBAL_SETUP, &in, &out, nullptr, nullptr, nullptr);
    printf("GLOBAL_SETUP err=%d flags=%08x flags2=%08x version=%u\n", err, out.out_flags, out.out_flags2, out.my_version);
    err = fn(PF_Cmd_PARAMS_SETUP, &in, &out, nullptr, nullptr, nullptr);
    printf("PARAMS_SETUP err=%d num_params=%d added=%zu\n", err, out.num_params, g_params.size());
    if ((size_t)out.num_params != g_params.size()) { printf("PARAM COUNT MISMATCH\n"); return 2; }
    {
        std::map<int, int> seen;
        int maxId = 0;
        for (size_t i = 1; i < g_params.size(); i++) {
            int id = (int)g_params[i].uu.id;
            maxId = std::max(maxId, id);
            if (seen.count(id)) { printf("DUPLICATE PARAM ID %d at %zu and %d\n", id, i, seen[id]); return 2; }
            seen[id] = (int)i;
            if (getenv("MOCK_LIST")) printf("  param %zu id=%d %s\n", i, id, g_params[i].PF_DEF_NAME);
        }
        printf("PARAM IDS unique, max id=%d\n", maxId);
    }
    err = fn(PF_Cmd_QUERY_DYNAMIC_FLAGS, &in, &out, nullptr, nullptr, nullptr);
    printf("QUERY_DYNAMIC_FLAGS err=%d flags=%08x flags2=%08x\n", err, out.out_flags, out.out_flags2);

    // input
    makeWorld(g_in, g_inBuf, g_W, g_H, 0, 0);
    g_raw.resize((size_t)g_W * g_H * 4);
    {
        FILE* f = fopen(argv[2], "rb");
        if (!f || fread(g_raw.data(), 1, g_raw.size(), f) != g_raw.size()) { fprintf(stderr, "read fail\n"); return 1; }
        fclose(f);
    }
    fillWorld(g_in, g_inBuf, g_now);

    PF_PreRenderInput pri;
    memset(&pri, 0, sizeof pri);
    pri.output_request.rect.left = -100000; pri.output_request.rect.top = -100000;
    pri.output_request.rect.right = 100000; pri.output_request.rect.bottom = 100000;
    pri.output_request.channel_mask = PF_ChannelMask_ARGB;
    pri.bitdepth = (short)g_bpc;
    PF_PreRenderOutput pro;
    memset(&pro, 0, sizeof pro);
    PF_PreRenderCallbacks prc;
    memset(&prc, 0, sizeof prc);
    prc.checkout_layer = checkout_layer;
    PF_PreRenderExtra pre = {&pri, &pro, &prc};
    err = fn(PF_Cmd_SMART_PRE_RENDER, &in, &out, nullptr, nullptr, &pre);
    printf("PRE_RENDER err=%d result=(%d,%d,%d,%d) max=(%d,%d,%d,%d)\n", err, pro.result_rect.left, pro.result_rect.top,
           pro.result_rect.right, pro.result_rect.bottom, pro.max_result_rect.left, pro.max_result_rect.top,
           pro.max_result_rect.right, pro.max_result_rect.bottom);
    if (err) return 3;
    g_outRect = pro.result_rect;
    int OW = g_outRect.right - g_outRect.left, OH = g_outRect.bottom - g_outRect.top;
    makeWorld(g_out, g_outBuf, OW, OH, g_outRect.left, g_outRect.top);

    PF_SmartRenderInput sri;
    memset(&sri, 0, sizeof sri);
    sri.output_request = pri.output_request;
    sri.bitdepth = (short)g_bpc;
    sri.pre_render_data = pro.pre_render_data;
    PF_SmartRenderCallbacks src;
    memset(&src, 0, sizeof src);
    src.checkout_layer_pixels = checkout_layer_pixels;
    src.checkin_layer_pixels = checkin_layer_pixels;
    src.checkout_output = checkout_output;
    PF_SmartRenderExtra sre = {&sri, &src};
    g_checkouts = 0;
    auto t0 = clock();
    err = fn(PF_Cmd_SMART_RENDER, &in, &out, nullptr, nullptr, &sre);
    auto t1 = clock();
    printf("SMART_RENDER err=%d %dx%d in %lu ms, param checkouts=%d\n", err, OW, OH, (unsigned long)((t1 - t0) * 1000 / CLOCKS_PER_SEC), g_checkouts);
    if (pro.delete_pre_render_data_func) pro.delete_pre_render_data_func(pro.pre_render_data);
    if (err) return 4;

    // write 8-bit straight RGBA
    std::vector<unsigned char> o((size_t)OW * OH * 4);
    for (int y = 0; y < OH; y++)
        for (int x = 0; x < OW; x++) {
            char* row = g_outBuf.data() + (size_t)y * g_out.rowbytes;
            float a, r, g, b;
            if (g_bpc == 32) { PF_PixelFloat* p = (PF_PixelFloat*)row + x; a = p->alpha; r = p->red; g = p->green; b = p->blue; }
            else if (g_bpc == 16) { PF_Pixel16* p = (PF_Pixel16*)row + x; a = p->alpha / 32768.f; r = p->red / 32768.f; g = p->green / 32768.f; b = p->blue / 32768.f; }
            else { PF_Pixel8* p = (PF_Pixel8*)row + x; a = p->alpha / 255.f; r = p->red / 255.f; g = p->green / 255.f; b = p->blue / 255.f; }
            unsigned char* d = &o[((size_t)y * OW + x) * 4];
            float ia = a > 1e-6f ? 1.f / a : 0;
            d[0] = (unsigned char)std::min(255.f, r * ia * 255 + .5f);
            d[1] = (unsigned char)std::min(255.f, g * ia * 255 + .5f);
            d[2] = (unsigned char)std::min(255.f, b * ia * 255 + .5f);
            d[3] = (unsigned char)std::min(255.f, a * 255 + .5f);
        }
    FILE* f = fopen(argv[5], "wb");
    fwrite(o.data(), 1, o.size(), f);
    fclose(f);
    printf("OUT %d %d\n", OW, OH);
    return 0;
}
