#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DRAWVISIBILITY_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DRAWVISIBILITY_H_

#include <array>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

// Draws that put nothing on the screen (KYTY_VIS_SKIP / live vis_skip, off by default).
//
// The GPU counts the samples every sampled draw passes (drawSampler.h). A draw is recognised in later
// frames by a key of what the packet says; when all draws of a key passed no more than the limit in
// their last results, the front thread drops them: no resource walk, no recording, no vertices. Every
// few frames they are drawn and counted again, so that what comes into view shows up again.
//
// vis_skip=1 only counts and reports, vis_skip=2 drops.
namespace Libs::Graphics {

// Travels with a draw from the front thread to the record thread.
struct VisibilityTicket {
	uint64_t key    = 0; // 0: not sampled
	uint32_t frame  = 0;
	uint32_t serial = 0; // counts all draws; the trace's name of the draw
	bool     trace  = false; // write the draw to the trace file (DrawTrace)
	bool     lod    = false; // the result is for AutoLod::AddCoverage

	[[nodiscard]] bool Active() const noexcept { return key != 0; }
};

class DrawVisibility {
public:
	// A result without a count: the draw was not recorded, or it does more than draw.
	static constexpr uint64_t Unknown = UINT64_MAX;

	enum class Kind : uint8_t { Color, Prepass, Shadow, Count };

	struct Policy {
		uint64_t samples = 0; // a draw with at most this many is hidden
		uint32_t every   = 8; // frames between two counts of a hidden draw
		uint32_t visible = 4; // frames between two counts of a visible one
		uint32_t confirm = 2; // hidden results in a row before it is dropped
		bool     drop    = false;
	};
	struct Answer {
		bool skip   = false;
		bool sample = false;
	};
	struct Result {
		uint64_t key     = 0;
		uint32_t frame   = 0;
		uint64_t samples = 0;
	};
	struct Totals {
		uint64_t draws = 0, sampled = 0, hidden = 0, elements = 0, hidden_elements = 0;
		uint64_t revealed = 0; // counts that found a hidden key visible again
	};

	// The front thread, in packet order. `frame` never decreases.
	[[nodiscard]] Answer Ask(uint64_t key, uint32_t frame, const Policy& policy, Kind kind, uint64_t elements);
	// Any thread: one result for every draw whose answer said sample.
	void Deliver(const std::vector<Result>& results);

	[[nodiscard]] const Totals& Get(Kind kind) const noexcept { return m_totals[static_cast<size_t>(kind)]; }
	void                        ResetTotals() noexcept;
	[[nodiscard]] size_t        Size() const noexcept { return m_entries.size(); }

	// The instance the renderer uses.
	static DrawVisibility& Instance();

private:
	struct Entry {
		uint32_t seen   = 0; // the last frame that drew it
		uint32_t asked  = 0; // the frame being counted, with `wanted` != 0
		uint32_t wanted = 0; // draws of that frame that are counted
		uint32_t known  = 0; // of them, results that came back
		uint32_t result = 0; // the frame of the last complete result
		uint32_t hidden = 0; // complete results in a row within the limit
		uint64_t most   = 0; // the most samples one of the counted draws passed
		bool     judged = false; // `result` is valid
	};

	void BeginFrame(uint32_t frame);
	void Apply(const Result& result);

	std::unordered_map<uint64_t, Entry> m_entries;
	std::vector<Result>                 m_taken;
	std::array<Totals, static_cast<size_t>(Kind::Count)> m_totals {};
	uint32_t                            m_frame   = 0;
	bool                                m_started = false;

	std::mutex          m_mutex;
	std::vector<Result> m_delivered;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DRAWVISIBILITY_H_
