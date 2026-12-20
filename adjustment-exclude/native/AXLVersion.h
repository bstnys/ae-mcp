#ifndef AXL_VERSION_H
#define AXL_VERSION_H
/* Shared between the C++ plug-in, the Mac PiPL (.r) and tools/make_pipl.py.
   Keep these numeric literals: the PiPL generator parses them. */
#define AXL_NAME "Adjustment Exclude"
#define AXL_MATCH_NAME "BSTNYS Adjustment Exclude"
#define AXL_URL "https://github.com/bstnys/ae-mcp"
#define AXL_CATEGORY "Utility"

#define AXL_MAJOR 1
#define AXL_MINOR 2
#define AXL_BUG 1
#define AXL_STAGE 3   /* PF_Stage_RELEASE */
#define AXL_BUILD 1
/* PF_VERSION(1,2,1,3,1) = (1<<19)|(2<<15)|(1<<11)|(3<<9)|1 */
#define AXL_VERSION_LONG 593409

/* PF_OutFlag_DEEP_COLOR_AWARE */
#define AXL_OUTFLAGS 0x02000000
/* I_USE_3D_CAMERA | SUPPORTS_SMART_RENDER | FLOAT_COLOR_AWARE | SUPPORTS_THREADED_RENDERING */
#define AXL_OUTFLAGS2 0x08001402

#endif
