#pragma once

// One worker owns the keyboard and mouse. Lower rank runs first. Submitting
// a more urgent job marks the active job. That job stops the current step
// and the same step goes back on the queue. Equal rank does not preempt.
//
// Start, Claim, and Daily Rewards close share one turn. Each item Use is
// its own interruptible step.
//
//   Start + daily rewards  rank 0
//   Capture / manual       ranks 1 and 2
//   Anti-AFK               rank 3
//   Auto Items             rank 4
//
// SendInput stays on that one worker, so these never press keys or move the
// mouse at the same time.
enum class InputOwner {
    Rejoin,
    Capture,
    Manual,
    AntiAfk,
    AutoItems,
};

inline int inputOwnerRank(InputOwner owner) {
    switch (owner) {
        case InputOwner::Rejoin:
            return 0;
        case InputOwner::Capture:
            return 1;
        case InputOwner::Manual:
            return 2;
        case InputOwner::AntiAfk:
            return 3;
        case InputOwner::AutoItems:
            return 4;
    }
    const InputOwner unhandled = owner;
    (void)unhandled;
    return 100;
}

inline bool inputShouldYield(InputOwner active, InputOwner waiting) {
    return inputOwnerRank(waiting) < inputOwnerRank(active);
}

// A step that stopped early for a higher-priority job is queued again.
// A finished step stays finished.
// A Use that already landed is finished, so a later Play does not click it again.
inline bool shouldRequeueInputStep(bool preempted, bool cancelled,
                                   bool finished) {
    return preempted && !cancelled && !finished;
}
