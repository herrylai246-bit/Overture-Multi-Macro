#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "AutoItemsPolicy.hpp"
#include "../app/Config.hpp"

// Calculates inventory clicks for the selected Roblox windows.
// Multi visits each eligible account and Single pins one window.
// Detection Start/Stop owns the loop. Account mode does not start or stop it.
class AutoItems {
public:
    ~AutoItems();

    void setSlots(std::vector<AutoItemSlot> slots);
    void setLayout(InventoryLayout layout);
    void setSingleAccountMode(bool single);
    // UTF-8 status from the worker. The sink may run on the input thread and
    // must only post back to the UI.
    void setStatusSink(std::function<void(std::string)> sink);
    // `clients` is empty when detection has no per-window biome yet. `fallback`
    // is the dashboard's latest biome and applies only in that case. `userId`
    // is a fallback when the player log has not reported one yet.
    void setBiomeContext(std::vector<auto_items::ClientBiome> clients,
                         std::string fallbackBiome);
    bool start();
    // Asks the worker to finish the current input and exit. Does not join, so
    // the UI thread can keep pumping messages.
    void requestStop();
    // requestStop, then join. Used when the window is going away.
    void stop();
    // Joins a worker that has already left run().
    void reap();
    bool running() const { return running_.load(); }

private:
    void run();
    std::uint64_t ownerId() const;

    std::atomic<bool> running_{false};
    // Spawn and join. Take this before mutex_.
    std::mutex lifecycleMutex_;
    std::mutex mutex_;
    bool stopRequested_ = false;
    bool singleAccountMode_ = false;
    std::uint64_t modeRevision_ = 0;
    std::uint64_t nextSlotRevision_ = 0;
    std::thread worker_;
    std::vector<AutoItemSlot> slots_;
    std::vector<std::uint64_t> slotRevisions_;
    // Only the worker reads or writes progress. Start joins any old worker.
    std::vector<auto_items::UseStamp> stamps_;
    std::unordered_map<std::uint32_t, std::int64_t> processBirths_;
    std::unordered_map<std::uint32_t, auto_items::ClientSession> processSessions_;
    InventoryLayout layout_;
    std::function<void(std::string)> statusSink_;
    std::vector<auto_items::ClientBiome> clients_;
    std::string fallbackBiome_;
};
