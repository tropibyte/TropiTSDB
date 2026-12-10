#include <cmath>
#include <limits>
#include <random>

#include "chunk/chunk.h"
#include "test.h"

using namespace ttsdb;

static void roundTrip(const std::vector<Sample>& in) {
    XorChunk c;
    for (const Sample& s : in) REQUIRE(c.append(s.t, s.v));
    std::vector<Sample> out = c.decode();
    REQUIRE(out.size() == in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (!(out[i] == in[i])) {
            CHECK_EQ(out[i].t, in[i].t);
            CHECK_EQ(out[i].v, in[i].v);
            return;
        }
    }
    size_t pos = 0;
    std::string ser = c.serialize();
    XorChunk back = XorChunk::deserialize(ser, pos);
    CHECK_EQ(pos, ser.size());
    CHECK_EQ(back.decode().size(), in.size());
    CHECK_EQ(back.minTime(), in.front().t);
    CHECK_EQ(back.maxTime(), in.back().t);
}

TEST(chunk, bit_stream) {
    BitWriter w;
    w.writeBit(true);
    w.writeBits(0b1011, 4);
    w.writeBits(0xDEADBEEFCAFEBABEULL, 64);
    BitReader r(w.bytes().data(), w.bitCount());
    CHECK(r.readBit());
    CHECK_EQ(r.readBits(4), uint64_t(0b1011));
    CHECK_EQ(r.readBits(64), uint64_t(0xDEADBEEFCAFEBABEULL));
    CHECK(r.atEnd());
    CHECK_THROWS(r.readBit());
    CHECK_EQ(signExtend(0x7F, 7), int64_t(-1));
    CHECK_EQ(signExtend(0x3F, 7), int64_t(63));
}

TEST(chunk, regular_counter) {
    std::vector<Sample> s;
    double v = 0;
    for (int i = 0; i < 120; ++i) {
        v += 1 + (i * 37) % 50;
        s.push_back({1'700'000'000'000LL + i * 15'000LL, v});
    }
    roundTrip(s);
    XorChunk c;
    for (const Sample& x : s) c.append(x.t, x.v);
    CHECK(c.sizeBytes() < 120 * 4);  // well under 16 bytes per sample
    CHECK(c.full());
    CHECK(!c.append(1'800'000'000'000LL, 1));
}

TEST(chunk, constant_and_special_values) {
    std::vector<Sample> s;
    for (int i = 0; i < 50; ++i) s.push_back({i * 1000LL, 42.0});
    roundTrip(s);
    std::vector<Sample> special = {{0, 1.5},
                                   {10, std::numeric_limits<double>::quiet_NaN()},
                                   {20, std::numeric_limits<double>::infinity()},
                                   {30, -std::numeric_limits<double>::infinity()},
                                   {40, 0.0},
                                   {50, -0.0},
                                   {60, 1e300},
                                   {70, -3.25}};
    roundTrip(special);
}

TEST(chunk, irregular_intervals) {
    std::mt19937 rng(7);
    std::uniform_int_distribution<int> jitter(-20, 20);
    std::vector<Sample> s;
    int64_t t = 1'000'000;
    for (int i = 0; i < 120; ++i) {
        t += 10'000 + jitter(rng);
        s.push_back({t, static_cast<double>(i % 7) * 10.0 + 5.0});
    }
    roundTrip(s);
    std::vector<Sample> gaps;
    int64_t steps[] = {1000, 1000, 1200, 1000, 3000, 900000, 1000, 1000, 5'000'000, 1000};
    int64_t tt = 0;
    for (int64_t st : steps) {
        tt += st;
        gaps.push_back({tt, static_cast<double>(tt % 1000)});
    }
    roundTrip(gaps);
}

TEST(chunk, ordering) {
    XorChunk c;
    c.append(100, 1);
    CHECK_THROWS(c.append(50, 2));
    CHECK(c.append(100, 3));  // equal timestamps are allowed in a chunk
    CHECK_EQ(c.numSamples(), size_t(2));
}
