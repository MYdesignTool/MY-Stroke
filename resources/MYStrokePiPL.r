#include "AEConfig.h"
#include "StrokeConfig.h"

#if !defined(AE_OS_WIN) || !defined(AE_PROC_INTELx64)
#error MY Stroke requires Windows x64.
#endif

resource 'PiPL' (16000) {
    {
        Kind { AEEffect },
        Name { STROKE_DISPLAY_NAME },
        Category { STROKE_CATEGORY },
        CodeWin64X86 { STROKE_ENTRY_POINT_NAME },
        AE_PiPL_Version { 2, 0 },
        AE_Effect_Spec_Version { STROKE_PF_API_VERSION, STROKE_PF_API_SUBVERSION },
        AE_Effect_Version { STROKE_VERSION },
        AE_Effect_Info_Flags { 0 },
        AE_Effect_Global_OutFlags { STROKE_OUT_FLAGS },
        AE_Effect_Global_OutFlags_2 { STROKE_OUT_FLAGS2 },
        AE_Effect_Match_Name { STROKE_MATCH_NAME },
        AE_Reserved_Info { STROKE_RESERVED_INFO }
    }
};
