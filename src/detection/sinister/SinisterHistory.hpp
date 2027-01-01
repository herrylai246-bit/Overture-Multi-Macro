#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "SinisterNpc.hpp"

// One inferred Halloween NPC. The list is newest first and capped.
struct SinisterSighting {
    int64_t atEpochMs = 0;
    std::string account;
    std::string userId;
    std::string jobId;
    std::string placeId;
    SinisterNpc npc = SinisterNpc::S;
};

// Discord mention built from optional role and user snowflakes.
// Empty ids produce no content, so the embed is sent without a ping.
struct SinisterPing {
    std::string content;
    std::vector<std::string> userIds;
    std::vector<std::string> roleIds;
};

// Keeps digits only. "<@&123>" and "<@123>" both become "123".
std::string discordSnowflake(const std::string& raw);

SinisterPing sinisterPing(const std::string& roleId, const std::string& userId);

namespace sinister_history {

std::string defaultPath();
std::vector<SinisterSighting> load(const std::string& path = {});
// Inserts at the front. Returns false when the file cannot be written.
bool append(const SinisterSighting& sighting, const std::string& path = {});
bool clear(const std::string& path = {});

}  // namespace sinister_history
