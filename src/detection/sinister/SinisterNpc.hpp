#pragma once

#include <cctype>
#include <string>

enum class SinisterNpc { None, S, P };

constexpr const char* sinisterNpcName(SinisterNpc npc) {
    switch (npc) {
    case SinisterNpc::S: return "Sinister S.";
    case SinisterNpc::P: return "Sinister P.";
    case SinisterNpc::None: return "";
    }
    return "";
}

constexpr const char* sinisterNpcBiome(SinisterNpc npc) {
    switch (npc) {
    case SinisterNpc::S: return "GRAVEYARD";
    case SinisterNpc::P: return "PUMPKIN MOON";
    case SinisterNpc::None: return "";
    }
    return "";
}

inline SinisterNpc sinisterNpcForBiome(const std::string& biome) {
    std::string key;
    key.reserve(biome.size());
    for (unsigned char c : biome) {
        if (!std::isspace(c)) key.push_back(static_cast<char>(std::toupper(c)));
    }
    if (key == "GRAVEYARD") return SinisterNpc::S;
    if (key == "PUMPKINMOON") return SinisterNpc::P;
    return SinisterNpc::None;
}
