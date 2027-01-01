#pragma once

#include <map>
#include <string>

namespace biome_stats {

std::string defaultPath();
std::map<std::string, int> load(const std::string& path = {});
bool save(const std::map<std::string, int>& counts, const std::string& path = {});
bool add(const std::string& biome, int delta = 1, const std::string& path = {});
bool reset(const std::string& path = {});

}  // namespace biome_stats
