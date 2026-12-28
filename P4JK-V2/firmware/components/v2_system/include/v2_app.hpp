#pragma once
#include "v2_memory.hpp"

namespace v2::app {
// Single coordinator only. Runtime modules have no application handles.
using Id = uint64_t;
constexpr size_t capacity = 4;
enum class State : uint8_t {
    Starting, Foreground, Suspending, Suspended, Resuming, Ending, CleanupFailed
};

// The name has static lifetime. Each live instance owns a distinct context.
// Context and embedded leases must outlive cleanup, including failed attempts.
// Hooks run synchronously and must not throw. A failed suspend/resume leaves
// the previous mode intact. Stop must tolerate partial startup and retries.
using Hook = esp_err_t (*)(Id, void *);
struct Definition {
    const char *name;
    void *context;
    Hook start, suspend, resume, stop;
};

struct Info {
    Id id;
    const char *name;
    State state;
    size_t count, bytes;
    esp_err_t cleanup_error;
};

// IDs are sequential for this boot. Zero means admission failed. On startup
// failure the original error is returned and out still identifies the attempt.
// If cleanup also failed, query(out, ...) exposes its error for end(out) retry.
esp_err_t start(const Definition &definition, Id &out);
// Suspend the current foreground before starting or resuming another instance.
Id foreground();
esp_err_t track(Id id, Lease &lease, void *handle, Lease::Release release, size_t bytes = 0);
esp_err_t suspend(Id id);
esp_err_t resume(Id id);
esp_err_t end(Id id);
bool query(Id id, Info &out);
// Returns total live entries, even if the caller's buffer is smaller.
size_t list(Info *out, size_t limit);
}
