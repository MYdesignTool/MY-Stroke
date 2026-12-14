#include "AEConfig.h"
#include "AE_EffectCB.h"
#include "AE_EffectCBSuites.h"
#include "AE_EffectGPUSuites.h"

#include "StrokeCuda.h"
#include "StrokeCudaPtx.h"
#include "StrokeCudaTypes.h"
#include "StrokeJoinSetup.h"
#include "StrokeSuites.h"

#include <Windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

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
            Load(download, "cuMemcpyDtoHAsync_v2");
            Load(upload, "cuMemcpyHtoDAsync_v2");
        }
    }

    ~Driver() { if (library_) { FreeLibrary(library_); } }
    Driver(const Driver&) = delete;
    Driver& operator=(const Driver&) = delete;

    bool Available() const
    {
        return init && push && pop && loadModule && unloadModule && function && launch && synchronize &&
               download && upload;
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
    CudaResult (WINAPI* download)(void*, cuda::DeviceAddress, std::size_t, CudaStream) = nullptr;
    CudaResult (WINAPI* upload)(cuda::DeviceAddress, const void*, std::size_t, CudaStream) = nullptr;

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
    CudaFunction extractAlpha = nullptr;
    CudaFunction analyzeRows = nullptr;
    CudaFunction analyzeRuns = nullptr;
    CudaFunction cullJoins = nullptr;
};

class Scratch {
public:
    enum class Location { Device, Host };

    Scratch(const PF_GPUDeviceSuite1& device, PF_ProgPtr effect, A_u_long index,
            Location location = Location::Device)
        : device_(device), effect_(effect), index_(index), location_(location) {}
    ~Scratch()
    {
        if (memory_) {
            if (location_ == Location::Host) {
                device_.FreeHostMemory(effect_, index_, memory_);
            } else {
                device_.FreeDeviceMemory(effect_, index_, memory_);
            }
        }
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;

    PF_Err Allocate(std::size_t bytes)
    {
        const PF_Err err = location_ == Location::Host
            ? device_.AllocateHostMemory(effect_, index_, bytes, &memory_)
            : device_.AllocateDeviceMemory(effect_, index_, bytes, &memory_);
        return !err && !memory_ ? PF_Err_OUT_OF_MEMORY : err;
    }

    std::uint64_t Address() const { return reinterpret_cast<std::uintptr_t>(memory_); }
    void* Data() const { return memory_; }

private:
    const PF_GPUDeviceSuite1& device_;
    PF_ProgPtr effect_;
    A_u_long index_;
    Location location_;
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
    const auto gradient = ProjectGradientAxis(settings);
    const auto& t = gradient.numerator;
    const auto& w = gradient.denominator;
    return {
        static_cast<int>(settings.fillMode), settings.cornerRoundness, settings.sharpenSourceAlpha,
        settings.width, settings.feather, settings.alphaThreshold, settings.opacity, settings.pixelSizeX,
        settings.pixelSizeY, color(settings.solidColor), color(settings.gradientStart), color(settings.gradientEnd),
        settings.gradientStartOpacity, settings.gradientEndOpacity,
        {t[0], t[1], t[2]}, {w[0], w[1], w[2]},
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

// The first and last opaque run suffice for many binary masks, including
// holes. An extra island adds opaque pixels inside the gap, invalidating the
// count. Any nonbinary sample also forces the original float-plane path.
bool PrepareRunJoins(const cuda::Work& work, const Settings& settings, const cuda::AlphaSpan* rows,
                     miter::PreparedJoins& joins)
{
    const auto* gaps = reinterpret_cast<const cuda::AlphaGap*>(rows + work.source.height);
    for (int y = 0; y < work.source.height; ++y) {
        const auto& gap = gaps[y];
        const auto& row = rows[y];
        if (gap.firstEnd < 0 ||
            row.opaquePixels != row.right - row.left - std::max(0, gap.lastStart - gap.firstEnd)) {
            return false;
        }
    }
    const auto bounds = work.seeds;
    const auto output = Bounds(work.destination);
    joins = miter::PrepareJoins(bounds.left, bounds.top, bounds.right, bounds.bottom,
        output.left, output.top, output.right, output.bottom, settings,
        miter::RunAlphaReader<cuda::AlphaSpan, cuda::AlphaGap>{rows, gaps, work.source.originX, work.source.originY});
    return true;
}

PF_Err PrepareGpuJoins(PF_InData* in, const PF_GPUDeviceSuite1& devices, A_u_long index, const Device& device,
                      CudaStream stream, cuda::Work& work, const Settings& settings, Scratch& joinMemory,
                      Scratch& uploadBuffer)
{
    const auto source = Bounds(work.source);
    const auto output = Bounds(work.destination);
    const bool invisibleGradient = (settings.fillMode == FillMode::DistanceGradient ||
                                    settings.fillMode == FillMode::PointGradient) &&
                                   settings.gradientStartOpacity <= 0 && settings.gradientEndOpacity <= 0;
    // Leave seeds empty on a no-op. The compositor still copies hidden RGB
    // and applies sharpening when only the gradient has zero opacity.
    if (!work.source.data || !HasArea(source) || !HasArea(output) ||
        settings.width <= 0 || settings.opacity <= 0 || invisibleGradient ||
        (settings.fillMode == FillMode::Texture && !work.texture.data)) {
        return PF_Err_NONE;
    }
    work.seeds = source;
    if (settings.opaqueRectangle) {
        work.rectangular = 1;
        return PF_Err_NONE;
    }
    // Round corners need no CPU trace. Reserve the extra stream sync for
    // substantial frames, where it can remove a large distance transform.
    const auto large = [](const cuda::Image& image) {
        return static_cast<std::int64_t>(image.width) * image.height >= 1024 * 1024;
    };
    const auto concave = UsesConcaveCorners(settings);
    const auto trace = UsesContourCorners(settings) || concave;
    if (!trace && !(large(work.source) && large(work.destination))) {
        return PF_Err_NONE;
    }

    const auto readAlpha = [&](Scratch& host, std::size_t bytes, const cuda::Image& image, CudaFunction kernel,
                               int width, unsigned blockWidth, unsigned blockHeight) -> PF_Err {
        if (const auto err = host.Allocate(bytes)) {
            return err;
        }
        Scratch deviceAlpha(devices, in->effect_ref, index);
        if (const auto err = deviceAlpha.Allocate(bytes)) {
            return err;
        }
        auto read = work;
        read.source = image;
        read.joinAlpha = deviceAlpha.Address();
        auto result = Launch(device, kernel, stream, read, width, image.height, blockWidth, blockHeight);
        if (result == kSuccess) {
            result = device.driver.download(host.Data(), read.joinAlpha, bytes, stream);
        }
        const auto sync = device.driver.synchronize(stream);
        return result == kSuccess && sync == kSuccess ? PF_Err_NONE : PF_Err_INTERNAL_STRUCT_DAMAGED;
    };

    // Shape layers can contain a hard rectangle inside a transparent canvas.
    // Verify the entire mask on-device before skipping contour and distance passes.
    miter::PreparedJoins joins;
    bool tracedRuns = false;
    if (CanUseOpaqueRectangle(settings, work.source.width, work.source.height)) {
        Scratch rows(devices, in->effect_ref, index, Scratch::Location::Host);
        const auto bytes = (sizeof(cuda::AlphaSpan) + (trace ? sizeof(cuda::AlphaGap) : 0)) * work.source.height;
        constexpr auto threads = cuda::alphaRowThreads;
        const auto kernel = trace ? device.analyzeRuns : device.analyzeRows;
        if (const auto err = readAlpha(rows, bytes, work.source, kernel, threads, threads, 1)) {
            return err;
        }
        cuda::Rect occupied{};
        const auto* spans = static_cast<const cuda::AlphaSpan*>(rows.Data());
        const auto rect = cuda::OpaqueBounds(spans, work.source.height, &occupied);
        work.seeds = {Shift(source.left, occupied.left), Shift(source.top, occupied.top),
                      Shift(source.left, occupied.right), Shift(source.top, occupied.bottom)};
        if (CanUseOpaqueRectangle(settings, rect.right - rect.left, rect.bottom - rect.top)) {
            work.rectangular = 1;
            return PF_Err_NONE;
        }
        if (trace && HasArea(work.seeds)) {
            tracedRuns = PrepareRunJoins(work, settings, spans, joins);
        }
    }

    const auto bounds = work.seeds;
    if (!trace || !HasArea(bounds)) {
        return PF_Err_NONE;
    }
    if (!tracedRuns) {
        // Crop only the temporary alpha view. Composition must still see the full
        // source, including any RGB under entirely transparent pixels.
        auto crop = work.source;
        crop.data += static_cast<cuda::DeviceAddress>(bounds.top - source.top) * crop.rowBytes +
                     static_cast<cuda::DeviceAddress>(bounds.left - source.left) * 4 * sizeof(float);
        crop.originX = bounds.left;
        crop.originY = bounds.top;
        crop.width = bounds.right - bounds.left;
        crop.height = bounds.bottom - bounds.top;
        Scratch hostAlpha(devices, in->effect_ref, index, Scratch::Location::Host);
        const auto alphaBytes = static_cast<std::size_t>(crop.width) * crop.height * sizeof(float);
        if (const auto err = readAlpha(hostAlpha, alphaBytes, crop, device.extractAlpha, crop.width, 16, 16)) {
            return err;
        }
        const auto* plane = static_cast<const float*>(hostAlpha.Data());
        joins = miter::PrepareJoins(bounds.left, bounds.top, bounds.right, bounds.bottom,
            output.left, output.top, output.right, output.bottom, settings,
            miter::PlaneAlphaReader{plane, bounds.left, bounds.top, crop.width});
    }
    work.traceCorners = joins.traceCorners;
    if (joins.patches.empty()) {
        return PF_Err_NONE;
    }
    if (joins.hasConcave && settings.fillMode == FillMode::SourceColor &&
        (joins.traceCorners || coverage::Unit(settings.cornerRoundness) == 1.0)) {
        work.concaveReach = ConcaveRadius(settings);
    }
    if (joins.patches.size() > static_cast<std::size_t>(std::numeric_limits<cuda::Index>::max())) {
        return PF_Err_OUT_OF_MEMORY;
    }

    const auto tile = cuda::joinTileSize;
    const auto tilesX = (output.right - output.left - 1) / tile + 1;
    const auto tilesY = (output.bottom - output.top - 1) / tile + 1;
    const auto tileCount = static_cast<std::size_t>(tilesX) * tilesY;
    const auto visitTiles = [&](const miter::JoinCoverage& patch, const auto& visit) {
        const auto left = (patch.left - output.left) / tile;
        const auto top = (patch.top - output.top) / tile;
        const auto right = (patch.right - 1 - output.left) / tile;
        const auto bottom = (patch.bottom - 1 - output.top) / tile;
        for (int y = top; y <= bottom; ++y) {
            for (int x = left; x <= right; ++x) {
                visit(static_cast<std::size_t>(y) * tilesX + x);
            }
        }
    };

    std::vector<cuda::Index> offsets(tileCount + 1);
    for (const auto& patch : joins.patches) {
        visitTiles(patch, [&](std::size_t i) { ++offsets[i + 1]; });
    }
    for (std::size_t i = 1; i < offsets.size(); ++i) {
        if (offsets[i] > std::numeric_limits<cuda::Index>::max() - offsets[i - 1]) {
            return PF_Err_OUT_OF_MEMORY;
        }
        offsets[i] += offsets[i - 1];
    }
    std::vector<cuda::Index> indices(static_cast<std::size_t>(offsets.back()));
    auto cursors = offsets;
    for (std::size_t i = 0; i < joins.patches.size(); ++i) {
        visitTiles(joins.patches[i], [&](std::size_t bin) {
            indices[cursors[bin]++] = static_cast<cuda::Index>(i);
        });
    }

    const auto patchBytes = joins.patches.size() * sizeof(miter::JoinCoverage);
    const auto offsetBytes = offsets.size() * sizeof(cuda::Index);
    const auto indexBytes = indices.size() * sizeof(cuda::Index);
    const auto bytes = patchBytes + offsetBytes + indexBytes;
    if (const auto err = joinMemory.Allocate(bytes)) {
        return err;
    }
    if (const auto err = uploadBuffer.Allocate(bytes)) {
        return err;
    }
    auto* uploadData = static_cast<std::byte*>(uploadBuffer.Data());
    std::memcpy(uploadData, joins.patches.data(), patchBytes);
    std::memcpy(uploadData + patchBytes, offsets.data(), offsetBytes);
    std::memcpy(uploadData + patchBytes + offsetBytes, indices.data(), indexBytes);
    work.joinPatches = joinMemory.Address();
    work.joinTileOffsets = work.joinPatches + patchBytes;
    work.joinTileIndices = work.joinTileOffsets + offsetBytes;
    work.joinTilesX = tilesX;
    auto result = device.driver.upload(joinMemory.Address(), uploadData, bytes, stream);
    if (result == kSuccess && indices.size() > tileCount * 4) {
        result = Launch(device, device.cullJoins, stream, work, tilesX * 32, tilesY, 128, 1);
    }
    // Keep the host buffer alive through RenderBands. Queue order makes
    // the uploaded and culled patch list visible without a CPU wait here.
    return result == kSuccess ? PF_Err_NONE : PF_Err_INTERNAL_STRUCT_DAMAGED;
}

PF_Err RenderBands(PF_InData* in, const PF_GPUDeviceSuite1& devices, A_u_long index,
                   const Device& device, CudaStream stream, cuda::Work& work, const Settings& settings)
{
    const auto source = work.seeds;
    const auto output = Bounds(work.destination);
    const auto width = output.right - output.left;
    const auto height = output.bottom - output.top;
    const auto padX = work.concaveReach > 0 ? SamplePadding(settings, settings.pixelSizeX)
                                           : Padding(settings, settings.pixelSizeX);
    const auto padY = work.concaveReach > 0 ? SamplePadding(settings, settings.pixelSizeY)
                                           : Padding(settings, settings.pixelSizeY);
    const auto seeds = SeedBounds(source, output, padX, padY);
    work.padY = padY;

    // Split long columns so a single thread need not sweep the entire frame.
    // The miter extent affects join patches, not the base distance field.
    // Source Color can still read an extended seed inside a concave patch.
    const auto scaleX = coverage::PixelSize(settings.pixelSizeX);
    const auto scaleY = coverage::PixelSize(settings.pixelSizeY);
    const auto radius = coverage::Positive(settings.width) + coverage::Positive(settings.feather);
    const auto guard = 2.0 * (scaleX + scaleY);
    const bool extendedColor = settings.fillMode == FillMode::SourceColor && UsesConcaveCorners(settings);
    // Even a row that is subsequently rejected by padY must take part
    // if it can defeat an in-range color seed. The sum of both axis
    // bounds is conservative for all three distance profiles.
    const auto search = std::ceil((radius + work.concaveReach + guard) / scaleY) + (extendedColor ? padY : 0);
    work.searchY = static_cast<int>(std::min<double>(std::numeric_limits<int>::max(), search));
    const auto seedHeight = static_cast<std::int64_t>(seeds.bottom) - seeds.top;
    const int slices = extendedColor && seedHeight * 2 < height
        ? 1 : std::min(65535, 1 + (height - 1) / std::max(128, work.searchY));
    Scratch scratch(devices, in->effect_ref, index);
    int bandWidth = width;
    if (!work.rectangular && work.source.data && (padX || padY) && HasArea(seeds)) {
        const auto rows = static_cast<std::size_t>(seeds.bottom - seeds.top);
        // Slice intervals are nonempty and disjoint. Their stack therefore
        // fits in the output height, even when the input includes a halo.
        const auto stackRows = slices > 1 ? static_cast<std::size_t>(height) : rows;
        const auto bytesPerColumn = (rows + stackRows + static_cast<std::size_t>(height)) * sizeof(std::int32_t);
        constexpr std::size_t maxScratchBytes = 32 * 1024 * 1024;
        // In an inner join the source-color lookup can use a seed beyond
        // the visible base stroke. Preserve the original seed band edges.
        const auto budget = extendedColor ? (3 * rows + height) * sizeof(cuda::Index) : bytesPerColumn;
        const auto columns = std::max<std::size_t>(1, maxScratchBytes / budget);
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
        if (!work.rectangular) {
            work.seeds = SeedBounds(source, work.output, padX, padY);
        }
        work.columnNearest = 0;
        const int columns = right - left;
        if (scratch.Address() && HasArea(work.seeds)) {
            const int rows = work.seeds.bottom - work.seeds.top;
            const auto rowBytes = static_cast<std::size_t>(rows) * columns * sizeof(std::int32_t);
            work.rowNearest = scratch.Address();
            work.envelopeRows = work.rowNearest + rowBytes;
            const auto stackRows = slices > 1 ? height : rows;
            work.columnNearest = work.envelopeRows + static_cast<std::size_t>(stackRows) * columns * sizeof(cuda::Index);
            work.envelopeStarts = work.columnNearest;
            constexpr auto threads = cuda::seedRowThreads;
            const bool indexed = work.seeds.right - work.seeds.left <= cuda::seedRowLimit;
            result = Launch(device, device.findRows, stream, work, indexed ? rows * threads : rows, 1, threads, 1);
            if (result == kSuccess) {
                result = Launch(device, device.findColumns, stream, work, columns, slices, 64, 1);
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
        device->driver.function(&device->compose, device->module, "StrokeCompose") != kSuccess ||
        device->driver.function(&device->cullJoins, device->module, "StrokeCullJoins") != kSuccess ||
        device->driver.function(&device->extractAlpha, device->module, "StrokeExtractAlpha") != kSuccess ||
        device->driver.function(&device->analyzeRows, device->module, "StrokeAnalyzeRows") != kSuccess ||
        device->driver.function(&device->analyzeRuns, device->module, "StrokeAnalyzeRuns") != kSuccess) {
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
    work.strokeOnly = settings.renderMode == RenderMode::StrokeOnly;
    work.textureMapping = settings.texture;
    Scratch joinMemory(*devices, in->effect_ref, request.device_index);
    Scratch uploadBuffer(*devices, in->effect_ref, request.device_index, Scratch::Location::Host);
    err = PrepareGpuJoins(in, *devices, request.device_index, *device, info.command_queuePV, work, settings,
                          joinMemory, uploadBuffer);
    if (!err) {
        err = RenderBands(in, *devices, request.device_index, *device, info.command_queuePV, work, settings);
    }
    if (err && work.joinPatches) {
        // Allocation or launch failure can bypass the normal final wait.
        device->driver.synchronize(info.command_queuePV);
    }
    return err;
}

}  // namespace stroke::gpu
