#pragma once
// @uml-node: RuntimeSlangBackend
// @uml-phase: P0
// @uml-status: new

#include "IShaderBackend.h"

#include <memory>
#include <string>
#include <unordered_map>

class RuntimeSlangBackend : public IShaderBackend
{
public:
    RuntimeSlangBackend();
    ~RuntimeSlangBackend() override;

    std::shared_ptr<Program> BuildOrLoadProgram(
        const ProgramDesc& desc,
        uint64_t versionId,
        std::string& buildLog) override;

    bool ExportPermutationArchive(
        const std::unordered_map<std::string, std::shared_ptr<Program>>& cache,
        const std::string& archivePath,
        std::string* outError = nullptr) const;

private:
    bool EnsureGlobalSession(std::string& buildLog);

    struct SessionState;
    std::unique_ptr<SessionState> m_SessionState;
};
