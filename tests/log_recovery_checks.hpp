#pragma once

// Included after the isolated log fixture helpers in watcher_test.cpp.
void testLogRewriteBetweenPolls() {
    std::printf("\nLog rewritten between polls\n");
    const auto path = logDir() + L"\\ZZTEST_Regrown_Player_ACCOUNT_last.log";
    writeClientLog(path, "11111111-2222-3333-4444-555555555555", "111111111", "RAINY", "401");
    const auto length = std::filesystem::file_size(path);
    std::vector<BiomeEvent> seen;
    RobloxLogWatcher watcher;
    const auto record = [&](const BiomeEvent& event) { seen.push_back(event); };
    check(watcher.startFile(path, true, record), "opens an in-place rewrite fixture");
    watcher.poll();
    const auto generation = watcher.sessionGeneration();
    writeClientLog(path, "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee", "222222222", "SNOWY", "402");
    check(std::filesystem::file_size(path) == length, "rewrite retains the previous byte length");
    for (int i = 0; i < 60 && seen.size() < 2; ++i) {
        watcher.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    check(seen.size() == 2 && seen.back().userId == "222222222" && seen.back().biome == "SNOWY",
          "equal-length rewrite cannot retain the old account or skip the first biome");
    check(watcher.sessionGeneration() > generation, "rewrite advances the session generation");
    watcher.stop();

    seen.clear();
    check(watcher.startFile(path, false, record), "bootstraps the previous join without replaying RPCs");
    watcher.poll();
    check(seen.empty() && watcher.joinInfo().userId == "222222222", "bootstrap remains silent");
    writeClientLog(path, "bbbbbbbb-bbbb-cccc-dddd-eeeeeeeeeeee", "333333333", "GLITCHED", "403");
    check(std::filesystem::file_size(path) > length, "new session regrows beyond the previous offset");
    watcher.poll();
    check(seen.size() == 1 && seen.front().userId == "333333333" && seen.front().biome == "GLITCHED",
          "regrown log clears bootstrapped state before processing new lines");
    const auto afterRewrite = watcher.sessionGeneration();
    {
        std::ofstream file(path.c_str(), std::ios::binary | std::ios::app);
        file << std::string(5000, 'x') << "\n";
    }
    watcher.poll();
    watcher.poll();
    check(seen.size() == 1 && watcher.sessionGeneration() == afterRewrite,
          "ordinary appends and idle polls do not replay earlier events");
    writeClientLog(path, "cccccccc-bbbb-cccc-dddd-eeeeeeeeeeee", "444444444", "GLITCHED", "404");
    {
        std::ofstream file(path.c_str(), std::ios::binary | std::ios::app);
        file << std::string(5000, 'x') << "\nleaveUGC\nold fragment";
    }
    watcher.poll();
    check(seen.size() == 2 && seen.back().userId == "444444444" && watcher.lastDisconnect().atMs,
          "a repeated suffix cannot hide a changed log header");
    watcher.stop();

    const auto header = [&] {
        std::ofstream file(path.c_str(), std::ios::binary);
        file << std::string(5000, 'x') << "\n";
    };
    header();
    appendClientSession(path, "dddddddd-bbbb-cccc-dddd-eeeeeeeeeeee", "555555555", "RAINY", "405");
    check(watcher.startFile(path, false, record), "bootstraps a log with a long shared header");
    {
        std::ofstream file(path.c_str(), std::ios::binary | std::ios::app);
        file << "leaveUGC\nold fragment";
    }
    watcher.poll();
    check(watcher.lastDisconnect().atMs && watcher.joinInfo().userId == "555555555",
          "records the previous disconnect before rotation");
    header();
    appendClientSession(path, "eeeeeeee-bbbb-cccc-dddd-eeeeeeeeeeee", "666666666", "SNOWY", "406");
    {
        std::ofstream file(path.c_str(), std::ios::binary | std::ios::app);
        file << std::string(80, 'y') << "\n";
    }
    watcher.poll();
    check(seen.size() == 3 && seen.back().userId == "666666666" &&
              watcher.lastDisconnect().atMs == 0 && watcher.joinInfo().complete(),
          "a shared header cannot hide a changed tail or carry an old disconnect into the new session");
    watcher.stop();

    // A long shared banner and identical diagnostic tail can surround a
    // different account or job. Split the join across the bootstrap buffer.
    const auto writeMiddle = [&](const char* job, const char* user, int extra) {
        {
            std::ofstream file(path.c_str(), std::ios::binary);
            file << std::string(65459, 'x') << "\r\n";
        }
        appendClientSession(path, job, user, "RAINY", "407");
        std::ofstream file(path.c_str(), std::ios::binary | std::ios::app);
        // Keep the end of the diagnostic line at the same absolute offset.
        file << std::string(5009 - std::strlen(user), 'y') << "\r\n" << std::string(extra, 'z');
    };
    const auto firstJob = "11111111-bbbb-cccc-dddd-eeeeeeeeeeee";
    const auto secondJob = "22222222-bbbb-cccc-dddd-eeeeeeeeeeee";
    writeMiddle(firstJob, "777777777", 0);
    seen.clear();
    check(watcher.startFile(path, false, record) && watcher.joinInfo().userId == "777777777" &&
              watcher.joinInfo().jobId == firstJob && seen.empty(),
          "a split join is bootstrapped without replaying the old biome");
    const auto originalGeneration = watcher.sessionGeneration();
    writeMiddle(secondJob, "777777777", 0);
    watcher.poll();
    check(seen.size() == 1 && watcher.joinInfo().jobId == secondJob &&
              watcher.sessionGeneration() > originalGeneration,
          "a changed job between matching log ends starts a new session");
    writeMiddle(secondJob, "888888888", 1);
    watcher.poll();
    check(seen.size() == 2 && seen.back().userId == "888888888" && watcher.joinInfo().jobId == secondJob,
          "a different account between matching log ends owns the new biome");
    writeMiddle(secondJob, "8888888889", 2);
    watcher.poll();
    check(seen.size() == 3 && seen.back().userId == "8888888889",
          "a longer user ID with the same digits at the start is a new account");
    const auto finalGeneration = watcher.sessionGeneration();
    {
        std::ofstream file(path.c_str(), std::ios::binary | std::ios::app);
        file << "further diagnostics\r\n";
    }
    watcher.poll();
    check(seen.size() == 3 && watcher.sessionGeneration() == finalGeneration,
          "normal appends preserve the current account without replay");
    watcher.stop();
    DeleteFileW(path.c_str());
}
