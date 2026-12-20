#include "AEConfig.h"
#include "AE_EffectVers.h"
#include "AXLVersion.h"

#ifndef AE_OS_WIN
	#include <AE_General.r>
#endif

resource 'PiPL' (16000) {
	{
		Kind { AEEffect },
		Name { AXL_NAME },
		Category { AXL_CATEGORY },
#ifdef AE_OS_WIN
		CodeWin64X86 {"EffectMain"},
#elif defined(AE_OS_MAC)
		CodeMacIntel64 {"EffectMain"},
		CodeMacARM64 {"EffectMain"},
#endif
		AE_PiPL_Version { 2, 0 },
		AE_Effect_Spec_Version { PF_PLUG_IN_VERSION, PF_PLUG_IN_SUBVERS },
		AE_Effect_Version { AXL_VERSION_LONG },
		AE_Effect_Info_Flags { 0 },
		AE_Effect_Global_OutFlags { AXL_OUTFLAGS },
		AE_Effect_Global_OutFlags_2 { AXL_OUTFLAGS2 },
		AE_Effect_Match_Name { AXL_MATCH_NAME },
		AE_Reserved_Info { 0 },
		AE_Effect_Support_URL { AXL_URL }
	}
};
