// Adjustment Exclude - After Effects effect (SmartFX, 8/16/32 bpc).
//
// Apply it LAST on an adjustment layer and pick up to five "Exclude Layer"s. Each excluded
// layer is re-drawn, with its own transform (parenting, 3D + comp camera included), opacity
// and visibility, over the adjusted image, so it looks untouched by the adjustment.
#include "AEConfig.h"
#include "entry.h"

#include "AEFX_SuiteHandlerTemplate.h"
#include "AE_Effect.h"
#include "AE_EffectCB.h"
#include "AE_EffectCBSuites.h"
#include "AE_EffectSuites.h"
#include "AE_GeneralPlug.h"
#include "AE_Macros.h"
#include "Param_Utils.h"

#include "AXLEngine.hpp"
#include "AXLVersion.h"

#include <cstdio>
#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace axl;

static_assert(AXL_OUTFLAGS == (PF_OutFlag_DEEP_COLOR_AWARE), "PiPL out flags mismatch");
static_assert(AXL_OUTFLAGS2 == (PF_OutFlag2_I_USE_3D_CAMERA | PF_OutFlag2_SUPPORTS_SMART_RENDER |
                                PF_OutFlag2_FLOAT_COLOR_AWARE | PF_OutFlag2_SUPPORTS_THREADED_RENDERING),
              "PiPL out flags2 mismatch");
static_assert(AXL_VERSION_LONG == PF_VERSION(AXL_MAJOR, AXL_MINOR, AXL_BUG, AXL_STAGE, AXL_BUILD), "version mismatch");

// ------------------------------------------------------------------ params
enum {
    P_INPUT = 0,
    P_LAYER1, P_LAYER2, P_LAYER3, P_LAYER4, P_LAYER5,
    P_AMOUNT,
    P_USE_OPACITY,
    P_VIEW,
    T_COVER,
    P_AUTO_COVER,
    P_COVER1,  // P_COVER1 .. P_COVER1 + kNumCovers - 1
    E_COVER = P_COVER1 + 16,
    NUM_PARAMS
};
static const int kNumCovers = 16;
static const int kNumLayers = 5;
// Disk ids. 1.1 shipped T_COVER=9, Covering Layer 1-5 = 10-14, topic end = 15; keep those so
// saved projects map onto the same streams, and give the new params fresh ids after them.
static const int kIdAutoCover = 16;
static int coverId(int i) { return i < 5 ? 10 + i : 17 + (i - 5); }
enum { VIEWP_RESULT = 1, VIEWP_MATTE, VIEWP_ONLY };

static AEGP_PluginID g_aegpId = 0;

static PF_Err About(PF_InData* in_data, PF_OutData* out_data, PF_ParamDef* params[], PF_LayerDef* output) {
    PF_SPRINTF(out_data->return_msg,
               "%s v%d.%d.%d\rApply last on an Adjustment Layer. The chosen layers are drawn back over the "
               "adjusted image so they look unaffected.\rLayers above this one, hidden layers and layers outside "
               "their in/out points are skipped.",
               AXL_NAME, AXL_MAJOR, AXL_MINOR, AXL_BUG);
    return PF_Err_NONE;
}

static PF_Err GlobalSetup(PF_InData* in_data, PF_OutData* out_data, PF_ParamDef* params[], PF_LayerDef* output) {
    out_data->my_version = PF_VERSION(AXL_MAJOR, AXL_MINOR, AXL_BUG, AXL_STAGE, AXL_BUILD);
    out_data->out_flags = AXL_OUTFLAGS;
    out_data->out_flags2 = AXL_OUTFLAGS2;
    try {
        AEFX_SuiteScoper<AEGP_UtilitySuite6> us(in_data, kAEGPUtilitySuite, kAEGPUtilitySuiteVersion6, nullptr);
        AEGP_PluginID id = 0;
        if (!us->AEGP_RegisterWithAEGP(nullptr, AXL_NAME, &id)) g_aegpId = id;
    } catch (...) {
    }
    return PF_Err_NONE;
}

static PF_Err ParamsSetup(PF_InData* in_data, PF_OutData* out_data, PF_ParamDef* params[], PF_LayerDef* output) {
    PF_ParamDef def;
    static const char* names[kNumLayers] = {"Exclude Layer 1", "Exclude Layer 2", "Exclude Layer 3", "Exclude Layer 4",
                                            "Exclude Layer 5"};
    for (int i = 0; i < kNumLayers; i++) {
        AEFX_CLR_STRUCT(def);
        def.flags = PF_ParamFlag_SUPERVISE;  // re-arm the auto covering slots when a layer is picked
        PF_ADD_LAYER(names[i], PF_LayerDefault_NONE, P_LAYER1 + i);
    }
    AEFX_CLR_STRUCT(def);
    PF_ADD_FLOAT_SLIDERX("Amount", 0, 100, 0, 100, 100, 1, PF_ValueDisplayFlag_PERCENT, 0, P_AMOUNT);
    AEFX_CLR_STRUCT(def);
    PF_ADD_CHECKBOXX("Use Layer Opacity", TRUE, 0, P_USE_OPACITY);
    AEFX_CLR_STRUCT(def);
    PF_ADD_POPUP("View", 3, VIEWP_RESULT, "Result|Exclusion Matte|Excluded Layers Only", P_VIEW);
    AEFX_CLR_STRUCT(def);
    PF_ADD_TOPIC("Covering Layers (stay adjusted)", T_COVER);
    AEFX_CLR_STRUCT(def);
    PF_ADD_CHECKBOXX("Auto: All Layers Above", TRUE, PF_ParamFlag_SUPERVISE, kIdAutoCover);
    for (int i = 0; i < kNumCovers; i++) {
        char name[32];
        std::snprintf(name, sizeof name, "Covering Layer %d", i + 1);
        AEFX_CLR_STRUCT(def);
        PF_ADD_LAYER(name, PF_LayerDefault_NONE, coverId(i));
    }
    AEFX_CLR_STRUCT(def);
    PF_END_TOPIC(15);
    out_data->num_params = NUM_PARAMS;
    return PF_Err_NONE;
}

// ------------------------------------------------------------------ helpers
struct ParamReader {
    PF_InData* in_data;
    PF_Err err = PF_Err_NONE;
    PF_ParamDef get(int idx) {
        PF_ParamDef p;
        AEFX_CLR_STRUCT(p);
        PF_Err e = PF_CHECKOUT_PARAM(in_data, idx, in_data->current_time, in_data->time_step, in_data->time_scale, &p);
        if (e && !err) err = e;
        return p;
    }
    double f(int idx) {
        PF_ParamDef p = get(idx);
        double v = p.u.fs_d.value;
        PF_CHECKIN_PARAM(in_data, &p);
        return v;
    }
    int popup(int idx) {
        PF_ParamDef p = get(idx);
        int v = p.u.pd.value;
        PF_CHECKIN_PARAM(in_data, &p);
        return v;
    }
    bool check(int idx) {
        PF_ParamDef p = get(idx);
        bool v = p.u.bd.value != 0;
        PF_CHECKIN_PARAM(in_data, &p);
        return v;
    }
};

static double dsOf(const PF_RationalScale& r) { return r.den ? (double)r.num / (double)r.den : 1.0; }

static void toDouble(const A_Matrix4& a, double o[4][4]) {
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) o[i][j] = a.mat[i][j];
}

static void toFloat(const PF_EffectWorld* w, PF_PixelFormat fmt, std::vector<float>& out) {
    int W = w->width, H = w->height;
    out.assign((size_t)W * H * 4, 0.0f);
    for (int y = 0; y < H; y++) {
        const char* row = (const char*)w->data + (size_t)y * w->rowbytes;
        float* o = &out[(size_t)y * W * 4];
        for (int x = 0; x < W; x++, o += 4) {
            if (fmt == PF_PixelFormat_ARGB128) {
                const PF_PixelFloat* p = (const PF_PixelFloat*)row + x;
                o[0] = p->red; o[1] = p->green; o[2] = p->blue; o[3] = p->alpha;
            } else if (fmt == PF_PixelFormat_ARGB64) {
                const PF_Pixel16* p = (const PF_Pixel16*)row + x;
                const float k = 1.0f / PF_MAX_CHAN16;
                o[0] = p->red * k; o[1] = p->green * k; o[2] = p->blue * k; o[3] = p->alpha * k;
            } else {
                const PF_Pixel8* p = (const PF_Pixel8*)row + x;
                const float k = 1.0f / PF_MAX_CHAN8;
                o[0] = p->red * k; o[1] = p->green * k; o[2] = p->blue * k; o[3] = p->alpha * k;
            }
        }
    }
}

static void fromFloat(const std::vector<float>& in, PF_EffectWorld* w, PF_PixelFormat fmt) {
    int W = w->width, H = w->height;
    for (int y = 0; y < H; y++) {
        char* row = (char*)w->data + (size_t)y * w->rowbytes;
        const float* s = &in[(size_t)y * W * 4];
        for (int x = 0; x < W; x++, s += 4) {
            if (fmt == PF_PixelFormat_ARGB128) {
                PF_PixelFloat* p = (PF_PixelFloat*)row + x;
                p->alpha = s[3]; p->red = s[0]; p->green = s[1]; p->blue = s[2];
                continue;
            }
            float a = std::min(1.0f, std::max(0.0f, s[3]));
            float r = std::min(1.0f, std::max(0.0f, s[0])), g = std::min(1.0f, std::max(0.0f, s[1])),
                  b = std::min(1.0f, std::max(0.0f, s[2]));
            if (fmt == PF_PixelFormat_ARGB64) {
                PF_Pixel16* p = (PF_Pixel16*)row + x;
                p->alpha = (A_u_short)(a * PF_MAX_CHAN16 + 0.5f);
                p->red = (A_u_short)(r * PF_MAX_CHAN16 + 0.5f);
                p->green = (A_u_short)(g * PF_MAX_CHAN16 + 0.5f);
                p->blue = (A_u_short)(b * PF_MAX_CHAN16 + 0.5f);
            } else {
                PF_Pixel8* p = (PF_Pixel8*)row + x;
                p->alpha = (A_u_char)(a * PF_MAX_CHAN8 + 0.5f);
                p->red = (A_u_char)(r * PF_MAX_CHAN8 + 0.5f);
                p->green = (A_u_char)(g * PF_MAX_CHAN8 + 0.5f);
                p->blue = (A_u_char)(b * PF_MAX_CHAN8 + 0.5f);
            }
        }
    }
}

// ------------------------------------------------------------------ layer lookup
struct LayerInfo {
    bool ok = false;
    AEGP_LayerIDVal id = AEGP_LayerIDVal_NONE;
    A_long stackIndex = 0;
    double opacity = 1.0;
    H3 layerToComp;  // full-res layer px -> comp px
};

struct HostContext {
    bool ok = false;
    AEGP_LayerH self = nullptr;
    AEGP_CompH comp = nullptr;
    A_long selfIndex = 0;
    A_Time compTime = {0, 1};
    H3 selfToComp;  // our full-res layer px -> comp px
    bool haveCam = false;
    double camInv[4][4];
    double camDist = 0, camW = 0, camH = 0;
};

static bool hostContext(PF_InData* in_data, HostContext& hc) {
    try {
        AEFX_SuiteScoper<AEGP_PFInterfaceSuite1> pfi(in_data, kAEGPPFInterfaceSuite, kAEGPPFInterfaceSuiteVersion1, nullptr);
        AEFX_SuiteScoper<AEGP_LayerSuite8> ls(in_data, kAEGPLayerSuite, kAEGPLayerSuiteVersion8, nullptr);
        if (pfi->AEGP_GetEffectLayer(in_data->effect_ref, &hc.self) || !hc.self) return false;
        if (ls->AEGP_GetLayerParentComp(hc.self, &hc.comp) || !hc.comp) return false;
        ls->AEGP_GetLayerIndex(hc.self, &hc.selfIndex);
        if (pfi->AEGP_ConvertEffectToCompTime(in_data->effect_ref, in_data->current_time, in_data->time_scale,
                                              &hc.compTime))
            return false;
        A_Matrix4 L;
        if (ls->AEGP_GetLayerToWorldXform(hc.self, &hc.compTime, &L)) return false;
        double Ld[4][4];
        toDouble(L, Ld);
        hc.selfToComp = layer2D(Ld);
        H3 tmp;
        if (!hc.selfToComp.invert(tmp)) return false;
        A_Matrix4 cam;
        A_FpLong dist = 0;
        A_short pw = 0, ph = 0;
        if (!pfi->AEGP_GetEffectCameraMatrix(in_data->effect_ref, &hc.compTime, &cam, &dist, &pw, &ph) && dist > 0) {
            double c[4][4];
            toDouble(cam, c);
            if (invert4(c, hc.camInv)) {
                hc.haveCam = true;
                hc.camDist = dist;
                hc.camW = pw;
                hc.camH = ph;
            }
        }
        hc.ok = true;
        return true;
    } catch (...) {
        return false;
    }
}

static LayerInfo layerInfo(PF_InData* in_data, const HostContext& hc, int paramIndex) {
    LayerInfo li;
    try {
        AEFX_SuiteScoper<AEGP_PFInterfaceSuite1> pfi(in_data, kAEGPPFInterfaceSuite, kAEGPPFInterfaceSuiteVersion1, nullptr);
        AEFX_SuiteScoper<AEGP_LayerSuite8> ls(in_data, kAEGPLayerSuite, kAEGPLayerSuiteVersion8, nullptr);
        AEFX_SuiteScoper<AEGP_StreamSuite5> ss(in_data, kAEGPStreamSuite, kAEGPStreamSuiteVersion5, nullptr);
        AEFX_SuiteScoper<AEGP_EffectSuite4> es(in_data, kAEGPEffectSuite, kAEGPEffectSuiteVersion4, nullptr);

        AEGP_LayerIDVal id = AEGP_LayerIDVal_NONE;
        AEGP_EffectRefH effectH = nullptr;
        if (pfi->AEGP_GetNewEffectForEffect(g_aegpId, in_data->effect_ref, &effectH) || !effectH) return li;
        AEGP_StreamRefH streamH = nullptr;
        if (!ss->AEGP_GetNewEffectStreamByIndex(g_aegpId, effectH, paramIndex, &streamH) && streamH) {
            AEGP_StreamValue2 v;
            std::memset(&v, 0, sizeof v);
            if (!ss->AEGP_GetNewStreamValue(g_aegpId, streamH, AEGP_LTimeMode_CompTime, &hc.compTime, FALSE, &v)) {
                id = v.val.layer_id;
                ss->AEGP_DisposeStreamValue(&v);
            }
            ss->AEGP_DisposeStream(streamH);
        }
        es->AEGP_DisposeEffect(effectH);
        if (id == AEGP_LayerIDVal_NONE) return li;

        AEGP_LayerH lh = nullptr;
        if (ls->AEGP_GetLayerFromLayerID(hc.comp, id, &lh) || !lh || lh == hc.self) return li;
        A_long idx = 0;
        ls->AEGP_GetLayerIndex(lh, &idx);
        if (idx <= hc.selfIndex) return li;  // above (or is) us: already unaffected
        A_Boolean on = FALSE;
        ls->AEGP_IsLayerVideoReallyOn(lh, &on);
        if (!on) return li;
        A_Boolean active = TRUE;
        ls->AEGP_IsVideoActive(lh, AEGP_LTimeMode_CompTime, &hc.compTime, &active);
        if (!active) return li;
        AEGP_LayerFlags flags = 0;
        ls->AEGP_GetLayerFlags(lh, &flags);
        if (flags & (AEGP_LayerFlag_ADJUSTMENT_LAYER | AEGP_LayerFlag_NULL_LAYER)) return li;

        AEGP_StreamVal2 ov;
        AEGP_StreamType ot;
        if (!ss->AEGP_GetLayerStreamValue(lh, AEGP_LayerStream_OPACITY, AEGP_LTimeMode_CompTime, &hc.compTime, FALSE,
                                          &ov, &ot))
            li.opacity = std::min(1.0, std::max(0.0, ov.one_d / 100.0));

        A_Matrix4 L;
        if (ls->AEGP_GetLayerToWorldXform(lh, &hc.compTime, &L)) return li;
        double Ld[4][4];
        toDouble(L, Ld);
        if (flags & AEGP_LayerFlag_LAYER_IS_3D) {
            if (!hc.haveCam) return li;
            li.layerToComp = layer3D(Ld, hc.camInv, hc.camDist, hc.camW, hc.camH);
        } else {
            li.layerToComp = layer2D(Ld);
        }
        li.stackIndex = idx;
        li.id = id;
        li.ok = true;
    } catch (...) {
        li.ok = false;
    }
    return li;
}

// ------------------------------------------------------------------ pre-render
struct PreRenderData {
    PF_LRect inRect;
    PF_LRect outRect;
    bool has[kNumLayers] = {};
    PF_LRect rect[kNumLayers];
    bool hasCover[kNumCovers] = {};
    PF_LRect coverRect[kNumCovers];
};
static void DeletePreRenderData(void* p) { delete reinterpret_cast<PreRenderData*>(p); }

static PF_Err PreRender(PF_InData* in_data, PF_OutData* out_data, PF_PreRenderExtra* extra) {
    PF_Err err = PF_Err_NONE;
    PF_RenderRequest req = extra->input->output_request;
    req.preserve_rgb_of_zero_alpha = FALSE;
    PF_CheckoutResult in_result;
    ERR(extra->cb->checkout_layer(in_data->effect_ref, P_INPUT, 0, &req, in_data->current_time, in_data->time_step,
                                  in_data->time_scale, &in_result));
    if (err) return err;

    std::unique_ptr<PreRenderData> prd(new PreRenderData);
    prd->inRect = in_result.result_rect;
    prd->outRect = in_result.result_rect;

    ParamReader R{in_data};
    double amount = R.f(P_AMOUNT);
    int view = R.popup(P_VIEW);
    if (R.err) return R.err;

    if (amount > 0 || view != VIEWP_RESULT) {
        // The excluded layer is checked out in its own layer space; its transform is applied in
        // SmartRender, so ask for all of it (AE clips the request to the layer's real bounds).
        PF_RenderRequest lreq = req;
        lreq.rect.left = -30000;
        lreq.rect.top = -30000;
        lreq.rect.right = 30000;
        lreq.rect.bottom = 30000;
        lreq.channel_mask = PF_ChannelMask_ARGB;
        for (int i = 0; i < kNumLayers; i++) {
            PF_CheckoutResult lr;
            AEFX_CLR_STRUCT(lr);
            if (!extra->cb->checkout_layer(in_data->effect_ref, P_LAYER1 + i, 1 + i, &lreq, in_data->current_time,
                                           in_data->time_step, in_data->time_scale, &lr)) {
                if (lr.result_rect.right > lr.result_rect.left && lr.result_rect.bottom > lr.result_rect.top) {
                    prd->has[i] = true;
                    prd->rect[i] = lr.result_rect;
                }
            }
        }
        // Covering layers: only check out slots whose layer really sits between this adjustment
        // layer and the lowest excluded layer (auto slots point at every layer below us).
        HostContext hc;
        if (hostContext(in_data, hc)) {
            std::vector<AEGP_LayerIDVal> excludedIds, seen;
            long lowest = 0;
            for (int i = 0; i < kNumLayers; i++) {
                if (!prd->has[i]) continue;
                LayerInfo li = layerInfo(in_data, hc, P_LAYER1 + i);
                if (!li.ok) continue;
                excludedIds.push_back(li.id);
                lowest = std::max(lowest, (long)li.stackIndex);
            }
            for (int i = 0; i < kNumCovers && !excludedIds.empty(); i++) {
                LayerInfo li = layerInfo(in_data, hc, P_COVER1 + i);
                if (!li.ok || li.stackIndex >= lowest) continue;
                if (std::find(excludedIds.begin(), excludedIds.end(), li.id) != excludedIds.end()) continue;
                if (std::find(seen.begin(), seen.end(), li.id) != seen.end()) continue;
                seen.push_back(li.id);
                PF_CheckoutResult lr;
                AEFX_CLR_STRUCT(lr);
                if (!extra->cb->checkout_layer(in_data->effect_ref, P_COVER1 + i, 1 + kNumLayers + i, &lreq,
                                               in_data->current_time, in_data->time_step, in_data->time_scale, &lr)) {
                    if (lr.result_rect.right > lr.result_rect.left && lr.result_rect.bottom > lr.result_rect.top) {
                        prd->hasCover[i] = true;
                        prd->coverRect[i] = lr.result_rect;
                    }
                }
            }
        }
    }

    extra->output->result_rect = in_result.result_rect;
    extra->output->max_result_rect = in_result.max_result_rect;
    extra->output->solid = FALSE;
    extra->output->pre_render_data = prd.release();
    extra->output->delete_pre_render_data_func = DeletePreRenderData;
    return err;
}

// ------------------------------------------------------------------ smart render
static PF_Err SmartRender(PF_InData* in_data, PF_OutData* out_data, PF_SmartRenderExtra* extra) {
    PF_Err err = PF_Err_NONE;
    PreRenderData* prd = reinterpret_cast<PreRenderData*>(extra->input->pre_render_data);
    if (!prd) return PF_Err_BAD_CALLBACK_PARAM;

    PF_EffectWorld *inW = nullptr, *outW = nullptr;
    ERR(extra->cb->checkout_layer_pixels(in_data->effect_ref, 0, &inW));
    ERR(extra->cb->checkout_output(in_data->effect_ref, &outW));
    if (err || !outW) return err;

    PF_PixelFormat fmt = PF_PixelFormat_ARGB32;
    {
        AEFX_SuiteScoper<PF_WorldSuite2> ws(in_data, kPFWorldSuite, kPFWorldSuiteVersion2, out_data);
        ws->PF_GetPixelFormat(outW, &fmt);
    }

    ParamReader R{in_data};
    double amount = std::min(1.0, std::max(0.0, R.f(P_AMOUNT) / 100.0));
    bool useOpacity = R.check(P_USE_OPACITY);
    int viewP = R.popup(P_VIEW);
    if (R.err) return R.err;
    int view = viewP == VIEWP_MATTE ? VIEW_MATTE : (viewP == VIEWP_ONLY ? VIEW_EXCLUDED_ONLY : VIEW_RESULT);

    // destination = copy of input (input and output share the same rect)
    std::vector<float> dst((size_t)outW->width * outW->height * 4, 0.0f);
    if (inW && inW->width == outW->width && inW->height == outW->height) {
        toFloat(inW, fmt, dst);
    }
    Img d;
    d.data = dst.data();
    d.w = outW->width;
    d.h = outW->height;
    d.stride = (long)outW->width * 4;
    d.ox = prd->outRect.left;
    d.oy = prd->outRect.top;

    std::vector<std::vector<float>> bufs;
    std::vector<std::pair<A_long, Source>> srcs;
    std::vector<Source> covers;
    bool anyLayer = false;
    for (int i = 0; i < kNumLayers; i++) anyLayer |= prd->has[i];
    if (anyLayer) {
        HostContext hc;
        if (hostContext(in_data, hc)) {
            double dsx = dsOf(in_data->downsample_x), dsy = dsOf(in_data->downsample_y);
            H3 S = H3::scale(dsx, dsy), Sinv = H3::scale(1.0 / dsx, 1.0 / dsy);
            H3 outToComp = hc.selfToComp * Sinv;
            bufs.reserve(kNumLayers + kNumCovers);
            auto load = [&](int paramIndex, int checkoutId, const PF_LRect& rect, double amt, LayerInfo& li,
                            Source& s) -> bool {
                li = layerInfo(in_data, hc, paramIndex);
                if (!li.ok) return false;
                H3 compToLayer;
                if (!li.layerToComp.invert(compToLayer)) return false;
                PF_EffectWorld* lw = nullptr;
                if (extra->cb->checkout_layer_pixels(in_data->effect_ref, checkoutId, &lw) || !lw || lw->width <= 0 ||
                    lw->height <= 0)
                    return false;
                bufs.emplace_back();
                toFloat(lw, fmt, bufs.back());
                s.img.data = bufs.back().data();
                s.img.w = lw->width;
                s.img.h = lw->height;
                s.img.stride = (long)lw->width * 4;
                s.img.ox = rect.left;
                s.img.oy = rect.top;
                s.outToSrc = S * compToLayer * outToComp;
                s.amount = (float)amt;
                s.stack = li.stackIndex;
                return true;
            };
            std::vector<AEGP_LayerIDVal> excludedIds;
            long lowest = 0;  // highest stack index among excluded layers
            for (int i = 0; i < kNumLayers; i++) {
                if (!prd->has[i]) continue;
                LayerInfo li;
                Source s;
                if (!load(P_LAYER1 + i, 1 + i, prd->rect[i], 1.0, li, s)) continue;
                s.amount = (float)(amount * (useOpacity ? li.opacity : 1.0));
                excludedIds.push_back(li.id);
                lowest = std::max(lowest, (long)li.stackIndex);
                srcs.emplace_back(li.stackIndex, s);
            }
            for (int i = 0; i < kNumCovers && !srcs.empty(); i++) {
                if (!prd->hasCover[i]) continue;
                LayerInfo li;
                Source s;
                if (!load(P_COVER1 + i, 1 + kNumLayers + i, prd->coverRect[i], 1.0, li, s)) continue;
                s.amount = (float)li.opacity;
                // a layer that is itself excluded, or below every excluded layer, covers nothing
                if (std::find(excludedIds.begin(), excludedIds.end(), li.id) != excludedIds.end()) continue;
                if (li.stackIndex >= lowest) continue;
                covers.push_back(s);
            }
        }
    }
    // bottom of the layer stack (highest index) first
    std::stable_sort(srcs.begin(), srcs.end(),
                     [](const std::pair<A_long, Source>& a, const std::pair<A_long, Source>& b) { return a.first > b.first; });
    std::vector<Source> ordered;
    for (auto& p : srcs) ordered.push_back(p.second);

    if (PF_ABORT(in_data)) return PF_Interrupt_CANCEL;
    try {
        composite(d, ordered, view, covers);
    } catch (...) {
        return PF_Err_OUT_OF_MEMORY;
    }
    fromFloat(dst, outW, fmt);
    return err;
}

// ------------------------------------------------------------------ auto covering slots
// An effect can only read layers its own layer params point at, so "every layer above the excluded
// one covers it" is done by filling the Covering Layer slots with the layers right below this
// adjustment layer whenever an Exclude Layer (or the Auto checkbox) changes. Layer params cannot
// carry expressions (they cannot vary over time), so the slots hold plain layer picks; PreRender
// re-checks the live stacking order and only uses slots that sit above an excluded layer, so
// reordering those layers keeps working.
static AEGP_LayerIDVal effectLayerParamId(const AEGP_StreamSuite5* ss, AEGP_EffectRefH effectH, int paramIndex,
                                          const A_Time& t) {
    AEGP_LayerIDVal id = AEGP_LayerIDVal_NONE;
    AEGP_StreamRefH streamH = nullptr;
    if (!ss->AEGP_GetNewEffectStreamByIndex(g_aegpId, effectH, paramIndex, &streamH) && streamH) {
        AEGP_StreamValue2 v;
        std::memset(&v, 0, sizeof v);
        if (!ss->AEGP_GetNewStreamValue(g_aegpId, streamH, AEGP_LTimeMode_CompTime, &t, TRUE, &v)) {
            id = v.val.layer_id;
            ss->AEGP_DisposeStreamValue(&v);
        }
        ss->AEGP_DisposeStream(streamH);
    }
    return id;
}

static void applyAutoCover(PF_InData* in_data) {
    if (!g_aegpId) return;
    try {
        AEFX_SuiteScoper<AEGP_PFInterfaceSuite1> pfi(in_data, kAEGPPFInterfaceSuite, kAEGPPFInterfaceSuiteVersion1, nullptr);
        AEFX_SuiteScoper<AEGP_LayerSuite8> ls(in_data, kAEGPLayerSuite, kAEGPLayerSuiteVersion8, nullptr);
        AEFX_SuiteScoper<AEGP_StreamSuite5> ss(in_data, kAEGPStreamSuite, kAEGPStreamSuiteVersion5, nullptr);
        AEFX_SuiteScoper<AEGP_EffectSuite4> es(in_data, kAEGPEffectSuite, kAEGPEffectSuiteVersion4, nullptr);
        AEFX_SuiteScoper<AEGP_UtilitySuite6> us(in_data, kAEGPUtilitySuite, kAEGPUtilitySuiteVersion6, nullptr);

        AEGP_LayerH self = nullptr;
        AEGP_CompH comp = nullptr;
        if (pfi->AEGP_GetEffectLayer(in_data->effect_ref, &self) || !self) return;
        if (ls->AEGP_GetLayerParentComp(self, &comp) || !comp) return;
        A_long selfIndex = 0, numLayers = 0;
        ls->AEGP_GetLayerIndex(self, &selfIndex);
        ls->AEGP_GetCompNumLayers(comp, &numLayers);
        A_Time t = {0, 1};
        pfi->AEGP_ConvertEffectToCompTime(in_data->effect_ref, in_data->current_time, in_data->time_scale, &t);

        AEGP_EffectRefH effectH = nullptr;
        if (pfi->AEGP_GetNewEffectForEffect(g_aegpId, in_data->effect_ref, &effectH) || !effectH) return;

        std::vector<AEGP_LayerIDVal> excluded;
        for (int i = 0; i < kNumLayers; i++) {
            AEGP_LayerIDVal id = effectLayerParamId(ss.get(), effectH, P_LAYER1 + i, t);
            if (id != AEGP_LayerIDVal_NONE) excluded.push_back(id);
        }

        // the layers right below us (closest first): those are the ones that can sit in front
        std::vector<AEGP_LayerIDVal> picks;
        for (A_long i = selfIndex + 1; i < numLayers && (int)picks.size() < kNumCovers; i++) {
            AEGP_LayerH lh = nullptr;
            if (ls->AEGP_GetCompLayerByIndex(comp, i, &lh) || !lh) continue;
            AEGP_ObjectType ot = AEGP_ObjectType_NONE;
            ls->AEGP_GetLayerObjectType(lh, &ot);
            if (ot != AEGP_ObjectType_AV && ot != AEGP_ObjectType_TEXT && ot != AEGP_ObjectType_VECTOR) continue;
            AEGP_LayerFlags flags = 0;
            ls->AEGP_GetLayerFlags(lh, &flags);
            if (flags & (AEGP_LayerFlag_ADJUSTMENT_LAYER | AEGP_LayerFlag_NULL_LAYER)) continue;
            AEGP_LayerIDVal id = AEGP_LayerIDVal_NONE;
            if (ls->AEGP_GetLayerID(lh, &id) || id == AEGP_LayerIDVal_NONE) continue;
            if (std::find(excluded.begin(), excluded.end(), id) != excluded.end()) continue;
            picks.push_back(id);
        }

        us->AEGP_StartUndoGroup("Auto Covering Layers");
        for (int i = 0; i < kNumCovers; i++) {
            AEGP_StreamRefH streamH = nullptr;
            if (ss->AEGP_GetNewEffectStreamByIndex(g_aegpId, effectH, P_COVER1 + i, &streamH) || !streamH) continue;
            AEGP_StreamValue2 v;
            std::memset(&v, 0, sizeof v);
            if (!ss->AEGP_GetNewStreamValue(g_aegpId, streamH, AEGP_LTimeMode_CompTime, &t, TRUE, &v)) {
                AEGP_LayerIDVal want = i < (int)picks.size() ? picks[i] : AEGP_LayerIDVal_NONE;
                if (v.val.layer_id != want) {
                    v.val.layer_id = want;
                    ss->AEGP_SetStreamValue(g_aegpId, streamH, &v);
                }
                ss->AEGP_DisposeStreamValue(&v);
            }
            ss->AEGP_DisposeStream(streamH);
        }
        us->AEGP_EndUndoGroup();
        es->AEGP_DisposeEffect(effectH);
    } catch (...) {
    }
}

static PF_Err UserChangedParam(PF_InData* in_data, PF_OutData* out_data, PF_ParamDef* params[],
                               const PF_UserChangedParamExtra* extra) {
    int idx = extra ? extra->param_index : -1;
    bool on = params[P_AUTO_COVER]->u.bd.value != 0;
    if (on && (idx == P_AUTO_COVER || (idx >= P_LAYER1 && idx < P_LAYER1 + kNumLayers))) {
        applyAutoCover(in_data);
        out_data->out_flags |= PF_OutFlag_FORCE_RERENDER;
    }
    return PF_Err_NONE;
}

// ------------------------------------------------------------------ entry
extern "C" DllExport PF_Err PluginDataEntryFunction2(PF_PluginDataPtr inPtr, PF_PluginDataCB2 inPluginDataCallBackPtr,
                                                     SPBasicSuite* inSPBasicSuitePtr, const char* inHostName,
                                                     const char* inHostVersion) {
    PF_Err result = PF_Err_INVALID_CALLBACK;
    result = PF_REGISTER_EFFECT_EXT2(inPtr, inPluginDataCallBackPtr, AXL_NAME, AXL_MATCH_NAME, AXL_CATEGORY,
                                     AE_RESERVED_INFO, "EffectMain", AXL_URL);
    return result;
}

extern "C" DllExport PF_Err EffectMain(PF_Cmd cmd, PF_InData* in_data, PF_OutData* out_data, PF_ParamDef* params[],
                                       PF_LayerDef* output, void* extra) {
    PF_Err err = PF_Err_NONE;
    try {
        switch (cmd) {
            case PF_Cmd_ABOUT: err = About(in_data, out_data, params, output); break;
            case PF_Cmd_GLOBAL_SETUP: err = GlobalSetup(in_data, out_data, params, output); break;
            case PF_Cmd_PARAMS_SETUP: err = ParamsSetup(in_data, out_data, params, output); break;
            case PF_Cmd_SMART_PRE_RENDER: err = PreRender(in_data, out_data, (PF_PreRenderExtra*)extra); break;
            case PF_Cmd_SMART_RENDER: err = SmartRender(in_data, out_data, (PF_SmartRenderExtra*)extra); break;
            case PF_Cmd_USER_CHANGED_PARAM:
                err = UserChangedParam(in_data, out_data, params, (const PF_UserChangedParamExtra*)extra);
                break;
            default: break;
        }
    } catch (PF_Err& thrown) {
        err = thrown;
    } catch (...) {
        err = PF_Err_INTERNAL_STRUCT_DAMAGED;
    }
    return err;
}
