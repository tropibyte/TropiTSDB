#include "chunk/chunk.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace ttsdb {

namespace {

uint64_t toBits(double v) {
    uint64_t b;
    std::memcpy(&b, &v, 8);
    return b;
}

double fromBits(uint64_t b) {
    double v;
    std::memcpy(&v, &b, 8);
    return v;
}

void putU64(std::string& out, uint64_t v) {
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<char>((v >> (8 * i)) & 0xFF));
}

uint64_t getU64(const std::string& in, size_t& pos) {
    if (pos + 8 > in.size()) throw std::runtime_error("chunk data is truncated");
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<uint64_t>(static_cast<uint8_t>(in[pos + static_cast<size_t>(i)])) << (8 * i);
    pos += 8;
    return v;
}

}  // namespace

bool Sample::operator==(const Sample& o) const {
    if (t != o.t) return false;
    if (std::isnan(v) && std::isnan(o.v)) return true;
    return v == o.v;
}

void BitWriter::writeBit(bool bit) {
    if (bits_ % 8 == 0) bytes_.push_back(0);
    if (bit) bytes_.back() |= static_cast<uint8_t>(0x80 >> (bits_ % 8));
    ++bits_;
}

void BitWriter::writeBits(uint64_t value, int nbits) {
    for (int i = nbits - 1; i >= 0; --i) writeBit((value >> i) & 1);
}

bool BitReader::readBit() {
    if (pos_ >= bits_) throw std::runtime_error("read past the end of a bit stream");
    bool b = (data_[pos_ / 8] >> (7 - pos_ % 8)) & 1;
    ++pos_;
    return b;
}

uint64_t BitReader::readBits(int nbits) {
    uint64_t v = 0;
    for (int i = 0; i < nbits; ++i) v = (v << 1) | (readBit() ? 1 : 0);
    return v;
}

int64_t signExtend(uint64_t v, int bits) {
    if (bits >= 64) return static_cast<int64_t>(v);
    uint64_t sign = 1ULL << (bits - 1);
    v &= (1ULL << bits) - 1;
    return static_cast<int64_t>((v ^ sign) - sign);
}

bool XorChunk::append(int64_t t, double v) {
    if (full()) return false;
    if (count_ > 0 && t < maxT_) throw std::invalid_argument("chunk samples must be in time order");
    uint64_t bits = toBits(v);
    if (count_ == 0) {
        w_.writeBits(static_cast<uint64_t>(t), 64);
        w_.writeBits(bits, 64);
        minT_ = t;
    } else if (count_ == 1) {
        int64_t delta = t - prevT_;
        if (delta > INT32_MAX) throw std::invalid_argument("sample gap too large for a chunk");
        w_.writeBits(static_cast<uint64_t>(delta), 32);
        prevDelta_ = delta;
    } else {
        int64_t delta = t - prevT_;
        int64_t dod = delta - prevDelta_;
        if (dod == 0) {
            w_.writeBit(false);
        } else if (dod >= -64 && dod <= 64) {
            w_.writeBits(0b10, 2);
            w_.writeBits(static_cast<uint64_t>(dod), 7);
        } else if (dod >= -256 && dod <= 255) {
            w_.writeBits(0b110, 3);
            w_.writeBits(static_cast<uint64_t>(dod), 9);
        } else if (dod >= -2048 && dod <= 2047) {
            w_.writeBits(0b1110, 4);
            w_.writeBits(static_cast<uint64_t>(dod), 12);
        } else {
            w_.writeBits(0b1111, 4);
            w_.writeBits(static_cast<uint64_t>(dod), 64);
        }
        prevDelta_ = delta;
    }
    if (count_ > 0) {
        uint64_t x = bits ^ prevV_;
        if (x == 0) {
            w_.writeBit(false);
        } else {
            w_.writeBit(true);
            int leading = std::countl_zero(x);
            int trailing = std::countr_zero(x);
            if (prevLeading_ >= 0 && leading >= prevLeading_ && trailing >= prevTrailing_) {
                w_.writeBit(false);
                int sig = 64 - prevLeading_ - prevTrailing_;
                w_.writeBits(x >> prevTrailing_, sig);
            } else {
                w_.writeBit(true);
                int sig = 64 - leading - trailing;
                w_.writeBits(static_cast<uint64_t>(leading), 5);
                w_.writeBits(static_cast<uint64_t>(sig == 64 ? 0 : sig), 6);
                w_.writeBits(x >> trailing, sig);
                prevLeading_ = leading;
                prevTrailing_ = trailing;
            }
        }
    }
    prevT_ = t;
    prevV_ = bits;
    maxT_ = t;
    ++count_;
    return true;
}

std::vector<Sample> XorChunk::decode() const {
    std::vector<Sample> out;
    if (count_ == 0) return out;
    out.reserve(count_);
    BitReader r(w_.bytes().data(), w_.bitCount());
    int64_t t = static_cast<int64_t>(r.readBits(64));
    uint64_t v = r.readBits(64);
    out.push_back({t, fromBits(v)});
    int64_t delta = 0;
    int leading = 0, trailing = 0;
    for (size_t i = 1; i < count_; ++i) {
        if (i == 1) {
            delta = signExtend(r.readBits(32), 32);
        } else if (!r.readBit()) {
            // dod == 0
        } else if (!r.readBit()) {
            delta += signExtend(r.readBits(7), 7);
        } else if (!r.readBit()) {
            delta += signExtend(r.readBits(9), 9);
        } else if (!r.readBit()) {
            delta += signExtend(r.readBits(12), 12);
        } else {
            delta += static_cast<int64_t>(r.readBits(64));
        }
        t += delta;
        if (r.readBit()) {
            if (r.readBit()) {
                leading = static_cast<int>(r.readBits(5));
                int sig = static_cast<int>(r.readBits(6));
                if (sig == 0) sig = 64;
                trailing = 64 - leading - sig;
            }
            int sig = 64 - leading - trailing;
            v ^= r.readBits(sig) << trailing;
        }
        out.push_back({t, fromBits(v)});
    }
    return out;
}

std::string XorChunk::serialize() const {
    std::string out;
    putU64(out, count_);
    putU64(out, static_cast<uint64_t>(minT_));
    putU64(out, static_cast<uint64_t>(maxT_));
    putU64(out, w_.bitCount());
    putU64(out, static_cast<uint64_t>(prevT_));
    putU64(out, static_cast<uint64_t>(prevDelta_));
    putU64(out, prevV_);
    putU64(out, static_cast<uint64_t>(static_cast<int64_t>(prevLeading_)));
    putU64(out, static_cast<uint64_t>(prevTrailing_));
    out.append(reinterpret_cast<const char*>(w_.bytes().data()), w_.bytes().size());
    return out;
}

XorChunk XorChunk::deserialize(const std::string& in, size_t& pos) {
    XorChunk c;
    c.count_ = getU64(in, pos);
    c.minT_ = static_cast<int64_t>(getU64(in, pos));
    c.maxT_ = static_cast<int64_t>(getU64(in, pos));
    size_t bits = getU64(in, pos);
    c.prevT_ = static_cast<int64_t>(getU64(in, pos));
    c.prevDelta_ = static_cast<int64_t>(getU64(in, pos));
    c.prevV_ = getU64(in, pos);
    c.prevLeading_ = static_cast<int>(static_cast<int64_t>(getU64(in, pos)));
    c.prevTrailing_ = static_cast<int>(getU64(in, pos));
    size_t nbytes = (bits + 7) / 8;
    if (pos + nbytes > in.size() || c.count_ > kMaxSamples) throw std::runtime_error("chunk data is truncated or corrupt");
    for (size_t i = 0; i < bits; ++i) c.w_.writeBit((static_cast<uint8_t>(in[pos + i / 8]) >> (7 - i % 8)) & 1);
    pos += nbytes;
    return c;
}

}  // namespace ttsdb
