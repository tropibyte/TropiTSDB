// ttsdbd: the TropiTSDB server.
//
//   ttsdbd [--config=tropitsdb.conf] [--server.port=9090] [--storage.data_dir=data]
//
// Compaction runs every `storage.compact_interval`, retention every
// `storage.retention_interval`.
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <thread>

#include "core/config.h"
#include "core/log.h"
#include "core/config.h"
#include "core/strings.h"
#include "server/api.h"

using namespace ttsdb;

namespace {
std::atomic<bool> g_stop{false};
void onSignal(int) { g_stop = true; }
}  // namespace

int main(int argc, char** argv) {
    core::Config cfg;
    std::string configPath = "tropitsdb.conf";
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (core::startsWith(a, "--config=")) configPath = a.substr(9);
        if (a == "--help" || a == "-h") {
            std::printf("usage: ttsdbd [--config=FILE] [--section.key=value ...]\n");
            return 0;
        }
    }
    std::string err;
    if (std::filesystem::exists(configPath) && !cfg.loadFile(configPath, &err)) {
        std::fprintf(stderr, "%s\n", err.c_str());
        return 1;
    }
    cfg.applyArgs(argc, argv);
    core::LogLevel level;
    if (core::parseLogLevel(cfg.getString("log.level", "info"), level)) core::setLogLevel(level);

    StorageOptions so;
    so.dir = cfg.getString("storage.data_dir", "data");
    so.blockDurationMs = cfg.getDurationMs("storage.block_duration", so.blockDurationMs);
    so.retentionMs = cfg.getDurationMs("storage.retention", so.retentionMs);
    so.oooWindowMs = cfg.getDurationMs("storage.out_of_order_window", so.oooWindowMs);
    so.rollupResolutionsMs.clear();
    for (const std::string& r : core::split(cfg.getString("storage.rollups", "5m,1h"), ',', true)) {
        int64_t ms = core::parseDurationMs(r);
        if (ms > 0) so.rollupResolutionsMs.push_back(ms);
    }
    Storage storage(so);
    try {
        storage.open();
    } catch (const std::exception& e) {
        core::logError("ttsdbd", std::string("cannot open storage: ") + e.what());
        return 1;
    }

    ApiOptions api;
    api.engine.lookbackMs = cfg.getDurationMs("query.lookback_delta", api.engine.lookbackMs);
    api.engine.maxSamples = static_cast<size_t>(cfg.getInt("query.max_samples", static_cast<int64_t>(api.engine.maxSamples)));
    core::Router router;
    registerRoutes(router, storage, api);

    core::ServerOptions hs;
    hs.host = cfg.getString("server.host", "127.0.0.1");
    hs.port = static_cast<uint16_t>(cfg.getInt("server.port", 9090));
    hs.threads = static_cast<int>(cfg.getInt("server.threads", 8));
    hs.maxBodyBytes = static_cast<size_t>(cfg.getInt("server.max_body_mb", 64)) * 1024 * 1024;
    hs.serverName = "ttsdbd";
    core::Server server(router, hs);
    if (!server.start(&err)) {
        core::logError("ttsdbd", err);
        return 1;
    }
    core::logInfo("ttsdbd", core::format("listening on %s:%u, data in %s", hs.host.c_str(), server.port(), so.dir.c_str()));
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    int64_t compactMs = cfg.getDurationMs("storage.compact_interval", 60000);
    int64_t retentionMs = cfg.getDurationMs("storage.retention_interval", 600000);
    auto lastCompact = std::chrono::steady_clock::now(), lastRetention = lastCompact;
    while (!g_stop) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        auto now = std::chrono::steady_clock::now();
        try {
            if (now - lastCompact >= std::chrono::milliseconds(compactMs)) {
                storage.compact(systemClockMs());
                lastCompact = now;
            }
            if (now - lastRetention >= std::chrono::milliseconds(retentionMs)) {
                int n = storage.applyRetention(systemClockMs());
                if (n) core::logInfo("ttsdbd", core::format("retention removed %d blocks", n));
                lastRetention = now;
            }
        } catch (const std::exception& e) {
            core::logError("ttsdbd", std::string("maintenance failed: ") + e.what());
        }
    }
    server.stop();
    storage.close();
    core::logInfo("ttsdbd", "stopped");
    return 0;
}
