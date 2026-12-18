#include "pch.h"
// @uml-node: RuntimeSlangBackend
// @uml-phase: P0

#include "RuntimeSlangBackend.h"
#include "ProgramManager.h"
#include "ProgramReflection.h"

#if !defined(NYX_ENABLE_RUNTIME_SLANG) || NYX_ENABLE_RUNTIME_SLANG
#include "slang-com-ptr.h"
#include "slang.h"
#endif

#include <filesystem>
#include <fstream>
#include <vector>

#if !defined(NYX_ENABLE_RUNTIME_SLANG) || NYX_ENABLE_RUNTIME_SLANG
using Slang::ComPtr;

struct RuntimeSlangBackend::SessionState
{
    ComPtr<slang::IGlobalSession> GlobalSession;
};
#else
struct RuntimeSlangBackend::SessionState
{
};
#endif

namespace
{
    constexpr uint32_t kShaderArchiveMagic = 0x5358594Eu; // 'NYXS'
    constexpr uint32_t kShaderArchiveVersion = 1u;

    void AppendLine(std::string& buildLog, const std::string& line)
    {
        buildLog += line;
        buildLog += "\n";
    }

#if !defined(NYX_ENABLE_RUNTIME_SLANG) || NYX_ENABLE_RUNTIME_SLANG
    void AppendDiagnostics(slang::IBlob* diagnostics, std::string& buildLog)
    {
        if (diagnostics == nullptr || diagnostics->getBufferPointer() == nullptr)
            return;

        const char* text = static_cast<const char*>(diagnostics->getBufferPointer());
        if (text[0] == 0)
            return;

        buildLog += text;
        if (buildLog.empty() || buildLog.back() != '\n')
            buildLog += "\n";
    }

    slang::CompilerOptionEntry MakeIntOption(
        slang::CompilerOptionName name,
        int32_t value)
    {
        slang::CompilerOptionEntry entry = {};
        entry.name = name;
        entry.value.kind = slang::CompilerOptionValueKind::Int;
        entry.value.intValue0 = value;
        return entry;
    }

    void DumpShaderBytecodeIfRequested(const ProgramDesc& desc, size_t entryPointIndex, slang::IBlob* code)
    {
        char shaderDumpDirectory[MAX_PATH];
        const DWORD shaderDumpDirectoryLength = GetEnvironmentVariableA(
            "NYX_SHADER_DUMP_DIR",
            shaderDumpDirectory,
            static_cast<DWORD>(std::size(shaderDumpDirectory)));
        if (shaderDumpDirectoryLength >= std::size(shaderDumpDirectory))
            return;

        std::filesystem::path directory;
        if (shaderDumpDirectoryLength > 0u)
        {
            directory = shaderDumpDirectory;
        }
#if defined(_DEBUG)
        else
        {
            directory = "../Build/ShaderDumps";
        }
#else
        else
        {
            return;
        }
#endif

        std::error_code error;
        std::filesystem::create_directories(directory, error);
        if (error)
            return;

        const std::filesystem::path path = directory /
            (std::to_string(std::hash<std::string>{}(desc.GetCacheKey())) + "-" +
             std::to_string(static_cast<uint32_t>(desc.GetEntryPoints()[entryPointIndex].Stage)) + ".dxil");
        std::ofstream stream(path, std::ios::binary);
        stream.write(static_cast<const char*>(code->getBufferPointer()), code->getBufferSize());
    }
#endif

    template <typename T>
    void WritePod(std::ofstream& out, const T& val)
    {
        out.write(reinterpret_cast<const char*>(&val), sizeof(T));
    }

    void WriteString(std::ofstream& out, const std::string& str)
    {
        const uint32_t len = static_cast<uint32_t>(str.size());
        WritePod(out, len);
        if (len > 0)
            out.write(str.data(), len);
    }
}

RuntimeSlangBackend::RuntimeSlangBackend() = default;
RuntimeSlangBackend::~RuntimeSlangBackend() = default;

#if !defined(NYX_ENABLE_RUNTIME_SLANG) || NYX_ENABLE_RUNTIME_SLANG
bool RuntimeSlangBackend::EnsureGlobalSession(std::string& buildLog)
{
    if (m_SessionState && m_SessionState->GlobalSession)
        return true;

    m_SessionState.reset(new SessionState());
    const SlangResult result = slang::createGlobalSession(m_SessionState->GlobalSession.writeRef());
    if (SLANG_FAILED(result))
    {
        AppendLine(buildLog, "Failed to create shader compilation global session.");
        m_SessionState.reset();
        return false;
    }
    return true;
}

std::shared_ptr<Program> RuntimeSlangBackend::BuildOrLoadProgram(
    const ProgramDesc& desc,
    uint64_t versionId,
    std::string& buildLog)
{
    buildLog.clear();
    if (!desc.IsValid())
    {
        AppendLine(buildLog, "Invalid ProgramDesc. Source file and at least one entry point are required.");
        return nullptr;
    }
    if (!EnsureGlobalSession(buildLog))
        return nullptr;

    slang::TargetDesc targetDesc = {};
    targetDesc.format = SLANG_DXIL;
    targetDesc.profile = m_SessionState->GlobalSession->findProfile(desc.GetTargetProfile().c_str());
    if (targetDesc.profile == SLANG_PROFILE_UNKNOWN)
    {
        AppendLine(buildLog, "Unknown shader target profile: " + desc.GetTargetProfile());
        return nullptr;
    }

    std::vector<slang::CompilerOptionEntry> compilerOptions;
#if defined(_DEBUG)
    constexpr int32_t kOptimizationLevel = SLANG_OPTIMIZATION_LEVEL_DEFAULT;
#else
    constexpr int32_t kOptimizationLevel = SLANG_OPTIMIZATION_LEVEL_HIGH;
#endif
    compilerOptions.push_back(MakeIntOption(
        slang::CompilerOptionName::Optimization,
        kOptimizationLevel));

    if (desc.GetGenerateDebugInfo())
    {
#if defined(PROFILE)
        constexpr int32_t kDebugInfoLevel = SLANG_DEBUG_INFO_LEVEL_STANDARD;
#else
        constexpr int32_t kDebugInfoLevel = SLANG_DEBUG_INFO_LEVEL_MAXIMAL;
#endif
        compilerOptions.push_back(MakeIntOption(
            slang::CompilerOptionName::DebugInformation,
            kDebugInfoLevel));
        compilerOptions.push_back(MakeIntOption(
            slang::CompilerOptionName::DebugInformationFormat,
            SLANG_DEBUG_INFO_FORMAT_C7));
    }
    targetDesc.compilerOptionEntries = compilerOptions.data();
    targetDesc.compilerOptionEntryCount = static_cast<uint32_t>(compilerOptions.size());

    std::vector<std::string> searchPaths;
    const std::string basePath = Utility::GetBasePath(desc.GetSourceFile());
    if (!basePath.empty())
        searchPaths.push_back(basePath);
    for (const std::string& includeDirectory : desc.GetIncludeDirectories())
        searchPaths.push_back(includeDirectory);

    std::vector<const char*> searchPathPtrs;
    searchPathPtrs.reserve(searchPaths.size());
    for (const std::string& path : searchPaths)
        searchPathPtrs.push_back(path.c_str());

    std::vector<slang::PreprocessorMacroDesc> macros;
    macros.reserve(desc.GetDefines().size());
    for (const ProgramDesc::Define& define : desc.GetDefines())
    {
        slang::PreprocessorMacroDesc macro = {};
        macro.name = define.Name.c_str();
        macro.value = define.Value.c_str();
        macros.push_back(macro);
    }

    slang::SessionDesc sessionDesc = {};
    sessionDesc.targets = &targetDesc;
    sessionDesc.targetCount = 1;
    sessionDesc.defaultMatrixLayoutMode = SLANG_MATRIX_LAYOUT_COLUMN_MAJOR;
    sessionDesc.searchPaths = searchPathPtrs.empty() ? nullptr : searchPathPtrs.data();
    sessionDesc.searchPathCount = static_cast<SlangInt>(searchPathPtrs.size());
    sessionDesc.preprocessorMacros = macros.empty() ? nullptr : macros.data();
    sessionDesc.preprocessorMacroCount = static_cast<SlangInt>(macros.size());

    ComPtr<slang::ISession> session;
    SlangResult result = m_SessionState->GlobalSession->createSession(sessionDesc, session.writeRef());
    if (SLANG_FAILED(result) || !session)
    {
        AppendLine(buildLog, "Failed to create shader compilation session.");
        return nullptr;
    }

    ComPtr<slang::IBlob> diagnostics;
    slang::IModule* module = session->loadModule(desc.GetSourceFile().c_str(), diagnostics.writeRef());
    AppendDiagnostics(diagnostics, buildLog);
    if (!module)
    {
        AppendLine(buildLog, "Failed to load shader module: " + desc.GetSourceFile());
        return nullptr;
    }

    std::vector<ComPtr<slang::IEntryPoint>> entryPoints;
    std::vector<slang::IComponentType*> componentTypes;
    componentTypes.reserve(desc.GetEntryPoints().size() + 1);
    componentTypes.push_back(module);

    for (const ProgramDesc::EntryPoint& entryPointDesc : desc.GetEntryPoints())
    {
        ComPtr<slang::IEntryPoint> entryPoint;
        result = module->findEntryPointByName(entryPointDesc.Name.c_str(), entryPoint.writeRef());
        if (SLANG_FAILED(result) || !entryPoint)
        {
            AppendLine(buildLog, "Failed to find shader entry point: " + entryPointDesc.Name);
            return nullptr;
        }
        componentTypes.push_back(entryPoint);
        entryPoints.push_back(entryPoint);
    }

    ComPtr<slang::IComponentType> composedProgram;
    diagnostics = nullptr;
    result = session->createCompositeComponentType(
        componentTypes.data(),
        componentTypes.size(),
        composedProgram.writeRef(),
        diagnostics.writeRef());
    AppendDiagnostics(diagnostics, buildLog);
    if (SLANG_FAILED(result) || !composedProgram)
    {
        AppendLine(buildLog, "Failed to compose shader program.");
        return nullptr;
    }

    ComPtr<slang::IComponentType> linkedProgram;
    diagnostics = nullptr;
    result = composedProgram->link(linkedProgram.writeRef(), diagnostics.writeRef());
    AppendDiagnostics(diagnostics, buildLog);
    if (SLANG_FAILED(result) || !linkedProgram)
    {
        AppendLine(buildLog, "Failed to link shader program.");
        return nullptr;
    }

    std::shared_ptr<Program> program(new Program(desc, versionId, buildLog));
    const int targetIndex = 0;

    ComPtr<slang::IBlob> layoutDiagnostics;
    slang::ProgramLayout* layout = linkedProgram->getLayout(targetIndex, layoutDiagnostics.writeRef());
    AppendDiagnostics(layoutDiagnostics, buildLog);
    if (layout == nullptr)
    {
        AppendLine(buildLog, "Failed to reflect shader program layout.");
        return nullptr;
    }

    ProgramReflection& reflection = program->GetMutableReflection();
    if (!ReflectProgramLayout(desc, layout, reflection, buildLog))
        return nullptr;
    if (!ProgramManager::BuildRootSignatureFromReflection(
        desc,
        reflection.GetMutableBindings(),
        reflection.UsesDescriptorHeapIndexing(),
        program->GetMutableRootSignature(),
        buildLog))
    {
        return nullptr;
    }

    for (size_t entryPointIndex = 0; entryPointIndex < desc.GetEntryPoints().size(); ++entryPointIndex)
    {
        ComPtr<slang::IBlob> code;
        diagnostics = nullptr;
        result = linkedProgram->getEntryPointCode(
            static_cast<SlangInt>(entryPointIndex),
            targetIndex,
            code.writeRef(),
            diagnostics.writeRef());
        AppendDiagnostics(diagnostics, buildLog);
        if (SLANG_FAILED(result) || !code)
        {
            AppendLine(
                buildLog,
                "Failed to emit shader bytecode for entry point: " +
                desc.GetEntryPoints()[entryPointIndex].Name);
            return nullptr;
        }

        DumpShaderBytecodeIfRequested(desc, entryPointIndex, code);
        program->SetBytecode(
            desc.GetEntryPoints()[entryPointIndex].Stage,
            code->getBufferPointer(),
            code->getBufferSize());
    }

    program->SetBuildLog(buildLog);
    return program;
}
#else
bool RuntimeSlangBackend::EnsureGlobalSession(std::string& buildLog)
{
    AppendLine(buildLog, "[RuntimeSlangBackend] Disabled on ARM64; runtime Slang compilation is unavailable.");
    return false;
}

std::shared_ptr<Program> RuntimeSlangBackend::BuildOrLoadProgram(
    const ProgramDesc& desc,
    uint64_t versionId,
    std::string& buildLog)
{
    (void)desc;
    (void)versionId;
    buildLog.clear();
    AppendLine(buildLog, "[RuntimeSlangBackend] Disabled on ARM64; load precompiled DXIL archive via PrecompiledDxilBackend.");
    return nullptr;
}
#endif

bool RuntimeSlangBackend::ExportPermutationArchive(
    const std::unordered_map<std::string, std::shared_ptr<Program>>& cache,
    const std::string& archivePath,
    std::string* outError) const
{
    std::ofstream out(archivePath, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        if (outError != nullptr)
            *outError = "Failed to open shader archive for write: " + archivePath;
        return false;
    }

    WritePod(out, kShaderArchiveMagic);
    WritePod(out, kShaderArchiveVersion);
    const uint32_t entryCount = static_cast<uint32_t>(cache.size());
    WritePod(out, entryCount);

    std::vector<uint8_t> reflectionBytes;
    for (const auto& kv : cache)
    {
        const std::string& key = kv.first;
        const std::shared_ptr<Program>& prog = kv.second;
        if (!prog)
            continue;

        if (!SerializeReflection(prog->GetReflection(), reflectionBytes))
        {
            if (outError != nullptr)
                *outError = "Failed to serialize reflection for key.";
            return false;
        }

        WriteString(out, key);
        const uint32_t reflSize = static_cast<uint32_t>(reflectionBytes.size());
        WritePod(out, reflSize);
        if (reflSize > 0)
            out.write(reinterpret_cast<const char*>(reflectionBytes.data()), reflSize);

        uint8_t stageMask = 0;
        for (uint8_t s = 0; s < static_cast<uint8_t>(ShaderStage::Count); ++s)
        {
            if (prog->HasBytecode(static_cast<ShaderStage>(s)))
                stageMask |= static_cast<uint8_t>(1u << s);
        }
        WritePod(out, stageMask);
        for (uint8_t s = 0; s < static_cast<uint8_t>(ShaderStage::Count); ++s)
        {
            const ShaderStage stage = static_cast<ShaderStage>(s);
            if (!prog->HasBytecode(stage))
                continue;
            const Program::Bytecode& bc = prog->GetBytecode(stage);
            const uint32_t bcSize = static_cast<uint32_t>(bc.Data.size());
            WritePod(out, bcSize);
            if (bcSize > 0)
                out.write(reinterpret_cast<const char*>(bc.Data.data()), bcSize);
        }
    }

    return out.good();
}
