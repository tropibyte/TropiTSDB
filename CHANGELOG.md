# Changelog

## 0.5.0 - 2026-12-10

First public release.

- Gorilla chunks (delta-of-delta timestamps, XOR values).
- In-memory head with an inverted label index and an out-of-order window.
- Write-ahead log with CRC-checked records and torn-tail recovery.
- Immutable blocks, retention and 5-minute / 1-hour rollups.
- InfluxDB line protocol and Prometheus text ingestion.
- PromQL subset: selectors, range functions, aggregations, binary and set operators.
- Prometheus-compatible HTTP API (`ttsdbd`) and an offline tool (`ttsdb`).
