#ifndef EMULATOR_SRC_GRAPHICS_SHADER_RECOMPILER_IR_PROGRAMCODEC_H_
#define EMULATOR_SRC_GRAPHICS_SHADER_RECOMPILER_IR_PROGRAMCODEC_H_

#include "graphics/shader/recompiler/ir/ShaderIR.h"
#include "graphics/shader/recompiler/ir/passes/ResourceMaterialization.h"

#include <cstdint>
#include <span>
#include <vector>

namespace Libs::Graphics::ShaderRecompiler::IR {

// Bytes of translated shader programs for the prepared shader cache (pipeline/preparedShaders.h).
//
// The encoding follows the field order of the IR structs. Adding or removing a field of a struct
// below does not compile until ProgramCodec.cpp names it; ResourcePlan is the exception (see
// PlanFields there). Files are only read by the build that wrote them, so there is no versioning.
// Decoders return false on malformed input and never read past the end.
//
// Not encoded: what RestoreResourcePlan derives again (SRT walker code, direct reads, evaluation
// slots) and per-walk scratch state.
void               EncodeResourcePlan(const ResourcePlan& plan, std::vector<uint8_t>& out);
[[nodiscard]] bool DecodeResourcePlan(std::span<const uint8_t> bytes, ResourcePlan& plan);

void               EncodeSpecialization(const ResourceSpecialization& value, std::vector<uint8_t>& out);
[[nodiscard]] bool DecodeSpecialization(std::span<const uint8_t> bytes, ResourceSpecialization& value);

void EncodeCompiledProgram(const CompiledShaderInfo& info, std::span<const uint32_t> spirv,
                           std::vector<uint8_t>& out);
[[nodiscard]] bool DecodeCompiledProgram(std::span<const uint8_t> bytes, CompiledShaderInfo& info,
                                         std::vector<uint32_t>& spirv);

} // namespace Libs::Graphics::ShaderRecompiler::IR

#endif // EMULATOR_SRC_GRAPHICS_SHADER_RECOMPILER_IR_PROGRAMCODEC_H_
