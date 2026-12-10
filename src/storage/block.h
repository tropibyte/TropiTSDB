// Immutable on-disk blocks, retention and downsampling.
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "chunk/chunk.h"
#include "core/json.h"
#include "model/labels.h"
#include "storage/head.h"

namespace ttsdb {

constexpr const char* kRollupLabel = "__rollup__";

struct BlockMeta {
    std::string id;
    int64_t minTime = 0;  // inclusive, ms
    int64_t maxTime = 0;  // inclusive, ms (newest sample)
    uint64_t numSeries = 0;
    uint64_t numSamples = 0;
    uint64_t numChunks = 0;
    int64_t resolutionMs = 0;  // 0 = raw data

    core::Value toJson() const;
    static BlockMeta fromJson(const core::Value& v);
};

using SeriesData = std::pair<Labels, std::vector<Sample>>;

class Block {
public:
    // Writes a block directory under `parentDir` and returns it opened.
    static Block write(const std::string& parentDir, const std::vector<SeriesData>& series, int64_t resolutionMs = 0);
    static Block open(const std::string& dir);

    const BlockMeta& meta() const { return meta_; }
    const std::string& dir() const { return dir_; }

    std::vector<SeriesData> select(const std::vector<Matcher>& matchers, int64_t mint, int64_t maxt) const;
    std::vector<Labels> seriesLabels(const std::vector<Matcher>& matchers) const;
    std::vector<std::string> labelNames() const { return postings_.labelNames(); }
    std::vector<std::string> labelValues(const std::string& n) const { return postings_.labelValues(n); }
    bool overlaps(int64_t mint, int64_t maxt) const { return meta_.minTime <= maxt && meta_.maxTime >= mint; }

private:
    struct Entry {
        Labels labels;
        std::vector<XorChunk> chunks;
    };
    void buildPostings();

    std::string dir_;
    BlockMeta meta_;
    std::vector<Entry> series_;
    Postings postings_;
};

// True when every sample in the block is older than `now - retentionMs`.
bool blockExpired(const BlockMeta& meta, int64_t now, int64_t retentionMs);

// Rollups of raw series at a resolution: for each input series, four series
// labeled __rollup__="min" | "max" | "sum" | "count", one sample per bucket.
// Buckets are aligned to multiples of the resolution since the epoch and
// stamped with the bucket's start time.
std::vector<SeriesData> downsample(const std::vector<SeriesData>& raw, int64_t resolutionMs);

}  // namespace ttsdb
