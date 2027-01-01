#include "SinisterHistory.hpp"

#include <windows.h>

#include <fstream>
#include <mutex>
#include <sstream>

#include "../../app/Config.hpp"
#include "../../common/Http.hpp"
#include "../../common/Json.hpp"

namespace {

std::mutex& historyMutex() {
    static std::mutex mutex;
    return mutex;
}

std::string pathOrDefault(const std::string& path) {
    return path.empty() ? sinister_history::defaultPath() : path;
}

constexpr std::size_t kMaxSightings = 200;

std::vector<SinisterSighting> readSightings(const std::string& file) {
    std::vector<SinisterSighting> sightings;
    if (file.empty()) return sightings;

    std::ifstream in(http::toWide(file).c_str(), std::ios::binary);
    if (!in) return sightings;
    std::stringstream buffer;
    buffer << in.rdbuf();

    json::Value root;
    if (!json::parse(buffer.str(), root) || !root.is_object()) return sightings;
    for (const json::Value& item : root["entries"].items()) {
        if (!item.is_object()) continue;
        SinisterSighting sighting;
        sighting.atEpochMs = item["atEpochMs"].as_int(0);
        if (sighting.atEpochMs <= 0) continue;
        sighting.account = item["account"].as_string();
        sighting.userId = item["userId"].as_string();
        sighting.jobId = item["jobId"].as_string();
        sighting.placeId = item["placeId"].as_string();
        // Records from before v1.0.3 were all Sinister S.
        if (item["npc"].as_string() == sinisterNpcName(SinisterNpc::P)) {
            sighting.npc = SinisterNpc::P;
        }
        sightings.push_back(std::move(sighting));
        if (sightings.size() >= kMaxSightings) break;
    }
    return sightings;
}

}  // namespace

std::string discordSnowflake(const std::string& raw) {
    std::string digits;
    digits.reserve(raw.size());
    for (unsigned char c : raw) {
        if (c >= '0' && c <= '9') digits.push_back(static_cast<char>(c));
    }
    if (digits.size() > 22) digits.resize(22);
    return digits;
}

SinisterPing sinisterPing(const std::string& roleId, const std::string& userId) {
    SinisterPing ping;
    const std::string role = discordSnowflake(roleId);
    const std::string user = discordSnowflake(userId);
    if (!user.empty()) {
        ping.content = "<@" + user + ">";
        ping.userIds.push_back(user);
    }
    if (!role.empty()) {
        if (!ping.content.empty()) ping.content += " ";
        ping.content += "<@&" + role + ">";
        ping.roleIds.push_back(role);
    }
    return ping;
}

namespace sinister_history {

std::string defaultPath() {
    const std::string directory = Config::configDir();
    if (directory.empty()) return {};
    return directory + "\\sinister-history.json";
}

std::vector<SinisterSighting> load(const std::string& path) {
    std::lock_guard<std::mutex> lock(historyMutex());
    return readSightings(pathOrDefault(path));
}

bool append(const SinisterSighting& sighting, const std::string& path) {
    if (sighting.atEpochMs <= 0) return false;
    std::lock_guard<std::mutex> lock(historyMutex());
    const std::string file = pathOrDefault(path);
    if (file.empty()) return false;

    std::vector<SinisterSighting> sightings = readSightings(file);
    sightings.insert(sightings.begin(), sighting);
    if (sightings.size() > kMaxSightings) {
        sightings.resize(kMaxSightings);
    }

    json::Value entries(json::Array{});
    for (const SinisterSighting& item : sightings) {
        json::Value entry;
        entry.set("atEpochMs", item.atEpochMs);
        entry.set("account", item.account);
        entry.set("userId", item.userId);
        entry.set("jobId", item.jobId);
        entry.set("placeId", item.placeId);
        entry.set("npc", sinisterNpcName(item.npc));
        entries.push_back(std::move(entry));
    }
    json::Value root;
    root.set("entries", std::move(entries));

    const std::wstring wideFile = http::toWide(file);
    const size_t slash = wideFile.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        CreateDirectoryW(wideFile.substr(0, slash).c_str(), nullptr);
    }
    return Config::writeFileAtomically(file, root.dump());
}

bool clear(const std::string& path) {
    std::lock_guard<std::mutex> lock(historyMutex());
    const std::string file = pathOrDefault(path);
    if (file.empty()) return false;
    json::Value root;
    root.set("entries", json::Value(json::Array{}));
    return Config::writeFileAtomically(file, root.dump());
}

}  // namespace sinister_history
