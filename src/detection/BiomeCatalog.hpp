#pragma once
#include <string>
#include <vector>

// Sol's RNG wiki groups weather into biomes, rare biomes, and event biomes.
// Time and developer-only realms are not part of this list: a future biome
// picker can reuse it without dropping junk entries.
enum class BiomeKind {
    Biome,
    Rare,
    Event,
};

struct BiomeProfile {
    std::string name;
    int discordColor = 0xFFFFFF;
    // True only for BiomeKind::Rare. Controls the rare alert and capture.
    bool rare = false;
    BiomeKind kind = BiomeKind::Biome;
    // Discord mass mentions are an explicit policy, independent of rarity.
    bool pingEveryone = false;
};

namespace BiomeCatalog {

// Canonical biomes, rare biomes, and event biomes. Weather tables list every
// row, including ones whose count is still zero.
const std::vector<BiomeProfile>& profiles();

// Same vector as profiles(). The future biome picker should call this so it
// cannot drift onto a second, junk-filled list.
const std::vector<BiomeProfile>& pickerProfiles();

// Case-insensitive lookup. Known aliases (SANDSTORM / SAND STORM, and the
// same kind of spacing difference for other multi-word biomes) collapse to
// one canonical profile so counts and toggles do not split. Unknown names
// pass through so a newly added in-game biome is still reported.
BiomeProfile forName(const std::string& name);

// Default set of biome names to monitor.
std::vector<std::string> defaultBiomeNames();

bool isRare(const std::string& name);

} // namespace BiomeCatalog
