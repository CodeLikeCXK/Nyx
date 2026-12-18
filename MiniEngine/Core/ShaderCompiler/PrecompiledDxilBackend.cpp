#include "pch.h"
// @uml-node: PrecompiledDxilBackend
// @uml-phase: P0
// Zero dependency on slang.h: loads offline SM 6.2 DXIL + serialized ProgramReflection + RootSignature.

#include "PrecompiledDxilBackend.h"
#include "ProgramManager.h"
#include "ProgramReflection.h"

#include <fstream>

namespace
{
    template <typename T>
    bool ReadPod(std::ifstream& in, T& value)
    {
        return static_cast<bool>(in.read(reinterpret_cast<char*>(&value), sizeof(T)));
    }

    bool ReadString(std::ifstream& in, std::string& str)
    {
        uint32_t len = 0;
        if (!ReadPod(in, len))
            return false;
        str.resize(len);
        if (len > 0 && !in.read(str.data(), len))
            return false;
        return true;
    }
}

PrecompiledDxilBackend::PrecompiledDxilBackend(const std::string& archivePath)
{
    std::string error;
    if (!LoadArchive(archivePath, &error))
    {
        Utility::Printf("[PrecompiledDxilBackend] Failed to load archive '%s': %s\n",
            archivePath.c_str(), error.c_str());
    }
}

bool PrecompiledDxilBackend::LoadArchive(const std::string& archivePath, std::string* outError)
{
    m_Entries.clear();
    m_ArchiveHeader = {};

    std::ifstream in(archivePath, std::ios::binary);
    if (!in)
    {
        if (outError != nullptr)
            *outError = "Cannot open precompiled shader archive: " + archivePath;
        return false;
    }

    if (!ReadPod(in, m_ArchiveHeader.Magic) ||
        !ReadPod(in, m_ArchiveHeader.Version) ||
        !ReadPod(in, m_ArchiveHeader.EntryCount))
    {
        if (outError != nullptr)
            *outError = "Truncated shader archive header.";
        return false;
    }

    if (m_ArchiveHeader.Magic != 0x5358594Eu || m_ArchiveHeader.Version != 1u)
    {
        if (outError != nullptr)
            *outError = "Unsupported shader archive magic or version.";
        return false;
    }

    for (uint32_t i = 0; i < m_ArchiveHeader.EntryCount; ++i)
    {
        std::string key;
        uint32_t reflSize = 0;
        if (!ReadString(in, key) || !ReadPod(in, reflSize))
        {
            if (outError != nullptr)
                *outError = "Corrupt shader archive entry header.";
            return false;
        }

        DxilEntry entry;
        entry.ReflectionBlob.resize(reflSize);
        if (reflSize > 0 && !in.read(reinterpret_cast<char*>(entry.ReflectionBlob.data()), reflSize))
        {
            if (outError != nullptr)
                *outError = "Truncated reflection blob in shader archive.";
            return false;
        }

        uint8_t stageMask = 0;
        if (!ReadPod(in, stageMask))
        {
            if (outError != nullptr)
                *outError = "Missing stage mask in shader archive.";
            return false;
        }

        for (uint8_t s = 0; s < static_cast<uint8_t>(ShaderStage::Count); ++s)
        {
            if ((stageMask & (1u << s)) == 0u)
                continue;
            uint32_t bcSize = 0;
            if (!ReadPod(in, bcSize))
            {
                if (outError != nullptr)
                    *outError = "Missing bytecode size in shader archive.";
                return false;
            }
            entry.StageBytecodes[s].resize(bcSize);
            if (bcSize > 0 && !in.read(reinterpret_cast<char*>(entry.StageBytecodes[s].data()), bcSize))
            {
                if (outError != nullptr)
                    *outError = "Truncated DXIL bytecode in shader archive.";
                return false;
            }
        }

        m_Entries.emplace(std::move(key), std::move(entry));
    }

    return true;
}

bool PrecompiledDxilBackend::DeserializeReflectionAndRootSig(
    const ProgramDesc& desc,
    const DxilEntry& entry,
    Program& outProgram,
    std::string& buildLog) const
{
    ProgramReflection& reflection = outProgram.GetMutableReflection();
    if (!DeserializeReflection(
            entry.ReflectionBlob.data(),
            entry.ReflectionBlob.size(),
            reflection,
            buildLog))
    {
        return false;
    }

    return ProgramManager::BuildRootSignatureFromReflection(
        desc,
        reflection.GetMutableBindings(),
        reflection.UsesDescriptorHeapIndexing(),
        outProgram.GetMutableRootSignature(),
        buildLog);
}

std::shared_ptr<Program> PrecompiledDxilBackend::BuildOrLoadProgram(
    const ProgramDesc& desc,
    uint64_t versionId,
    std::string& buildLog)
{
    buildLog.clear();
    if (!desc.IsValid())
    {
        buildLog = "Invalid ProgramDesc.\n";
        return nullptr;
    }

    const std::string key = desc.GetCacheKey();
    auto iter = m_Entries.find(key);
    if (iter == m_Entries.end())
    {
        buildLog = "Precompiled DXIL entry not found for permutation: " + desc.GetSourceFile() + "\n";
        return nullptr;
    }

    std::shared_ptr<Program> program(new Program(desc, versionId, buildLog));
    if (!DeserializeReflectionAndRootSig(desc, iter->second, *program, buildLog))
        return nullptr;

    for (const ProgramDesc::EntryPoint& ep : desc.GetEntryPoints())
    {
        const size_t stageIdx = static_cast<size_t>(ep.Stage);
        const std::vector<uint8_t>& bc = iter->second.StageBytecodes[stageIdx];
        if (bc.empty())
        {
            buildLog += "Missing precompiled DXIL bytecode for stage.\n";
            return nullptr;
        }
        program->SetBytecode(ep.Stage, bc.data(), bc.size());
    }

    program->SetBuildLog(buildLog);
    return program;
}
