#include "AutoItems.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "../accounts/AccountLauncher.hpp"
#include "../detection/AccountAutomationGate.hpp"
#include "CursorClick.hpp"
#include "DailyClaim.hpp"
#include "../common/Http.hpp"
#include "RobloxInputCoordinator.hpp"
#include "../capture/WindowCapture.hpp"

namespace {

static_assert(VK_BACK == auto_items::kInventoryKeyBackspace,
              "inventory backspace must match the virtual-key allowlist");
static_assert(VK_CONTROL == auto_items::kInventoryKeyControl,
              "inventory control must match the virtual-key allowlist");
static_assert(static_cast<unsigned short>('A') ==
                  auto_items::kInventoryKeySelectAll,
              "inventory select-all must match the virtual-key allowlist");

constexpr std::int64_t kAccountRetryDelayMs = 5000;

void restoreForeground(HWND window, HWND original) {
    if (GetForegroundWindow() == window && original && IsWindow(original) &&
        original != window) {
        SetForegroundWindow(original);
    }
}

bool waitMs(int milliseconds, const std::function<bool()>& canSend) {
    if (milliseconds <= 0) return !canSend || canSend();
    constexpr int kStepMs = 16;
    for (int slept = 0; slept < milliseconds;) {
        if (canSend && !canSend()) return false;
        const int slice = std::min(kStepMs, milliseconds - slept);
        Sleep(static_cast<DWORD>(slice));
        slept += slice;
    }
    return !canSend || canSend();
}

// Hotbar digits are rejected here. Item names go out as Unicode, not as
// virtual-key digits.
bool sendVirtualKey(WORD key, bool up, const std::function<bool()>& canSend) {
    if (!auto_items::inventoryVirtualKeyAllowed(key)) return false;
    if (canSend && !canSend()) return false;
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = key;
    if (up) input.ki.dwFlags = KEYEVENTF_KEYUP;
    return SendInput(1, &input, sizeof(INPUT)) == 1;
}

bool tapVirtualKey(WORD key, const std::function<bool()>& canSend) {
    if (!sendVirtualKey(key, false, canSend)) return false;
    const bool held = waitMs(15, canSend);
    const bool released = sendVirtualKey(key, true, {});
    return held && released;
}

bool selectAllSearch(const std::function<bool()>& canSend) {
    if (!sendVirtualKey(VK_CONTROL, false, canSend)) return false;
    const bool typed = tapVirtualKey(static_cast<WORD>('A'), canSend);
    const bool released = sendVirtualKey(VK_CONTROL, true, {});
    return typed && released;
}

bool typeUnicode(const std::wstring& text, const std::function<bool()>& canSend) {
    for (wchar_t character : text) {
        if (canSend && !canSend()) return false;
        INPUT down{};
        down.type = INPUT_KEYBOARD;
        down.ki.wVk = 0;
        down.ki.wScan = character;
        down.ki.dwFlags = KEYEVENTF_UNICODE;
        INPUT up = down;
        up.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
        INPUT pair[2] = {down, up};
        if (SendInput(2, pair, sizeof(INPUT)) != 2) return false;
        Sleep(12);
    }
    return true;
}

bool replaceSearch(const std::wstring& text, const std::function<bool()>& canSend) {
    if (!selectAllSearch(canSend)) return false;
    for (int i = 0; i < auto_items::kSearchClearBackspaces; ++i) {
        if (!tapVirtualKey(VK_BACK, canSend)) return false;
    }
    return typeUnicode(text, canSend);
}

bool clickControl(HWND window, auto_items::InventoryControl control,
                  const InventoryLayout& layout,
                  const std::function<bool()>& canSend, std::string& failure) {
    if (!canSend()) return false;
    RECT client{};
    if (!GetClientRect(window, &client)) {
        if (failure.empty()) failure = auto_items::kViewportMissStatus;
        return false;
    }
    const auto point = auto_items::inventoryClick(
        control, client.right - client.left, client.bottom - client.top, layout);
    if (!point.valid ||
        !cursor_click::clickClient(window, point.x, point.y, canSend)) {
        if (canSend() && failure.empty()) {
            failure = auto_items::kViewportMissStatus;
        }
        return false;
    }
    return true;
}

bool needsAccountFilter(const std::vector<AutoItemSlot>& slots) {
    for (const AutoItemSlot& slot : slots) {
        if (slot.enabled && !slot.accountUserIds.empty()) return true;
    }
    return false;
}

std::string userIdForProcess(DWORD processId,
                             const std::vector<auto_items::ClientBiome>& clients) {
    const std::string logged =
        AccountLauncher::userIdForRunningProcess(processId);
    if (!logged.empty()) return logged;
    for (const auto_items::ClientBiome& client : clients) {
        if (client.processId == processId && !client.userId.empty()) {
            return client.userId;
        }
    }
    return {};
}

// Report Use as soon as the mouse-up is sent, even if Stop or a higher
// priority turn interrupts the subsequent pause or close.
bool runInventorySession(HWND window, const auto_items::ItemRequest* request,
                         const InventoryLayout& layout,
                         const std::function<bool()>& canSend, bool& opened,
                         std::string& failure) {
    using auto_items::InventoryActionKind;
    using auto_items::InventoryControl;
    POINT cursor{};
    const bool hadCursor = GetCursorPos(&cursor) != FALSE;
    const auto finish = [&](bool result) {
        if (hadCursor) SetCursorPos(cursor.x, cursor.y);
        return result;
    };
    bool used = false;
    auto closeIfOpen = [&] {
        if (!opened) return true;
        if (!clickControl(window, InventoryControl::Close, layout, canSend,
                          failure)) return false;
        opened = false;
        return true;
    };
    // Every Use starts from a closed backpack. If a higher priority turn
    // interrupted one, close the panel we opened before running a new plan.
    if (!closeIfOpen()) return finish(false);
    if (!request) return finish(true);
    const auto plan = auto_items::inventoryItemPlan(*request);
    for (const auto_items::InventoryAction& action : plan) {
        bool ok = false;
        switch (action.kind) {
            case InventoryActionKind::Click:
                if (action.control == InventoryControl::Open) {
                    opened = clickControl(window, action.control, layout,
                                          canSend, failure);
                    ok = opened;
                } else if (action.control == InventoryControl::Close) {
                    ok = closeIfOpen();
                } else {
                    ok = clickControl(window, action.control, layout, canSend,
                                      failure);
                    if (ok && action.control == InventoryControl::Use) used = true;
                }
                break;
            case InventoryActionKind::ReplaceSearch:
                ok = replaceSearch(http::toWide(action.text), canSend);
                break;
            case InventoryActionKind::CommitItem:
                ok = true;
                break;
        }
        if (!ok || (action.pauseAfterMs > 0 && !waitMs(action.pauseAfterMs, canSend))) {
            if (action.kind != InventoryActionKind::Click ||
                action.control != InventoryControl::Close) closeIfOpen();
            break;
        }
    }
    return finish(used);
}

}  // namespace

AutoItems::~AutoItems() { stop(); }

void AutoItems::setSlots(std::vector<AutoItemSlot> slots) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::uint64_t> revisions;
    revisions.reserve(slots.size());
    for (size_t index = 0; index < slots.size(); ++index) {
        const AutoItemSlot& slot = slots[index];
        size_t oldIndex = index;
        if (slot.runtimeId != 0 &&
            (oldIndex >= slots_.size() || slots_[oldIndex].runtimeId != slot.runtimeId)) {
            const auto found = std::find_if(slots_.begin(), slots_.end(),
                [&](const AutoItemSlot& old) { return old.runtimeId == slot.runtimeId; });
            oldIndex = static_cast<size_t>(found - slots_.begin());
        }
        if (oldIndex < slots_.size()) {
            const AutoItemSlot& old = slots_[oldIndex];
            if (old.runtimeId == slot.runtimeId && old.enabled == slot.enabled &&
                old.itemName == slot.itemName && old.quantity == slot.quantity &&
                old.intervalSeconds == slot.intervalSeconds &&
                old.biomes == slot.biomes && old.accountUserIds == slot.accountUserIds) {
                revisions.push_back(slotRevisions_[oldIndex]);
                continue;
            }
        }
        revisions.push_back(++nextSlotRevision_);
    }
    slots_ = std::move(slots);
    slotRevisions_ = std::move(revisions);
}

void AutoItems::setLayout(InventoryLayout layout) {
    std::lock_guard<std::mutex> lock(mutex_);
    layout_ = std::move(layout);
}

void AutoItems::setStatusSink(std::function<void(std::string)> sink) {
    std::lock_guard<std::mutex> lock(mutex_);
    statusSink_ = std::move(sink);
}

void AutoItems::setSingleAccountMode(bool single) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (singleAccountMode_ != single) ++modeRevision_;
    singleAccountMode_ = single;
}

void AutoItems::setBiomeContext(std::vector<auto_items::ClientBiome> clients,
                                std::string fallbackBiome) {
    std::lock_guard<std::mutex> lock(mutex_);
    clients_ = std::move(clients);
    fallbackBiome_ = std::move(fallbackBiome);
}

bool AutoItems::start() {
    std::lock_guard<std::mutex> life(lifecycleMutex_);
    bool already = false;
    bool stopping = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (running_.load()) {
            already = true;
            stopping = stopRequested_;
        }
    }
    if (already) return !stopping;
    if (worker_.joinable()) worker_.join();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopRequested_ = false;
        running_.store(true);
    }
    try {
        worker_ = std::thread([this] { run(); });
    } catch (...) {
        running_.store(false);
        return false;
    }
    return true;
}

void AutoItems::requestStop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopRequested_ = true;
    }
    robloxInputCoordinator().cancelForOwner(ownerId());
}

void AutoItems::stop() {
    requestStop();
    std::lock_guard<std::mutex> life(lifecycleMutex_);
    if (worker_.joinable()) worker_.join();
    running_.store(false);
}

void AutoItems::reap() {
    std::lock_guard<std::mutex> life(lifecycleMutex_);
    if (running_.load()) return;
    if (worker_.joinable()) worker_.join();
}

std::uint64_t AutoItems::ownerId() const {
    return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(this));
}

void AutoItems::run() {
    struct ClearRunning {
        std::atomic<bool>& running;
        ~ClearRunning() { running.store(false); }
    } clearRunning{running_};

    auto stopping = [this] {
        std::lock_guard<std::mutex> lock(mutex_);
        return stopRequested_;
    };
    auto pause = [&](int milliseconds) {
        constexpr int kStepMs = 25;
        for (int slept = 0; slept < milliseconds;) {
            if (stopping()) return false;
            const int slice = std::min(kStepMs, milliseconds - slept);
            std::this_thread::sleep_for(std::chrono::milliseconds(slice));
            slept += slice;
        }
        return !stopping();
    };

    const auto nowMs = [] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch()).count();
    };
    // Each session starts with the backpack closed. Keep the state of our
    // own toggle across queued turns, including a higher-priority Start.
    std::unordered_map<DWORD, HWND> inventoryLeftOpen;
    std::unordered_map<DWORD, HWND> checkedStarts;
    std::unordered_map<DWORD, std::int64_t> accountRetryAfter;
    auto& checkedSessions = processSessions_;
    DWORD pinnedProcessId = 0;
    std::int64_t pinnedBirth = 0;
    std::uint64_t pinModeRevision = 0;
    bool reportedSingleSelection = false;

    // Each queued turn sends at most one Use. A preempted turn that already
    // sent Use completes; a turn interrupted earlier is safe to try again.
    auto runOneStep = [this, &checkedStarts](HWND window, HWND original, DWORD processId,
                            std::int64_t birth,
                            const auto_items::ItemRequest* request,
                            const std::function<bool()>& eligible,
                            const InventoryLayout& layout, bool& bagOpen,
                            bool& waitingForGame, bool restoreAfter) {
        InputTask task;
        task.kind = InputTaskKind::AutoItem;
        task.window = window;
        task.processId = processId;
        task.processCreationFileTime = birth;
        task.ownerId = ownerId();
        task.externalCancel = [&eligible] { return !eligible(); };
        task.action = [window, original, processId, request, &layout,
                       &bagOpen, &waitingForGame, &checkedStarts, restoreAfter,
                       this](const InputTaskContext& context) {
            if (context.cancelled() || context.preempted()) {
                if (context.preempted() && !context.cancelled()) {
                    std::function<void(std::string)> waiting;
                    {
                        std::lock_guard<std::mutex> lock(mutex_);
                        waiting = statusSink_;
                    }
                    if (waiting) {
                        waiting(
                            "正在等待 Start 與每日獎勵操作完成，之後會繼續使用道具。");
                    }
                }
                return false;
            }
            waitingForGame = false;
            const bool focusChanged = GetForegroundWindow() != window;
            if (!RobloxInputCoordinator::focusWindow(window)) return false;
            const auto finish = [&](bool done) {
                // Keep the same account in front between items. An urgent
                // Start turn restores this window when it is done.
                if (context.cancelled() || (done && restoreAfter) ||
                    (!done && !context.preempted())) {
                    restoreForeground(window, original);
                }
                return done;
            };
            if (context.cancelled() || context.preempted()) {
                return finish(false);
            }
            const auto canSend = [&] {
                return !context.cancelled() && !context.preempted() &&
                       context.canInput();
            };
            if (focusChanged && !waitMs(100, canSend)) return finish(false);
            std::function<void(std::string)> sink;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                sink = statusSink_;
            }
            const auto cancelled = [&] {
                return context.cancelled() || context.preempted();
            };
            const auto previousStart = checkedStarts.find(processId);
            const bool firstTurn = request &&
                (previousStart == checkedStarts.end() || previousStart->second != window);
            bool inspectedStart = false;
            if (firstTurn) {
                window_capture::Frame frame;
                const bool captured =
                    window_capture::captureVisibleClientFrame(window, frame);
                auto startup = auto_items::startupCheck(
                    captured, frame.width, frame.height, frame.pixels.size(), false);
                if (startup != auto_items::StartupCheck::RetryCapture) {
                    startup = auto_items::startupCheck(
                        true, frame.width, frame.height, frame.pixels.size(),
                        window_capture::playButtonTextVisible(frame));
                }
                if (startup != auto_items::StartupCheck::ContinueToRewards) {
                    waitingForGame = true;
                    if (sink && canSend()) {
                        sink(startup == auto_items::StartupCheck::RetryCapture
                            ? "暫時無法檢查 Start 畫面，將稍後重試。"
                            : "等待 Roblox 進入遊戲後再使用道具。");
                    }
                    return finish(false);
                }
                inspectedStart = true;
            }
            if (!daily_claim::retryPendingRewards(window, canSend, cancelled, firstTurn)) {
                if (canSend()) {
                    waitingForGame = true;
                    if (sink) sink("尚未確認每日獎勵視窗已關閉，已暫停使用道具。");
                }
                return finish(false);
            }
            if (inspectedStart && canSend()) checkedStarts[processId] = window;
            std::string failure;
            const bool used = runInventorySession(window, request, layout,
                                                  canSend, bagOpen, failure);
            if (used) {
                if (request && sink && !context.cancelled()) sink(auto_items::kRunningStatus);
                return finish(true);
            }
            if (sink && !context.cancelled() && !context.preempted() &&
                !failure.empty()) {
                sink(failure);
            }
            return finish(false);
        };
        return robloxInputCoordinator().run(std::move(task));
    };
    while (true) {
        std::vector<AutoItemSlot> slots;
        std::vector<std::uint64_t> revisions;
        std::vector<auto_items::ClientBiome> clients;
        std::string fallback;
        InventoryLayout layout;
        std::uint64_t modeRevision = 0;
        bool single = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopRequested_) return;
            slots = slots_;
            revisions = slotRevisions_;
            clients = clients_;
            fallback = fallbackBiome_;
            modeRevision = modeRevision_;
            single = singleAccountMode_;
            if (single) layout = layout_;
        }
        if (!auto_items::hasEnabledAutoItem(slots) && inventoryLeftOpen.empty()) {
            if (!pause(250)) return;
            continue;
        }

        const std::vector<HWND> windows = window_capture::robloxWindows();
        const bool filterAccounts = !single && needsAccountFilter(slots);
        std::vector<HWND> hwnds;
        std::vector<auto_items::Target> targets;
        hwnds.reserve(windows.size());
        targets.reserve(windows.size());
        std::set<DWORD> observedProcesses;
        const auto forgetProgress = [&](DWORD processId) {
            inventoryLeftOpen.erase(processId);
            checkedStarts.erase(processId);
            accountRetryAfter.erase(processId);
            checkedSessions.erase(processId);
            stamps_.erase(std::remove_if(stamps_.begin(), stamps_.end(),
                [&](const auto_items::UseStamp& stamp) {
                    return stamp.processId == processId;
                }), stamps_.end());
        };
        for (HWND window : windows) {
            DWORD processId = 0;
            GetWindowThreadProcessId(window, &processId);
            if (processId == 0 || !observedProcesses.insert(processId).second) continue;
            const auto birth = window_capture::processCreationFileTime(processId);
            if (birth == 0) continue;
            auto& lastBirth = processBirths_[processId];
            if (lastBirth != 0 && lastBirth != birth) forgetProgress(processId);
            lastBirth = birth;
            const auto session = auto_items::sessionForProcess(processId, clients);
            auto& previousSession = checkedSessions[processId];
            if (auto_items::sessionChanged(previousSession, session)) {
                // A server hop replaces the game UI even when Windows keeps
                // the same process and window. Recheck its startup gates, but
                // retain this account's landed uses and cooldowns.
                inventoryLeftOpen.erase(processId);
                checkedStarts.erase(processId);
                accountRetryAfter.erase(processId);
                if (auto_items::accountChanged(previousSession, session)) {
                    stamps_.erase(std::remove_if(stamps_.begin(), stamps_.end(),
                        [&](const auto_items::UseStamp& stamp) {
                            return stamp.processId == processId;
                        }), stamps_.end());
                }
            }
            auto_items::rememberSession(previousSession, session);
            HWND gameWindow = window_capture::robloxWindowForProcess(processId, windows, true);
            if (!gameWindow) continue;
            auto_items::Target target;
            target.processId = processId;
            target.biome = auto_items::biomeForProcess(processId, clients, fallback);
            if (filterAccounts) target.userId = userIdForProcess(processId, clients);
            targets.push_back(target);
            hwnds.push_back(gameWindow);
        }
        for (auto process = processBirths_.begin(); process != processBirths_.end();) {
            if (observedProcesses.count(process->first) == 0 &&
                window_capture::processCreationFileTime(process->first) != process->second) {
                forgetProgress(process->first);
                process = processBirths_.erase(process);
            } else {
                ++process;
            }
        }

        if (pinModeRevision != modeRevision) {
            pinnedProcessId = 0;
            pinnedBirth = 0;
            pinModeRevision = modeRevision;
            reportedSingleSelection = false;
        }
        if (single) {
            DWORD foregroundProcessId = 0;
            GetWindowThreadProcessId(GetForegroundWindow(), &foregroundProcessId);
            const auto birth = processBirths_.find(pinnedProcessId);
            const bool pinnedClosed = pinnedProcessId != 0 &&
                (birth == processBirths_.end() || birth->second != pinnedBirth);
            DWORD selected = auto_items::selectSingleTarget(
                targets, pinnedClosed ? 0 : pinnedProcessId, foregroundProcessId);
            if (pinnedClosed && selected != foregroundProcessId) selected = 0;
            if (selected == 0) {
                if ((pinnedClosed || (pinnedProcessId == 0 && targets.size() > 1)) &&
                    !targets.empty() &&
                    !reportedSingleSelection) {
                    std::function<void(std::string)> sink;
                    {
                        std::lock_guard<std::mutex> lock(mutex_);
                        sink = statusSink_;
                    }
                    if (sink) sink("請切換到要自動使用道具的 Roblox 視窗。");
                    reportedSingleSelection = true;
                }
                if (!pause(250)) return;
                continue;
            }
            pinnedProcessId = selected;
            pinnedBirth = processBirths_.at(selected);
            reportedSingleSelection = false;
            const auto target = std::find_if(targets.begin(), targets.end(),
                [&](const auto_items::Target& candidate) {
                    return candidate.processId == selected;
                });
            const HWND window = hwnds[static_cast<size_t>(target - targets.begin())];
            const auto_items::Target pinned = *target;
            targets.assign(1, pinned);
            hwnds.assign(1, window);
        }

        const std::vector<auto_items::DueUse> due =
            auto_items::dueUses(slots, targets, stamps_, nowMs(), single);
        std::vector<std::vector<auto_items::DueUse>> byWindow(hwnds.size());
        for (const auto_items::DueUse& use : due) {
            for (size_t i = 0; i < targets.size(); ++i) {
                if (targets[i].processId != use.processId) continue;
                byWindow[i].push_back(use);
                break;
            }
        }

        for (size_t i = 0; i < hwnds.size(); ++i) {
            const DWORD processId = targets[i].processId;
            const auto birth = processBirths_.at(processId);
            const auto expectedSession = checkedSessions.at(processId);
            // Called with mutex_ held, including immediately before every
            // queued input. Do not let a snapshot from the previous server
            // continue typing or using items in its replacement session.
            const auto sessionStillCurrent = [&] {
                return !auto_items::sessionChanged(expectedSession,
                    auto_items::sessionForProcess(processId, clients_));
            };
            const auto ready = [&] {
                return !account_automation::gate().isBlocked(processId, birth) &&
                       !AccountLauncher::playSequencePending(processId, birth);
            };
            if (!ready()) continue;
            const auto retry = accountRetryAfter.find(processId);
            if (retry != accountRetryAfter.end() && nowMs() < retry->second) continue;
            // Complete this account's due uses before moving to the next
            // window. An interrupted Use resumes after the Start turn.
            const HWND window = hwnds[i];
            const HWND original = GetForegroundWindow();
            const auto& uses = byWindow[i];
            const auto open = inventoryLeftOpen.find(processId);
            bool bagOpen = open != inventoryLeftOpen.end() && open->second == window;
            const auto rememberBag = [&] {
                if (bagOpen) inventoryLeftOpen[processId] = window;
                else inventoryLeftOpen.erase(processId);
            };
            bool waitingForGame = false;
            if (uses.empty()) {
                if (!bagOpen) continue;
                const auto cleanupEligible = [&] {
                    if (!ready()) return false;
                    std::lock_guard<std::mutex> lock(mutex_);
                    return !stopRequested_ && modeRevision_ == modeRevision &&
                           sessionStillCurrent();
                };
                runOneStep(window, original, processId, birth, nullptr,
                           cleanupEligible, layout, bagOpen, waitingForGame, true);
                rememberBag();
                if (bagOpen) accountRetryAfter[processId] = nowMs() + kAccountRetryDelayMs;
                continue;
            }
            for (size_t useIndex = 0; useIndex < uses.size(); ++useIndex) {
                const auto_items::DueUse& use = uses[useIndex];
                const auto revision = revisions[static_cast<size_t>(use.slotIndex)];
                const auto eligible = [&] {
                    if (!ready()) return false;
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (stopRequested_ || modeRevision_ != modeRevision ||
                        !sessionStillCurrent()) return false;
                    const auto current = std::find(slotRevisions_.begin(),
                                                   slotRevisions_.end(), revision);
                    if (current == slotRevisions_.end()) return false;
                    const AutoItemSlot& slot =
                        slots_[static_cast<size_t>(current - slotRevisions_.begin())];
                    auto_items::Target target = targets[i];
                    target.biome = auto_items::biomeForProcess(
                        processId, clients_, fallbackBiome_);
                    if (!single && !slot.accountUserIds.empty()) {
                        for (const auto& client : clients_) {
                            if (client.processId == processId && !client.userId.empty()) {
                                target.userId = client.userId;
                                break;
                            }
                        }
                    }
                    return auto_items::dueUseStillEligible(slot, use, target, single);
                };
                auto_items::ItemRequest request{use.itemName, 1, use.slotIndex};
                for (int click = 0; click < use.quantity; ++click) {
                    if (stopping()) return;
                    if (!eligible()) break;
                    const bool finalUseOfRow = click + 1 == use.quantity;
                    const bool finalStep = useIndex + 1 == uses.size() && finalUseOfRow;
                    const bool sent = runOneStep(window, original, processId, birth,
                                                 &request, eligible, layout,
                                                  bagOpen, waitingForGame,
                                                 finalStep);
                    rememberBag();
                    if (sent) {
                        auto_items::noteLandedUse(stamps_, use, click + 1, nowMs());
                    } else {
                        if (!waitingForGame && eligible()) {
                            auto_items::noteMiss(stamps_, use, nowMs());
                        }
                        break;
                    }
                }
                if (waitingForGame) {
                    accountRetryAfter[processId] = nowMs() + kAccountRetryDelayMs;
                    break;
                }
            }
        }
        if (!pause(250)) return;
    }
}
