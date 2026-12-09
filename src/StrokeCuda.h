#pragma once

#include "AE_Effect.h"
#include "StrokeRender.h"

namespace stroke::gpu {

PF_Err Setup(PF_InData* in, PF_OutData* out, PF_GPUDeviceSetupExtra& extra);
PF_Err Setdown(PF_GPUDeviceSetdownExtra& extra);
PF_Err Render(PF_InData* in, const PF_SmartRenderInput& request, PF_EffectWorld* source,
              PF_EffectWorld* texture, PF_EffectWorld& destination, const Settings& settings);

}  // namespace stroke::gpu
