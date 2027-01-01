#pragma once

#include <string>

#include "../../src/accounts/AccountStore.hpp"

template <typename Check>
void accountStoreResolvedLinkChecks(Check check) {
    const std::string original =
        "https://www.roblox.com/share?code=original&type=Server";
    const std::string resolved =
        "https://www.roblox.com/games/123/game?privateServerLinkCode=resolved";
    const std::string newer =
        "https://www.roblox.com/share?code=newer&type=Server";

    AccountStore store;
    RobloxAccount account;
    account.userId = "101";
    account.username = "first";
    account.privateServerLink = original;
    account.enabled = false;
    store.addOrUpdate(account);
    RobloxAccount peer;
    peer.userId = "202";
    peer.privateServerLink = original;
    store.addOrUpdate(peer);

    check(store.applyResolvedPrivateServerLinkIfUnchanged(
              account.userId, original, resolved),
          "launch resolution replaces the unchanged original share link");
    check(store.findByUserId(account.userId)->privateServerLink == resolved &&
              !store.findByUserId(account.userId)->enabled &&
              store.findByUserId(account.userId)->username == "first" &&
              store.findByUserId(peer.userId)->privateServerLink == original,
          "resolved link changes only its account's link, preserving state and peers");
    check(!store.applyResolvedPrivateServerLinkIfUnchanged(
              account.userId, original, resolved) &&
              !store.applyResolvedPrivateServerLinkIfUnchanged(
                  account.userId, resolved, resolved),
          "duplicate and already-resolved launch results are no-ops");

    store.findByUserId(account.userId)->privateServerLink = newer;
    check(!store.applyResolvedPrivateServerLinkIfUnchanged(
              account.userId, original, resolved) &&
              store.findByUserId(account.userId)->privateServerLink == newer,
          "late launch resolution cannot overwrite a newly edited server link");
    check(!store.applyResolvedPrivateServerLinkIfUnchanged(
              account.userId, newer, "") &&
              store.findByUserId(account.userId)->privateServerLink == newer,
          "empty launch resolution cannot erase the saved server link");
    check(!store.applyResolvedPrivateServerLinkIfUnchanged(
              "missing", original, resolved) &&
              store.accounts().size() == 2,
          "launch resolution does not recreate a missing account");

    store.removeByUserId(account.userId);
    check(!store.applyResolvedPrivateServerLinkIfUnchanged(
              account.userId, original, resolved) &&
              store.findByUserId(account.userId) == nullptr,
          "late launch resolution cannot restore a deleted account");
    account.privateServerLink = newer;
    store.addOrUpdate(account);
    check(!store.applyResolvedPrivateServerLinkIfUnchanged(
              account.userId, original, resolved) &&
              store.findByUserId(account.userId)->privateServerLink == newer,
          "re-added account retains its newer link after an old launch completes");
}
