#pragma once
// @uml-node: IShaderBackend
// @uml-phase: P0
// @uml-status: interface

#include "Program.h"
#include "ProgramDesc.h"

#include <cstdint>
#include <memory>
#include <string>

class IShaderBackend
{
public:
    virtual ~IShaderBackend() = default;

    virtual std::shared_ptr<Program> BuildOrLoadProgram(
        const ProgramDesc& desc,
        uint64_t versionId,
        std::string& buildLog) = 0;
};
