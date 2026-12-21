// Fracture - After Effects effect wrapper (SmartFX, 8/16/32 bpc).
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

#include "FractureEngine.hpp"
#include "FractureVersion.h"

#include <cstdio>
#include <memory>

using namespace frac;

static_assert(FRACTURE_OUTFLAGS == (PF_OutFlag_WIDE_TIME_INPUT | PF_OutFlag_NON_PARAM_VARY | PF_OutFlag_I_EXPAND_BUFFER |
                                    PF_OutFlag_I_USE_SHUTTER_ANGLE | PF_OutFlag_DEEP_COLOR_AWARE),
              "PiPL out flags mismatch");
static_assert(FRACTURE_OUTFLAGS2 ==
                  (PF_OutFlag2_SUPPORTS_QUERY_DYNAMIC_FLAGS | PF_OutFlag2_I_USE_3D_CAMERA | PF_OutFlag2_I_USE_3D_LIGHTS |
                   PF_OutFlag2_PARAM_GROUP_START_COLLAPSED_FLAG | PF_OutFlag2_REVEALS_ZERO_ALPHA |
                   PF_OutFlag2_SUPPORTS_SMART_RENDER | PF_OutFlag2_FLOAT_COLOR_AWARE |
                   PF_OutFlag2_AUTOMATIC_WIDE_TIME_INPUT | PF_OutFlag2_DEPENDS_ON_UNREFERENCED_MASKS |
                   PF_OutFlag2_SUPPORTS_THREADED_RENDERING),
              "PiPL out flags2 mismatch");
static_assert(FRACTURE_VERSION_LONG == PF_VERSION(FRACTURE_MAJOR, FRACTURE_MINOR, FRACTURE_BUG, FRACTURE_STAGE, FRACTURE_BUILD),
              "version mismatch");

// ------------------------------------------------------------------ params
enum {
    P_INPUT = 0,
    T_SHATTER, P_DESTRUCTION, P_PATTERN, P_SIZE, P_SIZE_VAR, P_DETAIL, P_SEED,
    // v1.3 (IDs 92..): freeze the image inside broken pieces
    P_FREEZE_MODE, P_FREEZE_STEPS,
    E_SHATTER,
    T_ORDER, P_PROPAGATION, P_IMPACT, P_SWEEP, P_RANDOMNESS, P_TIMING_LAYER, P_INVERT_TIMING, E_ORDER,
    T_MASK, P_MASK_SOURCE, P_MASK, P_INVERT_MASK, P_MASK_FEATHER, E_MASK,
    T_CRACK, P_CRACKS, P_CRACK_LEAD, P_CRACK_WIDTH, P_CRACK_COLOR, P_CRACK_OPACITY, E_CRACK,
    T_PHYS, P_TIME_MODE, P_DRIVE_DUR, P_TIME_SCALE, P_GRAV_DIR, P_GRAVITY, P_GRAV_DEPTH, P_FORCE, P_FORCE_RAND,
    P_DEPTH_FORCE, P_SPIN, P_SPIN_RAND, P_DRAG, E_PHYS,
    T_FLOOR, P_FLOOR, P_FLOOR_POINT, P_BOUNCE, P_FRICTION, E_FLOOR,
    T_LOOK, P_THICKNESS, P_SIDE_MODE, P_SIDE_COLOR, P_BACK_MODE, P_FACE_SHADING, E_LOOK,
    T_LIGHT, P_LIGHTING, P_LIGHT_DIR, P_LIGHT_ELEV, P_LIGHT_INT, P_AMBIENT, E_LIGHT,
    T_FADE, P_FADE_MODE, P_FADE_START, P_FADE_DUR,
    // v1.2 burn controls: shown inside Fade Out but given new IDs (85+) so older projects keep theirs
    P_BURN_EDGE, P_BURN_CHAR, P_EMBER_COLOR, P_EMBER_COLOR2, P_EMBER_GLOW, P_CHAR_COLOR, P_BURN_SCALE, P_BURN_NOISE, P_BURN_SPACE,
    E_FADE,
    T_CAM, P_CAM_MODE, P_FOCAL, E_CAM,
    T_RENDER, P_OUTPUT, P_MB, P_SHUTTER, P_MB_SAMPLES, P_EXTEND, E_RENDER,
    // v1.1: appended at the end so existing projects keep their parameter IDs
    T_ROUGH, P_ROUGH_AMOUNT, P_ROUGH_SCALE, P_ROUGH_DETAIL, E_ROUGH,
    NUM_PARAMS
};

// Parameter index -> disk ID. IDs never change between versions: params added later are shown
// inside their group but get fresh IDs, and every older param keeps the ID it shipped with.
struct InsertedBlock {
    int first, count, idBase;
};
static constexpr InsertedBlock kInserted[] = {
    {P_FREEZE_MODE, P_FREEZE_STEPS - P_FREEZE_MODE + 1, 92},  // v1.3
    {P_BURN_EDGE, P_EMBER_COLOR - P_BURN_EDGE + 1, 85},       // v1.2
    {P_EMBER_COLOR2, 1, 94},                                  // v1.4
    {P_EMBER_GLOW, P_BURN_NOISE - P_EMBER_GLOW + 1, 88},      // v1.2
    {P_BURN_SPACE, 1, 95},                                    // v1.5
};
static constexpr int PID(int idx) {
    int shift = 0;
    for (const auto& b : kInserted) {
        if (idx >= b.first && idx < b.first + b.count) return b.idBase + (idx - b.first);
        if (idx >= b.first + b.count) shift += b.count;
    }
    return idx - shift;
}
static constexpr bool pidsUnique() {
    for (int a = 1; a < NUM_PARAMS; a++)
        for (int b = a + 1; b < NUM_PARAMS; b++)
            if (PID(a) == PID(b)) return false;
    return true;
}
static_assert(PID(NUM_PARAMS - 1) == 84, "last pre-1.2 param must keep ID 84");
static_assert(PID(P_EMBER_COLOR) == 87 && PID(P_EMBER_GLOW) == 88 && PID(P_BURN_NOISE) == 91, "1.2 IDs moved");
static_assert(PID(P_FADE_DUR) == 67 && PID(E_FADE) == 68 && PID(E_SHATTER) == 8, "old IDs moved");
static_assert(pidsUnique(), "duplicate param IDs");

enum { MASKSRC_OFF = 1, MASKSRC_ALL, MASKSRC_SELECTED };
enum { CAM_BUILTIN = 1, CAM_COMP, CAM_ORTHO };
enum { MB_OFF = 1, MB_COMP, MB_ON };
enum { LIGHT_BUILTIN = 1, LIGHT_COMP };

static PF_Err About(PF_InData* in_data, PF_OutData* out_data, PF_ParamDef* params[], PF_LayerDef* output) {
    PF_SPRINTF(out_data->return_msg,
               "%s v%d.%d.%d\rIrregular shard destruction with real 3D pieces.\rMasks: set the mask mode to None to "
               "keep the rest of the layer visible.",
               FRACTURE_NAME, FRACTURE_MAJOR, FRACTURE_MINOR, FRACTURE_BUG);
    return PF_Err_NONE;
}

static PF_Err GlobalSetup(PF_InData* in_data, PF_OutData* out_data, PF_ParamDef* params[], PF_LayerDef* output) {
    out_data->my_version = PF_VERSION(FRACTURE_MAJOR, FRACTURE_MINOR, FRACTURE_BUG, FRACTURE_STAGE, FRACTURE_BUILD);
    out_data->out_flags = FRACTURE_OUTFLAGS;
    out_data->out_flags2 = FRACTURE_OUTFLAGS2;
    return PF_Err_NONE;
}

#define TOPIC(NAME, ID, COLLAPSED)                          \
    do {                                                    \
        AEFX_CLR_STRUCT(def);                               \
        def.flags = (COLLAPSED) ? PF_ParamFlag_START_COLLAPSED : 0; \
        PF_ADD_TOPIC(NAME, ID);                             \
    } while (0)
#define END_TOPIC(ID)        \
    do {                     \
        AEFX_CLR_STRUCT(def); \
        PF_END_TOPIC(ID);    \
    } while (0)
#define FSLIDER(NAME, VMIN, VMAX, SMIN, SMAX, DFLT, PREC, DISP, ID) \
    PF_ADD_FLOAT_SLIDERX(NAME, VMIN, VMAX, SMIN, SMAX, DFLT, PREC, DISP, 0, ID)
#define PERCENT(NAME, DFLT, ID) FSLIDER(NAME, 0, 100, 0, 100, DFLT, 1, PF_ValueDisplayFlag_PERCENT, ID)
#define POPUP(NAME, N, DFLT, STR, ID) \
    do {                              \
        AEFX_CLR_STRUCT(def);         \
        PF_ADD_POPUP(NAME, N, DFLT, STR, ID); \
    } while (0)
#define CHECK(NAME, DFLT, ID) PF_ADD_CHECKBOXX(NAME, DFLT, 0, ID)
#define ANGLE(NAME, DFLT, ID) \
    do {                      \
        AEFX_CLR_STRUCT(def); \
        PF_ADD_ANGLE(NAME, DFLT, ID); \
    } while (0)
#define POINT(NAME, X, Y, ID) \
    do {                      \
        AEFX_CLR_STRUCT(def); \
        PF_ADD_POINT(NAME, X, Y, 0, ID); \
    } while (0)
#define COLOR(NAME, R, G, B, ID) \
    do {                         \
        AEFX_CLR_STRUCT(def);    \
        PF_ADD_COLOR(NAME, R, G, B, ID); \
    } while (0)

static PF_Err ParamsSetup(PF_InData* in_data, PF_OutData* out_data, PF_ParamDef* params[], PF_LayerDef* output) {
    PF_ParamDef def;

    TOPIC("Shatter", PID(T_SHATTER), false);
    FSLIDER("Destruction", 0, 100, 0, 100, 0, 1, PF_ValueDisplayFlag_PERCENT, PID(P_DESTRUCTION));
    POPUP("Pattern", 4, 1, "Voronoi|Glass|Triangles|Bricks", PID(P_PATTERN));
    FSLIDER("Shard Size", 3, 4000, 5, 400, 60, 1, 0 /* px */, PID(P_SIZE));
    PERCENT("Size Variation", 50, PID(P_SIZE_VAR));
    PERCENT("Smaller Near Impact", 50, PID(P_DETAIL));
    AEFX_CLR_STRUCT(def);
    PF_ADD_SLIDER("Seed", 0, 1000000, 0, 1000, 0, PID(P_SEED));
    POPUP("Freeze Broken Pieces", 3, 1, "Off|At First Break|At Each Piece's Break", PID(P_FREEZE_MODE));
    AEFX_CLR_STRUCT(def);
    PF_ADD_SLIDER("Freeze Frames", 1, 64, 1, 32, 8, PID(P_FREEZE_STEPS));
    END_TOPIC(PID(E_SHATTER));

    TOPIC("Impact & Order", PID(T_ORDER), false);
    POPUP("Break Order", 4, 1, "From Impact Point|Directional Sweep|Random|Timing Layer", PID(P_PROPAGATION));
    POINT("Impact Point", 50, 50, PID(P_IMPACT));
    ANGLE("Sweep Direction", 90, PID(P_SWEEP));
    PERCENT("Order Randomness", 25, PID(P_RANDOMNESS));
    AEFX_CLR_STRUCT(def);
    PF_ADD_LAYER("Timing Layer", PF_LayerDefault_NONE, PID(P_TIMING_LAYER));
    CHECK("Invert Timing", FALSE, PID(P_INVERT_TIMING));
    END_TOPIC(PID(E_ORDER));

    TOPIC("Mask", PID(T_MASK), true);
    POPUP("Break Area", 3, 1, "Whole Layer|All Masks|Selected Mask", PID(P_MASK_SOURCE));
    AEFX_CLR_STRUCT(def);
    def.param_type = PF_Param_PATH;
    PF_STRNNCPY(def.PF_DEF_NAME, "Mask", sizeof(def.PF_DEF_NAME));
    def.u.path_d.dephault = 0;
    def.uu.id = PID(P_MASK);
    {
        PF_Err e = PF_ADD_PARAM(in_data, -1, &def);
        if (e) return e;
    }
    CHECK("Invert Area", FALSE, PID(P_INVERT_MASK));
    FSLIDER("Area Feather", 0, 1000, 0, 200, 0, 1, 0 /* px */, PID(P_MASK_FEATHER));
    END_TOPIC(PID(E_MASK));

    TOPIC("Cracks", PID(T_CRACK), true);
    CHECK("Show Cracks", TRUE, PID(P_CRACKS));
    PERCENT("Crack Lead", 10, PID(P_CRACK_LEAD));
    FSLIDER("Crack Width", 0, 50, 0, 10, 1.5, 1, 0 /* px */, PID(P_CRACK_WIDTH));
    COLOR("Crack Color", 15, 15, 15, PID(P_CRACK_COLOR));
    PERCENT("Crack Opacity", 80, PID(P_CRACK_OPACITY));
    END_TOPIC(PID(E_CRACK));

    TOPIC("Physics", PID(T_PHYS), false);
    POPUP("Motion Time", 2, 1, "Real Time After Break|Driven by Destruction", PID(P_TIME_MODE));
    FSLIDER("Drive Duration (s)", 0.1, 60, 0.5, 10, 3, 2, 0, PID(P_DRIVE_DUR));
    FSLIDER("Speed", 0, 10, 0, 3, 1, 2, 0, PID(P_TIME_SCALE));
    ANGLE("Gravity Direction", 180, PID(P_GRAV_DIR));
    FSLIDER("Gravity Strength", 0, 20000, 0, 4000, 1200, 0, 0, PID(P_GRAVITY));
    FSLIDER("Gravity Depth", -20000, 20000, -3000, 3000, 0, 0, 0, PID(P_GRAV_DEPTH));
    FSLIDER("Explosion Force", 0, 20000, 0, 2000, 350, 0, 0, PID(P_FORCE));
    PERCENT("Force Randomness", 35, PID(P_FORCE_RAND));
    FSLIDER("Depth Force", -20000, 20000, -2000, 2000, 250, 0, 0, PID(P_DEPTH_FORCE));
    FSLIDER("Rotation Speed", 0, 10000, 0, 1500, 300, 0, 0, PID(P_SPIN));
    PERCENT("Rotation Randomness", 60, PID(P_SPIN_RAND));
    FSLIDER("Air Resistance", 0, 50, 0, 5, 0.4, 2, 0, PID(P_DRAG));
    END_TOPIC(PID(E_PHYS));

    TOPIC("Floor", PID(T_FLOOR), true);
    CHECK("Floor Collision", FALSE, PID(P_FLOOR));
    POINT("Floor Position", 50, 100, PID(P_FLOOR_POINT));
    PERCENT("Bounce", 35, PID(P_BOUNCE));
    PERCENT("Friction", 30, PID(P_FRICTION));
    END_TOPIC(PID(E_FLOOR));

    TOPIC("Shard Look", PID(T_LOOK), true);
    FSLIDER("Thickness", 0, 1000, 0, 60, 6, 1, 0 /* px */, PID(P_THICKNESS));
    POPUP("Side Color", 2, 1, "From Shard|Custom", PID(P_SIDE_MODE));
    COLOR("Custom Side Color", 140, 140, 140, PID(P_SIDE_COLOR));
    POPUP("Back Face", 2, 1, "Image (Darkened)|Side Color", PID(P_BACK_MODE));
    PERCENT("Face Shading", 60, PID(P_FACE_SHADING));
    END_TOPIC(PID(E_LOOK));

    TOPIC("Lighting", PID(T_LIGHT), true);
    POPUP("Light Source", 2, 1, "Built-in|Comp Lights", PID(P_LIGHTING));
    ANGLE("Light Direction", 315, PID(P_LIGHT_DIR));
    FSLIDER("Light Elevation", 0, 90, 0, 90, 45, 1, 0, PID(P_LIGHT_ELEV));
    FSLIDER("Light Intensity", 0, 500, 0, 300, 100, 0, PF_ValueDisplayFlag_PERCENT, PID(P_LIGHT_INT));
    FSLIDER("Ambient", 0, 300, 0, 200, 35, 0, PF_ValueDisplayFlag_PERCENT, PID(P_AMBIENT));
    END_TOPIC(PID(E_LIGHT));

    TOPIC("Fade Out", PID(T_FADE), true);
    POPUP("Fade Mode", 5, 1, "None|Fade|Shrink|Fade + Shrink|Burn", PID(P_FADE_MODE));
    FSLIDER("Fade Start (s)", 0, 600, 0, 10, 1.5, 2, 0, PID(P_FADE_START));
    FSLIDER("Fade Duration (s)", 0.01, 600, 0.01, 10, 1, 2, 0, PID(P_FADE_DUR));
    FSLIDER("Burn Ember Width", 0, 500, 0, 40, 4, 1, 0 /* px */, PID(P_BURN_EDGE));
    FSLIDER("Burn Char Width", 0, 1000, 0, 100, 12, 1, 0 /* px */, PID(P_BURN_CHAR));
    COLOR("Burn Ember Color", 255, 107, 15, PID(P_EMBER_COLOR));
    COLOR("Burn Ember Color 2", 178, 20, 0, PID(P_EMBER_COLOR2));
    FSLIDER("Burn Ember Glow", 0, 1000, 0, 400, 150, 0, PF_ValueDisplayFlag_PERCENT, PID(P_EMBER_GLOW));
    COLOR("Burn Char Color", 15, 9, 5, PID(P_CHAR_COLOR));
    FSLIDER("Burn Noise Size", 1, 2000, 2, 200, 30, 1, 0 /* px */, PID(P_BURN_SCALE));
    PERCENT("Burn Raggedness", 40, PID(P_BURN_NOISE));
    POPUP("Burn Space", 2, 1, "Flat on Screen|On Piece Surface", PID(P_BURN_SPACE));
    END_TOPIC(PID(E_FADE));

    TOPIC("Camera", PID(T_CAM), true);
    POPUP("Camera", 3, 1, "Built-in Perspective|Comp Camera|Orthographic", PID(P_CAM_MODE));
    FSLIDER("Focal Length", 50, 50000, 300, 5000, 1800, 0, 0 /* px */, PID(P_FOCAL));
    END_TOPIC(PID(E_CAM));

    TOPIC("Render", PID(T_RENDER), true);
    POPUP("Output", 3, 1, "Full|Shards Only|Remaining Only", PID(P_OUTPUT));
    POPUP("Motion Blur", 3, 2, "Off|Use Comp Setting|On", PID(P_MB));
    FSLIDER("Shutter Angle", 0, 720, 0, 360, 180, 0, 0, PID(P_SHUTTER));
    AEFX_CLR_STRUCT(def);
    PF_ADD_SLIDER("Blur Samples", 2, 64, 2, 32, 8, PID(P_MB_SAMPLES));
    FSLIDER("Extend Bounds", 0, 10000, 0, 2000, 600, 0, 0 /* px */, PID(P_EXTEND));
    END_TOPIC(PID(E_RENDER));

    TOPIC("Roughen Edges", PID(T_ROUGH), false);
    FSLIDER("Edge Roughness", 0, 500, 0, 40, 0, 1, 0 /* px */, PID(P_ROUGH_AMOUNT));
    FSLIDER("Roughness Scale", 1, 2000, 2, 100, 12, 1, 0 /* px */, PID(P_ROUGH_SCALE));
    AEFX_CLR_STRUCT(def);
    PF_ADD_SLIDER("Roughness Detail", 1, 8, 1, 6, 3, PID(P_ROUGH_DETAIL));
    END_TOPIC(PID(E_ROUGH));

    out_data->num_params = NUM_PARAMS;
    return PF_Err_NONE;
}

// ------------------------------------------------------------------ param access
struct ParamReader {
    PF_InData* in_data;
    A_long t, step;
    A_u_long scale;
    PF_Err err = PF_Err_NONE;
    PF_ParamDef get(int idx) {
        PF_ParamDef p;
        AEFX_CLR_STRUCT(p);
        PF_Err e = PF_CHECKOUT_PARAM(in_data, idx, t, step, scale, &p);
        if (e && !err) err = e;
        return p;
    }
    void put(PF_ParamDef& p) { PF_CHECKIN_PARAM(in_data, &p); }
    double f(int idx) {
        PF_ParamDef p = get(idx);
        double v = p.u.fs_d.value;
        put(p);
        return v;
    }
    int popup(int idx) {
        PF_ParamDef p = get(idx);
        int v = p.u.pd.value;
        put(p);
        return v;
    }
    bool check(int idx) {
        PF_ParamDef p = get(idx);
        bool v = p.u.bd.value != 0;
        put(p);
        return v;
    }
    int slider(int idx) {
        PF_ParamDef p = get(idx);
        int v = p.u.sd.value;
        put(p);
        return v;
    }
    double angle(int idx) {
        PF_ParamDef p = get(idx);
        double v = FIX_2_FLOAT(p.u.ad.value);
        put(p);
        return v;
    }
    V2 point(int idx) {  // full-res layer px
        PF_ParamDef p = get(idx);
        V2 v(FIX_2_FLOAT(p.u.td.x_value), FIX_2_FLOAT(p.u.td.y_value));
        put(p);
        return v;
    }
    void color(int idx, float out[3]) {
        PF_ParamDef p = get(idx);
        out[0] = p.u.cd.value.red / 255.f;
        out[1] = p.u.cd.value.green / 255.f;
        out[2] = p.u.cd.value.blue / 255.f;
        put(p);
    }
    PF_PathID path(int idx) {
        PF_ParamDef p = get(idx);
        PF_PathID v = p.u.path_d.path_id;
        put(p);
        return v;
    }
};

static double dsOf(const PF_RationalScale& r) { return r.den ? (double)r.num / (double)r.den : 1.0; }

static void readSettings(PF_InData* in_data, ParamReader& R, Settings& s, double& feather, int& maskSrc,
                         bool& invertMask, int& camMode, double& focal, int& mbMode, double& shutter, int& mbSamples,
                         double& extend) {
    s.destruction = clamp01(R.f(P_DESTRUCTION) / 100.0);
    s.pattern = R.popup(P_PATTERN) - 1;
    s.shardSize = R.f(P_SIZE);
    s.sizeVariation = R.f(P_SIZE_VAR) / 100.0;
    s.impactDetail = R.f(P_DETAIL) / 100.0;
    s.seed = R.slider(P_SEED);
    s.propagation = R.popup(P_PROPAGATION) - 1;
    // point params are in downsampled layer coordinates during render
    double dsx = dsOf(in_data->downsample_x), dsy = dsOf(in_data->downsample_y);
    V2 ip = R.point(P_IMPACT);
    s.impact = V2(ip.x / dsx, ip.y / dsy);
    s.sweepAngleDeg = R.angle(P_SWEEP);
    s.randomness = R.f(P_RANDOMNESS) / 100.0;
    s.invertTiming = R.check(P_INVERT_TIMING);
    maskSrc = R.popup(P_MASK_SOURCE);
    invertMask = R.check(P_INVERT_MASK);
    feather = R.f(P_MASK_FEATHER);
    s.cracks = R.check(P_CRACKS);
    s.crackLead = R.f(P_CRACK_LEAD) / 100.0;
    s.crackWidth = R.f(P_CRACK_WIDTH);
    R.color(P_CRACK_COLOR, s.crackColor);
    s.crackOpacity = R.f(P_CRACK_OPACITY) / 100.0;
    s.timeMode = R.popup(P_TIME_MODE) - 1;
    s.driveDuration = R.f(P_DRIVE_DUR);
    s.timeScale = R.f(P_TIME_SCALE);
    s.gravityAngleDeg = R.angle(P_GRAV_DIR);
    s.gravity = R.f(P_GRAVITY);
    s.gravityDepth = R.f(P_GRAV_DEPTH);
    s.force = R.f(P_FORCE);
    s.forceRandom = R.f(P_FORCE_RAND) / 100.0;
    s.depthForce = R.f(P_DEPTH_FORCE);
    s.spin = R.f(P_SPIN);
    s.spinRandom = R.f(P_SPIN_RAND) / 100.0;
    s.drag = R.f(P_DRAG);
    s.floor = R.check(P_FLOOR);
    V2 fp = R.point(P_FLOOR_POINT);
    s.floorPoint = V2(fp.x / dsx, fp.y / dsy);
    s.bounce = R.f(P_BOUNCE) / 100.0;
    s.friction = R.f(P_FRICTION) / 100.0;
    s.thickness = R.f(P_THICKNESS);
    s.sideMode = R.popup(P_SIDE_MODE) - 1;
    R.color(P_SIDE_COLOR, s.sideColor);
    s.backMode = R.popup(P_BACK_MODE) - 1;
    s.faceShading = R.f(P_FACE_SHADING) / 100.0;
    s.compLights = R.popup(P_LIGHTING) == LIGHT_COMP;
    s.lightAngleDeg = R.angle(P_LIGHT_DIR);
    s.lightElevationDeg = R.f(P_LIGHT_ELEV);
    s.lightIntensity = R.f(P_LIGHT_INT) / 100.0;
    s.ambient = R.f(P_AMBIENT) / 100.0;
    s.fadeMode = R.popup(P_FADE_MODE) - 1;
    s.fadeStart = R.f(P_FADE_START);
    s.fadeDuration = R.f(P_FADE_DUR);
    s.burnEdge = R.f(P_BURN_EDGE);
    s.burnChar = R.f(P_BURN_CHAR);
    R.color(P_EMBER_COLOR, s.emberColor);
    R.color(P_EMBER_COLOR2, s.emberColor2);
    s.emberGlow = R.f(P_EMBER_GLOW) / 100.0;
    R.color(P_CHAR_COLOR, s.charColor);
    s.burnScale = R.f(P_BURN_SCALE);
    s.burnNoise = R.f(P_BURN_NOISE) / 100.0;
    s.burnScreen = R.popup(P_BURN_SPACE) == 1;
    camMode = R.popup(P_CAM_MODE);
    focal = R.f(P_FOCAL);
    s.output = R.popup(P_OUTPUT) - 1;
    mbMode = R.popup(P_MB);
    shutter = R.f(P_SHUTTER);
    mbSamples = R.slider(P_MB_SAMPLES);
    extend = R.f(P_EXTEND);
    s.roughAmount = R.f(P_ROUGH_AMOUNT);
    s.roughScale = R.f(P_ROUGH_SCALE);
    s.roughDetail = R.slider(P_ROUGH_DETAIL);
}

// ------------------------------------------------------------------ dynamic flags
static PF_Err QueryDynamicFlags(PF_InData* in_data, PF_OutData* out_data, PF_ParamDef* params[], void* extra) {
    PF_Err err = PF_Err_NONE;
    ParamReader R{in_data, in_data->current_time, in_data->time_step, in_data->time_scale};
    int cam = R.popup(P_CAM_MODE), light = R.popup(P_LIGHTING), msrc = R.popup(P_MASK_SOURCE), mb = R.popup(P_MB);
    if (R.err) return R.err;
    if (cam == CAM_COMP) out_data->out_flags2 |= PF_OutFlag2_I_USE_3D_CAMERA;
    else out_data->out_flags2 &= ~PF_OutFlag2_I_USE_3D_CAMERA;
    if (light == LIGHT_COMP || cam == CAM_COMP) out_data->out_flags2 |= PF_OutFlag2_I_USE_3D_LIGHTS;
    else out_data->out_flags2 &= ~PF_OutFlag2_I_USE_3D_LIGHTS;
    if (msrc == MASKSRC_ALL) out_data->out_flags2 |= PF_OutFlag2_DEPENDS_ON_UNREFERENCED_MASKS;
    else out_data->out_flags2 &= ~PF_OutFlag2_DEPENDS_ON_UNREFERENCED_MASKS;
    if (mb == MB_COMP) out_data->out_flags |= PF_OutFlag_I_USE_SHUTTER_ANGLE;
    else out_data->out_flags &= ~PF_OutFlag_I_USE_SHUTTER_ANGLE;
    return err;
}

// ------------------------------------------------------------------ pre-render
struct PreRenderData {
    PF_LRect inRect;
    PF_LRect outRect;
    PF_LRect timingRect;
    bool hasTiming = false;
    // frozen-piece frames: checkout id kFreezeIdBase + i holds the layer at the time destruction
    // first reached freezeLevels[i]
    std::vector<double> freezeLevels;
};
enum { kFreezeIdBase = 2 };
enum { FREEZE_OFF = 1, FREEZE_FIRST, FREEZE_EACH };

// Layer times (ascending) at which Destruction first reached each freeze level. Only levels at or
// below the current Destruction are needed: no piece with a higher release value is broken yet.
static void planFreeze(PF_InData* in_data, int mode, int steps, double nowP, std::vector<double>& levels,
                       std::vector<A_long>& times) {
    levels.clear();
    times.clear();
    if (mode != FREEZE_FIRST && mode != FREEZE_EACH) return;
    if (nowP <= 0) return;
    std::vector<double> want;
    if (mode == FREEZE_FIRST)
        want.push_back(1e-4);
    else {
        int n = std::max(1, std::min(64, steps));
        for (int b = 0; b < n; b++) want.push_back(b == 0 ? 1e-4 : (double)b / n);
    }
    A_long step = std::max<A_long>(1, in_data->time_step);
    A_long count = std::max<A_long>(0, in_data->current_time / step);
    if (count > 2000) {
        step = (A_long)std::ceil((double)in_data->current_time / 2000.0);
        count = in_data->current_time / step;
    }
    size_t w = 0;
    for (A_long k = 0; k <= count && w < want.size(); k++) {
        A_long t = in_data->current_time - (count - k) * step;
        double P = nowP;
        if (k < count) {
            ParamReader H{in_data, t, in_data->time_step, in_data->time_scale};
            P = clamp01(H.f(P_DESTRUCTION) / 100.0);
        }
        bool first = true;
        while (w < want.size() && want[w] <= P && want[w] <= nowP) {
            if (first && (times.empty() || times.back() != t)) {  // same frame twice: keep the lower level
                levels.push_back(want[w]);
                times.push_back(t);
            }
            first = false;
            w++;
        }
    }
}
static void DeletePreRenderData(void* p) { delete reinterpret_cast<PreRenderData*>(p); }

static PF_Err PreRender(PF_InData* in_data, PF_OutData* out_data, PF_PreRenderExtra* extra) {
    PF_Err err = PF_Err_NONE;
    ParamReader R{in_data, in_data->current_time, in_data->time_step, in_data->time_scale};
    double extend = R.f(P_EXTEND);
    int prop = R.popup(P_PROPAGATION);
    int freezeMode = R.popup(P_FREEZE_MODE);
    int freezeSteps = R.slider(P_FREEZE_STEPS);
    double nowP = clamp01(R.f(P_DESTRUCTION) / 100.0);
    if (R.err) return R.err;
    double dsx = dsOf(in_data->downsample_x), dsy = dsOf(in_data->downsample_y);

    PF_RenderRequest req = extra->input->output_request;
    req.rect.left = 0;
    req.rect.top = 0;
    req.rect.right = (A_long)std::ceil(in_data->width * dsx);
    req.rect.bottom = (A_long)std::ceil(in_data->height * dsy);
    req.preserve_rgb_of_zero_alpha = FALSE;
    req.channel_mask = PF_ChannelMask_ARGB;

    PF_CheckoutResult in_result;
    ERR(extra->cb->checkout_layer(in_data->effect_ref, P_INPUT, 0, &req, in_data->current_time, in_data->time_step,
                                  in_data->time_scale, &in_result));
    if (err) return err;

    std::unique_ptr<PreRenderData> prd(new PreRenderData);
    prd->inRect = in_result.result_rect;

    if (prop - 1 == PROP_LAYER) {
        PF_CheckoutResult t_result;
        PF_RenderRequest treq = req;
        if (!extra->cb->checkout_layer(in_data->effect_ref, P_TIMING_LAYER, 1, &treq, in_data->current_time,
                                       in_data->time_step, in_data->time_scale, &t_result)) {
            prd->hasTiming = true;
            prd->timingRect = t_result.result_rect;
        }
    }

    {
        std::vector<double> levels;
        std::vector<A_long> times;
        planFreeze(in_data, freezeMode, freezeSteps, nowP, levels, times);
        for (size_t i = 0; i < times.size(); i++) {
            PF_CheckoutResult f_result;
            PF_RenderRequest freq = req;
            if (extra->cb->checkout_layer(in_data->effect_ref, P_INPUT, kFreezeIdBase + (A_long)prd->freezeLevels.size(),
                                          &freq, times[i], in_data->time_step, in_data->time_scale, &f_result))
                break;  // keep ids contiguous
            prd->freezeLevels.push_back(levels[i]);
        }
    }

    A_long ex = (A_long)std::ceil(extend * dsx), ey = (A_long)std::ceil(extend * dsy);
    PF_LRect maxR;
    maxR.left = -ex;
    maxR.top = -ey;
    maxR.right = (A_long)std::ceil(in_data->width * dsx) + ex;
    maxR.bottom = (A_long)std::ceil(in_data->height * dsy) + ey;
    PF_LRect want = extra->input->output_request.rect;
    PF_LRect res;
    res.left = std::max(want.left, maxR.left);
    res.top = std::max(want.top, maxR.top);
    res.right = std::min(want.right, maxR.right);
    res.bottom = std::min(want.bottom, maxR.bottom);
    if (res.right < res.left) res.right = res.left;
    if (res.bottom < res.top) res.bottom = res.top;
    extra->output->result_rect = res;
    extra->output->max_result_rect = maxR;
    extra->output->solid = FALSE;
    prd->outRect = res;
    extra->output->pre_render_data = prd.release();
    extra->output->delete_pre_render_data_func = DeletePreRenderData;
    return err;
}

// ------------------------------------------------------------------ pixel conversion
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
            float a = std::min(1.0f, std::max(0.0f, s[3]));
            float r = std::min(a, std::max(0.0f, s[0])), g = std::min(a, std::max(0.0f, s[1])),
                  b = std::min(a, std::max(0.0f, s[2]));
            if (fmt == PF_PixelFormat_ARGB128) {
                PF_PixelFloat* p = (PF_PixelFloat*)row + x;
                p->alpha = s[3]; p->red = s[0]; p->green = s[1]; p->blue = s[2];
            } else if (fmt == PF_PixelFormat_ARGB64) {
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

// ------------------------------------------------------------------ masks
static void flattenBezier(V2 p0, V2 c1, V2 c2, V2 p1, Poly& out) {
    double l = len(c1 - p0) + len(c2 - c1) + len(p1 - c2);
    int n = std::max(1, std::min(200, (int)(l / 3.0)));
    for (int i = 1; i <= n; i++) {
        double t = (double)i / n, u = 1 - t;
        out.push_back(p0 * (u * u * u) + c1 * (3 * u * u * t) + c2 * (3 * u * t * t) + p1 * (t * t * t));
    }
}

static bool buildMask(PF_InData* in_data, PF_OutData* out_data, int maskSrc, PF_PathID selected, bool invert,
                      double feather, const Grid& src, double dsx, double dsy, std::vector<float>& mask) {
    AEFX_SuiteScoper<PF_PathQuerySuite1> pq(in_data, kPFPathQuerySuite, kPFPathQuerySuiteVersion1, nullptr);
    AEFX_SuiteScoper<PF_PathDataSuite1> pd(in_data, kPFPathDataSuite, kPFPathDataSuiteVersion1, nullptr);
    std::vector<PF_PathID> ids;
    if (maskSrc == MASKSRC_SELECTED) {
        if (selected != PF_PathID_NONE) ids.push_back(selected);
    } else {
        A_long n = 0;
        pq->PF_NumPaths(in_data->effect_ref, &n);
        for (A_long i = 0; i < n; i++) {
            PF_PathID id = PF_PathID_NONE;
            if (!pq->PF_PathInfo(in_data->effect_ref, i, &id) && id != PF_PathID_NONE) ids.push_back(id);
        }
    }
    if (ids.empty()) return false;
    size_t N = (size_t)src.w * src.h;
    mask.assign(N, 0.0f);
    std::vector<float> cov(N);
    bool first = true, any = false;
    for (PF_PathID id : ids) {
        PF_PathOutlinePtr outline = nullptr;
        if (pq->PF_CheckoutPath(in_data->effect_ref, id, in_data->current_time, in_data->time_step,
                                in_data->time_scale, &outline) || !outline)
            continue;
        PF_Boolean open = FALSE, inverted = FALSE;
        PF_MaskMode mode = PF_MaskMode_ADD;
        A_long segs = 0;
        pd->PF_PathIsOpen(in_data->effect_ref, outline, &open);
        pd->PF_PathNumSegments(in_data->effect_ref, outline, &segs);
        pd->PF_PathIsInverted(in_data->effect_ref, id, &inverted);
        pd->PF_PathGetMaskMode(in_data->effect_ref, id, &mode);
        Poly poly;
        if (!open && segs > 0) {
            PF_PathVertex v0, v1;
            pd->PF_PathVertexInfo(in_data->effect_ref, outline, 0, &v0);
            poly.push_back(V2(v0.x, v0.y));
            for (A_long s = 0; s < segs; s++) {
                pd->PF_PathVertexInfo(in_data->effect_ref, outline, s + 1, &v1);
                V2 p0(v0.x, v0.y), p1(v1.x, v1.y);
                flattenBezier(p0, V2(v0.x + v0.tan_out_x, v0.y + v0.tan_out_y), V2(v1.x + v1.tan_in_x, v1.y + v1.tan_in_y),
                              p1, poly);
                v0 = v1;
            }
        }
        pq->PF_CheckinPath(in_data->effect_ref, id, FALSE, outline);
        if (poly.size() < 3) continue;
        // path vertices are in full-resolution layer coordinates
        rasterizeCoverage({poly}, src.w, src.h, dsx, dsy, src.ox, src.oy, cov.data());
        if (inverted)
            for (auto& c : cov) c = 1 - c;
        if (first) {
            if (mode == PF_MaskMode_SUBTRACT || mode == PF_MaskMode_INTERSECT) std::fill(mask.begin(), mask.end(), 1.0f);
            first = false;
        }
        for (size_t i = 0; i < N; i++) {
            float m = mask[i], c = cov[i];
            switch (mode) {
                case PF_MaskMode_SUBTRACT: m = m * (1 - c); break;
                case PF_MaskMode_INTERSECT: m = m * c; break;
                case PF_MaskMode_LIGHTEN: m = std::max(m, c); break;
                case PF_MaskMode_DARKEN: m = std::min(m, c); break;
                case PF_MaskMode_DIFFERENCE: m = std::fabs(m - c); break;
                case PF_MaskMode_ACCUM: m = std::min(1.0f, m + c); break;
                default: m = m + c - m * c; break;  // ADD and NONE
            }
            mask[i] = m;
        }
        any = true;
    }
    if (!any) return false;
    if (feather > 0) boxBlur(mask.data(), src.w, src.h, feather * 0.5 * dsx);
    if (invert)
        for (auto& m : mask) m = 1 - m;
    return true;
}

// ------------------------------------------------------------------ comp camera / lights
// Row-vector 4x4 helpers (AE convention: p' = p * M)
static V3 xformPoint(const A_Matrix4& M, V3 p) {
    double x = p.x * M.mat[0][0] + p.y * M.mat[1][0] + p.z * M.mat[2][0] + M.mat[3][0];
    double y = p.x * M.mat[0][1] + p.y * M.mat[1][1] + p.z * M.mat[2][1] + M.mat[3][1];
    double z = p.x * M.mat[0][2] + p.y * M.mat[1][2] + p.z * M.mat[2][2] + M.mat[3][2];
    return V3(x, y, z);
}
static bool invert4(const A_Matrix4& a, A_Matrix4& out) {
    double m[16], inv[16];
    for (int i = 0; i < 16; i++) m[i] = a.mat[i / 4][i % 4];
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
    if (std::fabs(det) < 1e-300) return false;
    det = 1.0 / det;
    for (int i = 0; i < 16; i++) out.mat[i / 4][i % 4] = inv[i] * det;
    return true;
}

// Build the 3x4 projection for "Comp Camera" mode. Returns false on failure.
static bool compCamera(PF_InData* in_data, PF_OutData* out_data, double dsx, double dsy, double ox, double oy, P34& P,
                       A_Matrix4& L, A_Time& compTime) {
    try {
        AEFX_SuiteScoper<AEGP_PFInterfaceSuite1> pfi(in_data, kAEGPPFInterfaceSuite, kAEGPPFInterfaceSuiteVersion1, nullptr);
        AEFX_SuiteScoper<AEGP_LayerSuite8> ls(in_data, kAEGPLayerSuite, kAEGPLayerSuiteVersion8, nullptr);
        AEGP_LayerH layerH = nullptr;
        if (pfi->AEGP_GetEffectLayer(in_data->effect_ref, &layerH) || !layerH) return false;
        if (pfi->AEGP_ConvertEffectToCompTime(in_data->effect_ref, in_data->current_time, in_data->time_scale, &compTime))
            return false;
        A_Matrix4 cam;
        A_FpLong dist = 0;
        A_short pw = 0, ph = 0;
        if (pfi->AEGP_GetEffectCameraMatrix(in_data->effect_ref, &compTime, &cam, &dist, &pw, &ph)) return false;
        if (ls->AEGP_GetLayerToWorldXform(layerH, &compTime, &L)) return false;
        A_Matrix4 camInv;
        if (!invert4(cam, camInv)) return false;
        // layer -> camera space (row vectors): Xc = [x y z 1] * L * camInv
        double LC[4][4];
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++) {
                double s = 0;
                for (int k = 0; k < 4; k++) s += L.mat[i][k] * camInv.mat[k][j];
                LC[i][j] = s;
            }
        // column form 3x4 for camera coords: row r of A = column r of LC
        double A[3][4];
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 4; c++) A[r][c] = LC[c][r];
        // comp screen (homogeneous): [dist*xc + pw/2*zc, dist*yc + ph/2*zc, zc]
        double K[3][3] = {{dist, 0, pw * 0.5}, {0, dist, ph * 0.5}, {0, 0, 1}};
        // comp xy -> layer xy: inverse of the layer's 2D affine (z = 0 plane)
        M3 A2;
        A2.m[0][0] = L.mat[0][0]; A2.m[0][1] = L.mat[1][0]; A2.m[0][2] = L.mat[3][0];
        A2.m[1][0] = L.mat[0][1]; A2.m[1][1] = L.mat[1][1]; A2.m[1][2] = L.mat[3][1];
        A2.m[2][0] = 0; A2.m[2][1] = 0; A2.m[2][2] = 1;
        M3 A2inv;
        if (!A2.invert(A2inv)) return false;
        M3 Mout;
        Mout.m[0][0] = dsx; Mout.m[0][1] = 0; Mout.m[0][2] = -ox;
        Mout.m[1][0] = 0; Mout.m[1][1] = dsy; Mout.m[1][2] = -oy;
        Mout.m[2][0] = 0; Mout.m[2][1] = 0; Mout.m[2][2] = 1;
        M3 Kc;
        std::memcpy(Kc.m, K, sizeof K);
        M3 chain = Mout * A2inv * Kc;
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 4; c++) {
                double s = 0;
                for (int k = 0; k < 3; k++) s += chain.m[r][k] * A[k][c];
                P.m[r][c] = s;
            }
        return true;
    } catch (...) {
        return false;
    }
}

static void compLights(PF_InData* in_data, PF_OutData* out_data, const A_Matrix4& L, bool haveL, const A_Time& compTime,
                       std::vector<Light>& lights) {
    try {
        AEFX_SuiteScoper<AEGP_PFInterfaceSuite1> pfi(in_data, kAEGPPFInterfaceSuite, kAEGPPFInterfaceSuiteVersion1, nullptr);
        AEFX_SuiteScoper<AEGP_LayerSuite8> ls(in_data, kAEGPLayerSuite, kAEGPLayerSuiteVersion8, nullptr);
        AEFX_SuiteScoper<AEGP_LightSuite2> lts(in_data, kAEGPLightSuite, kAEGPLightSuiteVersion2, nullptr);
        AEFX_SuiteScoper<AEGP_StreamSuite5> ss(in_data, kAEGPStreamSuite, kAEGPStreamSuiteVersion5, nullptr);
        AEGP_LayerH layerH = nullptr;
        AEGP_CompH compH = nullptr;
        if (pfi->AEGP_GetEffectLayer(in_data->effect_ref, &layerH) || !layerH) return;
        if (ls->AEGP_GetLayerParentComp(layerH, &compH) || !compH) return;
        A_Matrix4 Linv;
        bool haveInv = haveL && invert4(L, Linv);
        A_long n = 0;
        ls->AEGP_GetCompNumLayers(compH, &n);
        for (A_long i = 0; i < n && lights.size() < 16; i++) {
            AEGP_LayerH lh = nullptr;
            if (ls->AEGP_GetCompLayerByIndex(compH, i, &lh) || !lh) continue;
            AEGP_ObjectType ot;
            if (ls->AEGP_GetLayerObjectType(lh, &ot) || ot != AEGP_ObjectType_LIGHT) continue;
            A_Boolean on = FALSE;
            ls->AEGP_IsLayerVideoReallyOn(lh, &on);
            if (!on) continue;
            A_Boolean active = TRUE;
            ls->AEGP_IsVideoActive(lh, AEGP_LTimeMode_CompTime, &compTime, &active);
            if (!active) continue;
            AEGP_LightType lt = AEGP_LightType_POINT;
            lts->AEGP_GetLightType(lh, &lt);
            AEGP_StreamVal2 v;
            AEGP_StreamType st;
            double inten = 1.0, cr = 1, cg = 1, cb = 1;
            if (!ss->AEGP_GetLayerStreamValue(lh, AEGP_LayerStream_INTENSITY, AEGP_LTimeMode_CompTime, &compTime, FALSE, &v, &st))
                inten = v.one_d / 100.0;
            if (!ss->AEGP_GetLayerStreamValue(lh, AEGP_LayerStream_COLOR, AEGP_LTimeMode_CompTime, &compTime, FALSE, &v, &st)) {
                cr = v.color.redF;
                cg = v.color.greenF;
                cb = v.color.blueF;
            }
            Light l;
            l.r = cr * inten;
            l.g = cg * inten;
            l.b = cb * inten;
            A_Matrix4 M;
            if (ls->AEGP_GetLayerToWorldXform(lh, &compTime, &M)) continue;
            V3 pos(M.mat[3][0], M.mat[3][1], M.mat[3][2]);
            V3 zax(M.mat[2][0], M.mat[2][1], M.mat[2][2]);
            if (lt == AEGP_LightType_AMBIENT || (int)lt == (int)AEGP_LightType_AMBIENT + 1) {  // ambient or environment
                l.type = 0;
            } else if (lt == AEGP_LightType_PARALLEL) {
                l.type = 1;
                V3 d = zax * -1.0;  // toward the light
                if (haveInv) {
                    V3 o = xformPoint(Linv, V3(0, 0, 0));
                    d = xformPoint(Linv, d) - o;
                }
                l.dir = normalize(d);
            } else {
                l.type = 2;
                l.pos = haveInv ? xformPoint(Linv, pos) : pos;
            }
            lights.push_back(l);
        }
    } catch (...) {
    }
}

// ------------------------------------------------------------------ smart render
static PF_Err SmartRender(PF_InData* in_data, PF_OutData* out_data, PF_SmartRenderExtra* extra) {
    PF_Err err = PF_Err_NONE;
    PreRenderData* prd = reinterpret_cast<PreRenderData*>(extra->input->pre_render_data);
    if (!prd) return PF_Err_BAD_CALLBACK_PARAM;

    PF_EffectWorld *inW = nullptr, *outW = nullptr, *timW = nullptr;
    ERR(extra->cb->checkout_layer_pixels(in_data->effect_ref, 0, &inW));
    ERR(extra->cb->checkout_output(in_data->effect_ref, &outW));
    if (err || !outW) return err;

    PF_PixelFormat fmt = PF_PixelFormat_ARGB32;
    {
        AEFX_SuiteScoper<PF_WorldSuite2> ws(in_data, kPFWorldSuite, kPFWorldSuiteVersion2, out_data);
        ws->PF_GetPixelFormat(outW, &fmt);
    }

    ParamReader R{in_data, in_data->current_time, in_data->time_step, in_data->time_scale};
    Settings s;
    double feather = 0, focal = 1800, shutter = 180, extend = 0;
    int maskSrc = MASKSRC_OFF, camMode = CAM_BUILTIN, mbMode = MB_OFF, mbSamples = 8;
    bool invertMask = false;
    readSettings(in_data, R, s, feather, maskSrc, invertMask, camMode, focal, mbMode, shutter, mbSamples, extend);
    PF_PathID selPath = (maskSrc == MASKSRC_SELECTED) ? R.path(P_MASK) : PF_PathID_NONE;
    if (R.err) return R.err;

    double dsx = dsOf(in_data->downsample_x), dsy = dsOf(in_data->downsample_y);

    // ---- source
    std::vector<float> srcBuf;
    FrameInput in;
    in.W = in_data->width;
    in.H = in_data->height;
    in.dsx = dsx;
    in.dsy = dsy;
    if (inW && inW->width > 0 && inW->height > 0) {
        toFloat(inW, fmt, srcBuf);
        in.src.w = inW->width;
        in.src.h = inW->height;
    } else {
        srcBuf.assign(4, 0.0f);
        in.src.w = in.src.h = 1;
    }
    in.src.data = srcBuf.data();
    in.src.stride = (long)in.src.w * 4;
    // smart checkouts carry the buffer origin in layer coordinates
    in.src.ox = inW ? inW->origin_x : prd->inRect.left;
    in.src.oy = inW ? inW->origin_y : prd->inRect.top;

    // ---- frozen-piece frames
    std::vector<std::vector<float>> freezeBufs;
    freezeBufs.reserve(prd->freezeLevels.size());
    for (size_t i = 0; i < prd->freezeLevels.size(); i++) {
        PF_EffectWorld* fw = nullptr;
        if (extra->cb->checkout_layer_pixels(in_data->effect_ref, kFreezeIdBase + (A_long)i, &fw) || !fw ||
            fw->width <= 0 || fw->height <= 0)
            break;
        freezeBufs.emplace_back();
        toFloat(fw, fmt, freezeBufs.back());
        Grid g;
        g.data = freezeBufs.back().data();
        g.w = fw->width;
        g.h = fw->height;
        g.stride = (long)g.w * 4;
        g.ox = fw->origin_x;
        g.oy = fw->origin_y;
        in.freeze.push_back(g);
        in.freezeLevel.push_back(prd->freezeLevels[i]);
    }

    // ---- mask
    std::vector<float> mask;
    if (maskSrc != MASKSRC_OFF) {
        bool ok = false;
        try {
            ok = buildMask(in_data, out_data, maskSrc, selPath, invertMask, feather, in.src, dsx, dsy, mask);
        } catch (...) {
            ok = false;
        }
        if (ok) in.mask = mask.data();
    } else if (invertMask) {
        mask.assign((size_t)in.src.w * in.src.h, 0.0f);  // inverted whole layer = nothing breaks
        in.mask = mask.data();
    }

    // ---- timing layer
    std::vector<float> timing;
    if (s.propagation == PROP_LAYER && prd->hasTiming) {
        if (!extra->cb->checkout_layer_pixels(in_data->effect_ref, 1, &timW) && timW && timW->width > 0) {
            std::vector<float> t;
            toFloat(timW, fmt, t);
            timing.resize((size_t)timW->width * timW->height);
            for (size_t i = 0; i < timing.size(); i++) {
                float a = t[i * 4 + 3];
                float l = 0.2126f * t[i * 4] + 0.7152f * t[i * 4 + 1] + 0.0722f * t[i * 4 + 2];
                timing[i] = a > 1e-6f ? std::min(1.0f, l / a) * a : 0.0f;  // un-premultiply, black where empty
            }
            in.timing = timing.data();
            in.tw = timW->width;
            in.th = timW->height;
        }
    }

    // ---- destruction history
    in.now = (double)in_data->current_time / in_data->time_scale;
    if (s.timeMode == TIME_REAL && in_data->current_time > 0) {
        A_long step = std::max<A_long>(1, in_data->time_step);
        A_long count = in_data->current_time / step;
        if (count > 2000) {
            step = (A_long)std::ceil((double)in_data->current_time / 2000.0);
            count = in_data->current_time / step;
        }
        in.histT0 = (double)(in_data->current_time - count * step) / in_data->time_scale;
        in.histDt = (double)step / in_data->time_scale;
        in.hist.reserve(count + 1);
        for (A_long k = 0; k <= count; k++) {
            A_long t = in_data->current_time - (count - k) * step;
            ParamReader H{in_data, t, in_data->time_step, in_data->time_scale};
            in.hist.push_back(clamp01(H.f(P_DESTRUCTION) / 100.0));
        }
        in.hist.back() = s.destruction;
    }
    {
        A_long half = std::max<A_long>(1, in_data->time_step / 2);
        ParamReader A{in_data, in_data->current_time - half, in_data->time_step, in_data->time_scale};
        ParamReader B{in_data, in_data->current_time + half, in_data->time_step, in_data->time_scale};
        double pa = A.f(P_DESTRUCTION) / 100.0, pb = B.f(P_DESTRUCTION) / 100.0;
        in.dPdt = (pb - pa) / ((double)(2 * half) / in_data->time_scale);
    }

    // ---- camera
    double ox = prd->outRect.left, oy = prd->outRect.top;
    A_Matrix4 L;
    A_Time compTime = {in_data->current_time, in_data->time_scale};
    bool haveL = false;
    if (camMode == CAM_COMP && compCamera(in_data, out_data, dsx, dsy, ox, oy, in.cam, L, compTime)) {
        in.camIdentityOnPlane = false;
        haveL = true;
    } else if (camMode == CAM_ORTHO) {
        in.cam = P34::orthographic(dsx, dsy, ox, oy);
    } else {
        in.cam = P34::builtinPerspective(in.W, in.H, focal, dsx, dsy, ox, oy);
    }
    if (s.compLights) {
        if (!haveL) {
            try {
                AEFX_SuiteScoper<AEGP_PFInterfaceSuite1> pfi(in_data, kAEGPPFInterfaceSuite, kAEGPPFInterfaceSuiteVersion1, nullptr);
                AEFX_SuiteScoper<AEGP_LayerSuite8> ls(in_data, kAEGPLayerSuite, kAEGPLayerSuiteVersion8, nullptr);
                AEGP_LayerH layerH = nullptr;
                if (!pfi->AEGP_GetEffectLayer(in_data->effect_ref, &layerH) && layerH &&
                    !pfi->AEGP_ConvertEffectToCompTime(in_data->effect_ref, in_data->current_time, in_data->time_scale, &compTime) &&
                    !ls->AEGP_GetLayerToWorldXform(layerH, &compTime, &L))
                    haveL = true;
            } catch (...) {
            }
        }
        compLights(in_data, out_data, L, haveL, compTime, in.lights);
    }

    // ---- motion blur
    if (mbMode == MB_ON) {
        in.motionBlur = true;
        in.shutterAngle = shutter / 360.0;
        in.shutterPhase = -in.shutterAngle * 0.5;
    } else if (mbMode == MB_COMP && in_data->shutter_angle > 0) {
        in.motionBlur = true;
        in.shutterAngle = FIX_2_FLOAT(in_data->shutter_angle);
        in.shutterPhase = FIX_2_FLOAT(in_data->shutter_phase);
    }
    in.mbSamples = mbSamples;
    in.frameDur = (double)std::max<A_long>(1, in_data->time_step) / in_data->time_scale;

    // ---- render
    std::vector<float> dstBuf((size_t)outW->width * outW->height * 4, 0.0f);
    Grid dst;
    dst.data = dstBuf.data();
    dst.w = outW->width;
    dst.h = outW->height;
    dst.stride = (long)outW->width * 4;
    dst.ox = prd->outRect.left;
    dst.oy = prd->outRect.top;

    if (PF_ABORT(in_data)) return PF_Interrupt_CANCEL;
    try {
        Engine eng;
        eng.buildShards(s, in);
        if (PF_ABORT(in_data)) return PF_Interrupt_CANCEL;
        eng.render(s, in, dst);
    } catch (...) {
        return PF_Err_OUT_OF_MEMORY;
    }
    fromFloat(dstBuf, outW, fmt);
    return err;
}

// ------------------------------------------------------------------ entry
extern "C" DllExport PF_Err PluginDataEntryFunction2(PF_PluginDataPtr inPtr, PF_PluginDataCB2 inPluginDataCallBackPtr,
                                                     SPBasicSuite* inSPBasicSuitePtr, const char* inHostName,
                                                     const char* inHostVersion) {
    PF_Err result = PF_Err_INVALID_CALLBACK;
    result = PF_REGISTER_EFFECT_EXT2(inPtr, inPluginDataCallBackPtr, FRACTURE_NAME, FRACTURE_MATCH_NAME,
                                     FRACTURE_CATEGORY, AE_RESERVED_INFO, "EffectMain", FRACTURE_URL);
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
            case PF_Cmd_QUERY_DYNAMIC_FLAGS: err = QueryDynamicFlags(in_data, out_data, params, extra); break;
            case PF_Cmd_SMART_PRE_RENDER: err = PreRender(in_data, out_data, (PF_PreRenderExtra*)extra); break;
            case PF_Cmd_SMART_RENDER: err = SmartRender(in_data, out_data, (PF_SmartRenderExtra*)extra); break;
            default: break;
        }
    } catch (...) {
        err = PF_Err_INTERNAL_STRUCT_DAMAGED;
    }
    return err;
}
