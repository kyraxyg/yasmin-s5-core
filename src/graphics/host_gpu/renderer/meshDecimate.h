#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_MESHDECIMATE_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_MESHDECIMATE_H_

// Fewer triangles for an indexed triangle list, by quadric edge collapse (Garland and Heckbert).
// Only the index list changes: a collapse moves a corner onto an existing vertex, so every other
// vertex attribute stays valid. Vertices at one position with different attributes (seams of
// texture coordinates or normals) only collapse along the seam, and open borders only along the
// border. No Vulkan and no emulator state in here; autoLod.cpp drives it.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

namespace Libs::Graphics::MeshDecimate {

struct Position {
	float x = 0, y = 0, z = 0;
	bool  operator==(const Position&) const = default;
};

struct Options {
	float    relative_error = 0.003f; // of the mesh's largest extent
	float    edge_error     = 0.5f;   // of the mean edge length; the smaller of both limits holds
	// Of the extent of the connected piece a vertex belongs to: a paved path is one mesh of many small
	// stones, and what is little for the path cuts the corners off a stone.
	float    piece_error    = 0.005f;
	// Pieces below this share of the mesh's extent stay whole: they are small next to the limits above,
	// and their bevels, which the collapse removes first, are what makes them look solid.
	float    whole_piece    = 0.1f;
	// Cosine of the largest turn of a remaining triangle in one collapse.
	float    turn_cosine    = 0.9f;
	// For meshes of at least 64 pieces: this share of the pieces is left out, spread evenly.
	float    drop_pieces    = 0.0f;
	uint32_t max_passes     = 24;
};

namespace Detail {

inline Position Sub(const Position& a, const Position& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Position Cross(const Position& a, const Position& b) {
	return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline float Dot(const Position& a, const Position& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float Length(const Position& a) { return std::sqrt(Dot(a, a)); }

// Sum of weighted squared distances to planes.
struct Quadric {
	double a00 = 0, a11 = 0, a22 = 0, a01 = 0, a02 = 0, a12 = 0, b0 = 0, b1 = 0, b2 = 0, c = 0, w = 0;

	void AddPlane(const Position& n, double d, double weight) {
		a00 += weight * n.x * n.x;
		a11 += weight * n.y * n.y;
		a22 += weight * n.z * n.z;
		a01 += weight * n.x * n.y;
		a02 += weight * n.x * n.z;
		a12 += weight * n.y * n.z;
		b0 += weight * n.x * d;
		b1 += weight * n.y * d;
		b2 += weight * n.z * d;
		c += weight * d * d;
		w += weight;
	}
	void Add(const Quadric& o) {
		a00 += o.a00, a11 += o.a11, a22 += o.a22, a01 += o.a01, a02 += o.a02, a12 += o.a12;
		b0 += o.b0, b1 += o.b1, b2 += o.b2, c += o.c, w += o.w;
	}
	// Mean squared distance of p to the planes.
	[[nodiscard]] double Error(const Position& p) const {
		if (w <= 0) return 0;
		const double x = p.x, y = p.y, z = p.z;
		const double e = a00 * x * x + a11 * y * y + a22 * z * z + 2 * (a01 * x * y + a02 * x * z + a12 * y * z) +
		                 2 * (b0 * x + b1 * y + b2 * z) + c;
		return std::abs(e) / w;
	}
};

struct PositionHash {
	size_t operator()(const Position& p) const {
		uint64_t h = std::bit_cast<uint32_t>(p.x);
		h          = (h * 0x9e3779b97f4a7c15ull) ^ std::bit_cast<uint32_t>(p.y);
		h          = (h * 0x9e3779b97f4a7c15ull) ^ std::bit_cast<uint32_t>(p.z);
		return static_cast<size_t>((h * 0x9e3779b97f4a7c15ull) >> 16u);
	}
};

} // namespace Detail

// The reduced index list, or an empty one when nothing could be removed or the input is unusable
// (an index past the positions, a position that is not finite).
inline std::vector<uint32_t> Decimate(std::span<const uint32_t> indices, std::span<const Position> positions,
                                      const Options& options) {
	using namespace Detail;
	constexpr uint32_t None = UINT32_MAX;
	if (indices.size() < 6 || indices.size() % 3 != 0) return {};

	// Points: vertices that share a position. point[v] for a vertex, at[p] for its position.
	std::vector<uint32_t>                                point(positions.size(), None);
	std::vector<Position>                                at;
	std::unordered_map<Position, uint32_t, PositionHash> welded;
	Position lo {INFINITY, INFINITY, INFINITY}, hi {-INFINITY, -INFINITY, -INFINITY};
	for (const auto v: indices) {
		if (v >= positions.size()) return {};
		if (point[v] != None) continue;
		auto p = positions[v];
		if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return {};
		p.x += 0.0f, p.y += 0.0f, p.z += 0.0f; // -0 and 0 are one position
		const auto [entry, added] = welded.try_emplace(p, static_cast<uint32_t>(at.size()));
		if (added) at.push_back(p);
		point[v] = entry->second;
		lo       = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
		hi       = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
	}

	std::vector<uint32_t> out;
	out.reserve(indices.size());
	double edge_sum = 0;
	for (size_t i = 0; i < indices.size(); i += 3) {
		const std::array<uint32_t, 3> t {indices[i], indices[i + 1], indices[i + 2]};
		const std::array<uint32_t, 3> p {point[t[0]], point[t[1]], point[t[2]]};
		if (p[0] == p[1] || p[1] == p[2] || p[0] == p[2]) continue;
		out.insert(out.end(), t.begin(), t.end());
		for (int e = 0; e < 3; e++) edge_sum += Length(Sub(at[p[e]], at[p[(e + 1) % 3]]));
	}
	if (out.empty()) return {};
	const float  extent = std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z});
	const double limit  = std::min<double>(extent * options.relative_error,
	                                       edge_sum / static_cast<double>(out.size()) * options.edge_error);

	// Per point: the square of the limit within its connected piece.
	std::vector<double> limit2(at.size());
	{
		std::vector<uint32_t> root(at.size());
		for (uint32_t p = 0; p < root.size(); p++) root[p] = p;
		const auto find = [&](uint32_t p) {
			while (root[p] != p) p = root[p] = root[root[p]];
			return p;
		};
		for (size_t i = 0; i < out.size(); i += 3) {
			const auto a = find(point[out[i]]);
			root[find(point[out[i + 1]])] = a;
			root[find(point[out[i + 2]])] = find(a);
		}
		std::vector<Position> low(at.size(), {INFINITY, INFINITY, INFINITY}), high(at.size(), {-INFINITY, -INFINITY, -INFINITY});
		for (uint32_t p = 0; p < at.size(); p++) {
			auto &l = low[find(p)], &h = high[find(p)];
			l = {std::min(l.x, at[p].x), std::min(l.y, at[p].y), std::min(l.z, at[p].z)};
			h = {std::max(h.x, at[p].x), std::max(h.y, at[p].y), std::max(h.z, at[p].z)};
		}
		for (uint32_t p = 0; p < at.size(); p++) {
			const auto  &l = low[find(p)], &h = high[find(p)];
			const double piece = std::max({h.x - l.x, h.y - l.y, h.z - l.z});
			const double own   = std::min(limit, piece * options.piece_error);
			limit2[p]          = piece < extent * options.whole_piece ? -1.0 : own * own; // -1: no collapse
		}
	}

	if (options.drop_pieces > 0) {
		std::vector<uint32_t> root(at.size()), number(at.size(), None);
		for (uint32_t p = 0; p < root.size(); p++) root[p] = p;
		const auto find = [&](uint32_t p) {
			while (root[p] != p) p = root[p] = root[root[p]];
			return p;
		};
		for (size_t i = 0; i < out.size(); i += 3) {
			root[find(point[out[i + 1]])] = find(point[out[i]]);
			root[find(point[out[i + 2]])] = find(point[out[i]]);
		}
		uint32_t pieces = 0;
		for (size_t i = 0; i < out.size(); i += 3) {
			if (auto& n = number[find(point[out[i]])]; n == None) n = pieces++;
		}
		if (pieces >= 64) {
			// The golden ratio spreads what is kept evenly over neighbours in the list.
			const auto dropped = [&](uint32_t n) {
				const double at_n = n * 0.6180339887498949;
				return at_n - std::floor(at_n) < options.drop_pieces;
			};
			size_t kept = 0;
			for (size_t i = 0; i < out.size(); i += 3) {
				if (dropped(number[find(point[out[i]])])) continue;
				for (size_t k = 0; k < 3; k++) out[kept + k] = out[i + k];
				kept += 3;
			}
			out.resize(kept);
			if (out.empty()) return {};
		}
	}

	std::vector<Quadric> quadrics(at.size());
	for (size_t i = 0; i < out.size(); i += 3) {
		const auto a = point[out[i]], b = point[out[i + 1]], c = point[out[i + 2]];
		auto       n    = Cross(Sub(at[b], at[a]), Sub(at[c], at[a]));
		const auto area = Length(n);
		if (area <= 0) continue;
		n = {n.x / area, n.y / area, n.z / area};
		for (const auto p: {a, b, c}) quadrics[p].AddPlane(n, -Dot(n, at[a]), area);
	}

	enum : uint8_t { Inner, Border, Locked };
	std::vector<uint8_t>  kind(at.size());
	std::vector<uint32_t> first(at.size() + 1), corners, move(at.size());
	std::vector<uint8_t>  touched(at.size());
	std::vector<uint32_t> become(positions.size());
	struct Edge {
		uint32_t a, b;
		bool     operator<(const Edge& o) const { return a != o.a ? a < o.a : b < o.b; }
		bool     operator==(const Edge&) const = default;
	};
	struct Candidate {
		double   error;
		uint32_t from, to;
	};
	std::vector<Edge>      edges;
	std::vector<Candidate> candidates;
	bool                   border_planes = false;

	for (uint32_t pass = 0; pass < options.max_passes; pass++) {
		// Directed edges; one without its opposite is a border, a repeated one is not a surface.
		edges.clear();
		for (size_t i = 0; i < out.size(); i += 3) {
			for (int e = 0; e < 3; e++) edges.push_back({point[out[i + e]], point[out[i + (e + 1) % 3]]});
		}
		std::sort(edges.begin(), edges.end());
		std::ranges::fill(kind, Inner);
		const auto has = [&](uint32_t a, uint32_t b) { return std::binary_search(edges.begin(), edges.end(), Edge {a, b}); };
		std::vector<uint8_t> open_edges(at.size());
		for (size_t i = 0; i < edges.size(); i++) {
			const auto& e = edges[i];
			if (i != 0 && edges[i - 1] == e) kind[e.a] = kind[e.b] = Locked;
			if (!has(e.b, e.a)) {
				for (const auto p: {e.a, e.b}) {
					if (kind[p] == Inner) kind[p] = Border;
					if (open_edges[p] < 3) open_edges[p]++;
				}
			}
		}
		for (size_t p = 0; p < at.size(); p++) {
			if (open_edges[p] > 2) kind[p] = Locked; // borders meet here
		}
		// Corners around every point.
		std::ranges::fill(first, 0u);
		for (const auto v: out) first[point[v] + 1]++;
		for (size_t p = 0; p < at.size(); p++) first[p + 1] += first[p];
		corners.resize(out.size());
		{
			auto next = first;
			for (uint32_t i = 0; i < out.size(); i++) corners[next[point[out[i]]]++] = i;
		}
		if (!border_planes) {
			// A plane through every border edge, upright on its triangle, holds the outline.
			border_planes = true;
			for (size_t i = 0; i < out.size(); i += 3) {
				for (int e = 0; e < 3; e++) {
					const auto a = point[out[i + e]], b = point[out[i + (e + 1) % 3]], c = point[out[i + (e + 2) % 3]];
					if (has(b, a)) continue;
					const auto along = Sub(at[b], at[a]);
					auto       n     = Cross(along, Cross(along, Sub(at[c], at[a])));
					const auto len   = Length(n);
					if (len <= 0) continue;
					n = {n.x / len, n.y / len, n.z / len};
					for (const auto p: {a, b}) quadrics[p].AddPlane(n, -Dot(n, at[a]), 10.0 * Dot(along, along));
				}
			}
		}

		candidates.clear();
		const auto consider = [&](uint32_t from, uint32_t to, bool border_edge) {
			if (kind[from] == Locked || (kind[from] == Border && !border_edge)) return;
			auto q = quadrics[from];
			q.Add(quadrics[to]);
			const auto error = q.Error(at[to]);
			if (error <= limit2[from]) candidates.push_back({error, from, to});
		};
		for (size_t i = 0; i < edges.size(); i++) {
			const auto& e = edges[i];
			if (i != 0 && edges[i - 1] == e) continue;
			const bool border = !has(e.b, e.a);
			if (!border && e.a > e.b) continue; // seen as (b, a)
			consider(e.a, e.b, border);
			consider(e.b, e.a, border);
		}
		std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
			return a.error != b.error ? a.error < b.error : (a.from != b.from ? a.from < b.from : a.to < b.to);
		});

		for (uint32_t p = 0; p < move.size(); p++) move[p] = p;
		for (uint32_t v = 0; v < become.size(); v++) become[v] = v;
		std::ranges::fill(touched, uint8_t {0});
		size_t collapsed = 0;
		for (const auto& candidate: candidates) {
			const auto from = candidate.from, to = candidate.to;
			if (touched[from] || touched[to]) continue;
			const std::span<const uint32_t> around {corners.data() + first[from], first[from + 1] - first[from]};
			// Every attribute variant at `from` needs a neighbour at `to` in a common triangle.
			std::array<std::pair<uint32_t, uint32_t>, 8> variants;
			uint32_t                                     variant_count = 0;
			bool                                         possible      = true;
			for (const auto corner: around) {
				const auto base = corner - corner % 3;
				const auto v    = out[corner];
				auto       it   = std::find_if(variants.begin(), variants.begin() + variant_count,
				                               [&](const auto& entry) { return entry.first == v; });
				if (it == variants.begin() + variant_count) {
					if (variant_count == variants.size()) {
						possible = false;
						break;
					}
					*it = {v, None};
					variant_count++;
				}
				for (int k = 0; k < 3 && it->second == None; k++) {
					if (point[out[base + k]] == to) it->second = out[base + k];
				}
			}
			for (uint32_t i = 0; i < variant_count; i++) possible = possible && variants[i].second != None;
			// No remaining triangle may turn over.
			for (size_t i = 0; possible && i < around.size(); i++) {
				const auto corner = around[i], base = corner - corner % 3, k = corner % 3;
				const auto b = move[point[out[base + (k + 1) % 3]]], c = move[point[out[base + (k + 2) % 3]]];
				if (b == to || c == to || b == c) continue;
				const auto side = Sub(at[c], at[b]);
				const auto n0 = Cross(side, Sub(at[from], at[b])), n1 = Cross(side, Sub(at[to], at[b]));
				possible = Dot(n0, n1) > options.turn_cosine * Length(n0) * Length(n1);
			}
			if (!possible) continue;
			for (uint32_t i = 0; i < variant_count; i++) become[variants[i].first] = variants[i].second;
			move[from] = to;
			quadrics[to].Add(quadrics[from]);
			touched[from] = touched[to] = 1;
			collapsed++;
		}
		if (collapsed == 0) break;
		size_t kept = 0;
		for (size_t i = 0; i < out.size(); i += 3) {
			const std::array<uint32_t, 3> t {become[out[i]], become[out[i + 1]], become[out[i + 2]]};
			if (point[t[0]] == point[t[1]] || point[t[1]] == point[t[2]] || point[t[0]] == point[t[2]]) continue;
			std::ranges::copy(t, out.begin() + static_cast<ptrdiff_t>(kept));
			kept += 3;
		}
		const bool slow = kept * 100 > out.size() * 98;
		out.resize(kept);
		if (slow) break;
	}
	return out.size() < indices.size() ? out : std::vector<uint32_t> {};
}

// The same for several lists that draw one surface: corner i of every list lies at corners[i]. Each
// gets the same triangles in the same order, so that passes which compare depths still agree.
// Empty when nothing could be removed.
inline std::vector<std::vector<uint32_t>> DecimateTogether(std::span<const std::vector<uint32_t>> lists,
                                                           std::span<const Position> corners,
                                                           const Options& options) {
	if (lists.empty()) return {};
	for (const auto& list: lists) {
		if (list.size() != corners.size()) return {};
	}
	// A joint vertex for every combination of the lists' vertices; source[j] is a corner that has it.
	std::vector<uint32_t> joint(corners.size()), source;
	for (const auto& list: lists) {
		std::unordered_map<uint64_t, uint32_t> ids;
		source.clear();
		for (uint32_t i = 0; i < corners.size(); i++) {
			const auto [entry, added] =
			    ids.try_emplace(uint64_t {joint[i]} << 32u | list[i], static_cast<uint32_t>(source.size()));
			if (added) source.push_back(i);
			joint[i] = entry->second;
		}
	}
	std::vector<Position> positions(source.size());
	for (size_t j = 0; j < source.size(); j++) positions[j] = corners[source[j]];
	const auto reduced = Decimate(joint, positions, options);
	if (reduced.empty()) return {};
	std::vector<std::vector<uint32_t>> out(lists.size(), std::vector<uint32_t>(reduced.size()));
	for (size_t k = 0; k < lists.size(); k++) {
		for (size_t i = 0; i < reduced.size(); i++) out[k][i] = lists[k][source[reduced[i]]];
	}
	return out;
}

// Vertex shader runs per triangle with a first-in-first-out vertex cache of `size` entries.
inline float CacheMissRatio(std::span<const uint32_t> indices, uint32_t vertices, uint32_t size) {
	std::vector<uint32_t> stamp(vertices);
	uint32_t              now = size + 1u, misses = 0;
	for (const auto v: indices) {
		if (now - stamp[v] <= size) continue;
		stamp[v] = now++;
		misses++;
	}
	return indices.empty() ? 0.0f : 3.0f * static_cast<float>(misses) / static_cast<float>(indices.size());
}

// The same triangles, each with its corners in the same order, sorted for a vertex cache of `size`
// entries (Sander, Nehab, Barczak: "Fast triangle reordering for vertex locality"). Every index
// must be below `vertices`; the size of the list must be a multiple of three.
inline std::vector<uint32_t> Reorder(std::span<const uint32_t> indices, uint32_t vertices, uint32_t size) {
	std::vector<uint32_t> first(size_t {vertices} + 1u), triangles(indices.size()), live(vertices), stamp(vertices);
	for (const auto v: indices) live[v]++;
	for (uint32_t v = 0; v < vertices; v++) first[v + 1u] = first[v] + live[v];
	{
		auto next = first;
		for (uint32_t i = 0; i < indices.size(); i++) triangles[next[indices[i]]++] = i / 3u;
	}
	std::vector<uint8_t>  emitted(indices.size() / 3u);
	std::vector<uint32_t> out, dead_ends, candidates;
	out.reserve(indices.size());
	uint32_t now = size + 1u, cursor = 0;
	int64_t  fan = -1;
	const auto next_vertex = [&]() -> int64_t {
		int64_t  best = -1;
		uint32_t best_age = 0;
		for (const auto v: candidates) {
			if (live[v] == 0) continue;
			const auto age = now - stamp[v];
			// Still in the cache after its remaining triangles were drawn.
			const auto priority = age + 2u * live[v] <= size ? age + 1u : 1u;
			if (best < 0 || priority > best_age) best = v, best_age = priority;
		}
		if (best >= 0) return best;
		while (!dead_ends.empty()) {
			const auto v = dead_ends.back();
			dead_ends.pop_back();
			if (live[v] != 0) return v;
		}
		for (; cursor < vertices; cursor++) {
			if (live[cursor] != 0) return cursor;
		}
		return -1;
	};
	while ((fan = next_vertex()) >= 0) {
		candidates.clear();
		for (auto i = first[fan]; i < first[fan + 1]; i++) {
			const auto triangle = triangles[i];
			if (emitted[triangle] != 0) continue;
			emitted[triangle] = 1;
			for (uint32_t k = 0; k < 3; k++) {
				const auto v = indices[size_t {triangle} * 3u + k];
				out.push_back(v);
				dead_ends.push_back(v);
				candidates.push_back(v);
				live[v]--;
				if (now - stamp[v] > size) stamp[v] = now++;
			}
		}
	}
	return out;
}

} // namespace Libs::Graphics::MeshDecimate

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_MESHDECIMATE_H_
