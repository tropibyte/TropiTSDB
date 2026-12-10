# TropiTSDB HTTP API

The API follows the Prometheus HTTP API. Responses look like
`{"status":"success","data":...}` or
`{"status":"error","errorType":"bad_data","error":"..."}`.

Times are RFC 3339 (`2026-12-10T12:00:00Z`, optional fraction and offset) or
Unix seconds with an optional fraction. Durations are `250ms`, `15s`, `5m`,
`1h30m`, `2d`, `1w`, or a number of seconds.

## Writing

| Method | Path | Notes |
|---|---|---|
| POST | `/api/v1/write?precision=ns\|us\|ms\|s` | InfluxDB line protocol. Returns `{"accepted", "out_of_order", "replaced", "rejected", "errors"}` |
| POST | `/api/v1/import/prometheus?timestamp=T` | Prometheus text format; `timestamp` applies to lines without one |

Line protocol mapping: `cpu,host=a usage=1,idle=2 <ts>` becomes the series
`cpu_usage{host="a"}` and `cpu_idle{host="a"}`. A field named `value` keeps
the bare measurement name (`mem value=1` -> `mem`). String fields are ignored.

## Querying

| Method | Path | Parameters |
|---|---|---|
| GET/POST | `/api/v1/query` | `query`, `time` (default: now) |
| GET/POST | `/api/v1/query_range` | `query`, `start`, `end`, `step` |
| GET | `/api/v1/series` | `match[]` (one or more) |
| GET | `/api/v1/labels` | |
| GET | `/api/v1/label/{name}/values` | |
| GET | `/api/v1/rollup` | `match[]`, `resolution` (5m or 1h), `agg` (min/max/sum/count), `start`, `end` |
| GET | `/api/v1/format_query` | `query`; returns the normalized expression |

POST bodies may be `application/x-www-form-urlencoded`, as Grafana sends them.

Result shapes:

```json
{"resultType": "vector", "result": [{"metric": {"__name__": "up", "job": "api"}, "value": [1765400000, "1"]}]}
{"resultType": "matrix", "result": [{"metric": {...}, "values": [[1765400000, "1"], [1765400060, "1"]]}]}
{"resultType": "scalar", "result": [1765400000, "42"]}
```

## Administration

| Method | Path | Notes |
|---|---|---|
| GET | `/api/v1/status/tsdb` | head series/samples/time range, blocks, WAL size |
| POST | `/api/v1/admin/compact` | compact the head now |
| POST | `/api/v1/admin/retention` | apply retention now |
| GET | `/health`, `/-/ready` | |

## PromQL support

| Area | Supported |
|---|---|
| Selectors | `name{l="v", l!="v", l=~"re", l!~"re"}`, `{__name__=~"..."}`, `offset 5m`, range `[5m]` |
| Range functions | `rate`, `irate`, `increase`, `delta`, `idelta`, `avg/min/max/sum/count/last/stddev_over_time`, `changes`, `resets` |
| Other functions | `abs`, `ceil`, `floor`, `round(v, to)`, `sqrt`, `exp`, `ln`, `log2`, `log10`, `clamp`, `clamp_min`, `clamp_max`, `time`, `scalar`, `vector`, `absent`, `sort`, `sort_desc`, `timestamp` |
| Aggregations | `sum`, `avg`, `min`, `max`, `count`, `group`, `stddev`, `stdvar`, `topk`, `bottomk`, `quantile`; `by (...)`, `without (...)` before or after the arguments |
| Operators | `^` (right associative), `* / %`, `+ -`, comparisons with optional `bool`, `and`, `or`, `unless`; `on(...)` / `ignoring(...)` for one-to-one vector matching |

Regex matchers are fully anchored. Instant selectors look back 5 minutes
(`query.lookback_delta`). Range selectors cover `(t - range, t]`.
