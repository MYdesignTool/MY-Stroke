#include "AEConfig.h"
#include "AE_Effect.h"

#include <Windows.h>
#include <cstdio>
#include <vector>

namespace {

// The real effect registers the controls. Index zero is the implicit input layer.
std::vector<PF_ParamDef> parameters(1);

bool Equal(const PF_LRect& a, const PF_LRect& b)
{
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

bool CheckBounds(PF_FilterProc effect, PF_InData& in, PF_LRect request, PF_LRect expected)
{
    PF_PreRenderCallbacks callbacks{};
    callbacks.checkout_layer = [](PF_ProgPtr, PF_ParamIndex, A_long, const PF_RenderRequest*,
                                  A_long, A_long, A_u_long, PF_CheckoutResult* result) -> PF_Err {
        // AE can supply the whole masked layer even for a partial output request.
        result->result_rect = result->max_result_rect = {20, 7, 475, 306};
        return PF_Err_NONE;
    };
    PF_PreRenderInput input{};
    input.output_request.rect = request;
    input.bitdepth = 8;
    PF_PreRenderOutput output{};
    PF_PreRenderExtra extra{&input, &output, &callbacks};
    const auto err = effect(PF_Cmd_SMART_PRE_RENDER, &in, nullptr, nullptr, nullptr, &extra);
    if (output.delete_pre_render_data_func) {
        output.delete_pre_render_data_func(output.pre_render_data);
    }
    if (err || !Equal(output.result_rect, expected) ||
        !Equal(output.max_result_rect, {-52, -65, 547, 378}) ||
        (output.flags & PF_RenderOutputFlag_RETURNS_EXTRA_PIXELS)) {
        const auto& r = output.result_rect;
        std::fprintf(stderr, "Unexpected SmartFX bounds [%ld,%ld,%ld,%ld] for request [%ld,%ld,%ld,%ld]\n",
                     r.left, r.top, r.right, r.bottom, request.left, request.top, request.right, request.bottom);
        return false;
    }
    return true;
}

}  // namespace

int wmain(int argc, wchar_t** argv)
{
    const auto module = argc == 2 ? LoadLibraryW(argv[1]) : nullptr;
    const auto effect = module ? reinterpret_cast<PF_FilterProc>(GetProcAddress(module, "EffectMain")) : nullptr;
    if (!effect) {
        std::fprintf(stderr, "Could not load MY Stroke.aex\n");
        return 1;
    }
    PF_InData in{};
    PF_OutData out{};
    in.pixel_aspect_ratio = in.downsample_x = in.downsample_y = {1, 1};
    in.inter.add_param = [](PF_ProgPtr, PF_ParamIndex, PF_ParamDefPtr def) -> PF_Err {
        parameters.push_back(*def);
        if (def->uu.id == 2) {  // Stroke Width
            parameters.back().u.fs_d.value = 68;
        }
        return PF_Err_NONE;
    };
    in.inter.checkout_param = [](PF_ProgPtr, PF_ParamIndex index, A_long, A_long, A_u_long,
                                 PF_ParamDef* value) -> PF_Err {
        *value = parameters.at(index);
        return PF_Err_NONE;
    };
    // AE 23.5 GPU Drop Shadow requested a top edge of -36. Returning -65 moved
    // the original layer down 29 pixels. A full request still needs that border.
    const bool ok = !effect(PF_Cmd_PARAMS_SETUP, &in, &out, nullptr, nullptr, nullptr) &&
        CheckBounds(effect, in, {-55, -36, 563, 352}, {-52, -36, 547, 352}) &&
        CheckBounds(effect, in, {-12, -10, 420, 240}, {-12, -10, 420, 240}) &&
        CheckBounds(effect, in, {-100, -100, 620, 400}, {-52, -65, 547, 378}) &&
        CheckBounds(effect, in, {600, 0, 640, 32}, {});
    FreeLibrary(module);
    return ok ? 0 : 1;
}
