#pragma once

#include <cstdint>

#include "SinisterNpc.hpp"

// The Halloween NPC pauses its biome timer. Use the same three-minute
// hold to infer Sinister S. in Graveyard and Sinister P. in Pumpkin Moon.
//
// Infer when the biome is still current at 3 minutes, the Player
// log is still being written, and the player has not left. WndProcessCheck
// and SingleSurfaceApp noise counts — a later game-content line is not
// required. leaveUGC, a disconnect, a biome change, a dead process, or a
// tail whose noise has stopped ends the observation.
// A new Player log file is a biome change: it ends the previous stretch.
// The fresh log has to observe the biome again and stay live for its own
// 3 minutes. A duplicate biome RPC inside the same log does not move
// the start. The log must have been written the last time that client's
// file was read.
//
// All watched Roblox sessions share one detection thread. On 2026-11-02
// seven clients were open. One title-screen Play hunt blocked that thread
// for 90s, so every other tail, including A9DE0, went unread together.
// A9DE0's own file never stalled: Graveyard at 17:33:26.745Z, a line at
// 17:36:29.855Z (longest gap 0.253s), join unchanged since 17:01:03Z, and
// the process stayed up until the player closed it at 17:43:25Z. Both
// suppresses landed in the same second because that was when the shared
// thread resumed, not because each process died.
//
// Silence is how old the last line was when THAT client's file was read
// (tailReadAtMs). Time spent afterwards on the other sessions' reads and
// process snapshots is not a stall. Callers must read every tail before
// they ask, so a biome that already ended is applied first.
struct SinisterWatchProof {
    bool processAlive = false;
    bool inGame = false;
    int64_t lastLineAtMs = 0;
    // Wall time when this client's file was last read. 0 means "use nowMs".
    int64_t tailReadAtMs = 0;
    int64_t disconnectAtMs = 0;
};

struct SinisterBiomeClock {
    static constexpr int64_t kInferAfterMs = 3 * 60 * 1000;
    // Measured against the last line actually read. A live Player log in
    // this session never went a second without a line, so 45s is a stopped
    // tail, not an idle Graveyard.
    static constexpr int64_t kMaxLogSilenceMs = 45 * 1000;
    // lastLineAtMs and the Graveyard start are both the line's write time.
    // A couple of seconds of skew still counts as the tail having reached
    // this stretch. Noise lines move lastLineAtMs the same way a presence
    // line does.
    static constexpr int64_t kLineSkewMs = 2000;

    enum class Decision { None, Infer, Clear, Suppressed };

    // Why sessionIsLive is false. None means the stretch is still live.
    enum class LiveBlock {
        None,
        Clock,
        Process,
        NotInGame,
        Disconnect,
        LogBehind,
        LogSilent
    };

    int64_t startedAtMs = 0;
    bool active = false;
    SinisterNpc npc = SinisterNpc::None;

    // Changing to another NPC biome ends the previous hold and starts a new
    // timer. Repeated observations of the same biome do not restart it.
    SinisterNpc observeBiome(SinisterNpc next, int64_t atMs) {
        if (npc == next) return SinisterNpc::None;
        const SinisterNpc cleared = active ? npc : SinisterNpc::None;
        observeEnd();
        npc = next;
        if (next != SinisterNpc::None) observeStart(atMs);
        return cleared;
    }

    // True only while this biome observation belongs to a live session.
    // nowMs is the decision time and still has to be positive. Silence is the
    // age of the last line at tailReadAtMs, so a later pass over the other
    // sessions does not make this file look stalled.
    static LiveBlock sessionBlock(int64_t nowMs, int64_t biomeStartedAtMs,
                                 const SinisterWatchProof& proof) {
        if (biomeStartedAtMs <= 0 || nowMs <= 0) return LiveBlock::Clock;
        if (!proof.processAlive) return LiveBlock::Process;
        if (!proof.inGame) return LiveBlock::NotInGame;
        if (proof.disconnectAtMs > 0 &&
            proof.disconnectAtMs >= biomeStartedAtMs) {
            return LiveBlock::Disconnect;
        }
        if (proof.lastLineAtMs <= 0 ||
            proof.lastLineAtMs + kLineSkewMs < biomeStartedAtMs) {
            return LiveBlock::LogBehind;
        }
        const int64_t readAt =
            proof.tailReadAtMs > 0 ? proof.tailReadAtMs : nowMs;
        if (readAt - proof.lastLineAtMs > kMaxLogSilenceMs) {
            return LiveBlock::LogSilent;
        }
        return LiveBlock::None;
    }

    static bool sessionIsLive(int64_t nowMs, int64_t biomeStartedAtMs,
                             const SinisterWatchProof& proof) {
        return sessionBlock(nowMs, biomeStartedAtMs, proof) ==
               LiveBlock::None;
    }

    static const char* sessionBlockReason(LiveBlock block) {
        switch (block) {
        case LiveBlock::None:
            return "";
        case LiveBlock::Clock:
            return "the biome clock is unset";
        case LiveBlock::Process:
            return "the Roblox process is not running";
        case LiveBlock::NotInGame:
            return "Roblox is not in a server";
        case LiveBlock::Disconnect:
            return "Roblox left or disconnected during this biome";
        case LiveBlock::LogBehind:
            return "the log tail never reached this biome";
        case LiveBlock::LogSilent:
            return "the log has not moved";
        }
        const LiveBlock unhandled = block;
        (void)unhandled;
        return "the session is not live";
    }

    // First observation of this Graveyard stretch. A repeat does not move the
    // start, so a second presence line cannot postpone the three-minute mark.
    void observeStart(int64_t atMs) {
        if (startedAtMs > 0 || atMs <= 0) return;
        startedAtMs = atMs;
        active = false;
    }

    // Leaves the stretch because the biome changed. True when Sinister had
    // already been inferred.
    bool observeEnd() {
        const bool wasActive = active;
        startedAtMs = 0;
        active = false;
        return wasActive;
    }

    // leaveUGC, a disconnect, or a newer Player log ends the stretch even
    // before 3 minutes. A later live log does not finish this timer. A soft
    // gap (missed process check, unread tail) must use tick() instead, so
    // one bad sample cannot cancel a Graveyard that is still going.
    Decision endStretch() {
        if (startedAtMs <= 0 && !active) return Decision::None;
        const bool wasActive = active;
        startedAtMs = 0;
        active = false;
        return wasActive ? Decision::Clear : Decision::Suppressed;
    }

    // True when this account already has a newer Player log. That file
    // replaces the older Graveyard watch. Equal times are the same file.
    static bool newerPlayerLogEndsStretch(int64_t thisLogFileTime,
                                          int64_t newestLogFileTimeForAccount) {
        return thisLogFileTime > 0 &&
               newestLogFileTimeForAccount > thisLogFileTime;
    }

    // Infer only when this stretch is still live at the three-minute mark.
    // A soft gap before that mark does not fire and does not erase the
    // start, so one missed process check cannot cancel a real Graveyard.
    // Once three minutes have passed, a dead session suppresses the stretch
    // for good. An alert that is already up clears as soon as the session dies.
    // leave, disconnect, and a new Player log call endStretch() instead.
    Decision tick(int64_t nowMs, bool sessionLive) {
        if (startedAtMs <= 0 || nowMs <= 0) return Decision::None;
        if (!sessionLive) {
            if (active) {
                startedAtMs = 0;
                active = false;
                return Decision::Clear;
            }
            if (nowMs - startedAtMs < kInferAfterMs) return Decision::None;
            startedAtMs = 0;
            active = false;
            return Decision::Suppressed;
        }
        if (active) return Decision::None;
        if (nowMs - startedAtMs < kInferAfterMs) return Decision::None;
        active = true;
        return Decision::Infer;
    }
};
