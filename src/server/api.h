// Prometheus-compatible HTTP API.
#pragma once

#include <functional>
#include <string>

#include "core/http.h"
#include "promql/promql.h"
#include "storage/storage.h"

namespace ttsdb {

struct ApiOptions {
    std::function<int64_t()> clock;  // milliseconds; defaults to the system clock
    promql::EngineOptions engine;
};

void registerRoutes(core::Router& router, Storage& storage, ApiOptions options = {});

// Accepts RFC 3339 ("2026-01-02T03:04:05Z", optional fraction) or Unix
// seconds with an optional fraction. Returns milliseconds; throws
// std::invalid_argument.
int64_t parseTimeParam(const std::string& s);
// "15s", "1m" or a number of seconds. Returns milliseconds.
int64_t parseStepParam(const std::string& s);
int64_t systemClockMs();

}  // namespace ttsdb
