#include "AllocCounter.h"

#include <atomic>

#if defined(__APPLE__)
 #include <mach/mach.h>
 #include <pthread.h>
 #include <execinfo.h>
 #include <string>
 #include <cstdlib>

extern "C"
{
    typedef void (malloc_logger_t) (std::uint32_t type, std::uintptr_t arg1, std::uintptr_t arg2,
                                    std::uintptr_t arg3, std::uintptr_t result,
                                    std::uint32_t numHotFramesToSkip);
    extern malloc_logger_t* malloc_logger;   // exported by libsystem_malloc
}

namespace
{
    std::atomic<pthread_t> countingThread { nullptr };
    std::atomic<std::int64_t> allocations { 0 }, frees { 0 };
    malloc_logger_t* previousLogger = nullptr;

    // libmalloc's type bits
    constexpr std::uint32_t kAllocate = 2, kDeallocate = 4;

    void* firstStack[48];
    std::atomic<int> firstStackDepth { 0 };
    std::atomic<bool> capturing { false };
    std::string firstStackText;

    void hook (std::uint32_t type, std::uintptr_t a1, std::uintptr_t a2, std::uintptr_t a3,
               std::uintptr_t result, std::uint32_t skip)
    {
        if (pthread_equal (pthread_self(), countingThread.load (std::memory_order_relaxed)))
        {
            if (type & kAllocate)
            {
                allocations.fetch_add (1, std::memory_order_relaxed);
                bool expected = false;
                if (firstStackDepth.load() == 0 && capturing.compare_exchange_strong (expected, true))
                    firstStackDepth = backtrace (firstStack, 48);   // backtrace() doesn't malloc
            }
            if (type & kDeallocate) frees.fetch_add (1, std::memory_order_relaxed);
        }
        if (previousLogger != nullptr)
            previousLogger (type, a1, a2, a3, result, skip);
    }
}

namespace loopo2::render
{
bool allocCounterAvailable()   { return true; }

void allocCounterBegin()
{
    allocations = 0;
    frees = 0;
    countingThread = pthread_self();
    if (malloc_logger != hook)
    {
        previousLogger = malloc_logger;
        malloc_logger = hook;
    }
}

void allocCounterEnd()
{
    countingThread = nullptr;
}

std::int64_t allocCounterAllocations()  { return allocations.load(); }
std::int64_t allocCounterFrees()        { return frees.load(); }

std::int64_t processFootprintBytes()
{
    task_vm_info_data_t info {};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info (mach_task_self(), TASK_VM_INFO, (task_info_t) &info, &count) != KERN_SUCCESS)
        return -1;
    return (std::int64_t) info.phys_footprint;
}

void allocCounterResetFirstStack()
{
    firstStackDepth = 0;
    capturing = false;
    firstStackText.clear();
}

const char* allocCounterFirstStack()
{
    const int depth = firstStackDepth.load();
    if (depth <= 0)
        return "";
    if (firstStackText.empty())
    {
        char** symbols = backtrace_symbols (firstStack, depth);
        for (int i = 0; i < depth && symbols != nullptr; ++i)
            firstStackText += std::string ("    ") + symbols[i] + "\n";
        std::free (symbols);
    }
    return firstStackText.c_str();
}
} // namespace loopo2::render

#else
namespace loopo2::render
{
bool allocCounterAvailable()   { return false; }
void allocCounterBegin()       {}
void allocCounterEnd()         {}
std::int64_t allocCounterAllocations()  { return -1; }
std::int64_t allocCounterFrees()        { return -1; }
const char* allocCounterFirstStack()    { return ""; }
void allocCounterResetFirstStack()      {}
std::int64_t processFootprintBytes()    { return -1; }
}
#endif
