#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <windows.h>

#include "RobloxLogWatcher.hpp"

struct RobloxClientInfo {
    std::wstring logPath;
    std::string logName;
    DWORD processId = 0;
    int64_t processCreationFileTime = 0;
    // Creation time of this client’s Player log. A newer file for the same
    // account ends the older Graveyard stretch.
    int64_t logCreatedFileTime = 0;
    uint64_t sessionGeneration = 0;
    JoinInfo join;
    DisconnectEvent lastDisconnect;
    std::string currentBiome;
    uint64_t linesRead = 0;
    uint64_t rpcLinesSeen = 0;
    int64_t lastLineAtMs = 0;
    int64_t lastPolledAtMs = 0;
};

// Discovers and tails every Roblox Player log independently. Each client owns a
// separate RobloxLogWatcher, preventing biome/account/join state from leaking
// between accounts.
class MultiRobloxLogWatcher {
public:
    using BiomeCallback =
        std::function<void(const RobloxClientInfo&, const BiomeEvent&)>;
    using ClientCallback = std::function<void(const RobloxClientInfo&)>;
    using DisconnectCallback =
        std::function<void(const RobloxClientInfo&, const DisconnectEvent&)>;

    bool start(BiomeCallback onBiome, ClientCallback onClientAdded = {},
               ClientCallback onClientRemoved = {},
               DisconnectCallback onDisconnect = {});
    void stop();
    void poll();

    std::vector<RobloxClientInfo> clients() const;
    size_t clientCount() const { return clients_.size(); }

private:
    struct Client {
        RobloxLogWatcher watcher;
        std::wstring path;
        DWORD processId = 0;
        int64_t processCreationFileTime = 0;
    };

    void discover();
    RobloxClientInfo infoFor(const Client& client) const;

    std::map<std::wstring, std::unique_ptr<Client>> clients_;
    BiomeCallback onBiome_;
    ClientCallback onClientAdded_;
    ClientCallback onClientRemoved_;
    DisconnectCallback onDisconnect_;
    int64_t startedFileTime_ = 0;
    int64_t nextDiscoveryMs_ = 0;
    bool running_ = false;
};
