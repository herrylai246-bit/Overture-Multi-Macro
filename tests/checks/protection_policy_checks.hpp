#pragma once

#include "../../src/detection/AccountAutomationGate.hpp"
#include "../../src/detection/OwnershipBiomeQueue.hpp"
#include "../../src/detection/ProtectionPolicy.hpp"

template <typename Check>
void protectionPolicyChecks(Check check) {
    using protection::NotificationAction;
    const protection::Session own{101, 1000, 1, "account-a", "job-a"};
    const protection::Session peer{102, 2000, 1, "account-b", "job-b"};
    const auto decision = [&](const protection::Session& current,
                              const protection::Session& verified,
                              bool paused = false, bool wrong = false) {
        return protection::notificationAction(true, current, verified, paused, wrong);
    };
    check(decision(own, {}) == NotificationAction::Hold,
          "a protected client with no completed ownership check holds biomes");
    auto unknown = own;
    unknown.userId.clear();
    check(decision(unknown, unknown) == NotificationAction::Hold,
          "matching job without account identity can never count as verified");
    check(decision(own, own) == NotificationAction::Send,
          "the exact verified account and session can send biomes");

    auto changed = own;
    changed.userId = "account-b";
    check(decision(changed, own) == NotificationAction::Hold,
          "a recycled log with a different account rejects the old ownership result");
    changed = own;
    changed.generation++;
    check(decision(changed, own) == NotificationAction::Hold,
          "the same job after log truncation must verify again");
    changed = own;
    changed.processCreationFileTime++;
    check(decision(changed, own) == NotificationAction::Hold,
          "a reused PID cannot inherit an old process's ownership result");
    changed = own;
    changed.processId++;
    check(decision(changed, own) == NotificationAction::Hold,
          "a replacement process cannot use the old process's verification");
    changed = own;
    changed.jobId = "new-job";
    check(decision(changed, own) == NotificationAction::Hold,
          "a server hop requires fresh verification even for the same account");
    check(decision(own, own, true) == NotificationAction::Hold,
          "a confirmed account pause overrides a formerly verified client");
    check(decision(own, {}, true, true) == NotificationAction::Drop,
          "events from a positively wrong server are discarded rather than replayed");

    protection::OwnershipResultFence fence;
    const protection::Observation olderOwn{own, 1200};
    const protection::Observation newerWrong{{103, 3000, 1, "account-a", "wrong-job"}, 3200};
    check(fence.accept(newerWrong) && !fence.accept(olderOwn),
          "an older still-live own window cannot resume a newer wrong window of the same account");
    const protection::Observation recoveredOwn{{103, 3000, 2, "account-a", "recovered-job"}, 3200};
    check(fence.accept(recoveredOwn) && !fence.accept(newerWrong),
          "a stale wrong result cannot re-pause the account after a newer same-process recovery");
    check(fence.accept(recoveredOwn),
          "a fresh positive own check on the exact paused session can recover it");
    check(fence.accept({peer, 2200}),
          "the recovery fence is independent for each account");
    const protection::Observation newLog{{103, 3000, 1, "account-a", "next-log-job"}, 4000};
    check(fence.accept(newLog) && !fence.accept(recoveredOwn),
          "a new Player log may reset generation without accepting old-log results");
    check(fence.accept({newLog.session, 5000}) && !fence.accept(newLog),
          "identical account/job/PID/generation in a replaced log still rejects the older file");

    account_automation::Gate gate;
    gate.updateClients({{101, 1000, "account-a"}, {102, 2000, "account-b"}});
    gate.pauseAccount("account-a");
    check(decision(peer, peer, gate.isAccountPaused("account-b")) == NotificationAction::Send,
          "one account's wrong server does not stop a verified peer's notifications");
    gate.updateClients({{103, 3000, "account-a"}});
    const protection::Session recovered{103, 3000, 2, "account-a", "new-job"};
    check(decision(recovered, {}, gate.isAccountPaused("account-a")) == NotificationAction::Hold &&
              gate.isBlocked(103, 3000),
          "a replacement window stays paused during an unconfirmed or failed check");
    gate.confirmOwnServer("account-a");
    check(decision(recovered, recovered, gate.isAccountPaused("account-a")) == NotificationAction::Send &&
              !gate.isBlocked(103, 3000),
          "a positive own-server result releases that account's input and notifications");

    protection::NotificationPermits permits;
    const auto queuedBeforePause = permits.get("account-a");
    const auto queuedPeer = permits.get("account-b");
    permits.revoke("account-a");
    check(!queuedBeforePause->load() && queuedPeer->load(),
          "pause revokes pending webhooks for only the affected account");
    permits.resume("account-a");
    check(!queuedBeforePause->load() && permits.get("account-a")->load(),
          "resuming cannot revive old queued notifications from the wrong session");
    check(!permits.get("persisted-pause", false)->load(),
          "restarting detection preserves a previously paused account's notification gate");

    OwnershipBiomeQueue held;
    BiomeEvent event;
    event.biome = "WINDY";
    event.detectedAtEpochMs = 1000;
    held.enqueue("job-a", event);
    check(held.expire(30999) == 0 && held.size() == 1,
          "missing login retains recent notifications for bounded verification time");
    check(held.expire(31000) == 1 && held.release("job-a").empty(),
          "expired unverified notifications are never flushed after login recovers");

    check(!protection::canAutomaticallyRejoin(true, false, true, true, false),
          "disabled saved accounts are not automatically relaunched");
    check(!protection::canAutomaticallyRejoin(true, true, true, true, true),
          "Stop policy does not relaunch an account while ownership-paused");
    check(protection::canAutomaticallyRejoin(true, true, true, true, false),
          "an enabled configured account may recover when policy permits");

    const int64_t pending = 1000;
    const int64_t failedDeepAt = 31000;
    const int64_t retryAt = failedDeepAt + OwnershipLookupPolicy::kDeepRetryMs;
    check(!OwnershipLookupPolicy::shouldDeepScan(pending, 33000, false, retryAt),
          "a failed 15-page scan does not restart at the shallow retry interval");
    check(OwnershipLookupPolicy::shouldDeepScan(pending, retryAt, false, retryAt),
          "failed deep scans become eligible again after cooldown");
    const int64_t refreshedAt = retryAt + OwnershipLookupPolicy::kDeepRefreshMs;
    check(!OwnershipLookupPolicy::shouldDeepScan(pending, retryAt + 30000, true, refreshedAt),
          "a successful full miss is not repeated at every shallow poll");
    check(OwnershipLookupPolicy::shouldDeepScan(pending, refreshedAt, true, refreshedAt),
          "a successful full miss is revisited to find delayed later-page entries");
}
