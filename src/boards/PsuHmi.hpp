#pragma once
// The board samc21_bench runs on: the PSU front panel (psu_hmi), an ATSAMC21G17A with Y1, an 8 MHz ceramic resonator
// on XIN/XOUT (psu_hmi src/HWConfig.hpp). Its LEDs hang off a PCA9956B, so this bench has no LED of its own: the
// log is the output.
#include <cstdint>
#include <string_view>

namespace HW::Board {
inline constexpr std::string_view name      = "PSU front panel (ATSAMC21G17A)";
inline constexpr std::uint64_t    crystalHz = 8'000'000;
}   // namespace HW::Board
