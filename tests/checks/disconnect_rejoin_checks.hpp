#pragma once

#include "../../src/detection/DisconnectRejoin.hpp"
#include "../../src/automation/InputTurn.hpp"

template <typename Check>
void disconnectRejoinChecks(Check check) {
    const RejoinSessionIdentity original{101, 1000, 1, "old-job"};
    const RejoinSessionIdentity peer{102, 2000, 1, "peer-job"};
    check(queuedRejoinSessionsStillCurrent({original}, {original}),
          "an unchanged queued ownership rejoin may proceed");
    check(queuedRejoinSessionsStillCurrent({original, peer}, {peer, original}),
          "watcher enumeration order does not cancel the same sessions");
    check(!queuedRejoinSessionsStillCurrent({original}, {}),
          "a queued ownership result does not relaunch a departed client");
    check(!queuedRejoinSessionsStillCurrent(
              {original}, {{101, 1000, 2, "new-job"}}),
          "a server hop while queued preserves the recovered session");
    check(!queuedRejoinSessionsStillCurrent(
              {original}, {{101, 3000, 1, "old-job"}}),
          "a reused PID while queued is not closed using the old result");
    check(!queuedRejoinSessionsStillCurrent({original}, {original, peer}),
          "a newly launched account window invalidates the old close set");
    check(!queuedRejoinSessionsStillCurrent({}, {}),
          "an ownership rejoin without a tracked session is discarded");
    const RejoinAccountReadiness readyAccount{true, true, true};
    check(!canRecoverSameAccountConflict(false, false, readyAccount),
          "monitor-only mode does not close duplicate account windows");
    check(!canRecoverSameAccountConflict(true, true, {false, true, true}),
          "conflict recovery preserves disabled accounts");
    check(!canRecoverSameAccountConflict(true, true, {true, false, true}),
          "conflict recovery cannot close clients without a saved cookie");
    check(!canRecoverSameAccountConflict(true, true, {true, true, false}),
          "conflict recovery cannot close clients without a private-server link");
    check(canRecoverSameAccountConflict(true, false, readyAccount),
          "private-server rejoin can repair an account conflict");
    check(canRecoverSameAccountConflict(false, true, readyAccount),
          "disconnect-only rejoin repairs conflicts instead of only closing clients");

    DisconnectRejoinInput ready;
    ready.enabled = true;
    ready.userIdKnown = true;
    ready.accountReady = true;
    ready.processIdentityKnown = true;
    const DisconnectRejoinDecision start = decideDisconnectRejoin(ready);
    check(start.action == DisconnectRejoinAction::Start,
          "a known in-game disconnect stops that account and rejoins");

    DisconnectRejoinInput launching = ready;
    launching.launchInProgress = true;
    check(decideDisconnectRejoin(launching).action ==
              DisconnectRejoinAction::Retry,
          "a disconnect during launch is kept until that launch finishes");

    DisconnectRejoinInput cooling = ready;
    cooling.cooldownActive = true;
    check(decideDisconnectRejoin(cooling).action == DisconnectRejoinAction::Retry,
          "a disconnect during the rejoin cooldown is tried again");

    DisconnectRejoinInput noAccount = ready;
    noAccount.accountReady = false;
    check(decideDisconnectRejoin(noAccount).action == DisconnectRejoinAction::Drop,
          "a disconnect without a saved private server is not relaunched");

    DisconnectRejoinInput title = ready;
    title.titleClientOpen = true;
    check(decideDisconnectRejoin(title).action == DisconnectRejoinAction::Drop,
          "a title-screen Start is not closed by a disconnect event");

    DisconnectRejoinInput off = ready;
    off.enabled = false;
    check(decideDisconnectRejoin(off).action == DisconnectRejoinAction::Drop,
          "disconnect rejoin stays off until the setting is on");

    DisconnectRejoinInput suppressed = ready;
    suppressed.suppressed = true;
    check(decideDisconnectRejoin(suppressed).action == DisconnectRejoinAction::Drop,
          "manually closed clients do not reconnect when suppression ends");
    check(!shouldRequeueInputStep(true, false, true),
          "a use that already landed is not clicked again when Play preempts");
    check(shouldRequeueInputStep(true, false, false),
          "a use that had not landed yet resumes after Play, Claim, and close");
}
