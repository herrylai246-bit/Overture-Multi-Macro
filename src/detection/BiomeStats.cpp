#include "BiomeStats.hpp"

#include <windows.h>

#include <fstream>
#include <sstream>

#include "../app/Config.hpp"
#include "../common/Http.hpp"
#include "../common/Json.hpp"

namespace biome_stats {
namespace {

std::string pathOrDefault(const std::string& path) {
    return path.empty() ? defaultPath() : path;
}

}  // namespace

std::string defaultPath() {
    const std::string directory = Config::configDir();
    if (directory.empty()) return {};
    return directory + "\\biome-stats.json";
}

std::map<std::string, int> load(const std::string& path) {
    std::map<std::string, int> counts;
    const std::string file = pathOrDefault(path);
    if (file.empty()) return counts;

    std::ifstream in(http::toWide(file).c_str(), std::ios::binary);
    if (!in) return counts;
    std::stringstream buffer;
    buffer << in.rdbuf();

    json::Value root;
    if (!json::parse(buffer.str(), root) || !root.is_object()) return counts;
    const json::Value& stored = root["counts"];
    if (!stored.is_object()) return counts;
    for (const auto& entry : stored.fields()) {
        if (entry.first.empty()) continue;
        const int value = static_cast<int>(entry.second.as_int(0));
        if (value > 0) counts[entry.first] = value;
    }
    return counts;
}

bool save(const std::map<std::string, int>& counts, const std::string& path) {
    const std::string file = pathOrDefault(path);
    if (file.empty()) return false;
    const std::wstring wideFile = http::toWide(file);
    const size_t slash = wideFile.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        CreateDirectoryW(wideFile.substr(0, slash).c_str(), nullptr);
    }

    json::Value stored;
    for (const auto& entry : counts) {
        if (entry.first.empty() || entry.second <= 0) continue;
        stored.set(entry.first, entry.second);
    }
    json::Value root;
    root.set("counts", stored);

    std::ofstream out(http::toWide(file).c_str(),
                      std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << root.dump();
    return true;
}

bool add(const std::string& biome, int delta, const std::string& path) {
    if (biome.empty() || delta == 0) return false;
    auto counts = load(path);
    counts[biome] += delta;
    if (counts[biome] <= 0) counts.erase(biome);
    return save(counts, path);
}

bool reset(const std::string& path) {
    return save({}, path);
}

}  // namespace biome_stats
