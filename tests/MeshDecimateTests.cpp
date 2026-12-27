#include "graphics/host_gpu/renderer/meshDecimate.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>

using namespace Libs::Graphics::MeshDecimate;

namespace {

void Check(bool ok, const char* what) {
	if (!ok) {
		std::printf("FAILED: %s\n", what);
		std::exit(1);
	}
}

struct Mesh {
	std::vector<Position> positions;
	std::vector<uint32_t> indices;
};

// side x side quads over [0, 1]^2 with height(x, y); `split` duplicates the column in the middle.
template <typename Height>
Mesh Grid(uint32_t side, Height&& height, bool split = false) {
	Mesh       mesh;
	const auto row = side + 1 + (split ? 1 : 0);
	for (uint32_t y = 0; y <= side; y++) {
		for (uint32_t x = 0; x < row; x++) {
			const auto  column = split && x > side / 2 ? x - 1 : x;
			const float fx = static_cast<float>(column) / side, fy = static_cast<float>(y) / side;
			mesh.positions.push_back({fx, fy, height(fx, fy)});
		}
	}
	for (uint32_t y = 0; y < side; y++) {
		for (uint32_t x = 0; x < side; x++) {
			const auto a = y * row + x + (split && x >= side / 2 ? 1 : 0), b = a + 1, c = a + row, d = c + 1;
			for (const auto i: {a, b, d, a, d, c}) mesh.indices.push_back(i);
		}
	}
	return mesh;
}

float Area(const Mesh& mesh, const std::vector<uint32_t>& indices, bool projected) {
	float sum = 0;
	for (size_t i = 0; i < indices.size(); i += 3) {
		const auto &a = mesh.positions[indices[i]], &b = mesh.positions[indices[i + 1]], &c = mesh.positions[indices[i + 2]];
		const auto n = Detail::Cross(Detail::Sub(b, a), Detail::Sub(c, a));
		sum += projected ? n.z / 2 : Detail::Length(n) / 2;
	}
	return sum;
}

} // namespace

// A crown of leaves: the share asked for goes, whole leaves only, the same ones in every list.
void TestDropPieces() {
	Mesh mesh;
	for (uint32_t leaf = 0; leaf < 400; leaf++) {
		const auto  base = static_cast<uint32_t>(mesh.positions.size());
		const float x = static_cast<float>(leaf % 20), y = static_cast<float>(leaf / 20);
		for (const auto& [dx, dy]: {std::pair {0.0f, 0.0f}, {0.5f, 0.0f}, {0.0f, 0.5f}, {0.5f, 0.5f}}) {
			mesh.positions.push_back({x + dx, y + dy, 0.0f});
		}
		for (const uint32_t i: {0u, 1u, 3u, 0u, 3u, 2u}) mesh.indices.push_back(base + i);
	}
	const auto options = Options {.relative_error = 0.0f, .drop_pieces = 0.5f};
	const std::vector<std::vector<uint32_t>> lists {mesh.indices, mesh.indices};
	const auto out = DecimateTogether(lists, [&] {
		std::vector<Position> corners;
		for (const auto i: mesh.indices) corners.push_back(mesh.positions[i]);
		return corners;
	}(), options);
	Check(out.size() == 2 && out[0] == out[1], "drop: the lists stay together");
	std::vector<uint32_t> triangles(400, 0);
	std::vector<uint32_t> quarters(4, 0);
	for (size_t i = 0; i < out[0].size(); i += 3) triangles[out[0][i] / 4]++;
	uint32_t kept = 0;
	for (uint32_t leaf = 0; leaf < 400; leaf++) {
		Check(triangles[leaf] == 0 || triangles[leaf] == 2, "drop: whole leaves");
		if (triangles[leaf] != 0) kept++, quarters[leaf / 100]++;
	}
	Check(kept > 180 && kept < 220, "drop: the share");
	for (const auto n: quarters) Check(n > 40 && n < 60, "drop: spread evenly");
}

// The same triangles in another order, with fewer vertex shader runs.
void TestReorder() {
	const auto mesh  = Grid(64, [](float, float) { return 0.0f; });
	auto       mixed = mesh.indices;
	uint32_t   seed  = 1;
	for (size_t i = mixed.size() / 3; i > 1; i--) {
		seed         = seed * 1664525u + 1013904223u;
		const auto j = (seed >> 8u) % i;
		for (size_t k = 0; k < 3; k++) std::swap(mixed[(i - 1) * 3 + k], mixed[j * 3 + k]);
	}
	const auto vertices = static_cast<uint32_t>(mesh.positions.size());
	const auto sorted   = [](const std::vector<uint32_t>& list) {
		std::vector<std::array<uint32_t, 3>> out;
		for (size_t i = 0; i < list.size(); i += 3) out.push_back({list[i], list[i + 1], list[i + 2]});
		std::sort(out.begin(), out.end());
		return out;
	};
	for (const std::vector<uint32_t>* list: {&mesh.indices, static_cast<const std::vector<uint32_t>*>(&mixed)}) {
		const auto better = Reorder(*list, vertices, 24);
		const auto before = CacheMissRatio(*list, vertices, 24), after = CacheMissRatio(better, vertices, 24);
		std::printf("reorder: %.3f -> %.3f vertices per triangle\n", before, after);
		Check(sorted(better) == sorted(*list), "reordering keeps every triangle and its corner order");
		Check(after < 0.8f, "a grid needs few vertex shader runs per triangle");
	}
	// A repeated and a degenerate triangle stay as well.
	const std::vector<uint32_t> odd {0, 1, 2, 0, 1, 2, 3, 3, 1};
	Check(sorted(Reorder(odd, 4, 24)) == sorted(odd), "repeated and degenerate triangles stay");
}

// A depth list with one vertex per position and a colour list with a seam, over one surface.
static void TestTogether() {
	const auto shape = [](float x, float y) { return 0.1f * std::sin(x * 5) * std::cos(y * 4); };
	const auto color = Grid(32, shape, true);
	std::vector<Position> corners;
	for (const auto v: color.indices) corners.push_back(color.positions[v]);
	std::vector<Position> depth_positions;
	std::vector<uint32_t> depth;
	for (const auto& p: corners) {
		const auto at = std::find(depth_positions.begin(), depth_positions.end(), p);
		depth.push_back(static_cast<uint32_t>(at - depth_positions.begin()));
		if (at == depth_positions.end()) depth_positions.push_back(p);
	}
	Check(depth_positions.size() < color.positions.size(), "the depth list has no seam");
	const std::vector<std::vector<uint32_t>> lists {depth, color.indices};
	const auto out = DecimateTogether(lists, corners, {});
	Check(out.size() == 2 && !out[0].empty() && out[0].size() == out[1].size(), "both lists get one size");
	std::printf("together: %zu -> %zu indices\n", corners.size(), out[0].size());
	Check(out[0].size() * 2 < corners.size(), "both lists shrink");
	for (size_t i = 0; i < out[0].size(); i++) {
		Check(depth_positions[out[0][i]] == color.positions[out[1][i]], "both lists have the same corners");
	}
	const auto left = [](uint32_t v) { return v % 34 <= 16; };
	for (size_t i = 0; i < out[1].size(); i += 3) {
		Check(left(out[1][i]) == left(out[1][i + 1]) && left(out[1][i]) == left(out[1][i + 2]), "the seam holds");
	}
	Check(DecimateTogether(std::vector<std::vector<uint32_t>> {depth, {0, 1, 2}}, corners, {}).empty(), "unequal sizes");
}

int main() {
	TestReorder();
	TestDropPieces();
	TestTogether();
	const auto flat = Grid(64, [](float, float) { return 0.0f; });
	const auto less = Decimate(flat.indices, flat.positions, {});
	std::printf("flat: %zu -> %zu indices\n", flat.indices.size(), less.size());
	Check(!less.empty() && less.size() * 20 < flat.indices.size(), "a plane keeps few triangles");
	Check(std::abs(Area(flat, less, true) - 1.0f) < 1e-4f, "the plane keeps its outline and has no holes");
	Check(Decimate(flat.indices, flat.positions, {}) == less, "same input, same result");

	const auto hill = Grid(64, [](float x, float y) {
		return 0.2f * std::sin(x * std::numbers::pi_v<float>) * std::sin(y * std::numbers::pi_v<float>);
	});
	const auto low = Decimate(hill.indices, hill.positions, {});
	std::printf("hill: %zu -> %zu indices\n", hill.indices.size(), low.size());
	Check(!low.empty() && low.size() * 3 < hill.indices.size(), "a smooth hill loses most triangles");
	Check(std::abs(Area(hill, low, true) - 1.0f) < 1e-3f, "the hill has neither holes nor folds");
	Check(std::abs(Area(hill, low, false) / Area(hill, hill.indices, false) - 1.0f) < 0.01f, "the hill keeps its shape");
	for (size_t i = 0; i < low.size(); i += 3) {
		const auto &a = hill.positions[low[i]], &b = hill.positions[low[i + 1]], &c = hill.positions[low[i + 2]];
		Check(Detail::Cross(Detail::Sub(b, a), Detail::Sub(c, a)).z > 0, "no triangle turned over");
	}
	const auto finer = Decimate(hill.indices, hill.positions, {.relative_error = 0.0003f});
	Check(finer.size() > low.size(), "a smaller error keeps more");

	// A seam: no triangle may mix vertices of both sides, and the seam stays closed.
	const auto seam = Grid(32, [](float, float) { return 0.0f; }, true);
	const auto cut  = Decimate(seam.indices, seam.positions, {});
	Check(!cut.empty() && std::abs(Area(seam, cut, true) - 1.0f) < 1e-4f, "the seam stays closed");
	const auto left = [&](uint32_t v) { return v % 34 <= 16; };
	for (size_t i = 0; i < cut.size(); i += 3) {
		Check(left(cut[i]) == left(cut[i + 1]) && left(cut[i]) == left(cut[i + 2]), "a triangle crosses the seam");
	}

	// A box: eight corners must stay.
	const std::vector<Position> box {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}, {0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}};
	const std::vector<uint32_t> faces {0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7, 0, 1, 5, 0, 5, 4,
	                                   1, 2, 6, 1, 6, 5, 2, 3, 7, 2, 7, 6, 3, 0, 4, 3, 4, 7};
	Check(Decimate(faces, box, {}).empty(), "a box has nothing to lose");

	// A paved path: round stones of 1 m along 100 m in one mesh. With the settings of the emulator they stay round.
	{
		Mesh               path;
		constexpr uint32_t Sides = 32, Stones = 80;
		for (uint32_t s = 0; s < Stones; s++) {
			const auto first = static_cast<uint32_t>(path.positions.size());
			for (const float z: {0.1f, 0.0f}) {
				for (uint32_t i = 0; i < Sides; i++) {
					const auto t = 2 * std::numbers::pi_v<float> * static_cast<float>(i) / Sides;
					path.positions.push_back({1.25f * s + 0.5f * std::cos(t), 0.5f * std::sin(t), z});
				}
			}
			path.positions.push_back({1.25f * s, 0, 0.1f});
			for (uint32_t i = 0; i < Sides; i++) {
				const auto n = first + (i + 1) % Sides, c = first + i;
				for (const auto v: {first + 2 * Sides, c, n, c + Sides, n + Sides, n, c + Sides, n, c}) path.indices.push_back(v);
			}
		}
		const auto worst = [&](float piece_error, float whole, float turn, size_t& left) {
			auto out = Decimate(path.indices, path.positions, {.relative_error = 0.001f, .edge_error = 0.5f, .piece_error = piece_error, .whole_piece = whole, .turn_cosine = turn});
			left     = out.size();
			if (out.empty()) return 1.0f;
			std::vector<float> top(Stones);
			for (size_t i = 0; i < out.size(); i += 3) {
				const std::vector<uint32_t> one(out.begin() + i, out.begin() + i + 3);
				const auto& c = path.positions[one[0]];
				if (c.z > 0.05f && path.positions[one[1]].z > 0.05f && path.positions[one[2]].z > 0.05f)
					top[static_cast<size_t>(std::lround(c.x / 1.25f))] += Area(path, one, true);
			}
			return *std::ranges::min_element(top) / (Sides / 2.0f * 0.25f * std::sin(2 * std::numbers::pi_v<float> / Sides));
		};
		size_t     before = 0, after = 0;
		const auto old = worst(1.0f, 0.0f, 0.25f, before), now = worst(Options {}.piece_error, 0.0f, Options {}.turn_cosine, after);
		std::printf("path: %zu indices; old limit %zu, worst stone %.3f; new limit %zu, worst stone %.3f\n", path.indices.size(),
		            before, old, after, now);
		Check(old < 0.9f, "the old limit cuts the corners off the stones");
		Check(now > 0.97f, "the stones stay round");
		Check(Decimate(path.indices, path.positions, {}).empty(), "small pieces of a large mesh stay whole");
	}

	Check(Decimate(std::vector<uint32_t> {0, 1, 9, 0, 1, 2}, box, {}).empty(), "an index past the vertices");
	Check(Decimate(std::vector<uint32_t> {0, 1, 2}, box, {}).empty(), "too small");
	auto broken          = flat.positions;
	broken[70].x         = NAN;
	Check(Decimate(flat.indices, broken, {}).empty(), "a position that is not a number");

	const auto large = Grid(400, [](float x, float y) { return 0.05f * std::sin(x * 9) * std::cos(y * 7); });
	const auto start = std::chrono::steady_clock::now();
	const auto small = Decimate(large.indices, large.positions, {});
	std::printf("large: %zu -> %zu indices in %.0f ms\n", large.indices.size(), small.size(),
	            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
	std::printf("MeshDecimateTests: all passed\n");
	return 0;
}
