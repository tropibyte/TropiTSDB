// Write-ahead log. Every record is: u32 payload length, u32 CRC-32 of the
// payload, payload. Payload type 1 defines a series (ref + labels), type 2
// carries samples. Replay stops at the first torn or corrupt record.
#pragma once

#include <cstdint>
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "chunk/chunk.h"
#include "model/labels.h"

namespace ttsdb {

uint32_t crc32(const void* data, size_t len);

struct WalSample {
    uint64_t ref;
    int64_t t;
    double v;
};

struct WalReplayStats {
    uint64_t records = 0;
    uint64_t series = 0;
    uint64_t samples = 0;
    bool truncated = false;  // a torn or corrupt tail was found and cut off
};

class Wal {
public:
    explicit Wal(std::string path) : path_(std::move(path)) {}
    ~Wal();
    Wal(const Wal&) = delete;
    Wal& operator=(const Wal&) = delete;

    void open();  // creates or appends
    void close();
    void logSeries(uint64_t ref, const Labels& labels);
    void logSamples(const std::vector<WalSample>& samples);
    void sync();
    // Replaces the log with a fresh one containing only `keep` series records.
    void reset(const std::vector<std::pair<uint64_t, Labels>>& keep);
    uint64_t sizeBytes() const;

    // Reads the log, calling the callbacks in order, and truncates a torn tail.
    WalReplayStats replay(const std::function<void(uint64_t, const Labels&)>& onSeries,
                          const std::function<void(const WalSample&)>& onSample);

    // Encoders, exposed for tests.
    static std::string encodeSeries(uint64_t ref, const Labels& labels);
    static std::string encodeSamples(const std::vector<WalSample>& samples);

private:
    void writeRecord(const std::string& payload);

    std::string path_;
    std::FILE* f_ = nullptr;
    mutable std::mutex mu_;
};

}  // namespace ttsdb
