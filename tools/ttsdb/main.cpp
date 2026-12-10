// ttsdb: offline tool for a TropiTSDB data directory.
//
//   ttsdb import <data-dir> <file> [--format=line|prom] [--precision=ns]
//   ttsdb query  <data-dir> <promql> [--time=<rfc3339|unix>]
//   ttsdb range  <data-dir> <promql> --start=T --end=T --step=15s
//   ttsdb inspect <data-dir>
//   ttsdb bench  [--series=100] [--samples=1000]       compression benchmark (in memory)
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <random>
#include <sstream>

#include "core/log.h"
#include "core/strings.h"
#include "ingest/ingest.h"
#include "promql/promql.h"
#include "server/api.h"

using namespace ttsdb;

static int usage() {
    std::fprintf(stderr,
                 "usage:\n  ttsdb import <dir> <file> [--format=line|prom] [--precision=ns]\n"
                 "  ttsdb query <dir> <promql> [--time=T]\n  ttsdb range <dir> <promql> --start=T --end=T --step=D\n"
                 "  ttsdb inspect <dir>\n  ttsdb bench [--series=N] [--samples=N]\n");
    return 2;
}

int main(int argc, char** argv) {
    core::setLogLevel(core::LogLevel::Warn);
    std::vector<std::string> args;
    std::map<std::string, std::string> flags;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (core::startsWith(a, "--") && a.find('=') != std::string::npos) flags[a.substr(2, a.find('=') - 2)] = a.substr(a.find('=') + 1);
        else args.push_back(a);
    }
    if (args.empty()) return usage();
    try {
        if (args[0] == "bench") {
            int nSeries = static_cast<int>(core::parseInt(flags.count("series") ? flags["series"] : "100").value_or(100));
            int nSamples = static_cast<int>(core::parseInt(flags.count("samples") ? flags["samples"] : "1000").value_or(1000));
            std::mt19937_64 rng(42);
            std::normal_distribution<double> noise(0, 1);
            size_t bytes = 0, samples = 0;
            auto t0 = std::chrono::steady_clock::now();
            for (int s = 0; s < nSeries; ++s) {
                XorChunk c;
                double v = 100 + s;
                for (int i = 0; i < nSamples; ++i) {
                    if (c.full()) {
                        bytes += c.sizeBytes();
                        c = XorChunk();
                    }
                    v += std::round(noise(rng) * 100) / 100;
                    c.append(1'700'000'000'000LL + i * 15'000LL, v);
                    ++samples;
                }
                bytes += c.sizeBytes();
            }
            double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            std::printf("%zu samples, %.2f bytes/sample, %.0f samples/s\n", samples, static_cast<double>(bytes) / static_cast<double>(samples),
                        static_cast<double>(samples) / secs);
            return 0;
        }
        if (args.size() < 2) return usage();
        StorageOptions so;
        so.dir = args[1];
        Storage st(so);
        st.open();
        if (args[0] == "import" && args.size() == 3) {
            std::ifstream in(args[2], std::ios::binary);
            if (!in) throw std::runtime_error("cannot open " + args[2]);
            std::stringstream ss;
            ss << in.rdbuf();
            std::string fmt = flags.count("format") ? flags["format"] : "line";
            ParsedBatch b = fmt == "prom" ? parsePrometheusText(ss.str(), systemClockMs())
                                          : parseLineProtocol(ss.str(), parsePrecision(flags.count("precision") ? flags["precision"] : "ns"), systemClockMs());
            AppendStats stats = st.appendBatch(b.samples);
            std::printf("%s\n", stats.toJson().dump(2).c_str());
            for (const std::string& e : b.errors) std::fprintf(stderr, "%s\n", e.c_str());
            return 0;
        }
        if (args[0] == "query" && args.size() == 3) {
            int64_t t = flags.count("time") ? parseTimeParam(flags["time"]) : systemClockMs();
            promql::Engine e(st);
            std::printf("%s\n", promql::Engine::toJson(e.instant(args[2], t), t).dump(2).c_str());
            return 0;
        }
        if (args[0] == "range" && args.size() == 3 && flags.count("start") && flags.count("end")) {
            promql::Engine e(st);
            int64_t s = parseTimeParam(flags["start"]);
            promql::Value v = e.range(args[2], s, parseTimeParam(flags["end"]), parseStepParam(flags.count("step") ? flags["step"] : "60"));
            std::printf("%s\n", promql::Engine::toJson(v, s).dump(2).c_str());
            return 0;
        }
        if (args[0] == "inspect") {
            std::printf("%s\n", st.status().dump(2).c_str());
            return 0;
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "ttsdb: %s\n", e.what());
        return 1;
    }
    return usage();
}
