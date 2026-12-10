# TropiTSDB architecture

TropiTSDB is a time-series database in the style of Prometheus and InfluxDB,
written in C++20 with no third-party dependencies. It accepts samples over
HTTP (Influx line protocol and Prometheus text format), stores them in
Gorilla-compressed chunks, and answers a PromQL subset with
Prometheus-compatible JSON.

## Layout

```
src/core/      JSON, HTTP server, strings, logging, config (shared)
src/model/     Labels, series identity, label matchers, durations
src/chunk/     Bit stream, Gorilla chunk encoder/decoder, iterators
src/storage/   Head (active series), out-of-order buffer, WAL, blocks, compaction,
               retention, downsampling, postings index, Storage facade
src/ingest/    Line-protocol and Prometheus exposition parsers
src/promql/    Lexer, parser, AST, evaluator, functions
src/server/    REST routes
tools/ttsdbd/  Server executable
tools/ttsdb/   Offline tool: inspect blocks, load test data, run a query
tests/         Unit and integration tests (`tt_tests`)
```

## Data model

A series is identified by its sorted label set (`__name__` is the metric
name). Samples are `(int64 milliseconds, double)`. Series ids are assigned in
the head; a 64-bit FNV-1a hash of the label set finds existing series.

## Write path

1. Parse the request into (labels, timestamp, value) triples.
2. Append a record to the WAL (length + CRC32 + payload).
3. Append to the series' head chunk. A sample older than the series' max time
   goes to the out-of-order buffer if it is within `ooo_window` (default 10
   minutes); otherwise it is rejected. A sample with the same timestamp as an
   existing one replaces it (last write wins).
4. A head chunk is sealed after 120 samples.

## Chunk encoding (Gorilla)

Timestamps: first value raw (64 bits), second as a 32-bit delta, then
delta-of-delta in two's-complement buckets: `0` -> '0'; [-64, 63] -> '10' +
7 bits; [-256, 255] -> '110' + 9 bits; [-2048, 2047] -> '1110' + 12 bits;
else '1111' + 64 bits.

Values: XOR with the previous value; '0' if equal; '10' + meaningful bits when
they fit the previous leading/trailing window; else '11' + 5 bits leading
zeros (capped at 31) + 6 bits length + meaningful bits.

## Blocks, retention, downsampling

`compact()` writes head data older than `block_duration` (default 2h) into an
immutable block directory (`meta.json`, `chunks.bin`, `index.json`) and drops
it from the head and WAL. Retention removes blocks whose newest sample is older
than `now - retention`. Downsampling writes 5-minute and 1-hour rollups
(min, max, sum, count) aligned to epoch multiples of the resolution.

## Query engine

Supported PromQL:
- selectors with `=`, `!=`, `=~`, `!~` (regexes are fully anchored), `offset`
- range vectors `[5m]`, durations `ms s m h d w y` and combinations (`1h30m`)
- functions: `rate`, `irate`, `increase`, `delta`, `avg_over_time`,
  `min_over_time`, `max_over_time`, `sum_over_time`, `count_over_time`,
  `last_over_time`, `abs`, `ceil`, `floor`, `round`, `clamp_min`, `clamp_max`,
  `time`, `scalar`, `vector`
- aggregations: `sum`, `avg`, `min`, `max`, `count`, `topk`, `bottomk` with
  `by (...)` / `without (...)`
- binary operators `+ - * / % ^` and comparisons between vectors and scalars,
  vector/vector matching on identical label sets (`on`, `ignoring`)

Range vectors select samples in the left-open window `(t - range, t]`.
Instant selectors use a 5-minute lookback. `rate` and `increase` correct for
counter resets and are computed from the first and last samples in the window
(no extrapolation; documented difference from Prometheus).

## REST API

```
POST /api/v1/write                 Influx line protocol (precision=ns|us|ms|s)
POST /api/v1/import/prometheus     Prometheus text format (?timestamp=)
GET  /api/v1/query                 query, time
GET  /api/v1/query_range           query, start, end, step
GET  /api/v1/series                match[], start, end
GET  /api/v1/labels, /api/v1/label/{name}/values
POST /api/v1/admin/compact, /api/v1/admin/retention
GET  /api/v1/status/tsdb, /health
```

## Test plan

Bit stream; chunk round trips (random walks, constant series, NaN/Inf,
irregular intervals); head ordering and OOO; WAL replay incl. torn tail;
compaction + reload; retention; downsampling; matchers; postings; parser
precedence; each function against hand-computed series; aggregations;
line protocol escaping; REST end-to-end via the router.
