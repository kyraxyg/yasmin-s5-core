#include "graphics/host_gpu/renderer/pipeline/preparedShaders.h"

#include "common/logging/log.h"
#include "graphics/host_gpu/renderer/pipeline/shaderEnvironment.h"

#include <algorithm>
#include <cinttypes>
#include <cstdlib>
#include <cstring>
#include <fmt/format.h>
#include <system_error>
#include <utility>
#include <xxhash.h>

namespace Libs::Graphics {

namespace {

namespace IR = ShaderRecompiler::IR;

constexpr uint64_t MaxRecipeBytes = 512ull << 20u;
constexpr uint64_t MaxOutputBytes = 3072ull << 20u;
// Raise when a recipe payload changes without changing one of the sizes below.
constexpr uint32_t RecipeVersion = 1;
constexpr size_t   KeptOutputs   = 2; // of other builds or options

enum Recipe : uint32_t { ProgramRecipe = 1, PermutationRecipe, GraphicsRecipe, ComputeRecipe };
enum Output : uint32_t { PlanOutput = 1, PermutationOutput };

void StoreLog(const std::string& line) {
	Log::WriteToConsoleAndLog("Prepared shaders: " + line + "\n");
}

uint64_t RecipeSignature() {
	const auto text = fmt::format(
	    "recipes v{} vs{} ps{} cs{} buffer{} image{} sampler{}", RecipeVersion,
	    sizeof(ShaderVertexInputInfo), sizeof(ShaderPixelInputInfo), sizeof(ShaderComputeInputInfo),
	    sizeof(IR::ResourceSpecialization::Buffer), sizeof(IR::ResourceSpecialization::Image),
	    sizeof(IR::ResourceSpecialization::Sampler));
	return XXH3_64bits(text.data(), text.size());
}

void PruneOutputs(const std::filesystem::path& directory, const std::string& title,
                  const std::filesystem::path& current) {
	std::error_code                                                                error;
	std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> others;
	for (const auto& entry: std::filesystem::directory_iterator(directory, error)) {
		const auto& path = entry.path();
		if (path != current && path.extension() == ".programs" &&
		    path.filename().string().starts_with(title + "-")) {
			std::error_code time_error;
			others.emplace_back(entry.last_write_time(time_error), path);
		}
	}
	std::ranges::sort(others, std::greater {}, [](const auto& other) { return other.first; });
	for (size_t i = KeptOutputs; i < others.size(); i++) {
		std::filesystem::remove(others[i].second, error);
		std::filesystem::remove(others[i].second.replace_extension(".journal"), error);
	}
}

void PutWord(std::vector<uint8_t>& out, uint64_t value) {
	const auto* bytes = reinterpret_cast<const uint8_t*>(&value);
	out.insert(out.end(), bytes, bytes + sizeof(value));
}

uint64_t GetWord(std::span<const uint8_t> in, size_t index) {
	uint64_t value = 0;
	std::memcpy(&value, in.data() + index * sizeof(value), sizeof(value));
	return value;
}

std::vector<uint8_t> EncodeRequest(const PreparedShaders::PermutationRequest& request) {
	std::vector<uint8_t> bytes;
	PutWord(bytes, request.program.low);
	PutWord(bytes, request.program.high);
	PutWord(bytes, request.push_data_cursor);
	IR::EncodeSpecialization(request.specialization, bytes);
	return bytes;
}

} // namespace

std::string ShaderEnvironment() {
	std::string text;
	for (const char* name: TranslationEnvironment) {
		if (const char* value = std::getenv(name); value != nullptr) {
			text += fmt::format("{}={}\n", name, value);
		}
	}
	return text;
}

std::unique_ptr<PreparedShaders> PreparedShaders::Open(const std::filesystem::path& directory,
                                                       const std::string&           title,
                                                       uint64_t options_signature) {
	const auto environment = ShaderEnvironment();
	const auto signature   = ShaderDiskCache::Signature(
	    XXH3_64bits_withSeed(environment.data(), environment.size(), options_signature));
	auto store             = std::unique_ptr<PreparedShaders>(new PreparedShaders());
	store->m_output_stem   = directory / fmt::format("{}-{:016x}", title, signature);
	auto outputs           = store->m_output_stem;
	outputs += ".programs";
	PruneOutputs(directory, title, outputs);
	store->m_recipes = RecordFile::Open(directory / (title + ".recipes"), RecipeSignature(), MaxRecipeBytes);
	store->m_outputs = RecordFile::Open(outputs, signature, MaxOutputBytes);
	if (store->m_recipes == nullptr || store->m_outputs == nullptr) return nullptr;
	StoreLog(fmt::format("{}: {} programs, {} variants, {} pipelines known; {} plans and {} variants ready",
	                     outputs.filename().string(), store->Programs().size(),
	                     store->Permutations().size(),
	                     store->GraphicsPipelines().size() + store->ComputePipelines().size(),
	                     store->m_outputs->List(PlanOutput).size(),
	                     store->m_outputs->List(PermutationOutput).size()));
	return store;
}

RecordId PreparedShaders::BytesId(std::span<const uint8_t> bytes) {
	const auto hash = XXH3_128bits(bytes.data(), bytes.size());
	return {hash.low64, hash.high64};
}

RecordId PreparedShaders::ProgramId(ShaderType stage, uint64_t hash, uint32_t user_data_count,
                                    uint32_t code_size, std::span<const uint32_t> static_state) {
	std::vector<uint8_t> bytes;
	PutWord(bytes, static_cast<uint64_t>(stage));
	PutWord(bytes, hash);
	PutWord(bytes, user_data_count);
	PutWord(bytes, code_size);
	const auto* state = reinterpret_cast<const uint8_t*>(static_state.data());
	bytes.insert(bytes.end(), state, state + static_state.size_bytes());
	return BytesId(bytes);
}

RecordId PreparedShaders::PermutationId(const PermutationRequest& request) {
	return BytesId(EncodeRequest(request));
}

bool PreparedShaders::HasPlan(const RecordId& program) const {
	return m_outputs->Contains(PlanOutput, program);
}

std::optional<IR::ResourcePlan> PreparedShaders::LoadPlan(const RecordId& program) {
	if (!HasPlan(program)) return std::nullopt;
	std::optional<IR::ResourcePlan> plan(std::in_place);
	const auto                      bytes = m_outputs->Read(PlanOutput, program);
	if (!bytes || !IR::DecodeResourcePlan(*bytes, *plan)) {
		StoreLog("a plan is damaged; it will be made again");
		m_outputs->Forget(PlanOutput, program);
		return std::nullopt;
	}
	return plan;
}

void PreparedShaders::StorePlan(const RecordId& program, const IR::ResourcePlan& plan) {
	if (HasPlan(program)) return;
	std::vector<uint8_t> bytes;
	IR::EncodeResourcePlan(plan, bytes);
	m_outputs->Append(PlanOutput, program, std::move(bytes));
}

bool PreparedShaders::HasPermutation(const RecordId& id) const {
	return m_outputs->Contains(PermutationOutput, id);
}

std::optional<PreparedShaders::CompiledPermutation> PreparedShaders::LoadPermutation(const RecordId& id) {
	if (!HasPermutation(id)) return std::nullopt;
	CompiledPermutation result;
	const auto          bytes = m_outputs->Read(PermutationOutput, id);
	if (!bytes || !IR::DecodeCompiledProgram(*bytes, result.program, result.spirv) ||
	    result.spirv.empty()) {
		StoreLog("a program is damaged; it will be made again");
		m_outputs->Forget(PermutationOutput, id);
		return std::nullopt;
	}
	return result;
}

void PreparedShaders::StorePermutation(const RecordId& id, const IR::CompiledShaderInfo& program,
                                       std::span<const uint32_t> spirv) {
	if (HasPermutation(id)) return;
	std::vector<uint8_t> bytes;
	IR::EncodeCompiledProgram(program, spirv, bytes);
	m_outputs->Append(PermutationOutput, id, std::move(bytes));
}

void PreparedShaders::RecordProgram(const RecordId& id, const ShaderDiskCache::Record& input) {
	if (m_recipes->Contains(ProgramRecipe, id)) return;
	m_recipes->Append(ProgramRecipe, id, ShaderDiskCache::Serialize(input));
}

void PreparedShaders::RecordPermutation(const RecordId& id, const PermutationRequest& request) {
	if (m_recipes->Contains(PermutationRecipe, id)) return;
	m_recipes->Append(PermutationRecipe, id, EncodeRequest(request));
}

void PreparedShaders::RecordGraphicsPipeline(const RecordId& id, std::vector<uint8_t> state) {
	m_recipes->Append(GraphicsRecipe, id, std::move(state));
}

void PreparedShaders::RecordComputePipeline(const RecordId& permutation) {
	m_recipes->Append(ComputeRecipe, permutation, {});
}

std::vector<RecordId> PreparedShaders::Programs() const {
	return m_recipes->List(ProgramRecipe);
}
std::vector<RecordId> PreparedShaders::Permutations() const {
	return m_recipes->List(PermutationRecipe);
}
std::vector<RecordId> PreparedShaders::GraphicsPipelines() const {
	return m_recipes->List(GraphicsRecipe);
}
std::vector<RecordId> PreparedShaders::ComputePipelines() const {
	return m_recipes->List(ComputeRecipe);
}

std::optional<ShaderDiskCache::Record> PreparedShaders::Program(const RecordId& id) const {
	const auto bytes = m_recipes->Read(ProgramRecipe, id);
	return bytes ? ShaderDiskCache::Deserialize(*bytes) : std::nullopt;
}

std::optional<PreparedShaders::PermutationRequest> PreparedShaders::Permutation(const RecordId& id) const {
	const auto bytes = m_recipes->Read(PermutationRecipe, id);
	if (!bytes || bytes->size() < 3 * sizeof(uint64_t)) return std::nullopt;
	PermutationRequest request;
	request.program          = {GetWord(*bytes, 0), GetWord(*bytes, 1)};
	request.push_data_cursor = static_cast<uint32_t>(GetWord(*bytes, 2));
	if (!IR::DecodeSpecialization(std::span(*bytes).subspan(3 * sizeof(uint64_t)), request.specialization)) {
		return std::nullopt;
	}
	return request;
}

std::optional<std::vector<uint8_t>> PreparedShaders::GraphicsPipeline(const RecordId& id) const {
	return m_recipes->Read(GraphicsRecipe, id);
}

void PreparedShaders::Flush() {
	m_recipes->Flush();
	m_outputs->Flush();
}

PrepareJournal::PrepareJournal(std::filesystem::path path) {
	const auto name = path.string();
	if (std::FILE* in = std::fopen(name.c_str(), "r"); in != nullptr) {
		char     event = 0;
		RecordId id;
		while (std::fscanf(in, " %c %" SCNx64 " %" SCNx64, &event, &id.low, &id.high) == 3) {
			if (event == '+') {
				m_unfinished[id]++;
			} else {
				m_unfinished.erase(id);
			}
		}
		std::fclose(in);
	}
	// Start over with only the open items.
	m_file = std::fopen(name.c_str(), "w");
	if (m_file == nullptr) return;
	for (const auto& [id, count]: m_unfinished) {
		for (uint32_t i = 0; i < count; i++) std::fprintf(m_file, "+ %" PRIx64 " %" PRIx64 "\n", id.low, id.high);
	}
	std::fflush(m_file);
}

PrepareJournal::~PrepareJournal() {
	if (m_file != nullptr) std::fclose(m_file);
}

bool PrepareJournal::Begin(const RecordId& id) {
	const std::lock_guard lock(m_mutex);
	if (const auto found = m_unfinished.find(id); found != m_unfinished.end() && found->second >= 2) return false;
	if (m_file != nullptr) {
		std::fprintf(m_file, "+ %" PRIx64 " %" PRIx64 "\n", id.low, id.high);
		std::fflush(m_file);
	}
	return true;
}

void PrepareJournal::End(const RecordId& id) {
	const std::lock_guard lock(m_mutex);
	if (m_file != nullptr) {
		std::fprintf(m_file, "- %" PRIx64 " %" PRIx64 "\n", id.low, id.high);
		std::fflush(m_file);
	}
}

} // namespace Libs::Graphics
