#include <Windows.h>

#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>

namespace {

using NvrtcProgram = struct _nvrtcProgram*;
using NvrtcResult = int;

// The build tool uses the public NVRTC C ABI. The plug-in itself imports none of it.
template<class Function>
Function LoadFunction(HMODULE module, const char* name)
{
    const auto address = GetProcAddress(module, name);
    if (!address) {
        throw std::runtime_error(std::string("Missing NVRTC entry point: ") + name);
    }
    Function function;
    static_assert(sizeof(function) == sizeof(address));
    std::memcpy(&function, &address, sizeof(function));
    return function;
}

struct NvrtcModule {
    DLL_DIRECTORY_COOKIE directory = nullptr;
    HMODULE module = nullptr;

    explicit NvrtcModule(const std::filesystem::path& library)
    {
        const auto dllPath = std::filesystem::absolute(library);
        if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)) {
            throw std::runtime_error("Could not set the build tool's DLL search directories");
        }
        directory = AddDllDirectory(dllPath.parent_path().c_str());
        module = LoadLibraryExW(dllPath.c_str(), nullptr,
                               LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!module) {
            const DWORD error = GetLastError();
            if (directory) {
                RemoveDllDirectory(directory);
            }
            throw std::runtime_error("Could not load the NVRTC library (Windows error " +
                                     std::to_string(error) + ")");
        }
    }

    ~NvrtcModule()
    {
        FreeLibrary(module);
        if (directory) {
            RemoveDllDirectory(directory);
        }
    }

    NvrtcModule(const NvrtcModule&) = delete;
    NvrtcModule& operator=(const NvrtcModule&) = delete;
};

using DestroyProgram = NvrtcResult (*)(NvrtcProgram*);

struct Program {
    DestroyProgram destroy;
    NvrtcProgram handle = nullptr;

    ~Program() { if (handle) { destroy(&handle); } }
};

std::string ReadFile(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw std::runtime_error("Could not read CUDA input: " + path.string());
    }
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

void Compile(const wchar_t* dll, const wchar_t* source, const wchar_t* types, const wchar_t* coverage,
             const wchar_t* texture, const wchar_t* joins, const wchar_t* output, unsigned long architecture)
{
    const NvrtcModule nvrtc(dll);
    const auto create = LoadFunction<NvrtcResult (*)(NvrtcProgram*, const char*, const char*, int,
        const char* const*, const char* const*)>(nvrtc.module, "nvrtcCreateProgram");
    const auto compile = LoadFunction<NvrtcResult (*)(NvrtcProgram, int, const char* const*)>(
        nvrtc.module, "nvrtcCompileProgram");
    const auto getLogSize = LoadFunction<NvrtcResult (*)(NvrtcProgram, size_t*)>(nvrtc.module, "nvrtcGetProgramLogSize");
    const auto getLog = LoadFunction<NvrtcResult (*)(NvrtcProgram, char*)>(nvrtc.module, "nvrtcGetProgramLog");
    const auto getSize = LoadFunction<NvrtcResult (*)(NvrtcProgram, size_t*)>(nvrtc.module, "nvrtcGetPTXSize");
    const auto getPtx = LoadFunction<NvrtcResult (*)(NvrtcProgram, char*)>(nvrtc.module, "nvrtcGetPTX");
    const auto errorString = LoadFunction<const char* (*)(NvrtcResult)>(nvrtc.module, "nvrtcGetErrorString");
    const auto version = LoadFunction<NvrtcResult (*)(int*, int*)>(nvrtc.module, "nvrtcVersion");
    const auto check = [&](NvrtcResult result) {
        if (result) { throw std::runtime_error(errorString(result)); }
    };

    int major = 0;
    int minor = 0;
    check(version(&major, &minor));
    std::cout << "Compiling CUDA PTX for compute_" << architecture << " with NVRTC " << major << '.' << minor << '\n';
    const auto kernelSource = ReadFile(source);
    const auto typeSource = ReadFile(types);
    const auto coverageSource = ReadFile(coverage);
    const auto textureSource = ReadFile(texture);
    const auto joinSource = ReadFile(joins);
    const char* headers[] = {typeSource.c_str(), coverageSource.c_str(), textureSource.c_str(), joinSource.c_str()};
    const char* headerNames[] = {"StrokeCudaTypes.h", "StrokeCoverage.h", "StrokeTexture.h", "StrokeJoinCoverage.h"};
    Program program{LoadFunction<DestroyProgram>(nvrtc.module, "nvrtcDestroyProgram")};
    check(create(&program.handle, kernelSource.c_str(), "StrokeCudaKernels.cu",
                 static_cast<int>(std::size(headers)), headers, headerNames));
    const auto architectureOption = "--gpu-architecture=compute_" + std::to_string(architecture);
    const char* options[] = {"--std=c++17", "--fmad=false", architectureOption.c_str()};
    const auto result = compile(program.handle, static_cast<int>(std::size(options)), options);
    size_t logSize = 0;
    if (!getLogSize(program.handle, &logSize) && logSize > 1) {
        std::string log(logSize, '\0');
        if (!getLog(program.handle, log.data())) {
            std::cerr << log.c_str();
        }
    }
    check(result);

    size_t size = 0;
    check(getSize(program.handle, &size));
    if (size <= 1) {
        throw std::runtime_error("NVRTC returned empty PTX");
    }
    std::string ptx(size, '\0');
    check(getPtx(program.handle, ptx.data()));
    std::ofstream file(std::filesystem::path(output), std::ios::binary);
    // A separate build step embeds the PTX and adds its trailing NUL.
    file.write(ptx.data(), static_cast<std::streamsize>(size - 1));
    if (!file) {
        throw std::runtime_error("Could not write CUDA PTX output");
    }
}

}  // namespace

int wmain(int argc, wchar_t* argv[])
{
    if (argc != 9) {
        std::cerr << "Usage: MYStrokeCompileCuda <nvrtc.dll> <kernels.cu> <types.h> <coverage.h> "
                     "<texture.h> <joins.h> <output.ptx> <architecture>\n";
        return 2;
    }
    try {
        wchar_t* end = nullptr;
        const auto architecture = std::wcstoul(argv[8], &end, 10);
        if (!architecture || *end != L'\0') {
            throw std::runtime_error("Invalid CUDA architecture number");
        }
        Compile(argv[1], argv[2], argv[3], argv[4], argv[5], argv[6], argv[7], architecture);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
