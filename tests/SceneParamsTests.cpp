// The scene settings rewriter (loader/sceneParams.h) on made-up files.
#include "loader/sceneParams.h"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <string>

using namespace Loader::SceneParams;

namespace {

#define CHECK(condition)                                                                           \
	do {                                                                                           \
		if (!(condition)) {                                                                        \
			std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                   \
			std::exit(1);                                                                          \
		}                                                                                          \
	} while (false)

constexpr const char* kFile = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\r\n\r\n<Scene>\r\n"
                              "\t<Fog>\r\n\t\t<Near>\r\n\t\t\t<Color>1.0 0.5 0.25 1.0</Color>\r\n\t\t\t<Enable>1</Enable>\r\n\t\t</Near>\r\n"
                              "\t\t<!-- <Far> is not here -->\r\n\t\t<Enable>0</Enable>\r\n\t</Fog>\r\n"
                              "\t<Lod>\r\n\t\t<Distance0>15.0</Distance0>\r\n\t</Lod>\r\n\t<Empty />\r\n\t<Mode/>\r\n"
                              "\t<MapSize>2048</MapSize>\r\n</Scene>\r\n";

std::string Must(const char* xml, const char* settings) {
	const auto text = Apply(xml, Parse(settings));
	CHECK(text.has_value());
	return *text;
}

void ParsesSettings() {
	const auto settings = Parse(" A_B=1 ;C=0.5 1 2;;bad;=3;D=;E_=1;_F=1;G__H=1;I=<x>;J=-1.5");
	CHECK(settings.size() == 3);
	CHECK((settings[0] == Setting {"A_B", "1"}) && (settings[1] == Setting {"C", "0.5 1 2"}) && (settings[2] == Setting {"J", "-1.5"}));
	CHECK(Parse("").empty());
}

void FindsValues() {
	CHECK(Find(kFile, "Fog_Near_Color") == "1.0 0.5 0.25 1.0");
	CHECK(Find(kFile, "Fog_Near_Enable") == "1" && Find(kFile, "Fog_Enable") == "0");
	CHECK(Find(kFile, "Lod_Distance0") == "15.0" && Find(kFile, "MapSize") == "2048");
	CHECK(Find(kFile, "Empty") == "" && Find(kFile, "Mode") == "");
	CHECK(!Find(kFile, "Fog") && !Find(kFile, "Fog_Far") && !Find(kFile, "Lod_Distance1") && !Find(kFile, "Scene_MapSize"));
}

void ReplacesAndAdds() {
	CHECK(Must(kFile, "") == kFile);
	auto text = Must(kFile, "Lod_Distance0=5");
	CHECK(Find(text, "Lod_Distance0") == "5" && text.size() == std::string(kFile).size() - 3);
	text = Must(kFile, "Fog_Enable=1;Lod_Distance1=7;Lod_Distance2=9;Occlusion=1;Shadow_Sun_Maps=2;Shadow_Sun_Far=30;Empty_Sub_Value=4;Mode=Fast");
	CHECK(Find(text, "Fog_Enable") == "1" && Find(text, "Fog_Near_Enable") == "1");
	CHECK(Find(text, "Lod_Distance0") == "15.0" && Find(text, "Lod_Distance1") == "7" && Find(text, "Lod_Distance2") == "9");
	CHECK(Find(text, "Occlusion") == "1" && Find(text, "Shadow_Sun_Maps") == "2" && Find(text, "Shadow_Sun_Far") == "30");
	CHECK(Find(text, "Empty_Sub_Value") == "4" && Find(text, "Mode") == "Fast" && Find(text, "MapSize") == "2048");
	CHECK(text.find("<Shadow>") == text.rfind("<Shadow>") && text.find("<Lod>") == text.rfind("<Lod>")); // no second group
	CHECK(Must(text.c_str(), "Mode=Fast") == text);
	// Limits only lower what is there.
	CHECK(Must(kFile, "MapSize<=4096;Lod_Distance0<=15;Shadow_Far<=30;Fog<=1") == kFile);
	CHECK(Find(Must(kFile, "Lod_Distance0<=9.5"), "Lod_Distance0") == "9.5");
}

void LeavesOtherFilesAlone() {
	for (const char* bad: {"", "plain text", "<a><b></a></b>", "<a>", "<a></a><b></b>", "</a>", "<a", "<a><!-- </a>", "< a></ a>"}) {
		CHECK(!Apply(bad, Parse("x=1")));
		CHECK(!Find(bad, "x"));
	}
	CHECK(!Apply(kFile, Parse("Fog=1"))); // a group is not a value
}

// Random trees and settings against a map of all values.
void RandomFiles() {
	std::mt19937 random(5);
	const char*  names[] = {"A", "B", "C", "Dd", "E1"};
	for (int round = 0; round < 3000; round++) {
		std::map<std::string, std::string> values;
		std::string                        xml  = "<Root>";
		const auto                         fill = [&](auto&& self, const std::string& path, int depth) -> void {
            for (const char* name: names) {
                if (random() % 3 == 0) continue;
                const auto full = path.empty() ? std::string(name) : path + "_" + name;
                if (random() % 4 == 0) xml += "\r\n\t";
                if (depth < 3 && random() % 3 == 0) {
                    const auto before = xml.size();
                    xml += "<" + std::string(name) + ">";
                    const auto inside = values.size();
                    self(self, full, depth + 1);
                    if (values.size() == inside) {
                        xml.resize(before);
                    } else {
                        xml += "</" + std::string(name) + ">";
                    }
                } else {
                    values[full] = std::to_string(random() % 100);
                    xml += "<" + std::string(name) + ">" + values[full] + "</" + name + ">";
                }
            }
		};
		fill(fill, "", 0);
		xml += "</Root>\r\n";
		std::vector<Setting> settings;
		for (int i = 0; i < 6; i++) {
			std::string name = names[random() % 5];
			for (auto more = random() % 3; more > 0; more--) name += std::string("_") + names[random() % 5];
			// Not a group, and nothing below a value: neither has a meaning in such a file.
			bool usable = true;
			for (const auto& [full, value]: values) {
				usable = usable && !full.starts_with(name + "_") && !name.starts_with(full + "_");
			}
			if (!usable) continue;
			settings.push_back({.name = name, .value = std::to_string(100 + random() % 100)});
			values[name] = settings.back().value;
		}
		const auto text = Apply(xml, settings);
		CHECK(text.has_value());
		for (const auto& [name, value]: values) CHECK(Find(*text, name) == value);
	}
}

} // namespace

int main() {
	ParsesSettings();
	FindsValues();
	ReplacesAndAdds();
	LeavesOtherFilesAlone();
	RandomFiles();
	std::puts("scene params: ok");
	return 0;
}
