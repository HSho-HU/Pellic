#pragma once

#include <cstddef>

namespace pellic {

struct MemoryStats {
    size_t workingSetBytes = 0;
    size_t privateBytes = 0;
};

void TrimIdleMemory() noexcept;
MemoryStats QueryProcessMemoryStats() noexcept;

}  // namespace pellic
