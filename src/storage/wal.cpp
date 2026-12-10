#include "storage/wal.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace ttsdb {

namespace fs = std::filesystem;

namespace {

void putU32(std::string& out, uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((v >> (8 * i)) & 0xFF));
}

uint32_t getU32(const std::string& in, size_t pos) {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(static_cast<uint8_t>(in[pos + static_cast<size_t>(i)])) << (8 * i);
    return v;
}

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
    throw std::runtime_error("bad varint in WAL record");
}

uint64_t zigzag(int64_t v) { return (static_cast<uint64_t>(v) << 1) ^ static_cast<uint64_t>(v >> 63); }
int64_t unzigzag(uint64_t v) { return static_cast<int64_t>(v >> 1) ^ -static_cast<int64_t>(v & 1); }

void putString(std::string& out, const std::string& s) {
    putVarint(out, s.size());
    out += s;
}

std::string getString(const std::string& in, size_t& pos) {
    uint64_t n = getVarint(in, pos);
    if (pos + n > in.size()) throw std::runtime_error("truncated string in WAL record");
    std::string s = in.substr(pos, n);
    pos += n;
    return s;
}

uint32_t crcTable[256];
bool crcInit = [] {
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crcTable[i] = c;
    }
    return true;
}();

}  // namespace

uint32_t crc32(const void* data, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) c = crcTable[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

Wal::~Wal() { close(); }

void Wal::open() {
    std::lock_guard<std::mutex> lock(mu_);
    if (f_) return;
    fs::path p(path_);
    if (p.has_parent_path()) fs::create_directories(p.parent_path());
    f_ = std::fopen(path_.c_str(), "ab");
    if (!f_) throw std::runtime_error("cannot open WAL " + path_);
}

void Wal::close() {
    std::lock_guard<std::mutex> lock(mu_);
    if (f_) {
        std::fflush(f_);
        std::fclose(f_);
        f_ = nullptr;
    }
}

std::string Wal::encodeSeries(uint64_t ref, const Labels& labels) {
    std::string p;
    p.push_back(1);
    putVarint(p, ref);
    putVarint(p, labels.size());
    for (const auto& [n, v] : labels.pairs()) {
        putString(p, n);
        putString(p, v);
    }
    return p;
}

std::string Wal::encodeSamples(const std::vector<WalSample>& samples) {
    std::string p;
    p.push_back(2);
    putVarint(p, samples.size());
    int64_t base = samples.empty() ? 0 : samples.front().t;
    putVarint(p, zigzag(base));
    for (const WalSample& s : samples) {
        putVarint(p, s.ref);
        putVarint(p, zigzag(s.t - base));
        float f = static_cast<float>(s.v);
        uint32_t bits;
        std::memcpy(&bits, &f, 4);
        putU32(p, bits);
    }
    return p;
}

void Wal::writeRecord(const std::string& payload) {
    std::string rec;
    putU32(rec, static_cast<uint32_t>(payload.size()));
    putU32(rec, crc32(payload.data(), payload.size()));
    rec += payload;
    std::lock_guard<std::mutex> lock(mu_);
    if (!f_) throw std::runtime_error("WAL is not open");
    if (std::fwrite(rec.data(), 1, rec.size(), f_) != rec.size()) throw std::runtime_error("WAL write failed");
}

void Wal::logSeries(uint64_t ref, const Labels& labels) { writeRecord(encodeSeries(ref, labels)); }

void Wal::logSamples(const std::vector<WalSample>& samples) {
    if (!samples.empty()) writeRecord(encodeSamples(samples));
}

void Wal::sync() {
    std::lock_guard<std::mutex> lock(mu_);
    if (f_) std::fflush(f_);
}

uint64_t Wal::sizeBytes() const {
    std::error_code ec;
    auto n = fs::file_size(path_, ec);
    return ec ? 0 : n;
}

void Wal::reset(const std::vector<std::pair<uint64_t, Labels>>& keep) {
    close();
    std::string tmp = path_ + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        for (const auto& [ref, labels] : keep) {
            std::string payload = encodeSeries(ref, labels);
            std::string rec;
            putU32(rec, static_cast<uint32_t>(payload.size()));
            putU32(rec, crc32(payload.data(), payload.size()));
            out << rec << payload;
        }
    }
    std::error_code ec;
    fs::remove(path_, ec);
    fs::rename(tmp, path_);
    open();
}

WalReplayStats Wal::replay(const std::function<void(uint64_t, const Labels&)>& onSeries,
                           const std::function<void(const WalSample&)>& onSample) {
    WalReplayStats st;
    std::ifstream in(path_, std::ios::binary);
    if (!in) return st;
    std::stringstream ss;
    ss << in.rdbuf();
    std::string data = ss.str();
    in.close();
    size_t pos = 0;
    while (pos < data.size()) {
        if (pos + 8 > data.size()) break;
        uint32_t len = getU32(data, pos);
        uint32_t crc = getU32(data, pos + 4);
        if (pos + 8 + len > data.size()) break;
        std::string payload = data.substr(pos + 8, len);
        if (crc32(payload.data(), payload.size()) != crc || payload.empty()) break;
        size_t p = 1;
        try {
            if (payload[0] == 1) {
                uint64_t ref = getVarint(payload, p);
                uint64_t n = getVarint(payload, p);
                std::vector<std::pair<std::string, std::string>> pairs;
                for (uint64_t i = 0; i < n; ++i) {
                    std::string name = getString(payload, p);
                    std::string value = getString(payload, p);
                    pairs.emplace_back(std::move(name), std::move(value));
                }
                onSeries(ref, Labels(std::move(pairs)));
                ++st.series;
            } else if (payload[0] == 2) {
                uint64_t n = getVarint(payload, p);
                int64_t base = unzigzag(getVarint(payload, p));
                for (uint64_t i = 0; i < n; ++i) {
                    WalSample s;
                    s.ref = getVarint(payload, p);
                    s.t = base + unzigzag(getVarint(payload, p));
                    if (p + 4 > payload.size()) throw std::runtime_error("truncated sample");
                    uint32_t bits = getU32(payload, p);
                    p += 4;
                    float f;
                    std::memcpy(&f, &bits, 4);
                    s.v = f;
                    onSample(s);
                    ++st.samples;
                }
            } else {
                break;
            }
        } catch (const std::exception&) {
            break;
        }
        ++st.records;
        pos += 8 + len;
    }
    if (pos < data.size()) {
        st.truncated = true;
        std::error_code ec;
        fs::resize_file(path_, pos, ec);
    }
    return st;
}

}  // namespace ttsdb
