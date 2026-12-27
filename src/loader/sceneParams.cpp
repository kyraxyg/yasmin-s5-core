#include "loader/sceneParams.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>

namespace Loader::SceneParams {

namespace {

struct Element {
	std::string_view name;
	size_t           begin    = 0; // of the opening tag
	size_t           content  = 0; // after the opening tag
	size_t           end      = 0; // of the content: where the closing tag begins
	size_t           parent   = SIZE_MAX;
	bool             short_form = false; // <name/>
	bool             group    = false;   // has elements inside
};

bool IsSpace(char c) {
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool IsNameChar(char c) {
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == ':';
}

// The elements in the order of their opening tags; empty when the text is not well formed.
std::vector<Element> Scan(std::string_view xml) {
	std::vector<Element> elements;
	std::vector<size_t>  open;
	size_t               at = 0;
	while ((at = xml.find('<', at)) != std::string_view::npos) {
		const auto rest = xml.substr(at);
		if (rest.starts_with("<!--")) {
			const auto end = xml.find("-->", at);
			if (end == std::string_view::npos) return {};
			at = end + 3u;
			continue;
		}
		const auto close = xml.find('>', at);
		if (close == std::string_view::npos) return {};
		if (rest.starts_with("<?") || rest.starts_with("<!")) {
			at = close + 1u;
			continue;
		}
		const bool closing = rest.starts_with("</");
		size_t     from    = at + (closing ? 2u : 1u);
		size_t     to      = from;
		while (to < close && (IsNameChar(xml[to]) || xml[to] == '_')) to++;
		const auto name = xml.substr(from, to - from);
		if (name.empty()) return {};
		if (closing) {
			if (open.empty() || elements[open.back()].name != name) return {};
			elements[open.back()].end = at;
			open.pop_back();
		} else {
			if (open.empty() && !elements.empty()) return {}; // a second root
			const bool short_form = xml[close - 1u] == '/';
			if (!open.empty()) elements[open.back()].group = true;
			elements.push_back({.name       = name,
			                    .begin      = at,
			                    .content    = close + 1u,
			                    .end        = close + 1u,
			                    .parent     = open.empty() ? SIZE_MAX : open.back(),
			                    .short_form = short_form});
			if (!short_form) open.push_back(elements.size() - 1u);
		}
		at = close + 1u;
	}
	if (!open.empty()) return {};
	return elements;
}

std::vector<std::string_view> Split(std::string_view name) {
	std::vector<std::string_view> parts;
	for (size_t at = 0; at <= name.size();) {
		const auto next = std::min(name.find('_', at), name.size());
		parts.push_back(name.substr(at, next - at));
		at = next + 1u;
	}
	return parts;
}

// The element that matches the most parts of the path, and how many it matches (the root matches none).
std::pair<size_t, size_t> Locate(const std::vector<Element>& elements, const std::vector<std::string_view>& path) {
	std::pair<size_t, size_t> best {0, 0};
	std::vector<size_t>       depth(elements.size(), SIZE_MAX); // matched parts, or none
	for (size_t i = 0; i < elements.size(); i++) {
		if (i == 0) {
			depth[i] = 0;
			continue;
		}
		const auto above = depth[elements[i].parent];
		if (above == SIZE_MAX || above >= path.size() || path[above] != elements[i].name) continue;
		depth[i] = above + 1u;
		if (depth[i] > best.second) best = {i, depth[i]};
	}
	return best;
}

bool Plain(std::string_view text, std::string_view more) {
	return !text.empty() && std::ranges::all_of(text, [&](char c) { return IsNameChar(c) || more.find(c) != std::string_view::npos; });
}

} // namespace

std::vector<Setting> Parse(std::string_view text) {
	std::vector<Setting> settings;
	while (!text.empty()) {
		const auto end   = std::min(text.find(';'), text.size());
		auto       entry = text.substr(0, end);
		text.remove_prefix(std::min(end + 1u, text.size()));
		while (!entry.empty() && IsSpace(entry.front())) entry.remove_prefix(1);
		while (!entry.empty() && IsSpace(entry.back())) entry.remove_suffix(1);
		const auto equals = entry.find('=');
		if (equals == std::string_view::npos) continue;
		const bool limit = equals != 0 && entry[equals - 1u] == '<';
		const auto name  = entry.substr(0, equals - (limit ? 1u : 0u));
		const auto value = entry.substr(equals + 1u);
		if (!Plain(name, "_") || name.starts_with('_') || name.ends_with('_') || name.find("__") != std::string_view::npos ||
		    !Plain(value, "_ +")) {
			continue;
		}
		settings.push_back({std::string(name), std::string(value), limit});
	}
	return settings;
}

std::optional<std::string> Find(std::string_view xml, std::string_view name) {
	const auto elements = Scan(xml);
	if (elements.empty()) return std::nullopt;
	const auto path          = Split(name);
	const auto [at, matched] = Locate(elements, path);
	if (matched != path.size() || elements[at].group) return std::nullopt;
	return std::string(xml.substr(elements[at].content, elements[at].end - elements[at].content));
}

std::optional<std::string> Apply(std::string_view xml, std::span<const Setting> settings) {
	std::string text(xml);
	if (Scan(text).empty()) return std::nullopt;
	for (const auto& setting: settings) {
		if (setting.limit) {
			const auto now = Find(text, setting.name);
			if (!now || std::strtod(now->c_str(), nullptr) <= std::strtod(setting.value.c_str(), nullptr)) continue;
		}
		const auto elements      = Scan(text);
		const auto path          = Split(setting.name);
		const auto [at, matched] = Locate(elements, path);
		const auto& element      = elements[at];
		if (matched == path.size() && element.group) return std::nullopt;
		std::string added;
		for (size_t i = matched; i < path.size(); i++) added.append("<").append(path[i]).append(">");
		added += setting.value;
		for (size_t i = path.size(); i > matched; i--) added.append("</").append(path[i - 1u]).append(">");
		if (element.short_form) {
			const std::string name(element.name);
			text.replace(element.begin, element.content - element.begin, "<" + name + ">" + added + "</" + name + ">");
		} else if (matched == path.size()) {
			text.replace(element.content, element.end - element.content, added);
		} else {
			text.insert(element.content, added);
		}
	}
	return text;
}

} // namespace Loader::SceneParams
