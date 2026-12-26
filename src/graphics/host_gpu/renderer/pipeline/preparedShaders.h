#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINE_PREPAREDSHADERS_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINE_PREPAREDSHADERS_H_

#include "graphics/host_gpu/renderer/pipeline/recordFile.h"
#include "graphics/host_gpu/renderer/pipeline/shaderDiskCache.h"
#include "graphics/shader/recompiler/ir/ProgramCodec.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace Libs::Graphics {

// --prepared-shaders: translated shaders kept between runs. Two files per title in _ShaderCache:
//
//   <title>.recipes          what the game asked for: guest programs, the specializations and the
//                            pipelines made of them. Survives an update of the app.
//   <title>-<sig>.programs   the results: resource plans, SPIR-V and its description. Valid only for
//                            the build and the shader options that wrote it (sig).
//
// A run reads a result when the game first needs it; nothing is loaded or translated at startup.
// The "Prepare shaders" button starts the emulator with --prepare-shaders, which goes through the
// recipes, makes every missing result and creates the pipelines, so that the driver's own cache
// (_PipelineCache) holds them as well.
class PreparedShaders {
public:
	struct PermutationRequest {
		RecordId                                     program;
		uint32_t                                     push_data_cursor = 0;
		ShaderRecompiler::IR::ResourceSpecialization specialization;
	};
	struct CompiledPermutation {
		ShaderRecompiler::IR::CompiledShaderInfo program;
		std::vector<uint32_t>                    spirv;
	};

	// options_signature: everything outside the program inputs that changes a translation.
	static std::unique_ptr<PreparedShaders> Open(const std::filesystem::path& directory,
	                                             const std::string& title, uint64_t options_signature);

	[[nodiscard]] static RecordId ProgramId(ShaderType stage, uint64_t hash, uint32_t user_data_count,
	                                        uint32_t                  code_size,
	                                        std::span<const uint32_t> static_state);
	[[nodiscard]] static RecordId PermutationId(const PermutationRequest& request);
	[[nodiscard]] static RecordId BytesId(std::span<const uint8_t> bytes);

	// Results. Load* is empty when there is none (or it is damaged; it is then forgotten).
	[[nodiscard]] bool HasPlan(const RecordId& program) const;
	[[nodiscard]] std::optional<ShaderRecompiler::IR::ResourcePlan> LoadPlan(const RecordId& program);
	void StorePlan(const RecordId& program, const ShaderRecompiler::IR::ResourcePlan& plan);
	[[nodiscard]] bool HasPermutation(const RecordId& id) const;
	[[nodiscard]] std::optional<CompiledPermutation> LoadPermutation(const RecordId& id);
	void StorePermutation(const RecordId& id, const ShaderRecompiler::IR::CompiledShaderInfo& program,
	                      std::span<const uint32_t> spirv);

	// Recipes.
	void RecordProgram(const RecordId& id, const ShaderDiskCache::Record& input);
	void RecordPermutation(const RecordId& id, const PermutationRequest& request);
	void RecordGraphicsPipeline(const RecordId& id, std::vector<uint8_t> state);
	void RecordComputePipeline(const RecordId& permutation);

	[[nodiscard]] std::vector<RecordId>                  Programs() const;
	[[nodiscard]] std::vector<RecordId>                  Permutations() const;
	[[nodiscard]] std::vector<RecordId>                  GraphicsPipelines() const;
	[[nodiscard]] std::vector<RecordId>                  ComputePipelines() const; // permutation ids
	[[nodiscard]] std::optional<ShaderDiskCache::Record> Program(const RecordId& id) const;
	[[nodiscard]] std::optional<PermutationRequest>      Permutation(const RecordId& id) const;
	[[nodiscard]] std::optional<std::vector<uint8_t>>    GraphicsPipeline(const RecordId& id) const;

	void Flush();

	// Which files this store uses: <directory>/<title>-<signature> without an extension.
	[[nodiscard]] const std::filesystem::path& OutputStem() const { return m_output_stem; }

private:
	PreparedShaders() = default;

	std::unique_ptr<RecordFile> m_recipes;
	std::unique_ptr<RecordFile> m_outputs;
	std::filesystem::path       m_output_stem;
};

// Notes which items a preparation is working on, so that an item that ended the emulator twice
// (the translator exits on guest code it does not support) is left out the third time.
class PrepareJournal {
public:
	explicit PrepareJournal(std::filesystem::path path);
	~PrepareJournal();
	PrepareJournal(const PrepareJournal&)            = delete;
	PrepareJournal& operator=(const PrepareJournal&) = delete;

	// False: skip this item.
	[[nodiscard]] bool Begin(const RecordId& id);
	void               End(const RecordId& id);

private:
	std::mutex                                           m_mutex;
	std::unordered_map<RecordId, uint32_t, RecordIdHash> m_unfinished;
	std::FILE*                                           m_file = nullptr;
};

// The KYTY_* variables that change what the recompiler produces. tests/ShaderEnvironmentTests.cpp
// fails when src/graphics/shader reads one that is neither here nor in its list of others.
[[nodiscard]] std::string ShaderEnvironment();

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINE_PREPAREDSHADERS_H_
