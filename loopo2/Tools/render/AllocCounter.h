#pragma once

// Counts heap allocations and frees made by one thread while counting is on,
// using libmalloc's malloc_logger hook (the one MallocStackLogging and
// Instruments use). macOS only; a no-op elsewhere. For checking that the
// audio callback never allocates.

#include <cstdint>

namespace loopo2::render
{

bool allocCounterAvailable();
void allocCounterBegin();     // start counting on the calling thread
void allocCounterEnd();
std::int64_t allocCounterAllocations();
std::int64_t allocCounterFrees();
// Call stack of the first allocation seen since the program started counting
// (symbolized; empty if none). Call only when not counting.
const char* allocCounterFirstStack();
void allocCounterResetFirstStack();
// This process's memory footprint in bytes (what Activity Monitor shows as
// "Memory"), or -1.
std::int64_t processFootprintBytes();

} // namespace loopo2::render
