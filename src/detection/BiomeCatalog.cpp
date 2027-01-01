#include "BiomeCatalog.hpp"

#include <algorithm>
#include <map>

namespace {

std::string upper(const std::string& s) {
    std::string out = s;
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return out;
}

BiomeProfile makeProfile(const char* name, int color, BiomeKind kind,
                         bool pingEveryone = false) {
    BiomeProfile profile;
    profile.name = name;
    profile.discordColor = color;
    profile.kind = kind;
    profile.rare = kind == BiomeKind::Rare;
    profile.pingEveryone = pingEveryone;
    return profile;
}

} // namespace

namespace BiomeCatalog {

const std::vector<BiomeProfile>& profiles() {
    // Colors for the original rows match the Android macro so both clients
    // post the same Discord embeds. Rare alert groups are set by the macro.
    static const std::vector<BiomeProfile> kProfiles = {
        // Biomes, alphabetical.
        makeProfile("CORRUPTION", 0x6D32A8, BiomeKind::Biome),
        makeProfile("HEAVEN", 0xFFE8A0, BiomeKind::Biome),
        makeProfile("HELL", 0xFF4719, BiomeKind::Biome),
        makeProfile("LOST FOREST", 0x1F7A4D, BiomeKind::Biome),
        makeProfile("NORMAL", 0xFFFFFF, BiomeKind::Biome),
        makeProfile("NULL", 0x838383, BiomeKind::Biome),
        makeProfile("RAINY", 0x027CBD, BiomeKind::Biome),
        makeProfile("SAND STORM", 0x8F7057, BiomeKind::Biome),
        makeProfile("SINGULARITY", 0x6B1818, BiomeKind::Biome),
        makeProfile("SNOWY", 0xDCEFF9, BiomeKind::Biome),
        makeProfile("STARFALL", 0x011AB7, BiomeKind::Biome),
        makeProfile("THE RADIANT FOREST", 0xD6F58A, BiomeKind::Biome),
        makeProfile("WINDY", 0xF2F6FF, BiomeKind::Biome),
        // The original three rare alerts explicitly allow a mass mention.
        makeProfile("CYBERSPACE", 0x0A1A3D, BiomeKind::Rare, true),
        makeProfile("DREAMSPACE", 0xEA9DDA, BiomeKind::Rare, true),
        makeProfile("GLITCHED", 0xBFFF00, BiomeKind::Rare, true),
        // Event biomes.
        makeProfile("AURORA", 0x3DDC97, BiomeKind::Event),
        makeProfile("BLAZING SUN", 0xFF7A18, BiomeKind::Event),
        makeProfile("BLOOD RAIN", 0xB11226, BiomeKind::Event),
        makeProfile("EGGLAND", 0xFFD700, BiomeKind::Event),
        makeProfile("GRAVEYARD", 0x7D8B74, BiomeKind::Event),
        makeProfile("INCINERATOR", 0xFF4D2E, BiomeKind::Event),
        makeProfile("PUMPKIN MOON", 0xF08A24, BiomeKind::Event),
    };
    return kProfiles;
}

const std::vector<BiomeProfile>& pickerProfiles() { return profiles(); }

BiomeProfile forName(const std::string& name) {
    const std::string key = upper(name);

    // Roblox reports both "SAND STORM" and "SANDSTORM". The other entries
    // are the same spacing/article difference for multi-word wiki names.
    static const std::map<std::string, std::string> kAliases = {
        {"SANDSTORM", "SAND STORM"},
        {"LOSTFOREST", "LOST FOREST"},
        {"RADIANT FOREST", "THE RADIANT FOREST"},
        {"RADIANTFOREST", "THE RADIANT FOREST"},
        {"THERADIANTFOREST", "THE RADIANT FOREST"},
        {"BLOODRAIN", "BLOOD RAIN"},
        {"BLAZINGSUN", "BLAZING SUN"},
        {"PUMPKINMOON", "PUMPKIN MOON"},
    };
    const auto alias = kAliases.find(key);
    const std::string resolved = (alias != kAliases.end()) ? alias->second : key;

    for (const auto& profile : profiles()) {
        if (profile.name == resolved) return profile;
    }
    return BiomeProfile{name, 0xFFFFFF, false, BiomeKind::Biome};
}

std::vector<std::string> defaultBiomeNames() {
    std::vector<std::string> names;
    for (const auto& profile : profiles()) names.push_back(profile.name);
    return names;
}

bool isRare(const std::string& name) { return forName(name).rare; }

} // namespace BiomeCatalog
