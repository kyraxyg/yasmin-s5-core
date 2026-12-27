#pragma once
#include <string_view>

namespace Libs::Graphics::AstroGraphics {
// Dropping first-use graphics work is not safe for persistent lighting,
// depth or history resources. Preserve background warm-up and installed
// cache hits; make only required compilation block for this Android title.
// PPSA21567 is the same game: a draw dropped while its first level loaded left
// the sky dark blue until the next load.
struct ReadinessPolicy {
    bool complete = false;
    constexpr bool AllowAsyncPrograms() const { return !complete; }
    constexpr bool BlockGraphicsPipeline(bool coverage_replay) const {
        return coverage_replay || complete;
    }
    constexpr bool BlockEmulatedMeshPipeline() const { return complete; }
};
constexpr ReadinessPolicy ForTitle(std::string_view title, bool android) {
    return {android && (title == "PPSA21564" || title == "PPSA21567")};
}
} // namespace Libs::Graphics::AstroGraphics
