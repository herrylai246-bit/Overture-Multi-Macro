#pragma once

#include "../../src/automation/InputTurn.hpp"

template <typename Check>
void inputTurnChecks(Check check) {
    check(inputOwnerRank(InputOwner::Rejoin) <
              inputOwnerRank(InputOwner::AntiAfk) &&
              inputOwnerRank(InputOwner::AntiAfk) <
                  inputOwnerRank(InputOwner::AutoItems),
          "rejoin outranks anti-afk, which outranks auto items");
    check(inputShouldYield(InputOwner::AutoItems, InputOwner::Rejoin) &&
              inputShouldYield(InputOwner::AntiAfk, InputOwner::Rejoin) &&
              inputShouldYield(InputOwner::AutoItems, InputOwner::AntiAfk),
          "auto items and anti-afk yield while rejoin or anti-afk is waiting");
    check(!inputShouldYield(InputOwner::Rejoin, InputOwner::AutoItems) &&
              !inputShouldYield(InputOwner::AntiAfk, InputOwner::AutoItems) &&
              !inputShouldYield(InputOwner::AutoItems, InputOwner::AutoItems) &&
              !inputShouldYield(InputOwner::AntiAfk, InputOwner::AntiAfk),
          "a job does not yield to itself or to a less urgent job");
    check(!inputShouldYield(InputOwner::Rejoin, InputOwner::Rejoin),
          "another account's Start cannot interrupt Start and Daily Rewards");
    check(shouldRequeueInputStep(true, false, false),
          "a preempted step that did not finish goes back on the queue");
    check(!shouldRequeueInputStep(true, false, true) &&
              !shouldRequeueInputStep(true, true, false) &&
              !shouldRequeueInputStep(false, false, false),
          "a finished step, a cancelled step, and a real failure stay off the queue");
}
