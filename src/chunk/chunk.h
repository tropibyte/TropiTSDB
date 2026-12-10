// Bit streams and Gorilla-compressed sample chunks.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ttsdb {

struct Sample {
    int64_t t = 0;  // milliseconds since the epoch
    double v = 0;
    bool operator==(const Sample& o) const;
};

class BitWriter {
public:
    void writeBit(bool bit);
    // Writes the low `nbits` bits of `value`, most significant first.
    void writeBits(uint64_t value, int nbits);
    const std::vector<uint8_t>& bytes() const { return bytes_; }
    size_t bitCount() const { return bits_; }

private:
    std::vector<uint8_t> bytes_;
    size_t bits_ = 0;
};

class BitReader {
public:
    BitReader(const uint8_t* data, size_t bitCount) : data_(data), bits_(bitCount) {}
    bool readBit();
    uint64_t readBits(int nbits);
    bool atEnd() const { return pos_ >= bits_; }
    size_t position() const { return pos_; }

private:
    const uint8_t* data_;
    size_t bits_;
    size_t pos_ = 0;
};

// Sign-extends the low `bits` bits of v.
int64_t signExtend(uint64_t v, int bits);

// An append-only chunk using delta-of-delta timestamps and XOR values.
class XorChunk {
public:
    static constexpr size_t kMaxSamples = 120;

    // Appends a sample; timestamps must not decrease. Returns false when the
    // chunk is full.
    bool append(int64_t t, double v);

    size_t numSamples() const { return count_; }
    bool full() const { return count_ >= kMaxSamples; }
    int64_t minTime() const { return minT_; }
    int64_t maxTime() const { return maxT_; }
    size_t sizeBytes() const { return w_.bytes().size(); }

    std::vector<Sample> decode() const;

    // Serialized form: count, minT, maxT, bit length, bytes.
    std::string serialize() const;
    static XorChunk deserialize(const std::string& data, size_t& pos);

private:
    BitWriter w_;
    size_t count_ = 0;
    int64_t minT_ = 0, maxT_ = 0;
    int64_t prevT_ = 0, prevDelta_ = 0;
    uint64_t prevV_ = 0;
    int prevLeading_ = -1, prevTrailing_ = 0;
};

}  // namespace ttsdb
