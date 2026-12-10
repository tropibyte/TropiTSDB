# TropiTSDB

TropiTSDB is a time-series database in the style of Prometheus and InfluxDB, written in C++20 with no third-party dependencies. It accepts samples in InfluxDB line protocol and the Prometheus text format, stores them in Gorilla-compressed chunks behind a write-ahead log, compacts them into immutable blocks with downsampled rollups, and answers a PromQL subset through a Prometheus-compatible HTTP API, so Grafana's Prometheus data source can query it directly.

## Features

- **Storage.** Delta-of-delta timestamp and XOR value compression takes about 1–2 bytes per sample. The head is in memory and has an inverted label index. A write-ahead log with CRC-checked records recovers data after a crash and cuts off a torn tail. Blocks are written on a two-hour boundary. Retention is applied per block, and 5-minute and 1-hour rollups (min, max, sum and count) are computed.
- **Writes.** Out-of-order samples are accepted within a configurable window, and the last write wins for a repeated timestamp. Metric and label names are validated, and each batch gets a detailed write report.
- **Ingest.** InfluxDB line protocol supports escapes, integer/unsigned/boolean fields and `ns`/`us`/`ms`/`s` precision. The Prometheus exposition format supports labels with escapes, `NaN` and `±Inf`, and optional timestamps.
- **PromQL.** Selectors support `=`, `!=`, `=~`, `!~` and `offset`. Range vectors are supported. The functions are `rate`, `irate`, `increase`, `delta`, `idelta`, `*_over_time`, `changes`, `resets`, `abs`, `ceil`, `floor`, `round`, `sqrt`, `exp`, `ln`, `log2`, `log10`, `clamp*`, `time`, `scalar`, `vector`, `absent`, `sort`, `sort_desc` and `timestamp`. The aggregations are `sum`, `avg`, `min`, `max`, `count`, `stddev`, `stdvar`, `topk`, `bottomk`, `quantile` and `group`, with `by` and `without`. Arithmetic and comparison operators support `bool`, `on` and `ignoring`, and the set operators `and`, `or` and `unless` are available.
- **API.** The endpoints are `/api/v1/query`, `/query_range`, `/series`, `/labels`, `/label/{name}/values`, `/status/tsdb`, admin compaction and retention, and a rollup read endpoint.
- **Tools.** `ttsdbd` is the server. `ttsdb` imports files, runs queries offline, inspects a data directory and benchmarks compression.

## Build

You need CMake 3.16+ and a C++20 compiler (MSVC 2022, GCC 11+ or Clang 14+).

```
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

On Windows, open the folder in Visual Studio 2022, or run `cmake -S . -B build -G "Visual Studio 17 2022"` and then `cmake --build build --config Release`.

The build options are `TT_BUILD_TESTS`, `TT_BUILD_TOOLS`, `TT_SANITIZE` and `TT_WARNINGS_AS_ERRORS`.

## Run

```
build/ttsdbd --config=config/tropitsdb.conf
```

```
curl -XPOST 'localhost:9090/api/v1/write?precision=s' --data-binary $'cpu,host=a usage=42.5 1765400000\ncpu,host=b usage=17 1765400000'
curl 'localhost:9090/api/v1/query?query=avg(cpu_usage)&time=1765400000'
curl 'localhost:9090/api/v1/query_range?query=rate(http_requests_total[5m])&start=1765400000&end=1765403600&step=60'
```

In Grafana, add a Prometheus data source pointing at `http://localhost:9090`.

See [docs/api.md](docs/api.md) for the API and [docs/architecture.md](docs/architecture.md) for the design.

## Differences from Prometheus

- `rate` and `increase` use the first and last samples in the window, without extrapolation to the window edges.
- There are no histograms, recording rules, alerting or remote write.

## Layout

```
src/core     JSON, HTTP server/client, config, logging
src/model    labels, matchers
src/chunk    bit streams, Gorilla chunks
src/storage  head, postings, WAL, blocks, retention, downsampling, Storage
src/ingest   line protocol and Prometheus text parsers
src/promql   lexer/parser and evaluator
src/server   HTTP API
tools        ttsdbd (server), ttsdb (offline tool)
tests        unit and integration tests
```

## License

MIT. See [LICENSE](LICENSE).
