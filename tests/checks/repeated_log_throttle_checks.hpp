#pragma once

#include "../../src/app/RepeatedLogThrottle.hpp"

template <typename Check>
void repeatedLogThrottleChecks(Check check) {
    diagnostics::RepeatedLogThrottle client;
    check(client.allow("ownership-check", 1000, 15000),
          "the first ownership lookup is logged");
    check(client.allow("biome-held", 1100, 5000),
          "a different status category is logged immediately");
    check(!client.allow("ownership-check", 1200, 15000),
          "a held-biome message cannot bypass ownership log throttling");
    check(!client.allow("biome-held", 1300, 5000),
          "alternating status categories cannot bypass either interval");
    check(client.allow("biome-held", 6100, 5000) &&
              !client.allow("ownership-check", 6200, 15000),
          "each status retains its own interval");
    check(client.allow("ownership-check", 16000, 15000),
          "suppressed polls do not postpone the next useful status indefinitely");

    diagnostics::RepeatedLogThrottle peer;
    check(peer.allow("ownership-check", 16100, 15000),
          "one account's status does not suppress another account");
    client = diagnostics::RepeatedLogThrottle{};
    check(client.allow("ownership-check", 16100, 15000),
          "replacing a client session logs its first lookup immediately");
    check(client.allow("ownership-check", 100, 15000) &&
              !client.allow("ownership-check", 101, 15000),
          "a backwards clock change restarts the interval instead of hiding logs");

    diagnostics::RepeatedLogThrottle bounded;
    bounded.allow("old-key", 1, 1000000);
    for (int i = 0; i < 32; ++i) {
        bounded.allow("key-" + std::to_string(i), i + 2, 1000000);
    }
    check(bounded.allow("old-key", 100, 1000000) &&
              !bounded.allow("key-31", 101, 1000000),
          "changing keys evicts only the oldest throttle entry at the storage limit");
}
