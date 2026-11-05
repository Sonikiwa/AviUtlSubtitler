#pragma once
#include <string>
#include <sstream>
#include <vector>
#include <stdexcept>
#include <algorithm>

// Native AviUtl2 .object aliases; preserve effect values while removing the
// source object's text, layer, frame range and grouping metadata.
inline std::string normalize_subtitle_style(std::string source) {
    if (source.compare(0, 3, "\xef\xbb\xbf") == 0) source.erase(0, 3);
    if (source.find('\0') != std::string::npos)
        throw std::runtime_error("UTF-8形式の.objectファイルを選択してください。");
    struct Effect { std::string body; bool text = false; };
    std::vector<Effect> effects;
    std::istringstream input(source);
    std::string line, root;
    int current = -1, text_count = 0;
    bool drawing = false;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == ';') continue;
        if (line.front() == '[' && line.back() == ']') {
            std::string section = line.substr(1, line.size() - 2);
            auto dot = section.find('.');
            if (dot == std::string::npos) {
                if (!root.empty() || (section != "Object" && section != "0"))
                    throw std::runtime_error("テキスト1個だけを保存した.objectを選択してください。");
                root = section; current = -1;
            } else {
                std::string suffix = section.substr(dot + 1);
                if (root.empty() || section.substr(0, dot) != root || suffix.empty() ||
                    !std::all_of(suffix.begin(), suffix.end(), [](char c) { return c >= '0' && c <= '9'; }) ||
                    suffix != std::to_string(effects.size()))
                    throw std::runtime_error("オブジェクトのエフェクト構成が不正です。");
                effects.emplace_back(); current = static_cast<int>(effects.size()) - 1;
            }
            continue;
        }
        if (root.empty()) throw std::runtime_error("AviUtl2の.object形式ではありません。");
        if (current < 0) {
            if (line.rfind("frame=", 0) == 0 && std::count(line.begin(), line.end(), ',') > 1)
                throw std::runtime_error("プリセット保存には中間点のないテキストを選択してください。");
            continue;
        }
        auto& effect = effects[current];
        if (line == "effect.name=テキスト") { effect.text = true; ++text_count; }
        if (line == "effect.name=標準描画") drawing = true;
        // effect.name always precedes its setting values in SDK-produced aliases.
        if (effect.text && line.rfind("テキスト=", 0) == 0) continue;
        if (effect.text && line.rfind("オブジェクトの長さを自動調節=", 0) == 0) continue;
        effect.body += line + "\n";
    }
    if (text_count != 1) throw std::runtime_error("テキストオブジェクト1個を選択してください。");
    if (!drawing) effects.push_back({"effect.name=標準描画\n"});
    std::string output = "[Object]\n";
    for (size_t i = 0; i < effects.size(); ++i) {
        output += "[Object." + std::to_string(i) + "]\n" + effects[i].body;
        if (effects[i].text) output += "テキスト=字幕\nオブジェクトの長さを自動調節=0\n";
    }
    return output;
}
