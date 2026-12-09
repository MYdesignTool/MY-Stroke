#include "AEConfig.h"
#include "AE_EffectCB.h"
#include "AE_EffectCBSuites.h"
#include "AE_EffectGPUSuites.h"

#include "StrokeCuda.h"
#include "StrokeCudaPtx.h"
#include "StrokeCudaTypes.h"
#include "StrokeSuites.h"

#include <Windows.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>

namespace stroke::gpu {
namespace {

// NVIDIA Driver API types used by the Windows x64 ABI.
using CudaContext = void*;
using CudaModule = void*;
using CudaFunction = void*;
using CudaStream = void*;
using CudaResult = int;
constexpr CudaResult kSuccess = 0;

class Driver {
public:
    Driver() : library_(LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
    {
        if (library_) {
            Load(init, "cuInit");
            Load(push, "cuCtxPushCurrent_v2");
            Load(pop, "cuCtxPopCurrent_v2");
            Load(loadModule, "cuModuleLoadData");
            Load(unloadModule, "cuModuleUnload");
            Load(function, "cuModuleGetFunction");
            Load(launch, "cuLaunchKernel");
            Load(synchronize, "cuStreamSynchronize");
        }
    }

    ~Driver() { if (library_) { FreeLibrary(library_); } }
    Driver(const Driver&) = delete;
    Driver& operator=(const Driver&) = delete;

    bool Available() const
    {
        return init && push && pop && loadModule && unloadModule && function && launch && synchronize;
    }

    CudaResult (WINAPI* init)(unsigned) = nullptr;
    CudaResult (WINAPI* push)(CudaContext) = nullptr;
    CudaResult (WINAPI* pop)(CudaContext*) = nullptr;
    CudaResult (WINAPI* loadModule)(CudaModule*, const void*) = nullptr;
    CudaResult (WINAPI* unloadModule)(CudaModule) = nullptr;
    CudaResult (WINAPI* function)(CudaFunction*, CudaModule, const char*) = nullptr;
    CudaResult (WINAPI* launch)(CudaFunction, unsigned, unsigned, unsigned, unsigned, unsigned,
                               unsigned, unsigned, CudaStream, void**, void**) = nullptr;
    CudaResult (WINAPI* synchronize)(CudaStream) = nullptr;

private:
    template<class Function>
    void Load(Function& target, const char* name)
    {
        target = reinterpret_cast<Function>(GetProcAddress(library_, name));
    }

    HMODULE library_;
};

class ContextScope {
public:
    ContextScope(const Driver& driver, CudaContext context)
        : driver_(driver), active_(context && driver_.push(context) == kSuccess) {}
    ~ContextScope()
    {
        if (active_) {
            CudaContext previous = nullptr;
            driver_.pop(&previous);
        }
    }
    ContextScope(const ContextScope&) = delete;
    ContextScope& operator=(const ContextScope&) = delete;
    explicit operator bool() const { return active_; }

private:
    const Driver& driver_;
    bool active_;
};

struct Device {
    ~Device()
    {
        if (module) {
            const ContextScope current(driver, context);
            if (current) {
                driver.unloadModule(module);
            }
        }
    }

    Driver driver;
    CudaContext context = nullptr;
    CudaModule module = nullptr;
    CudaFunction findRows = nullptr;
    CudaFunction findColumns = nullptr;
    CudaFunction compose = nullptr;
};

class Scratch {
public:
    Scratch(const PF_GPUDeviceSuite1& device, PF_ProgPtr effect, A_u_long index)
        : device_(device), effect_(effect), index_(index) {}
    ~Scratch() { if (memory_) { device_.FreeDeviceMemory(effect_, index_, memory_); } }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;

    PF_Err Allocate(std::size_t bytes)
    {
        const PF_Err err = device_.AllocateDeviceMemory(effect_, index_, bytes, &memory_);
        return !err && !memory_ ? PF_Err_OUT_OF_MEMORY : err;
    }

    std::uint64_t Address() const { return reinterpret_cast<std::uintptr_t>(memory_); }

private:
    const PF_GPUDeviceSuite1& device_;
    PF_ProgPtr effect_;
    A_u_long index_;
    void* memory_ = nullptr;
};

bool HasArea(const cuda::Rect& rect)
{
    return rect.left < rect.right && rect.top < rect.bottom;
}

std::int32_t Shift(std::int32_t value, std::int32_t offset)
{
    return static_cast<std::int32_t>(std::clamp<std::int64_t>(
        static_cast<std::int64_t>(value) + offset, std::numeric_limits<std::int32_t>::min(),
        std::numeric_limits<std::int32_t>::max()));
}

cuda::Rect Bounds(const cuda::Image& world)
{
    return {world.originX, world.originY, Shift(world.originX, world.width), Shift(world.originY, world.height)};
}

cuda::Rect SeedBounds(const cuda::Rect& source, const cuda::Rect& output, int padX, int padY)
{
    return {std::max(source.left, Shift(output.left, -padX)), std::max(source.top, Shift(output.top, -padY)),
            std::min(source.right, Shift(output.right, padX)), std::min(source.bottom, Shift(output.bottom, padY))};
}

cuda::Settings DeviceSettings(const Settings& settings)
{
    const auto color = [](const Color& c) { return cuda::Color{c.red, c.green, c.blue}; };
    return {
        static_cast<int>(settings.fillMode), settings.squareCorners, settings.sharpenSourceAlpha,
        settings.width, settings.feather, settings.alphaThreshold, settings.opacity, settings.pixelSizeX,
        settings.pixelSizeY, color(settings.solidColor), color(settings.gradientStart), color(settings.gradientEnd),
        {settings.gradientStartPoint.x, settings.gradientStartPoint.y},
        {settings.gradientEndPoint.x, settings.gradientEndPoint.y},
        settings.gradientStartOpacity, settings.gradientEndOpacity,
        settings.gradientPixelSizeX, settings.gradientPixelSizeY,
    };
}

PF_Err ReadWorld(PF_InData* in, const PF_WorldSuite2& worlds, const PF_GPUDeviceSuite1& devices,
                 PF_EffectWorld* image, cuda::Image& output)
{
    if (!image || image->width <= 0 || image->height <= 0) {
        return PF_Err_NONE;
    }
    PF_PixelFormat format = PF_PixelFormat_INVALID;
    PF_Err err = worlds.PF_GetPixelFormat(image, &format);
    if (err) {
        return err;
    }
    if (format != PF_PixelFormat_GPU_BGRA128 || image->rowbytes < 16LL * image->width ||
        image->rowbytes % 16 != 0) {
        return PF_Err_BAD_CALLBACK_PARAM;
    }
    void* pixels = nullptr;
    err = devices.GetGPUWorldData(in->effect_ref, image, &pixels);
    if (err || !pixels) {
        return err ? err : PF_Err_BAD_CALLBACK_PARAM;
    }
    output = {reinterpret_cast<std::uintptr_t>(pixels), image->rowbytes, image->width, image->height,
              image->origin_x, image->origin_y};
    return PF_Err_NONE;
}

CudaResult Launch(const Device& device, CudaFunction kernel, CudaStream stream, cuda::Work& work,
                  int width, int height, unsigned blockWidth, unsigned blockHeight)
{
    void* args[] = {&work};
    const auto gridWidth = (static_cast<unsigned>(width) + blockWidth - 1) / blockWidth;
    const auto gridHeight = (static_cast<unsigned>(height) + blockHeight - 1) / blockHeight;
    return device.driver.launch(kernel, gridWidth, gridHeight, 1, blockWidth, blockHeight, 1, 0,
                                stream, args, nullptr);
}

PF_Err RenderBands(PF_InData* in, const PF_GPUDeviceSuite1& devices, A_u_long index,
                   const Device& device, CudaStream stream, cuda::Work& work, const Settings& settings)
{
    const auto source = Bounds(work.source);
    const auto output = Bounds(work.destination);
    const auto width = output.right - output.left;
    const auto height = output.bottom - output.top;
    const auto padX = Padding(settings, settings.pixelSizeX);
    const auto padY = Padding(settings, settings.pixelSizeY);
    const auto seeds = SeedBounds(source, output, padX, padY);
    work.padY = padY;

    Scratch scratch(devices, in->effect_ref, index);
    int bandWidth = width;
    if (work.source.data && (padX || padY) && HasArea(seeds)) {
        const auto rows = static_cast<std::size_t>(seeds.bottom - seeds.top);
        const auto bytesPerColumn = (rows * 3 + static_cast<std::size_t>(height)) * sizeof(std::int32_t);
        constexpr std::size_t maxScratchBytes = 32 * 1024 * 1024;
        const auto columns = std::max<std::size_t>(1, maxScratchBytes / bytesPerColumn);
        bandWidth = static_cast<int>(std::min(columns, static_cast<std::size_t>(width)));
        const PF_Err err = scratch.Allocate(bytesPerColumn * static_cast<std::size_t>(bandWidth));
        if (err) {
            return err;
        }
    }

    CudaResult result = kSuccess;
    for (int left = output.left; left < output.right && result == kSuccess;) {
        const int right = std::min(Shift(left, bandWidth), output.right);
        work.output = {left, output.top, right, output.bottom};
        work.seeds = SeedBounds(source, work.output, padX, padY);
        work.columnNearest = 0;
        const int columns = right - left;
        if (scratch.Address() && HasArea(work.seeds)) {
            const int rows = work.seeds.bottom - work.seeds.top;
            const auto rowBytes = static_cast<std::size_t>(rows) * columns * sizeof(std::int32_t);
            work.rowNearest = scratch.Address();
            work.envelopeRows = work.rowNearest + rowBytes;
            work.envelopeStarts = work.envelopeRows + rowBytes;
            work.columnNearest = work.envelopeStarts + rowBytes;
            result = Launch(device, device.findRows, stream, work, rows, 1, 64, 1);
            if (result == kSuccess) {
                result = Launch(device, device.findColumns, stream, work, columns, 1, 64, 1);
            }
        }
        if (result == kSuccess) {
            result = Launch(device, device.compose, stream, work, columns, height, 16, 16);
        }
        left = right;
    }

    // The borrowed stream may still hold work after a later launch fails.
    const CudaResult streamResult = device.driver.synchronize(stream);
    return result == kSuccess && streamResult == kSuccess ? PF_Err_NONE : PF_Err_INTERNAL_STRUCT_DAMAGED;
}

}  // namespace

PF_Err Setup(PF_InData* in, PF_OutData* out, PF_GPUDeviceSetupExtra& extra)
{
    extra.output->gpu_data = nullptr;
    out->out_flags2 &= ~PF_OutFlag2_SUPPORTS_GPU_RENDER_F32;
    if (extra.input->what_gpu != PF_GPU_Framework_CUDA) {
        return PF_Err_NONE;
    }
    ScopedSuite<PF_GPUDeviceSuite1> devices(in->pica_basicP, kPFGPUDeviceSuite, kPFGPUDeviceSuiteVersion1);
    PF_GPUDeviceInfo info{};
    if (!devices || devices->GetDeviceInfo(in->effect_ref, extra.input->device_index, &info) ||
        !info.compatibleB || !info.contextPV) {
        return PF_Err_NONE;
    }
    auto device = std::make_unique<Device>();
    if (!device->driver.Available() || device->driver.init(0) != kSuccess) {
        return PF_Err_NONE;
    }
    device->context = info.contextPV;
    const ContextScope context(device->driver, device->context);
    if (!context || device->driver.loadModule(&device->module, StrokeCudaPtx()) != kSuccess ||
        device->driver.function(&device->findRows, device->module, "StrokeFindRowSeeds") != kSuccess ||
        device->driver.function(&device->findColumns, device->module, "StrokeFindColumnSeeds") != kSuccess ||
        device->driver.function(&device->compose, device->module, "StrokeCompose") != kSuccess) {
        return PF_Err_NONE;
    }

    out->out_flags2 |= PF_OutFlag2_SUPPORTS_GPU_RENDER_F32;
    extra.output->gpu_data = device.release();
    return PF_Err_NONE;
}

PF_Err Setdown(PF_GPUDeviceSetdownExtra& extra)
{
    delete static_cast<const Device*>(extra.input->gpu_data);
    return PF_Err_NONE;
}

PF_Err Render(PF_InData* in, const PF_SmartRenderInput& request, PF_EffectWorld* source,
              PF_EffectWorld* texture, PF_EffectWorld& destination, const Settings& settings)
{
    if (destination.width <= 0 || destination.height <= 0) {
        return PF_Err_NONE;
    }
    const auto* device = static_cast<const Device*>(request.gpu_data);
    ScopedSuite<PF_GPUDeviceSuite1> devices(in->pica_basicP, kPFGPUDeviceSuite, kPFGPUDeviceSuiteVersion1);
    ScopedSuite<PF_WorldSuite2> worlds(in->pica_basicP, kPFWorldSuite, kPFWorldSuiteVersion2);
    PF_GPUDeviceInfo info{};
    if (!device || !devices || !worlds || request.what_gpu != PF_GPU_Framework_CUDA ||
        devices->GetDeviceInfo(in->effect_ref, request.device_index, &info) || info.contextPV != device->context) {
        return PF_Err_BAD_CALLBACK_PARAM;
    }
    const ContextScope context(device->driver, device->context);
    if (!context) {
        return PF_Err_INTERNAL_STRUCT_DAMAGED;
    }

    cuda::Work work{};
    PF_Err err = ReadWorld(in, *worlds, *devices, source, work.source);
    if (!err && texture) {
        err = ReadWorld(in, *worlds, *devices, texture, work.texture);
    }
    if (!err) {
        err = ReadWorld(in, *worlds, *devices, &destination, work.destination);
    }
    if (err) {
        return err;
    }
    work.settings = DeviceSettings(settings);
    work.textureMapping = settings.texture;
    return RenderBands(in, *devices, request.device_index, *device, info.command_queuePV, work, settings);
}

}  // namespace stroke::gpu
