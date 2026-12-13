#include "core/memory_trim.h"

#include <windows.h>
#include <psapi.h>

namespace pellic {

void TrimIdleMemory() noexcept {
    ::HeapCompact(::GetProcessHeap(), 0);
    ::SetProcessWorkingSetSize(
        ::GetCurrentProcess(),
        static_cast<SIZE_T>(-1),
        static_cast<SIZE_T>(-1));
}

MemoryStats QueryProcessMemoryStats() noexcept {
    MemoryStats stats{};
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (::GetProcessMemoryInfo(
            ::GetCurrentProcess(),
            reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc),
            sizeof(pmc))) {
        stats.workingSetBytes = pmc.WorkingSetSize;
        stats.privateBytes = pmc.PrivateUsage;
    }
    return stats;
}

}  // namespace pellic
