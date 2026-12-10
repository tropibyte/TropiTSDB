#include "storage/head.h"

#include <algorithm>
#include <cmath>

namespace ttsdb {

const char* appendResultName(AppendResult r) {
    switch (r) {
        case AppendResult::Ok: return "ok";
        case AppendResult::OutOfOrder: return "out_of_order";
        case AppendResult::Replaced: return "replaced";
        case AppendResult::TooOld: return "too_old";
        case AppendResult::Invalid: return "invalid";
    }
    return "invalid";
}

// ---------------------------------------------------------------- MemSeries

std::vector<Sample> MemSeries::chunkSamples(int64_t mint, int64_t maxt) const {
    std::vector<Sample> out;
    auto take = [&](const XorChunk& c) {
        if (c.numSamples() == 0 || c.maxTime() < mint || c.minTime() > maxt) return;
        for (const Sample& s : c.decode())
            if (s.t >= mint && s.t <= maxt) out.push_back(s);
    };
    for (const XorChunk& c : chunks) take(c);
    take(active);
    return out;
}

std::vector<Sample> MemSeries::samples(int64_t mint, int64_t maxt) const {
    std::vector<Sample> base = chunkSamples(mint, maxt);
    if (ooo.empty()) return base;
    std::map<int64_t, double> merged;
    for (const Sample& s : base) merged[s.t] = s.v;
    for (auto it = ooo.lower_bound(mint); it != ooo.end() && it->first <= maxt; ++it) merged[it->first] = it->second;
    std::vector<Sample> out;
    out.reserve(merged.size());
    for (const auto& [t, v] : merged) out.push_back({t, v});
    return out;
}

void MemSeries::truncateBefore(int64_t before) {
    chunks.erase(std::remove_if(chunks.begin(), chunks.end(), [&](const XorChunk& c) { return c.maxTime() < before; }),
                 chunks.end());
    if (active.numSamples() > 0 && active.maxTime() < before) active = XorChunk();
    ooo.erase(ooo.begin(), ooo.lower_bound(before));
}

size_t MemSeries::numSamples() const {
    size_t n = active.numSamples() + ooo.size();
    for (const XorChunk& c : chunks) n += c.numSamples();
    return n;
}

int64_t MemSeries::minTime() const {
    int64_t m = INT64_MAX;
    if (!chunks.empty()) m = chunks.front().minTime();
    else if (active.numSamples()) m = active.minTime();
    if (!ooo.empty()) m = std::min(m, ooo.begin()->first);
    return m;
}

// ----------------------------------------------------------------- Postings

void Postings::add(SeriesRef ref, const Labels& labels) {
    for (const auto& [n, v] : labels.pairs()) index_[n][v].insert(ref);
    all_.insert(ref);
}

void Postings::remove(SeriesRef ref, const Labels& labels) {
    for (const auto& [n, v] : labels.pairs()) {
        auto ni = index_.find(n);
        if (ni == index_.end()) continue;
        auto vi = ni->second.find(v);
        if (vi == ni->second.end()) continue;
        vi->second.erase(ref);
        if (vi->second.empty()) ni->second.erase(vi);
        if (ni->second.empty()) index_.erase(ni);
    }
    all_.erase(ref);
}

std::set<SeriesRef> Postings::matching(const Matcher& m) const {
    std::set<SeriesRef> out;
    auto ni = index_.find(m.name());
    // Series without the label have the value "".
    if (m.matches("")) {
        std::set<SeriesRef> withLabel;
        if (ni != index_.end())
            for (const auto& [v, refs] : ni->second) withLabel.insert(refs.begin(), refs.end());
        std::set_difference(all_.begin(), all_.end(), withLabel.begin(), withLabel.end(), std::inserter(out, out.end()));
    }
    if (ni == index_.end()) return out;
    if (m.type() == MatchType::Equal) {
        auto vi = ni->second.find(m.value());
        if (vi != ni->second.end()) out.insert(vi->second.begin(), vi->second.end());
        return out;
    }
    for (const auto& [v, refs] : ni->second)
        if (m.matches(v)) out.insert(refs.begin(), refs.end());
    return out;
}

std::set<SeriesRef> Postings::select(const std::vector<Matcher>& matchers) const {
    std::set<SeriesRef> result = all_;
    for (const Matcher& m : matchers) {
        std::set<SeriesRef> mm;
        if (m.type() == MatchType::NotEqual || m.type() == MatchType::NotRegex) {
            // Union of the values that pass the negative matcher.
            auto ni = index_.find(m.name());
            if (ni != index_.end())
                for (const auto& [v, refs] : ni->second)
                    if (m.matches(v)) mm.insert(refs.begin(), refs.end());
        } else {
            mm = matching(m);
        }
        std::set<SeriesRef> next;
        std::set_intersection(result.begin(), result.end(), mm.begin(), mm.end(), std::inserter(next, next.end()));
        result.swap(next);
        if (result.empty()) break;
    }
    return result;
}

std::vector<std::string> Postings::labelNames() const {
    std::vector<std::string> out;
    for (const auto& [n, vals] : index_) out.push_back(n);
    return out;
}

std::vector<std::string> Postings::labelValues(const std::string& name) const {
    std::vector<std::string> out;
    auto ni = index_.find(name);
    if (ni == index_.end()) return out;
    for (const auto& [v, refs] : ni->second) out.push_back(v);
    return out;
}

// --------------------------------------------------------------------- Head

SeriesRef Head::getOrCreate(const Labels& labels, bool* created) {
    uint64_t h = labels.hash();
    {
        std::shared_lock lock(mu_);
        auto range = byHash_.equal_range(h);
        for (auto it = range.first; it != range.second; ++it) {
            if (series_.at(it->second)->labels == labels) {
                if (created) *created = false;
                return it->second;
            }
        }
    }
    std::unique_lock lock(mu_);
    auto range = byHash_.equal_range(h);
    for (auto it = range.first; it != range.second; ++it) {
        if (series_.at(it->second)->labels == labels) {
            if (created) *created = false;
            return it->second;
        }
    }
    SeriesRef ref = nextRef_++;
    auto s = std::make_unique<MemSeries>();
    s->ref = ref;
    s->labels = labels;
    series_[ref] = std::move(s);
    byHash_.emplace(h, ref);
    postings_.add(ref, labels);
    if (created) *created = true;
    return ref;
}

void Head::restoreSeries(SeriesRef ref, const Labels& labels) {
    std::unique_lock lock(mu_);
    if (series_.count(ref)) return;
    auto s = std::make_unique<MemSeries>();
    s->ref = ref;
    s->labels = labels;
    series_[ref] = std::move(s);
    byHash_.emplace(labels.hash(), ref);
    postings_.add(ref, labels);
    nextRef_ = std::max(nextRef_, ref + 1);
}

AppendResult Head::append(SeriesRef ref, int64_t t, double v) {
    std::unique_lock lock(mu_);
    auto it = series_.find(ref);
    if (it == series_.end()) return AppendResult::Invalid;
    MemSeries& s = *it->second;
    if (s.maxTime != INT64_MIN && t < s.maxTime) {
        if (s.maxTime - t > opts_.oooWindowMs) return AppendResult::TooOld;
        bool replaced = s.ooo.count(t) != 0;
        s.ooo[t] = v;
        ++oooAccepted_;
        return replaced ? AppendResult::Replaced : AppendResult::OutOfOrder;
    }
    if (s.active.full()) {
        s.chunks.push_back(std::move(s.active));
        s.active = XorChunk();
    }
    s.active.append(t, v);
    s.maxTime = t;
    return AppendResult::Ok;
}

std::vector<Head::Selected> Head::select(const std::vector<Matcher>& matchers, int64_t mint, int64_t maxt) const {
    std::shared_lock lock(mu_);
    std::vector<Selected> out;
    for (SeriesRef ref : postings_.select(matchers)) {
        const MemSeries& s = *series_.at(ref);
        Selected sel{ref, s.labels, s.samples(mint, maxt)};
        if (!sel.samples.empty()) out.push_back(std::move(sel));
    }
    return out;
}

std::vector<Labels> Head::seriesLabels(const std::vector<Matcher>& matchers) const {
    std::shared_lock lock(mu_);
    std::vector<Labels> out;
    for (SeriesRef ref : postings_.select(matchers)) out.push_back(series_.at(ref)->labels);
    return out;
}

std::vector<std::string> Head::labelNames() const {
    std::shared_lock lock(mu_);
    return postings_.labelNames();
}

std::vector<std::string> Head::labelValues(const std::string& name) const {
    std::shared_lock lock(mu_);
    return postings_.labelValues(name);
}

void Head::truncateBefore(int64_t before) {
    std::unique_lock lock(mu_);
    for (auto it = series_.begin(); it != series_.end();) {
        MemSeries& s = *it->second;
        s.truncateBefore(before);
        if (s.numSamples() == 0 && s.maxTime < before) {
            postings_.remove(s.ref, s.labels);
            auto range = byHash_.equal_range(s.labels.hash());
            for (auto h = range.first; h != range.second; ++h) {
                if (h->second == s.ref) {
                    byHash_.erase(h);
                    break;
                }
            }
            it = series_.erase(it);
        } else {
            ++it;
        }
    }
}

size_t Head::numSeries() const {
    std::shared_lock lock(mu_);
    return series_.size();
}

uint64_t Head::numSamples() const {
    std::shared_lock lock(mu_);
    uint64_t n = 0;
    for (const auto& [ref, s] : series_) n += s->numSamples();
    return n;
}

int64_t Head::minTime() const {
    std::shared_lock lock(mu_);
    int64_t m = INT64_MAX;
    for (const auto& [ref, s] : series_) m = std::min(m, s->minTime());
    return m;
}

int64_t Head::maxTime() const {
    std::shared_lock lock(mu_);
    int64_t m = INT64_MIN;
    for (const auto& [ref, s] : series_) m = std::max(m, s->maxTime);
    return m;
}

}  // namespace ttsdb
