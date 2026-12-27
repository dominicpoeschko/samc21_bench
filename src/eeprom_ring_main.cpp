// samc21_bench eeprom_ring: Kvasir::EepromEmulator over THREE rows of the C21's RWWEE array (chip_atsam_common
// NVMCTRL.hpp; the row count is free since the .eeprom layout is), written three times round the ring. Judges itself:
// RING|DONE|ok=..|fail=..
//
// What it shows
//   - `EepromEmulator<Clock, std::uint32_t, 3, Nvm::Array::rwwee>`: a value with its CRC-16 in the next slot of the
//     valid page, a full page moves on to the next page, the first page of a row erases the row before it once the
//     value is in - after every write exactly one page of the 12 is valid (rows of four 64-byte pages, DS60001479M
//     27.6.2), and it walks through all three rows
//   - every write read back from the flash (readFlashValue) and through value()
//   - what survives a reset: the boot line names the value the run before left (0 on an erased RWWEE array)
#include "HWConfig.hpp"
//
#include <array>
#include <chip/atsam_common/NVMCTRL.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <kvasir/Runtime/BootReport.hpp>
#include <kvasir/Runtime/FaultHandler.hpp>
#include <kvasir/Runtime/StackProtector.hpp>
#include <kvasir/StartUp/StartUp.hpp>
#include <kvasir/Util/Periodic.hpp>
#include <string_view>

using namespace std::chrono_literals;

using Ring = Kvasir::EepromEmulator<Clock, std::uint32_t, 3, Kvasir::Nvm::Array::rwwee>;

using StackProtector = Kvasir::StackProtector<>;
using FaultHandler   = Kvasir::Fault::HandlerFor<>;

using Startup = Kvasir::Startup::Startup<HW::ClockSettings,
                                         Clock,
                                         FaultHandler,
                                         HW::ComBackend,
                                         Kvasir::Boot::Report<>,
                                         StackProtector,
                                         Ring>;

namespace {
constexpr std::size_t rows        = 3;
constexpr std::size_t pagesPerRow = Kvasir::NVMCTRL::Traits::pagesPerRow;
constexpr std::size_t perRing
  = rows * pagesPerRow * Ring::numTypes;   // writes until the ring is round once

std::uint32_t ok   = 0;
std::uint32_t fail = 0;

void judge(bool             good,
           std::string_view what) {
    if(good) {
        ++ok;
    } else {
        ++fail;
        UC_LOG_E("RING|CHECK|{}|FAIL", what);
    }
}

struct Valid {
    std::size_t pages{};   // valid pages of the ring
    std::size_t row{};     // the row of the last one
};

Valid validPages() {
    Valid v{};
    for(std::size_t r = 0; r != rows; ++r) {
        for(auto const& page : Ring::rows[r].pages) {
            if(Ring::Index::validIndex(page.validBlock)) {
                ++v.pages;
                v.row = r;
            }
        }
    }
    return v;
}
}   // namespace

int main() {
    // the boot line (version, reset cause, what the run before ended in) came from Boot::Report before main
    std::uint32_t const stored = Ring::value();
    UC_LOG_I("RING|BOOT|stored={}|rows={}|pages={}|slots={}|at={:#x}",
             stored,
             rows,
             rows * pagesPerRow,
             Ring::numTypes,
             Ring::where());

    std::size_t   lastRow   = rows;   // none yet
    std::size_t   rowEnters = 0;
    unsigned      rowsSeen  = 0;
    std::uint32_t written   = stored;
    for(std::size_t i = 0; i != 3 * perRing; ++i) {
        Ring::value() = ++written;
        judge(Ring::writeValue(), "writeValue() true: the flash holds it");
        judge(Ring::readFlashValue() == written, "readFlashValue() = the value written");
        auto const v = validPages();
        judge(v.pages == 1, "exactly one valid page");
        if(v.row != lastRow) {
            ++rowEnters;
            lastRow = v.row;
        }
        rowsSeen |= 1U << v.row;
    }
    UC_LOG_I("RING|WALK|writes={}|rowEnters={}|rowsSeen={:#x}|last={}",
             3 * perRing,
             rowEnters,
             rowsSeen,
             written);
    judge(rowsSeen == 0b111U, "every row of the three held the valid page");
    judge(rowEnters >= 3 * rows, "three times round: nine row changes at least");
    judge(!Ring::pending(), "nothing pending");

    UC_LOG_I("RING|DONE|ok={}|fail={}", ok, fail);

    Kvasir::Every<Clock> tick{10s};
    while(true) {
        if(tick.due()) { UC_LOG_I("RING|IDLE|stored={}", Ring::readFlashValue()); }
        Startup::run<Kvasir::Hook::MainLoop>();
    }
}

template struct Kvasir::Startup::Start<Startup>;
