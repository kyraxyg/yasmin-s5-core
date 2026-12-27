#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINE_BINDREPEAT_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINE_BINDREPEAT_H_

#include "graphics/shader/recompiler/ir/ResourceSnapshot.h"

#include <cstdint>

// A measurement (KYTY_BIND_REPEAT=1 / live knob bind_repeat=1, default off): how many of the stages
// PrepareBindings prepares repeat one of the previous frame or the draw before, that is how much
// work a cache of prepared bindings could save. Changes nothing. Record thread only.
namespace Libs::Graphics::BindRepeat {

[[nodiscard]] bool Enabled();
void Note(const void* program, const ShaderRecompiler::IR::ResourceSnapshot& resources, uint64_t frame);

} // namespace Libs::Graphics::BindRepeat

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINE_BINDREPEAT_H_
