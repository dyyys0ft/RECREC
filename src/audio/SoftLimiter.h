#pragma once

#include <cmath>
#include <cstdint>

namespace recrec
{
    // Soft-knee limiter above -3 dBFS. Everything below the knee passes at
    // unity, so quiet material keeps its level; peaks that would clip are
    // compressed smoothly instead of hard-clipping.
    inline int32_t SoftLimit(int32_t value)
    {
        constexpr int32_t knee = 23170;  // ~ -3 dBFS
        constexpr float span = 9597.0f;  // 32767 - knee
        if (value > knee)
            return knee + static_cast<int32_t>(
                span * std::tanhf((value - knee) / span));
        if (value < -knee)
            return -knee - static_cast<int32_t>(
                span * std::tanhf((-value - knee) / span));
        return value;
    }
}
