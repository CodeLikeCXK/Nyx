//
// Copyright (c) Moon. All rights reserved.
// This code is licensed under the MIT License (MIT).
// THIS CODE IS PROVIDED *AS IS* WITHOUT WARRANTY OF
// ANY KIND, EITHER EXPRESS OR IMPLIED, INCLUDING ANY
// IMPLIED WARRANTIES OF FITNESS FOR A PARTICULAR
// PURPOSE, MERCHANTABILITY, OR NON-INFRINGEMENT.
//

#include "pch.h"
#include "ProgramManager.h"

#include "ProgramReflection.h"
#include "PrecompiledDxilBackend.h"
#include "RuntimeSlangBackend.h"

#include <filesystem>
#include <mutex>
#include <unordered_map>

#ifndef NYX_DUMP_PROGRAM_REFLECTION
#define NYX_DUMP_PROGRAM_REFLECTION 0
#endif

namespace
{
    void AppendLine(std::string& buildLog, const std::string& line)
    {
        buildLog += line;
        buildLog += "\n";
    }

    const char* ParameterKindToString(ProgramParameterKind kind)
    {
        switch (kind)
        {
        case ProgramParameterKind::Root: return "Root";
        case ProgramParameterKind::Struct: return "Struct";
        case ProgramParameterKind::Array: return "Array";
        case ProgramParameterKind::ConstantBuffer: return "ConstantBuffer";
        case ProgramParameterKind::ParameterBlock: return "ParameterBlock";
        case ProgramParameterKind::Uniform: return "Uniform";
        case ProgramParameterKind::SRV: return "SRV";
        case ProgramParameterKind::UAV: return "UAV";
        case ProgramParameterKind::Sampler: return "Sampler";
        default: return "Unknown";
        }
    }

    const char* BindingKindToString(ProgramBindingKind kind)
    {
        switch (kind)
        {
        case ProgramBindingKind::ConstantBuffer: return "CBV";
        case ProgramBindingKind::RootConstants: return "RootConstants";
        case ProgramBindingKind::SRV: return "SRV";
        case ProgramBindingKind::UAV: return "UAV";
        case ProgramBindingKind::RootBufferSRV: return "RootBufferSRV";
        case ProgramBindingKind::RootBufferUAV: return "RootBufferUAV";
        case ProgramBindingKind::Sampler: return "Sampler";
        case ProgramBindingKind::StaticSampler: return "StaticSampler";
        default: return "Unknown";
        }
    }

    std::string GetBindingDebugName(const ProgramBinding& binding)
    {
        if (binding.Kind == ProgramBindingKind::ConstantBuffer ||
            binding.Kind == ProgramBindingKind::RootConstants)
        {
            return binding.Name + ".$uniforms";
        }
        return binding.Name;
    }

    uint32_t GetBindingNamespace(ProgramBindingKind kind)
    {
        switch (kind)
        {
        case ProgramBindingKind::ConstantBuffer:
        case ProgramBindingKind::RootConstants:
            return 0;
        case ProgramBindingKind::SRV:
        case ProgramBindingKind::RootBufferSRV:
            return 1;
        case ProgramBindingKind::UAV:
        case ProgramBindingKind::RootBufferUAV:
            return 2;
        case ProgramBindingKind::Sampler:
        case ProgramBindingKind::StaticSampler:
            return 3;
        default:
            return UINT_MAX;
        }
    }

    bool ValidateBindingRanges(
        const std::vector<ProgramBinding>& bindings,
        std::string& buildLog)
    {
        for (size_t firstIndex = 0; firstIndex < bindings.size(); ++firstIndex)
        {
            const ProgramBinding& first = bindings[firstIndex];
            const uint32_t firstNamespace = GetBindingNamespace(first.Kind);
            if (firstNamespace == UINT_MAX || first.Count == 0)
            {
                AppendLine(buildLog, "[ProgramReflection] Invalid physical binding range: '" + first.Name + "'.");
                return false;
            }

            const bool firstUnbounded = (first.Count == UINT_MAX);
            const uint64_t firstEnd = firstUnbounded
                ? UINT64_MAX
                : static_cast<uint64_t>(first.Register) + first.Count;
            if (!firstUnbounded && firstEnd > static_cast<uint64_t>(UINT_MAX) + 1)
            {
                AppendLine(buildLog, "[ProgramReflection] Binding range overflows: '" + first.Name + "'.");
                return false;
            }

            for (size_t secondIndex = firstIndex + 1; secondIndex < bindings.size(); ++secondIndex)
            {
                const ProgramBinding& second = bindings[secondIndex];
                if (firstNamespace != GetBindingNamespace(second.Kind) || first.Space != second.Space)
                    continue;

                const bool secondUnbounded = (second.Count == UINT_MAX);
                const uint64_t secondEnd = secondUnbounded
                    ? UINT64_MAX
                    : static_cast<uint64_t>(second.Register) + second.Count;
                if (first.Register < secondEnd && second.Register < firstEnd)
                {
                    AppendLine(
                        buildLog,
                        "[ProgramReflection] Binding ranges overlap: '" + first.Name +
                        "' (register " + std::to_string(first.Register) +
                        ", space " + std::to_string(first.Space) +
                        ") and '" + second.Name + "' (register " +
                        std::to_string(second.Register) + ", space " +
                        std::to_string(second.Space) + ").");
                    return false;
                }
            }
        }
        return true;
    }

#ifdef _DEBUG
    void AppendParameterTreeNode(
        const ProgramReflection& reflection,
        uint32_t parameterIndex,
        uint32_t depth,
        std::string& buildLog)
    {
        const ProgramParameter* parameter = reflection.GetParameter(parameterIndex);
        if (parameter == nullptr)
            return;

        std::string line(depth * 2, ' ');
        if (parameter->Kind == ProgramParameterKind::Root)
            line += "$Root";
        else if (parameter->Name.empty())
            line += "[]";
        else
            line += parameter->Name;

        line += " : ";
        line += ParameterKindToString(parameter->Kind);
        if (parameter->RelativeUniformOffset != 0)
            line += " relativeUniform=" + std::to_string(parameter->RelativeUniformOffset);

        if (parameter->Kind == ProgramParameterKind::Array)
        {
            line += " count=" + std::to_string(parameter->ArrayCount);
            line += " uniformStride=" + std::to_string(parameter->UniformStride);
        }

        if (parameter->Kind == ProgramParameterKind::Uniform)
        {
            line += " size=" + std::to_string(parameter->UniformSize);
            if (parameter->UniformTypeStride > parameter->UniformSize)
                line += " typeStride=" + std::to_string(parameter->UniformTypeStride);
            line += " scalarType=" + std::to_string(parameter->ScalarType);
            line += " shape=" + std::to_string(parameter->RowCount) + "x" +
                std::to_string(parameter->ColumnCount);
            if (parameter->MatrixLayout != ProgramMatrixLayout::None)
            {
                line += parameter->MatrixLayout == ProgramMatrixLayout::RowMajor
                    ? " rowMajor"
                    : " columnMajor";
                line += " matrixStride=" + std::to_string(parameter->MatrixVectorStride);
            }
            if (parameter->UniformBindingIndex < reflection.GetBindings().size())
            {
                line += " owner='";
                line += reflection.GetBindings()[parameter->UniformBindingIndex].Name;
                line += "'";
            }
        }
        else if (parameter->BindingIndex < reflection.GetBindings().size())
        {
            line += " binding='";
            line += reflection.GetBindings()[parameter->BindingIndex].Name;
            line += "'";
        }

        AppendLine(buildLog, line);
        for (uint32_t childIndex : parameter->Children)
            AppendParameterTreeNode(reflection, childIndex, depth + 1, buildLog);
    }

    void AppendReflectionDebugLog(
        const ProgramReflection& reflection,
        std::string& buildLog)
    {
        AppendLine(buildLog, "[ProgramReflection] Parameter tree:");
        AppendParameterTreeNode(
            reflection,
            ProgramReflection::RootParameterIndex,
            0,
            buildLog);

        AppendLine(buildLog, "[ProgramReflection] Root signature layout:");
        for (const ProgramBinding& binding : reflection.GetBindings())
        {
            std::string line = "  '" + GetBindingDebugName(binding) + "' ";
            line += BindingKindToString(binding.Kind);
            line += " register=";
            switch (binding.Kind)
            {
            case ProgramBindingKind::ConstantBuffer:
            case ProgramBindingKind::RootConstants: line += "b"; break;
            case ProgramBindingKind::SRV:
            case ProgramBindingKind::RootBufferSRV: line += "t"; break;
            case ProgramBindingKind::UAV:
            case ProgramBindingKind::RootBufferUAV: line += "u"; break;
            case ProgramBindingKind::Sampler:
            case ProgramBindingKind::StaticSampler: line += "s"; break;
            default: break;
            }
            line += std::to_string(binding.Register);
            line += " space=" + std::to_string(binding.Space);
            line += " count=" + std::to_string(binding.Count);

            if (binding.Kind == ProgramBindingKind::StaticSampler)
                line += " static";
            else
            {
                line += " root=" + std::to_string(binding.RootIndex);
                if (binding.IsDescriptorTableBinding())
                    line += " tableOffset=" + std::to_string(binding.TableOffset);
            }

            if (binding.Kind == ProgramBindingKind::ConstantBuffer ||
                binding.Kind == ProgramBindingKind::RootConstants)
            {
                line += " bytes=" + std::to_string(binding.SizeInBytes);
            }
            AppendLine(buildLog, line);
        }
    }
#endif

    bool BuildRootSignatureInternal(
        const ProgramDesc& desc,
        std::vector<ProgramBinding>& bindings,
        bool usesDescriptorHeapIndexing,
        bool allowUnboundedTables,
        RootSignature& rootSignature,
        std::string& buildLog)
    {
        (void)usesDescriptorHeapIndexing;
#if defined(_DEBUG) && NYX_DUMP_PROGRAM_REFLECTION
        AppendLine(buildLog, "[ProgramReflection] Reflected physical bindings:");
        if (usesDescriptorHeapIndexing)
        {
            AppendLine(
                buildLog,
                "[ProgramReflection] Direct descriptor heap root signature flags requested.");
        }
        for (const ProgramBinding& binding : bindings)
        {
            AppendLine(
                buildLog,
                "  '" + GetBindingDebugName(binding) + "' " +
                BindingKindToString(binding.Kind) +
                " register=" + std::to_string(binding.Register) +
                " space=" + std::to_string(binding.Space) +
                " count=" + std::to_string(binding.Count));
        }
#endif

        if (!ValidateBindingRanges(bindings, buildLog))
            return false;

        std::vector<size_t> cbvBindings;
        std::vector<size_t> rootConstantBindings;
        std::vector<size_t> rootBufferSRVBindings;
        std::vector<size_t> rootBufferUAVBindings;
        std::vector<size_t> srvBindings;
        std::vector<size_t> uavBindings;
        std::vector<size_t> samplerBindings;
        std::vector<size_t> unboundedSrvUavBindings;
        std::vector<size_t> unboundedSamplerBindings;
        std::vector<size_t> staticSamplerBindings;

        auto isUnboundedBinding = [allowUnboundedTables](const ProgramBinding& binding) -> bool
        {
            if (!allowUnboundedTables || !binding.IsDescriptorTableBinding())
                return false;
            return binding.Count == UINT_MAX || binding.Space > 0u;
        };

        for (size_t bindingIndex = 0; bindingIndex < bindings.size(); ++bindingIndex)
        {
            if (isUnboundedBinding(bindings[bindingIndex]))
            {
                if (bindings[bindingIndex].Kind == ProgramBindingKind::Sampler)
                    unboundedSamplerBindings.push_back(bindingIndex);
                else
                    unboundedSrvUavBindings.push_back(bindingIndex);
                continue;
            }
            switch (bindings[bindingIndex].Kind)
            {
            case ProgramBindingKind::ConstantBuffer: cbvBindings.push_back(bindingIndex); break;
            case ProgramBindingKind::RootConstants: rootConstantBindings.push_back(bindingIndex); break;
            case ProgramBindingKind::RootBufferSRV: rootBufferSRVBindings.push_back(bindingIndex); break;
            case ProgramBindingKind::RootBufferUAV: rootBufferUAVBindings.push_back(bindingIndex); break;
            case ProgramBindingKind::SRV: srvBindings.push_back(bindingIndex); break;
            case ProgramBindingKind::UAV: uavBindings.push_back(bindingIndex); break;
            case ProgramBindingKind::Sampler: samplerBindings.push_back(bindingIndex); break;
            case ProgramBindingKind::StaticSampler: staticSamplerBindings.push_back(bindingIndex); break;
            default: break;
            }
        }

        const uint32_t rootParamCount =
            static_cast<uint32_t>(cbvBindings.size()) +
            static_cast<uint32_t>(rootConstantBindings.size()) +
            static_cast<uint32_t>(rootBufferSRVBindings.size()) +
            static_cast<uint32_t>(rootBufferUAVBindings.size()) +
            (srvBindings.empty() ? 0u : 1u) +
            (uavBindings.empty() ? 0u : 1u) +
            (samplerBindings.empty() ? 0u : 1u) +
            (unboundedSrvUavBindings.empty() ? 0u : 1u) +
            (unboundedSamplerBindings.empty() ? 0u : 1u);
        if (rootParamCount > 16)
        {
            AppendLine(buildLog, "[ProgramReflection] Auto root signature exceeds 16 root parameters.");
            return false;
        }

        uint64_t rootSignatureDwordCount = static_cast<uint64_t>(cbvBindings.size()) * 2;
        for (size_t bindingIndex : rootConstantBindings)
            rootSignatureDwordCount += bindings[bindingIndex].Num32BitValues;
        rootSignatureDwordCount += static_cast<uint64_t>(rootBufferSRVBindings.size()) * 2;
        rootSignatureDwordCount += static_cast<uint64_t>(rootBufferUAVBindings.size()) * 2;
        rootSignatureDwordCount += srvBindings.empty() ? 0u : 1u;
        rootSignatureDwordCount += uavBindings.empty() ? 0u : 1u;
        rootSignatureDwordCount += samplerBindings.empty() ? 0u : 1u;
        rootSignatureDwordCount += unboundedSrvUavBindings.empty() ? 0u : 1u;
        rootSignatureDwordCount += unboundedSamplerBindings.empty() ? 0u : 1u;
        if (rootSignatureDwordCount > 64)
        {
            AppendLine(
                buildLog,
                "[ProgramReflection] Auto root signature costs " +
                std::to_string(rootSignatureDwordCount) +
                " DWORDs; D3D12 allows at most 64.");
            return false;
        }

        auto validateDescriptorTable = [&bindings, &buildLog](
            const std::vector<size_t>& bindingIndices,
            const char* tableName)
        {
            uint64_t descriptorCount = 0;
            for (size_t bindingIndex : bindingIndices)
                descriptorCount += bindings[bindingIndex].Count;

            // DynamicDescriptorHeap currently tracks assigned table slots with
            // a 32-bit bitmap. Reject larger reflected regular tables.
            if (descriptorCount > 32)
            {
                AppendLine(
                    buildLog,
                    std::string("[ProgramReflection] ") + tableName +
                    " descriptor table requires " + std::to_string(descriptorCount) +
                    " slots; the current dynamic descriptor heap supports at most 32 per table.");
                return false;
            }
            return true;
        };
        if (!validateDescriptorTable(srvBindings, "SRV") ||
            !validateDescriptorTable(uavBindings, "UAV") ||
            !validateDescriptorTable(samplerBindings, "sampler"))
        {
            return false;
        }

        rootSignature.Reset(
            rootParamCount,
            static_cast<uint32_t>(staticSamplerBindings.size()));

        uint32_t rootIndex = 0;
        for (size_t bindingIndex : cbvBindings)
        {
            ProgramBinding& binding = bindings[bindingIndex];
            binding.RootIndex = rootIndex;
            binding.TableOffset = 0;
            rootSignature[rootIndex].InitAsConstantBuffer(
                binding.Register,
                D3D12_SHADER_VISIBILITY_ALL,
                binding.Space);
            ++rootIndex;
        }

        for (size_t bindingIndex : rootConstantBindings)
        {
            ProgramBinding& binding = bindings[bindingIndex];
            binding.RootIndex = rootIndex;
            binding.TableOffset = 0;
            rootSignature[rootIndex].InitAsConstants(
                binding.Register,
                binding.Num32BitValues,
                D3D12_SHADER_VISIBILITY_ALL,
                binding.Space);
            ++rootIndex;
        }

        for (size_t bindingIndex : rootBufferSRVBindings)
        {
            ProgramBinding& binding = bindings[bindingIndex];
            binding.RootIndex = rootIndex;
            binding.TableOffset = 0;
            rootSignature[rootIndex].InitAsBufferSRV(
                binding.Register,
                D3D12_SHADER_VISIBILITY_ALL,
                binding.Space);
            ++rootIndex;
        }

        for (size_t bindingIndex : rootBufferUAVBindings)
        {
            ProgramBinding& binding = bindings[bindingIndex];
            binding.RootIndex = rootIndex;
            binding.TableOffset = 0;
            rootSignature[rootIndex].InitAsBufferUAV(
                binding.Register,
                D3D12_SHADER_VISIBILITY_ALL,
                binding.Space);
            ++rootIndex;
        }

        auto initDescriptorTable = [&rootSignature, &bindings, &rootIndex](
            const std::vector<size_t>& bindingIndices,
            D3D12_DESCRIPTOR_RANGE_TYPE rangeType)
        {
            if (bindingIndices.empty())
                return;

            const uint32_t tableRootIndex = rootIndex++;
            rootSignature[tableRootIndex].InitAsDescriptorTable(
                static_cast<UINT>(bindingIndices.size()));

            uint32_t tableOffset = 0;
            for (UINT rangeIndex = 0; rangeIndex < bindingIndices.size(); ++rangeIndex)
            {
                ProgramBinding& binding = bindings[bindingIndices[rangeIndex]];
                binding.RootIndex = tableRootIndex;
                binding.TableOffset = tableOffset;
                rootSignature[tableRootIndex].SetTableRange(
                    rangeIndex,
                    rangeType,
                    binding.Register,
                    binding.Count,
                    binding.Space);
                tableOffset += binding.Count;
            }
        };

        initDescriptorTable(srvBindings, D3D12_DESCRIPTOR_RANGE_TYPE_SRV);
        initDescriptorTable(uavBindings, D3D12_DESCRIPTOR_RANGE_TYPE_UAV);
        initDescriptorTable(samplerBindings, D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER);

        auto initUnboundedTable = [&rootSignature, &bindings, &rootIndex](
            const std::vector<size_t>& bindingIndices)
        {
            if (bindingIndices.empty())
                return;

            const uint32_t tableRootIndex = rootIndex++;
            rootSignature[tableRootIndex].InitAsDescriptorTable(
                static_cast<UINT>(bindingIndices.size()));

            for (UINT rangeIndex = 0; rangeIndex < bindingIndices.size(); ++rangeIndex)
            {
                ProgramBinding& binding = bindings[bindingIndices[rangeIndex]];
                binding.RootIndex = tableRootIndex;
                binding.TableOffset = 0;
                D3D12_DESCRIPTOR_RANGE_TYPE rangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                if (binding.Kind == ProgramBindingKind::UAV)
                    rangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
                else if (binding.Kind == ProgramBindingKind::Sampler)
                    rangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;

                rootSignature[tableRootIndex].SetTableRange(
                    rangeIndex,
                    rangeType,
                    binding.Register,
                    binding.Count,
                    binding.Space,
                    0u);
            }
        };

        initUnboundedTable(unboundedSrvUavBindings);
        initUnboundedTable(unboundedSamplerBindings);

        for (size_t bindingIndex : staticSamplerBindings)
        {
            ProgramBinding& binding = bindings[bindingIndex];
            const ProgramDesc::StaticSampler* sampler = desc.FindStaticSampler(binding.Name);
            ASSERT(sampler != nullptr);
            if (sampler == nullptr)
                return false;

            binding.RootIndex = UINT_MAX;
            binding.TableOffset = 0;
            rootSignature.InitStaticSampler(
                binding.Register,
                sampler->Desc,
                sampler->Visibility,
                binding.Space);
        }

        const std::string rootSignatureName =
            "Program RS: " + Utility::RemoveBasePath(desc.GetSourceFile());
        D3D12_ROOT_SIGNATURE_FLAGS rootSignatureFlags = desc.GetRootSignatureFlags();
        if (allowUnboundedTables)
        {
            rootSignatureFlags &= ~(
                D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
                D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED);
        }

#if defined(_DEBUG) && NYX_DUMP_PROGRAM_REFLECTION
        Utility::Printf("[ProgramReflection] Creating root signature '%s':\n", rootSignatureName.c_str());
        if (rootSignatureFlags != D3D12_ROOT_SIGNATURE_FLAG_NONE)
        {
            Utility::Printf(
                "  RootFlags=%d\n",
                rootSignatureFlags);
        }
        for (const ProgramBinding& binding : bindings)
        {
            const std::string bindingDebugName = GetBindingDebugName(binding);
            Utility::Printf(
                "  %s '%s': register=%u space=%u count=%u root=%u tableOffset=%u bytes=%u\n",
                BindingKindToString(binding.Kind),
                bindingDebugName.c_str(),
                binding.Register,
                binding.Space,
                binding.Count,
                binding.RootIndex,
                binding.TableOffset,
                binding.SizeInBytes);
        }
#endif
        rootSignature.Finalize(Utility::UTF8ToWideString(rootSignatureName), rootSignatureFlags);
        return true;
    }
}

bool ProgramManager::BuildRootSignatureFromReflection(
    const ProgramDesc& desc,
    std::vector<ProgramBinding>& bindings,
    bool usesDescriptorHeapIndexing,
    RootSignature& rootSignature,
    std::string& buildLog)
{
    return BuildRootSignatureInternal(
        desc,
        bindings,
        usesDescriptorHeapIndexing,
        desc.GetTargetProfile() == "sm_6_2",
        rootSignature,
        buildLog);
}

bool ProgramManager::BuildUnboundedTableRootSig(
    const ProgramDesc& desc,
    std::vector<ProgramBinding>& bindings,
    RootSignature& rootSignature,
    std::string& buildLog)
{
    return BuildRootSignatureInternal(desc, bindings, false, true, rootSignature, buildLog);
}

ProgramManager& ProgramManager::Get()
{
    static ProgramManager s_Manager;
    return s_Manager;
}

void ProgramManager::SetShaderBackend(std::unique_ptr<IShaderBackend> backend)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Backend = std::move(backend);
    m_Cache.clear();
}

IShaderBackend& ProgramManager::EnsureBackend()
{
    if (!m_Backend)
    {
#if !defined(NYX_ENABLE_RUNTIME_SLANG) || NYX_ENABLE_RUNTIME_SLANG
        m_Backend = std::make_unique<RuntimeSlangBackend>();
#else
        std::string archivePath = "Shaders_sm62.nyxshdr";
        if (!std::filesystem::exists(archivePath))
        {
            wchar_t exePath[MAX_PATH] = {};
            if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0)
            {
                const std::filesystem::path candidate = std::filesystem::path(exePath).parent_path() / L"Shaders_sm62.nyxshdr";
                if (std::filesystem::exists(candidate))
                    archivePath = candidate.string();
            }
        }
        m_Backend = std::make_unique<PrecompiledDxilBackend>(archivePath);
#endif
    }
    return *m_Backend;
}

std::shared_ptr<Program> ProgramManager::GetProgram(const ProgramDesc& desc, std::string* outBuildLog)
{
    std::lock_guard<std::mutex> lock(m_Mutex);

    const std::string key = desc.GetCacheKey();
    auto iter = m_Cache.find(key);
    if (iter != m_Cache.end())
    {
        if (outBuildLog != nullptr)
            *outBuildLog = iter->second->GetBuildLog();
        return iter->second;
    }

    std::string buildLog;
    std::shared_ptr<Program> program = BuildProgram(desc, buildLog);
    if (outBuildLog != nullptr)
        *outBuildLog = buildLog;

    if (program)
        m_Cache[key] = program;
    return program;
}

void ProgramManager::ClearCache()
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Cache.clear();
}

std::shared_ptr<Program> ProgramManager::BuildProgram(const ProgramDesc& desc, std::string& buildLog)
{
    return EnsureBackend().BuildOrLoadProgram(desc, m_NextVersionId++, buildLog);
}
