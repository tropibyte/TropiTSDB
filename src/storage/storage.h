// Storage: the head, the WAL and the blocks behind one interface.
#pragma once

#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <vector>

#include "core/json.h"
#include "storage/block.h"
#include "storage/head.h"
#include "storage/wal.h"

namespace ttsdb {

struct StorageOptions {
    std::string dir;                                   // empty = in memory, no WAL or blocks
    int64_t blockDurationMs = 2 * 3600 * 1000LL;       // head data older than this is compacted
    int64_t retentionMs = 15 * 86400 * 1000LL;
    int64_t oooWindowMs = 10 * 60 * 1000LL;
    std::vector<int64_t> rollupResolutionsMs{5 * 60 * 1000LL, 3600 * 1000LL};
};

struct AppendStats {
    uint64_t accepted = 0;
    uint64_t outOfOrder = 0;
    uint64_t replaced = 0;
    uint64_t rejected = 0;
    std::vector<std::string> errors;  // first few rejection reasons
    core::Value toJson() const;
    void add(AppendResult r, const std::string& what);
};

class Storage {
public:
    explicit Storage(StorageOptions options = {});
    ~Storage();

    // Opens blocks and replays the WAL (no-op for in-memory storage).
    void open();
    void close();

    AppendResult append(const Labels& labels, int64_t t, double v);
    AppendStats appendBatch(const std::vector<std::pair<Labels, Sample>>& samples);

    // Raw samples for every series matching all matchers, merged across
    // blocks and the head, sorted by labels. Rollup series are excluded.
    std::vector<SeriesData> select(const std::vector<Matcher>& matchers, int64_t mint, int64_t maxt) const;
    // Rollup series at a resolution (from rollup blocks).
    std::vector<SeriesData> selectRollup(const std::vector<Matcher>& matchers, int64_t resolutionMs, int64_t mint,
                                         int64_t maxt) const;
    std::vector<Labels> series(const std::vector<Matcher>& matchers) const;
    std::vector<std::string> labelNames() const;
    std::vector<std::string> labelValues(const std::string& name) const;

    // Moves head data older than the last full block boundary before
    // (now - blockDuration) into blocks (plus rollups). Returns blocks written.
    int compact(int64_t now);
    // Deletes blocks whose data is entirely older than now - retention.
    int applyRetention(int64_t now);

    size_t numBlocks() const;
    std::vector<BlockMeta> blocks() const;
    const Head& head() const { return head_; }
    core::Value status() const;
    const StorageOptions& options() const { return opts_; }

private:
    std::string blocksDir() const;
    std::string walPath() const;

    StorageOptions opts_;
    Head head_;
    std::unique_ptr<Wal> wal_;
    mutable std::shared_mutex blocksMu_;
    std::vector<Block> blocks_;
    std::mutex compactMu_;
};

}  // namespace ttsdb
