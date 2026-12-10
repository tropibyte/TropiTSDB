#include "storage/block.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>

#include "core/strings.h"

namespace ttsdb {

namespace fs = std::filesystem;
using core::Value;

namespace {

void putVarint(std::string& out, uint64_t v) {
    while (v >= 0x80) {
        out.push_back(static_cast<char>((v & 0x7F) | 0x80));
        v >>= 7;
    }
    out.push_back(static_cast<char>(v));
}

uint64_t getVarint(const std::string& in, size_t& pos) {
    uint64_t v = 0;
    for (int shift = 0; shift < 64 && pos < in.size(); shift += 7) {
        uint8_t b = static_cast<uint8_t>(in[pos++]);
        v |= static_cast<uint64_t>(b & 0x7F) << shift;
        if (!(b & 0x80)) return v;
    }
    throw std::runtime_error("bad varint in block");
}

void putString(std::string& out, const std::string& s) {
    putVarint(out, s.size());
    out += s;
}

std::string getString(const std::string& in, size_t& pos) {
    uint64_t n = getVarint(in, pos);
    if (pos + n > in.size()) throw std::runtime_error("truncated block");
    std::string s = in.substr(pos, n);
    pos += n;
    return s;
}

std::string readAll(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open " + p.string());
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

int64_t floorDiv(int64_t a, int64_t b) {
    int64_t q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) --q;
    return q;
}

}  // namespace

Value BlockMeta::toJson() const {
    return Value::object({{"id", id},
                          {"min_time", minTime},
                          {"max_time", maxTime},
                          {"num_series", numSeries},
                          {"num_samples", numSamples},
                          {"num_chunks", numChunks},
                          {"resolution_ms", resolutionMs}});
}

BlockMeta BlockMeta::fromJson(const Value& v) {
    BlockMeta m;
    m.id = v.getString("id");
    m.minTime = v.getInt("min_time");
    m.maxTime = v.getInt("max_time");
    m.numSeries = static_cast<uint64_t>(v.getInt("num_series"));
    m.numSamples = static_cast<uint64_t>(v.getInt("num_samples"));
    m.numChunks = static_cast<uint64_t>(v.getInt("num_chunks"));
    m.resolutionMs = v.getInt("resolution_ms");
    return m;
}

Block Block::write(const std::string& parentDir, const std::vector<SeriesData>& series, int64_t resolutionMs) {
    Block b;
    b.meta_.resolutionMs = resolutionMs;
    b.meta_.minTime = INT64_MAX;
    b.meta_.maxTime = INT64_MIN;
    std::string data;
    std::vector<const SeriesData*> sorted;
    for (const SeriesData& s : series)
        if (!s.second.empty()) sorted.push_back(&s);
    std::sort(sorted.begin(), sorted.end(), [](const SeriesData* a, const SeriesData* b) { return a->first < b->first; });
    putVarint(data, sorted.size());
    for (const SeriesData* s : sorted) {
        Entry e;
        e.labels = s->first;
        XorChunk cur;
        for (const Sample& smp : s->second) {
            if (cur.full()) {
                e.chunks.push_back(std::move(cur));
                cur = XorChunk();
            }
            cur.append(smp.t, smp.v);
            b.meta_.minTime = std::min(b.meta_.minTime, smp.t);
            b.meta_.maxTime = std::max(b.meta_.maxTime, smp.t);
            ++b.meta_.numSamples;
        }
        if (cur.numSamples()) e.chunks.push_back(std::move(cur));
        putVarint(data, e.labels.size());
        for (const auto& [n, v] : e.labels.pairs()) {
            putString(data, n);
            putString(data, v);
        }
        putVarint(data, e.chunks.size());
        for (const XorChunk& c : e.chunks) data += c.serialize();
        b.meta_.numChunks += e.chunks.size();
        b.series_.push_back(std::move(e));
    }
    b.meta_.numSeries = b.series_.size();
    if (b.series_.empty()) b.meta_.minTime = b.meta_.maxTime = 0;
    b.meta_.id = core::format("%013lld-%s", static_cast<long long>(b.meta_.minTime), core::randomId(8).c_str());
    if (resolutionMs) b.meta_.id += "-r" + std::to_string(resolutionMs / 1000);
    fs::path dir = fs::path(parentDir) / b.meta_.id;
    fs::path tmp = fs::path(parentDir) / (b.meta_.id + ".tmp");
    fs::create_directories(tmp);
    {
        std::ofstream out(tmp / "chunks.bin", std::ios::binary);
        out.write(data.data(), static_cast<std::streamsize>(data.size()));
        if (!out) throw std::runtime_error("cannot write block chunks");
    }
    {
        std::ofstream out(tmp / "meta.json", std::ios::binary);
        out << b.meta_.toJson().dump(1) << '\n';
    }
    fs::rename(tmp, dir);
    b.dir_ = dir.string();
    b.buildPostings();
    return b;
}

Block Block::open(const std::string& dir) {
    Block b;
    b.dir_ = dir;
    b.meta_ = BlockMeta::fromJson(Value::parse(readAll(fs::path(dir) / "meta.json")));
    std::string data = readAll(fs::path(dir) / "chunks.bin");
    size_t pos = 0;
    uint64_t n = getVarint(data, pos);
    for (uint64_t i = 0; i < n; ++i) {
        Entry e;
        uint64_t nl = getVarint(data, pos);
        std::vector<std::pair<std::string, std::string>> pairs;
        for (uint64_t j = 0; j < nl; ++j) {
            std::string name = getString(data, pos);
            std::string value = getString(data, pos);
            pairs.emplace_back(std::move(name), std::move(value));
        }
        e.labels = Labels(std::move(pairs));
        uint64_t nc = getVarint(data, pos);
        for (uint64_t j = 0; j < nc; ++j) e.chunks.push_back(XorChunk::deserialize(data, pos));
        b.series_.push_back(std::move(e));
    }
    b.buildPostings();
    return b;
}

void Block::buildPostings() {
    for (size_t i = 0; i < series_.size(); ++i) postings_.add(i, series_[i].labels);
}

std::vector<SeriesData> Block::select(const std::vector<Matcher>& matchers, int64_t mint, int64_t maxt) const {
    std::vector<SeriesData> out;
    if (!overlaps(mint, maxt)) return out;
    for (SeriesRef i : postings_.select(matchers)) {
        const Entry& e = series_[i];
        std::vector<Sample> samples;
        for (const XorChunk& c : e.chunks) {
            if (c.maxTime() < mint || c.minTime() > maxt) continue;
            for (const Sample& s : c.decode())
                if (s.t >= mint && s.t <= maxt) samples.push_back(s);
        }
        if (!samples.empty()) out.emplace_back(e.labels, std::move(samples));
    }
    return out;
}

std::vector<Labels> Block::seriesLabels(const std::vector<Matcher>& matchers) const {
    std::vector<Labels> out;
    for (SeriesRef i : postings_.select(matchers)) out.push_back(series_[i].labels);
    return out;
}

bool blockExpired(const BlockMeta& meta, int64_t now, int64_t retentionMs) {
    return meta.minTime < now - retentionMs;
}

std::vector<SeriesData> downsample(const std::vector<SeriesData>& raw, int64_t resolutionMs) {
    if (resolutionMs <= 0) throw std::invalid_argument("resolution must be positive");
    std::vector<SeriesData> out;
    for (const auto& [labels, samples] : raw) {
        struct Agg {
            double min = 0, max = 0, sum = 0;
            uint64_t count = 0;
        };
        std::map<int64_t, Agg> buckets;
        for (const Sample& s : samples) {
            if (std::isnan(s.v)) continue;
            int64_t b = floorDiv(s.t, resolutionMs) * resolutionMs;
            Agg& a = buckets[b];
            if (a.count == 0) a.min = s.v;
            a.min = std::min(a.min, s.v);
            a.max = std::max(a.max, s.v);
            a.sum += s.v;
            ++a.count;
        }
        if (buckets.empty()) continue;
        std::vector<Sample> mn, mx, sm, ct;
        for (const auto& [t, a] : buckets) {
            mn.push_back({t, a.min});
            mx.push_back({t, a.max});
            sm.push_back({t, a.sum});
            ct.push_back({t, static_cast<double>(a.count)});
        }
        out.emplace_back(labels.with(kRollupLabel, "min"), std::move(mn));
        out.emplace_back(labels.with(kRollupLabel, "max"), std::move(mx));
        out.emplace_back(labels.with(kRollupLabel, "sum"), std::move(sm));
        out.emplace_back(labels.with(kRollupLabel, "count"), std::move(ct));
    }
    return out;
}

}  // namespace ttsdb
