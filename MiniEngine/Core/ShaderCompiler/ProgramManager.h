//
// Copyright (c) Moon. All rights reserved.
// This code is licensed under the MIT License (MIT).
// THIS CODE IS PROVIDED *AS IS* WITHOUT WARRANTY OF
// ANY KIND, EITHER EXPRESS OR IMPLIED, INCLUDING ANY
// IMPLIED WARRANTIES OF FITNESS FOR A PARTICULAR
// PURPOSE, MERCHANTABILITY, OR NON-INFRINGEMENT.
//

#pragma once

#include "pch.h"
#include "IShaderBackend.h"
#include "Program.h"

#include <memory>
#include <mutex>
#include <unordered_map>

class ProgramManager
{
public:
    static ProgramManager& Get();

    std::shared_ptr<Program> GetProgram(const ProgramDesc& desc, std::string* outBuildLog = nullptr);
    void SetShaderBackend(std::unique_ptr<IShaderBackend> backend);
    void ClearCache();

    static bool BuildRootSignatureFromReflection(
        const ProgramDesc& desc,
        std::vector<ProgramBinding>& bindings,
        bool usesDescriptorHeapIndexing,
        RootSignature& rootSignature,
        std::string& buildLog);

    static bool BuildUnboundedTableRootSig(
        const ProgramDesc& desc,
        std::vector<ProgramBinding>& bindings,
        RootSignature& rootSignature,
        std::string& buildLog);

private:
    ProgramManager() = default;

    IShaderBackend& EnsureBackend();
    std::shared_ptr<Program> BuildProgram(const ProgramDesc& desc, std::string& buildLog);

    std::mutex m_Mutex;
    uint64_t m_NextVersionId = 1;
    std::unordered_map<std::string, std::shared_ptr<Program>> m_Cache;
    std::unique_ptr<IShaderBackend> m_Backend;
};
