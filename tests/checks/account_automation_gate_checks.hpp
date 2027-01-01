#pragma once

#include <atomic>
#include <chrono>
#include <future>
#include <thread>

#include "../../src/detection/AccountAutomationGate.hpp"
#include "../../src/automation/RobloxInputCoordinator.hpp"

template <typename Check>
void accountAutomationGateChecks(Check check) {
    account_automation::Gate gate;
    gate.updateClients({{101, 1001, "account-a"}, {202, 2002, "account-b"}});
    gate.pauseAccount("account-a");
    check(gate.isBlocked(101, 1001) && !gate.isBlocked(202, 2002),
          "wrong-server pause affects only that account's input");
    gate.updateClients({{101, 1001, ""}});
    check(gate.isBlocked(101, 1001),
          "temporary missing join data does not release a known paused account");
    gate.updateClients({});
    check(gate.isBlocked(101, 1001),
          "temporary watcher omission does not release a live paused process");
    gate.updateClients({{303, 3003, "account-a"}});
    check(gate.isBlocked(303, 3003),
          "the same account remains paused after receiving a new process");
    check(!gate.isBlocked(101, 9999),
          "an old PID binding cannot block a different process creation");
    gate.updateClients({{101, 9999, "account-b"}});
    check(!gate.isBlocked(101, 9999) && gate.isBlocked(303, 3003),
          "a PID reused by a peer is allowed without releasing the original account");
    gate.updateClients({{303, 4004, ""}});
    check(!gate.isBlocked(303, 4004) && gate.isAccountPaused("account-a"),
          "unknown identity in a new process is not inherited from a recycled PID");
    gate.updateClients({{303, 4004, "account-a"}});
    check(gate.isBlocked(303, 4004),
          "a paused account is blocked as soon as its new process is identified");
    gate.confirmOwnServer("account-b");
    check(gate.isBlocked(303, 4004),
          "a peer's own-server confirmation does not release the paused account");
    gate.confirmOwnServer("account-a");
    check(!gate.isBlocked(303, 4004) && !gate.isAccountPaused("account-a"),
          "a positive own-server result releases that account");
    gate.pauseAccount("");
    check(!gate.isAccountPaused("") && !gate.isBlocked(0, 0),
          "missing identity never creates a global pause");
    gate.pauseAccount("account-a");
    gate.reset();
    check(!gate.isBlocked(303, 4004) && !gate.isAccountPaused("account-a"),
          "explicit protection disable clears runtime pause and process bindings");

    gate.updateClients({{101, 1001, "account-a"}, {202, 2002, "account-b"}});
    const auto oldAlert = gate.pauseRevision(101, 1001);
    const auto peerAlert = gate.pauseRevision(202, 2002);
    check(gate.allowedSince(101, 1001, oldAlert),
          "an unpaused source permits its current queued alert");
    gate.pauseAccount("account-a");
    const auto pausedRevision = gate.pauseRevision(101, 1001);
    check(!gate.allowedSince(101, 1001, oldAlert) &&
              gate.allowedSince(202, 2002, peerAlert),
          "a pause invalidates this account's queued alert while allowing peers");
    gate.pauseAccount("account-a");
    check(gate.pauseRevision(101, 1001) == pausedRevision,
          "repeated wrong-server observations do not create new pause revisions");
    gate.confirmOwnServer("account-a");
    check(!gate.allowedSince(101, 1001, oldAlert) &&
              gate.allowedSince(101, 1001, gate.pauseRevision(101, 1001)),
          "own-server recovery does not revive alerts queued before the pause");
    const auto unknownAlert = gate.pauseRevision(303, 3003);
    gate.updateClients({{303, 3003, "account-a"}});
    check(!gate.allowedSince(303, 3003, unknownAlert),
          "later account attribution rejects an alert from before its pause");
    check(!gate.allowedSince(101, 9999, oldAlert) &&
              !gate.allowedSince(0, 0, 0),
          "stale process identity and missing source identity cannot deliver alerts");
    const auto beforeReset = gate.pauseRevision(202, 2002);
    gate.reset();
    gate.updateClients({{202, 2002, "account-b"}});
    check(!gate.allowedSince(202, 2002, beforeReset) &&
              gate.allowedSince(202, 2002, gate.pauseRevision(202, 2002)),
          "resetting protection cannot revive an old queued alert revision");
}

// Runs only with the hidden fake Roblox processes owned by watcher_test.
// No task sends input, changes focus, or touches a real account.
template <typename Check>
void accountAutomationCoordinatorChecks(Check check,
                                        DWORD firstPid, std::int64_t firstBirth,
                                        DWORD peerPid, std::int64_t peerBirth) {
    using namespace std::chrono_literals;
    auto& gate = account_automation::gate();
    gate.reset();
    gate.updateClients({{firstPid, firstBirth, "gate-first"},
                        {peerPid, peerBirth, "gate-peer"}});
    struct ResetGate {
        ~ResetGate() { account_automation::gate().reset(); }
    } reset;

    std::promise<void> entered;
    std::promise<bool> activeDone, queuedDone, peerDone;
    auto enteredFuture = entered.get_future();
    auto activeFuture = activeDone.get_future();
    auto queuedFuture = queuedDone.get_future();
    auto peerFuture = peerDone.get_future();
    std::atomic<bool> queuedRan{false};
    RobloxInputCoordinator coordinator;

    InputTask active;
    active.kind = InputTaskKind::AutoItem;
    active.processId = firstPid;
    active.processCreationFileTime = firstBirth;
    active.action = [&](const InputTaskContext& context) {
        entered.set_value();
        const auto until = std::chrono::steady_clock::now() + 3s;
        while (!context.cancelled() && std::chrono::steady_clock::now() < until) {
            std::this_thread::sleep_for(1ms);
        }
        return !context.cancelled();
    };
    active.onComplete = [&](bool success) { activeDone.set_value(success); };
    coordinator.submit(std::move(active));
    const bool started = enteredFuture.wait_for(3s) == std::future_status::ready;
    check(started, "account input begins before ownership pause is confirmed");
    if (!started) return;

    InputTask queued;
    queued.kind = InputTaskKind::AutoItem;
    queued.processId = firstPid;
    // Deliberately omit birth: legacy callers must still consult the gate
    // using the process's actual creation identity rather than bypass it.
    queued.action = [&](const InputTaskContext&) {
        queuedRan.store(true);
        return true;
    };
    queued.onComplete = [&](bool success) { queuedDone.set_value(success); };
    coordinator.submit(std::move(queued));

    InputTask peer;
    peer.kind = InputTaskKind::AutoItem;
    peer.processId = peerPid;
    peer.processCreationFileTime = peerBirth;
    peer.action = [](const InputTaskContext&) { return true; };
    peer.onComplete = [&](bool success) { peerDone.set_value(success); };
    coordinator.submit(std::move(peer));
    gate.pauseAccount("gate-first");

    check(activeFuture.wait_for(3s) == std::future_status::ready &&
              !activeFuture.get(),
          "a wrong-server pause cancels the active account turn promptly");
    check(queuedFuture.wait_for(3s) == std::future_status::ready &&
              !queuedFuture.get() && !queuedRan.load(),
          "queued legacy input for the paused account never starts");
    check(peerFuture.wait_for(3s) == std::future_status::ready && peerFuture.get(),
          "another account's queued input continues during the pause");

    gate.confirmOwnServer("gate-first");
    InputTask resumed;
    resumed.kind = InputTaskKind::AutoItem;
    resumed.processId = firstPid;
    resumed.processCreationFileTime = firstBirth;
    resumed.action = [](const InputTaskContext&) { return true; };
    check(coordinator.run(std::move(resumed)),
          "account input resumes after positive own-server confirmation");
}
