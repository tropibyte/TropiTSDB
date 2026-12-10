#include <filesystem>

#include "storage/storage.h"
#include "test.h"

using namespace ttsdb;
namespace fs = std::filesystem;

static Labels L(const char* name, std::initializer_list<std::pair<std::string, std::string>> extra = {}) {
    std::vector<std::pair<std::string, std::string>> p(extra);
    p.emplace_back(kMetricName, name);
    return Labels(std::move(p));
}

static fs::path tempDir(const char* name) {
    fs::path d = fs::temp_directory_path() / name;
    fs::remove_all(d);
    return d;
}

TEST(storage, head_append_and_select) {
    Head h;
    SeriesRef a = h.getOrCreate(L("up", {{"job", "api"}}));
    SeriesRef b = h.getOrCreate(L("up", {{"job", "web"}}));
    bool created = true;
    CHECK_EQ(h.getOrCreate(L("up", {{"job", "api"}}), &created), a);
    CHECK(!created);
    for (int i = 0; i < 300; ++i) {
        CHECK(h.append(a, i * 1000, i) == AppendResult::Ok);
        CHECK(h.append(b, i * 1000, 2 * i) == AppendResult::Ok);
    }
    auto sel = h.select({Matcher(kMetricName, "up", MatchType::Equal), Matcher("job", "web", MatchType::Equal)}, 10'000, 19'000);
    REQUIRE(sel.size() == 1);
    CHECK_EQ(sel[0].samples.size(), size_t(10));
    CHECK_EQ(sel[0].samples[0].v, 20.0);
    CHECK_EQ(h.numSeries(), size_t(2));
    CHECK_EQ(h.numSamples(), uint64_t(600));
    CHECK(h.append(999, 0, 0) == AppendResult::Invalid);
}

TEST(storage, out_of_order_window) {
    Head h(HeadOptions{60'000});
    SeriesRef s = h.getOrCreate(L("temp"));
    h.append(s, 100'000, 1);
    h.append(s, 200'000, 3);
    CHECK(h.append(s, 150'000, 2) == AppendResult::OutOfOrder);
    CHECK(h.append(s, 150'000, 2.5) == AppendResult::Replaced);
    CHECK(h.append(s, 100'000, 9) == AppendResult::TooOld);
    auto sel = h.select({Matcher(kMetricName, "temp", MatchType::Equal)}, 0, 300'000);
    REQUIRE(sel.size() == 1);
    REQUIRE(sel[0].samples.size() == 3);
    CHECK_EQ(sel[0].samples[1].t, int64_t(150'000));
    CHECK_EQ(sel[0].samples[1].v, 2.5);
    CHECK_EQ(h.outOfOrderAccepted(), uint64_t(2));
}

TEST(storage, postings_and_matchers) {
    Head h;
    h.getOrCreate(L("http", {{"code", "200"}, {"job", "api"}}));
    h.getOrCreate(L("http", {{"code", "500"}, {"job", "api"}}));
    h.getOrCreate(L("http", {{"code", "404"}, {"job", "web"}}));
    auto count = [&](std::vector<Matcher> m) { return h.seriesLabels(m).size(); };
    CHECK_EQ(count({Matcher("job", "api", MatchType::Equal)}), size_t(2));
    CHECK_EQ(count({Matcher("code", "200|404", MatchType::Regex)}), size_t(2));
    CHECK_EQ(count({Matcher("code", "500", MatchType::NotEqual)}), size_t(2));
    CHECK_EQ(count({Matcher("job", "api", MatchType::Equal), Matcher("code", "2..", MatchType::NotRegex)}), size_t(1));
    CHECK_EQ(count({Matcher("missing", "", MatchType::Equal)}), size_t(3));
    CHECK_EQ(h.labelValues("code").size(), size_t(3));
    CHECK_EQ(h.labelNames().size(), size_t(3));
}

TEST(storage, wal_replay) {
    fs::path dir = tempDir("ttsdb_wal_test");
    {
        StorageOptions o;
        o.dir = dir.string();
        Storage st(o);
        st.open();
        for (int i = 0; i < 100; ++i) st.append(L("cpu", {{"host", "a"}}), 1000LL * i, i * 0.5);
        st.append(L("mem", {{"host", "a"}}), 5000, 1024);
        st.close();
    }
    StorageOptions o;
    o.dir = dir.string();
    Storage st(o);
    st.open();
    auto data = st.select({Matcher(kMetricName, "cpu", MatchType::Equal)}, 0, 1'000'000);
    REQUIRE(data.size() == 1);
    REQUIRE(data[0].second.size() == 100);
    CHECK_EQ(data[0].second[99].v, 49.5);
    CHECK_EQ(st.series({Matcher("host", "a", MatchType::Equal)}).size(), size_t(2));
    fs::remove_all(dir);
}

TEST(storage, wal_torn_tail) {
    fs::path dir = tempDir("ttsdb_wal_torn");
    fs::create_directories(dir);
    std::string path = (dir / "wal.log").string();
    {
        Wal w(path);
        w.open();
        w.logSeries(1, L("x"));
        w.logSamples({{1, 1000, 1}, {1, 2000, 2}});
        w.close();
    }
    {
        std::FILE* f = std::fopen(path.c_str(), "ab");
        std::fputs("\x10\x00\x00\x00garbage", f);
        std::fclose(f);
    }
    Wal w(path);
    int series = 0, samples = 0;
    WalReplayStats st = w.replay([&](uint64_t, const Labels&) { ++series; }, [&](const WalSample&) { ++samples; });
    CHECK(st.truncated);
    CHECK_EQ(series, 1);
    CHECK_EQ(samples, 2);
    WalReplayStats again = w.replay([](uint64_t, const Labels&) {}, [](const WalSample&) {});
    CHECK(!again.truncated);
    CHECK_EQ(crc32("123456789", 9), 0xCBF43926u);
    fs::remove_all(dir);
}

TEST(storage, compaction_blocks_and_reopen) {
    fs::path dir = tempDir("ttsdb_compact_test");
    const int64_t hour = 3600'000;
    StorageOptions o;
    o.dir = dir.string();
    o.blockDurationMs = 2 * hour;
    o.rollupResolutionsMs = {5 * 60'000};
    {
        Storage st(o);
        st.open();
        for (int64_t t = 0; t < 6 * hour; t += 60'000) st.append(L("load", {{"host", "a"}}), t, static_cast<double>(t / 60'000 % 50));
        int written = st.compact(6 * hour + 1);
        CHECK(written >= 2);
        CHECK(st.numBlocks() >= 2);
        auto data = st.select({Matcher(kMetricName, "load", MatchType::Equal)}, 0, 6 * hour);
        REQUIRE(data.size() == 1);
        CHECK_EQ(data[0].second.size(), size_t(360));
        st.append(L("load", {{"host", "a"}}), 6 * hour, 7);
        st.close();
    }
    Storage st(o);
    st.open();
    auto data = st.select({Matcher(kMetricName, "load", MatchType::Equal)}, 0, 7 * hour);
    REQUIRE(data.size() == 1);
    CHECK_EQ(data[0].second.size(), size_t(361));
    auto rolled = st.selectRollup({Matcher(kMetricName, "load", MatchType::Equal), Matcher(kRollupLabel, "count", MatchType::Equal)},
                                  5 * 60'000, 0, 2 * hour);
    REQUIRE(rolled.size() == 1);
    CHECK_EQ(rolled[0].second.front().v, 5.0);
    CHECK_EQ(st.labelNames().size(), size_t(2));
    fs::remove_all(dir);
}

TEST(storage, retention) {
    fs::path dir = tempDir("ttsdb_retention_test");
    const int64_t hour = 3600'000;
    StorageOptions o;
    o.dir = dir.string();
    o.blockDurationMs = hour;
    o.retentionMs = 10 * hour;
    o.rollupResolutionsMs = {};
    Storage st(o);
    st.open();
    for (int64_t t = 0; t < 4 * hour; t += 300'000) st.append(L("m"), t, 1);
    st.compact(5 * hour);
    size_t before = st.numBlocks();
    CHECK(before >= 3);
    CHECK_EQ(st.applyRetention(8 * hour), 0);
    CHECK_EQ(st.applyRetention(30 * hour), static_cast<int>(before));
    CHECK_EQ(st.numBlocks(), size_t(0));
    fs::remove_all(dir);
}

TEST(storage, downsample) {
    std::vector<SeriesData> raw = {{L("m"), {{0, 1}, {60'000, 5}, {299'999, 3}, {300'000, 10}}}};
    auto out = downsample(raw, 300'000);
    REQUIRE(out.size() == 4);
    auto find = [&](const char* agg) -> const std::vector<Sample>& {
        for (const auto& s : out)
            if (s.first.get(kRollupLabel) == agg) return s.second;
        throw std::runtime_error("missing");
    };
    CHECK_EQ(find("min")[0].v, 1.0);
    CHECK_EQ(find("max")[0].v, 5.0);
    CHECK_EQ(find("sum")[0].v, 9.0);
    CHECK_EQ(find("count")[0].v, 3.0);
    CHECK_EQ(find("count")[1].t, int64_t(300'000));
    CHECK_THROWS(downsample(raw, 0));
}

TEST(storage, invalid_input_rejected) {
    Storage st;
    st.open();
    AppendStats s = st.appendBatch({{L("9bad"), {0, 1}}, {L("ok", {{"__reserved", "x"}}), {0, 1}}, {L("fine"), {0, 1}}});
    CHECK_EQ(s.accepted, uint64_t(1));
    CHECK_EQ(s.rejected, uint64_t(2));
    CHECK_EQ(s.errors.size(), size_t(2));
}
