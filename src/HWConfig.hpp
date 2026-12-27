#pragma once
// The bench's clock tree and log backend: XOSC (8 MHz) -> DPLL96M -> GCLK0 at 48 MHz through chip_atsamc21's
// Kvasir::Clocks::Sam::Tree (chip/ClockTree.hpp).

// uc_log.hpp reads kvasir_config.hpp (log sink, log clock) before anything else; every other header in
// any order.
#include "boards/PsuHmi.hpp"
#include "chip/chip.hpp"
#include "uc_log/uc_log.hpp"

using Clock = HW::SystickClock;

namespace HW {
using ComBackend = uc_log::ComBackend<uc_log::Tag::User>;

struct ClockSettings {
    // 8 MHz / (2 (3 + 1)) = 1 MHz x 48 = 48 MHz, inside f_IN 32 kHz..2 MHz (Table 45-52); 2 wait states at 2.7 V
    // (Table 45-41: 1 only to 38 MHz)
    using Tree
      = Kvasir::Clocks::Sam::Tree<{.cpu = clockSpeedValue, .source = {.hz = Board::crystalHz}}>;
    static_assert(Tree::dpll.div == 3 && Tree::dpll.ldr == 47 && Tree::dpll.ldrFrac == 0
                    && Tree::dpll.presc == 0 && Tree::dpll.gclkDiv == 1 && Tree::waitStates == 2,
                  "the solver result psu_hmi and rgb_rotary run on");
    using Provides = Tree::Provides;   // ClkMain and ProcessorClock at 48 MHz, which SysTick claims

    static void coreClockInit() { Tree::coreClockInit(); }

    static void peripheryClockInit() {}
};
}   // namespace HW
