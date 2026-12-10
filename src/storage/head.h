// The head: in-memory series receiving new samples, with an inverted index
// from label pairs to series.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

#include "chunk/chunk.h"
#include "model/labels.h"

namespace ttsdb {

using SeriesRef = uint64_t;

enum class AppendResult { Ok, OutOfOrder, Replaced, TooOld, Invalid };
const char* appendResultName(AppendResult r);

struct MemSeries {
    SeriesRef ref = 0;
    Labels labels;
    std::vector<XorChunk> chunks;     // sealed, oldest first
    XorChunk active;
    std::map<int64_t, double> ooo;    // out-of-order and replaced samples
    int64_t maxTime = INT64_MIN;

    // In-order samples from the chunks only.
    std::vector<Sample> chunkSamples(int64_t mint, int64_t maxt) const;
    // All samples in [mint, maxt], sorted, with out-of-order and replaced
    // samples merged in (they win over a chunk sample at the same time).
    std::vector<Sample> samples(int64_t mint, int64_t maxt) const;
    // Drops everything older than `before` (chunks fully before it, and OOO entries).
    void truncateBefore(int64_t before);
    size_t numSamples() const;
    int64_t minTime() const;
};

// Inverted index: label name -> value -> series.
class Postings {
public:
    void add(SeriesRef ref, const Labels& labels);
    void remove(SeriesRef ref, const Labels& labels);
    // Series matching every matcher.
    std::set<SeriesRef> select(const std::vector<Matcher>& matchers) const;
    std::vector<std::string> labelNames() const;
    std::vector<std::string> labelValues(const std::string& name) const;
    const std::set<SeriesRef>& all() const { return all_; }

private:
    std::set<SeriesRef> matching(const Matcher& m) const;
    std::map<std::string, std::map<std::string, std::set<SeriesRef>>> index_;
    std::set<SeriesRef> all_;
};

struct HeadOptions {
    int64_t oooWindowMs = 10 * 60 * 1000;  // accept samples this far behind a series' newest sample
};

class Head {
public:
    explicit Head(HeadOptions opts = {}) : opts_(opts) {}

    // Finds or creates the series for the labels.
    SeriesRef getOrCreate(const Labels& labels, bool* created = nullptr);
    // Creates the series with a given ref (WAL replay).
    void restoreSeries(SeriesRef ref, const Labels& labels);
    AppendResult append(SeriesRef ref, int64_t t, double v);

    struct Selected {
        SeriesRef ref;
        Labels labels;
        std::vector<Sample> samples;
    };
    std::vector<Selected> select(const std::vector<Matcher>& matchers, int64_t mint, int64_t maxt) const;
    std::vector<Labels> seriesLabels(const std::vector<Matcher>& matchers) const;
    std::vector<std::string> labelNames() const;
    std::vector<std::string> labelValues(const std::string& name) const;

    // Calls fn(series) for every series (read lock held).
    template <typename Fn>
    void forEach(Fn&& fn) const {
        std::shared_lock lock(mu_);
        for (const auto& [ref, s] : series_) fn(*s);
    }
    // Drops data older than `before`; removes series left empty.
    void truncateBefore(int64_t before);

    size_t numSeries() const;
    uint64_t numSamples() const;
    int64_t minTime() const;
    int64_t maxTime() const;
    uint64_t outOfOrderAccepted() const { return oooAccepted_; }

private:
    HeadOptions opts_;
    mutable std::shared_mutex mu_;
    std::unordered_map<SeriesRef, std::unique_ptr<MemSeries>> series_;
    std::unordered_multimap<uint64_t, SeriesRef> byHash_;
    Postings postings_;
    SeriesRef nextRef_ = 1;
    uint64_t oooAccepted_ = 0;
};

}  // namespace ttsdb
