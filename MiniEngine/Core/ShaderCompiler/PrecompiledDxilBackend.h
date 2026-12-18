#pragma once
// @uml-node: PrecompiledDxilBackend
// @uml-phase: P0
// @uml-status: new

#include "IShaderBackend.h"

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

class PrecompiledDxilBackend : public IShaderBackend
{
public:
    struct ShaderArchiveHeader
    {
        uint32_t Magic = 0x5358594Eu; // 'NYXS'
        uint32_t Version = 1u;
        uint32_t EntryCount = 0u;
    };

    struct DxilEntry
    {
        std::vector<uint8_t> ReflectionBlob;
        std::array<std::vector<uint8_t>, static_cast<size_t>(ShaderStage::Count)> StageBytecodes;
    };

    PrecompiledDxilBackend() = default;
    explicit PrecompiledDxilBackend(const std::string& archivePath);

    bool LoadArchive(const std::string& archivePath, std::string* outError = nullptr);

    std::shared_ptr<Program> BuildOrLoadProgram(
        const ProgramDesc& desc,
        uint64_t versionId,
        std::string& buildLog) override;

private:
    bool DeserializeReflectionAndRootSig(
        const ProgramDesc& desc,
        const DxilEntry& entry,
        Program& outProgram,
        std::string& buildLog) const;

    ShaderArchiveHeader m_ArchiveHeader{};
    std::unordered_map<std::string, DxilEntry> m_Entries;
};
