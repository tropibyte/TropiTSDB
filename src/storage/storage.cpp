#include "storage/storage.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <set>

#include "core/log.h"
#include "core/strings.h"

namespace ttsdb {

namespace fs = std::filesystem;
using core::Value;

Value AppendStats::toJson() const {
    Value errs = Value::array();
    for (const std::string& e : errors) errs.push(e);
    return Value::object({{"accepted", accepted},
                          {"out_of_order", outOfOrder},
                          {"replaced", replaced},
                          {"rejected", rejected},
                          {"errors", errs}});
}

void AppendStats::add(AppendResult r, const std::string& what) {
    switch (r) {
        case AppendResult::Ok: ++accepted; break;
        case AppendResult::OutOfOrder: ++accepted; ++outOfOrder; break;
        case AppendResult::Replaced: ++accepted; ++replaced; break;
        default:
            ++rejected;
            if (errors.size() < 10) errors.push_back(what + ": " + appendResultName(r));
    }
}

Storage::Storage(StorageOptions options) : opts_(std::move(options)), head_(HeadOptions{opts_.oooWindowMs}) {}

Storage::~Storage() { close(); }

std::string Storage::blocksDir() const { return (fs::path(opts_.dir) / "blocks").string(); }
std::string Storage::walPath() const { return (fs::path(opts_.dir) / "wal" / "wal.log").string(); }

void Storage::open() {
    if (opts_.dir.empty()) return;
    fs::create_directories(blocksDir());
    {
        std::unique_lock lock(blocksMu_);
        for (const auto& e : fs::directory_iterator(blocksDir())) {
            if (!e.is_directory()) continue;
            std::string name = e.path().filename().string();
            if (core::endsWith(name, ".tmp")) {
                std::error_code ec;
                fs::remove_all(e.path(), ec);  // interrupted compaction
                continue;
            }
            try {
                blocks_.push_back(Block::open(e.path().string()));
            } catch (const std::exception& ex) {
                core::logError("storage", "skipping block " + name + ": " + ex.what());
            }
        }
        std::sort(blocks_.begin(), blocks_.end(),
                  [](const Block& a, const Block& b) { return a.meta().minTime < b.meta().minTime; });
    }
    wal_ = std::make_unique<Wal>(walPath());
    WalReplayStats st = wal_->replay([this](uint64_t ref, const Labels& l) { head_.restoreSeries(ref, l); },
                                     [this](const WalSample& s) { head_.append(s.ref, s.t, s.v); });
    if (st.truncated) core::logWarn("storage", "WAL had a torn tail; it was truncated");
    core::logInfo("storage", core::format("replayed %llu series and %llu samples, %zu blocks",
                                          static_cast<unsigned long long>(st.series),
                                          static_cast<unsigned long long>(st.samples), blocks_.size()));
    wal_->open();
}

void Storage::close() {
    if (wal_) {
        wal_->sync();
        wal_->close();
    }
}

AppendResult Storage::append(const Labels& labels, int64_t t, double v) {
    AppendStats st = appendBatch({{labels, Sample{t, v}}});
    if (st.accepted) return st.replaced ? AppendResult::Replaced : (st.outOfOrder ? AppendResult::OutOfOrder : AppendResult::Ok);
    return st.errors.empty() || st.errors[0].find("too_old") == std::string::npos ? AppendResult::Invalid
                                                                                   : AppendResult::TooOld;
}

AppendStats Storage::appendBatch(const std::vector<std::pair<Labels, Sample>>& samples) {
    AppendStats st;
    std::vector<WalSample> walSamples;
    for (const auto& [labels, s] : samples) {
        if (!validMetricName(labels.metricName())) {
            st.add(AppendResult::Invalid, "invalid metric name '" + labels.metricName() + "'");
            continue;
        }
        bool badLabel = false;
        for (const auto& [n, v] : labels.pairs())
            if (n != kMetricName && (!validLabelName(n) || core::startsWith(n, "__"))) badLabel = true;
        if (badLabel) {
            st.add(AppendResult::Invalid, labels.toString());
            continue;
        }
        bool created = false;
        SeriesRef ref = head_.getOrCreate(labels, &created);
        if (created && wal_) wal_->logSeries(ref, labels);
        AppendResult r = head_.append(ref, s.t, s.v);
        st.add(r, labels.toString());
        if (r == AppendResult::Ok || r == AppendResult::OutOfOrder || r == AppendResult::Replaced)
            walSamples.push_back({ref, s.t, s.v});
    }
    if (wal_ && !walSamples.empty()) {
        // Keep records small enough to replay incrementally.
        for (size_t i = 0; i < walSamples.size(); i += 5000) {
            std::vector<WalSample> part(walSamples.begin() + static_cast<long>(i),
                                        walSamples.begin() + static_cast<long>(std::min(walSamples.size(), i + 5000)));
            wal_->logSamples(part);
        }
        wal_->sync();
    }
    return st;
}

static bool isRollup(const Labels& l) { return l.has(kRollupLabel); }

std::vector<SeriesData> Storage::select(const std::vector<Matcher>& matchers, int64_t mint, int64_t maxt) const {
    std::map<Labels, std::map<int64_t, double>> merged;
    {
        std::shared_lock lock(blocksMu_);
        for (const Block& b : blocks_) {
            if (b.meta().resolutionMs != 0) continue;
            for (auto& [labels, samples] : b.select(matchers, mint, maxt))
                for (const Sample& s : samples) merged[labels][s.t] = s.v;
        }
    }
    for (auto& sel : head_.select(matchers, mint, maxt)) {
        if (isRollup(sel.labels)) continue;
        auto& m = merged[sel.labels];
        for (const Sample& s : sel.samples) m[s.t] = s.v;
    }
    std::vector<SeriesData> out;
    for (auto& [labels, m] : merged) {
        std::vector<Sample> v;
        v.reserve(m.size());
        for (const auto& [t, val] : m) v.push_back({t, val});
        out.emplace_back(labels, std::move(v));
    }
    return out;
}

std::vector<SeriesData> Storage::selectRollup(const std::vector<Matcher>& matchers, int64_t resolutionMs, int64_t mint,
                                              int64_t maxt) const {
    std::map<Labels, std::map<int64_t, double>> merged;
    std::shared_lock lock(blocksMu_);
    for (const Block& b : blocks_) {
        if (b.meta().resolutionMs != resolutionMs) continue;
        for (auto& [labels, samples] : b.select(matchers, mint, maxt))
            for (const Sample& s : samples) merged[labels][s.t] = s.v;
    }
    std::vector<SeriesData> out;
    for (auto& [labels, m] : merged) {
        std::vector<Sample> v;
        for (const auto& [t, val] : m) v.push_back({t, val});
        out.emplace_back(labels, std::move(v));
    }
    return out;
}

std::vector<Labels> Storage::series(const std::vector<Matcher>& matchers) const {
    std::set<Labels> all;
    {
        std::shared_lock lock(blocksMu_);
        for (const Block& b : blocks_)
            if (b.meta().resolutionMs == 0)
                for (const Labels& l : b.seriesLabels(matchers)) all.insert(l);
    }
    for (const Labels& l : head_.seriesLabels(matchers)) all.insert(l);
    return {all.begin(), all.end()};
}

std::vector<std::string> Storage::labelNames() const {
    std::set<std::string> all;
    {
        std::shared_lock lock(blocksMu_);
        for (const Block& b : blocks_)
            for (const std::string& n : b.labelNames())
                if (n != kRollupLabel) all.insert(n);
    }
    for (const std::string& n : head_.labelNames()) all.insert(n);
    return {all.begin(), all.end()};
}

std::vector<std::string> Storage::labelValues(const std::string& name) const {
    std::set<std::string> all;
    {
        std::shared_lock lock(blocksMu_);
        for (const Block& b : blocks_)
            if (b.meta().resolutionMs == 0)
                for (const std::string& v : b.labelValues(name)) all.insert(v);
    }
    for (const std::string& v : head_.labelValues(name)) all.insert(v);
    return {all.begin(), all.end()};
}

int Storage::compact(int64_t now) {
    if (opts_.dir.empty()) return 0;
    std::lock_guard<std::mutex> guard(compactMu_);
    int64_t bd = opts_.blockDurationMs;
    int64_t cutoff = ((now - bd) / bd) * bd;  // last block boundary at least one block old
    if (head_.minTime() >= cutoff || head_.numSeries() == 0) return 0;

    // Group head data older than the cutoff into block-aligned ranges.
    std::map<int64_t, std::vector<SeriesData>> byRange;
    head_.forEach([&](const MemSeries& s) {
        std::vector<Sample> old = s.chunkSamples(INT64_MIN, cutoff - 1);
        std::map<int64_t, std::vector<Sample>> parts;
        for (const Sample& smp : old) parts[(smp.t / bd) * bd].push_back(smp);
        for (auto& [start, samples] : parts) byRange[start].emplace_back(s.labels, std::move(samples));
    });
    int written = 0;
    std::vector<Block> fresh;
    for (auto& [start, series] : byRange) {
        fresh.push_back(Block::write(blocksDir(), series, 0));
        ++written;
        for (int64_t res : opts_.rollupResolutionsMs) {
            std::vector<SeriesData> rolled = downsample(series, res);
            if (!rolled.empty()) {
                fresh.push_back(Block::write(blocksDir(), rolled, res));
                ++written;
            }
        }
    }
    {
        std::unique_lock lock(blocksMu_);
        for (Block& b : fresh) blocks_.push_back(std::move(b));
        std::sort(blocks_.begin(), blocks_.end(),
                  [](const Block& a, const Block& b) { return a.meta().minTime < b.meta().minTime; });
    }
    head_.truncateBefore(cutoff);

    // Rewrite the WAL with what is left in the head.
    if (wal_) {
        std::vector<std::pair<uint64_t, Labels>> keep;
        std::vector<WalSample> samples;
        head_.forEach([&](const MemSeries& s) {
            keep.emplace_back(s.ref, s.labels);
            for (const Sample& smp : s.samples(cutoff, INT64_MAX)) samples.push_back({s.ref, smp.t, smp.v});
        });
        wal_->reset(keep);
        std::sort(samples.begin(), samples.end(), [](const WalSample& a, const WalSample& b) { return a.t < b.t; });
        for (size_t i = 0; i < samples.size(); i += 5000) {
            std::vector<WalSample> part(samples.begin() + static_cast<long>(i),
                                        samples.begin() + static_cast<long>(std::min(samples.size(), i + 5000)));
            wal_->logSamples(part);
        }
        wal_->sync();
    }
    core::logInfo("storage", core::format("compacted head data before %lld into %d blocks", static_cast<long long>(cutoff), written));
    return written;
}

int Storage::applyRetention(int64_t now) {
    std::unique_lock lock(blocksMu_);
    int removed = 0;
    for (auto it = blocks_.begin(); it != blocks_.end();) {
        if (blockExpired(it->meta(), now, opts_.retentionMs)) {
            std::error_code ec;
            fs::remove_all(it->dir(), ec);
            it = blocks_.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    return removed;
}

size_t Storage::numBlocks() const {
    std::shared_lock lock(blocksMu_);
    return blocks_.size();
}

std::vector<BlockMeta> Storage::blocks() const {
    std::shared_lock lock(blocksMu_);
    std::vector<BlockMeta> out;
    for (const Block& b : blocks_) out.push_back(b.meta());
    return out;
}

Value Storage::status() const {
    Value blocks = Value::array();
    for (const BlockMeta& m : this->blocks()) blocks.push(m.toJson());
    int64_t hmin = head_.minTime(), hmax = head_.maxTime();
    return Value::object({{"head", Value::object({{"series", head_.numSeries()},
                                                  {"samples", head_.numSamples()},
                                                  {"min_time", hmin == INT64_MAX ? Value() : Value(hmin)},
                                                  {"max_time", hmax == INT64_MIN ? Value() : Value(hmax)},
                                                  {"out_of_order_accepted", head_.outOfOrderAccepted()}})},
                          {"blocks", blocks},
                          {"wal_bytes", wal_ ? wal_->sizeBytes() : 0},
                          {"retention_ms", opts_.retentionMs},
                          {"block_duration_ms", opts_.blockDurationMs}});
}

}  // namespace ttsdb
