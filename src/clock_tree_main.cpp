// samc21_bench clock_tree: Kvasir::Clocks::Sam::Tree on the SAM C21 - XOSC 8 MHz -> DPLL96M -> GCLK0 at 48 MHz, every
// wait bounded - and the clock gates' read-back. Judges itself: TREE|DONE|ok=..|fail=..
//
// What it shows
//   - the C21 Tree (chip_atsamc21 chip/ClockTree.hpp over atsam_common/ClockTree.hpp): Kvasir::XOSC::configure (GAIN
//     for 8 MHz, 20.8.5; STARTUP 0x6, Table 20-5), XoscReadyBound, DPLL::configure with LBYPASS (errata 1.25.1),
//     DpllLockBound, then RWS 2 (Table 45-41) and generator 0 on the DPLL; f_CPU checked against the speed grade
//     (Tables 45-8/45-9) at compile time
//   - its Provides: Hal::Clk<ClkMain, 48 MHz> and Startup::ProcessorClock<48 MHz>, the clock SysTick claims
//   - the read-back of what the Tree wrote: GENCTRL0.SRC (7 = DPLL96M, 16.8.3) and DIV, STATUS.XOSCRDY,
//     DPLLSTATUS.CLKRDY, NVMCTRL.CTRLB.RWS
//   - PM::isEnabled<Base>() on the C21 (atsam_common/ClockGate.hpp): SERCOM2 off after a reset (APBCMASK resets to 0,
//     17.8.9), on after PM::enable, off after PM::disable; NVMCTRL's two gates (AHBMASK and APBBMASK) both set
//   - the CPU clock against the printer's: a TREE|TICK line every 10 s of SysTick; the printer's receive times over
//     60 s give the real f_CPU (the resonator's tolerance, not the DPLL's)
//
// The Tree's refusals (64 MHz on a 48 MHz part, a DFLL kind, ...) are must-fail cases of chip_atsamc21
// (tests/conformance/tree_must_fail.cpp, ctest).
#include "HWConfig.hpp"
//
#include <chrono>
#include <cstdint>
#include <kvasir/Runtime/BootReport.hpp>
#include <kvasir/Runtime/FaultHandler.hpp>
#include <kvasir/Runtime/StackProtector.hpp>
#include <kvasir/StartUp/StartUp.hpp>
#include <kvasir/Util/Periodic.hpp>
#include <string_view>

using namespace std::chrono_literals;

using StackProtector = Kvasir::StackProtector<>;
using FaultHandler   = Kvasir::Fault::HandlerFor<>;

using Startup = Kvasir::Startup::Startup<HW::ClockSettings,
                                         Clock,
                                         FaultHandler,
                                         HW::ComBackend,
                                         Kvasir::Boot::Report<>,
                                         StackProtector>;

namespace {
using Gclk   = Kvasir::Peripheral::GCLK::Registers<>;
using Osc    = Kvasir::Peripheral::OSCCTRL::Registers<>;
using Nvmc   = Kvasir::Peripheral::NVMCTRL::Registers<>;
using Sercom = Kvasir::Peripheral::SERCOM_I2CM::Registers<2>;

std::uint32_t ok   = 0;
std::uint32_t fail = 0;

void judge(bool             good,
           std::string_view what) {
    if(good) {
        ++ok;
    } else {
        ++fail;
    }
    UC_LOG_I("TREE|CHECK|{}|{}", what, std::string_view{good ? "ok" : "FAIL"});
}
}   // namespace

int main() {
    // the boot line (version, reset cause, what the run before ended in) came from Boot::Report before main
    UC_LOG_I("samc21_bench clock_tree on {}: {} Hz from XOSC {} Hz, DIV {} LDR {}, {} wait states",
             HW::Board::name,
             HW::clockSpeedValue,
             HW::Board::crystalHz,
             HW::ClockSettings::Tree::dpll.div,
             HW::ClockSettings::Tree::dpll.ldr,
             HW::ClockSettings::Tree::waitStates);

    auto const g0 = apply(read(Gclk::GENCTRL<0>::src), read(Gclk::GENCTRL<0>::div));
    UC_LOG_I("TREE|GCLK0|src={}|div={}",
             static_cast<unsigned>(get<0>(g0)),
             static_cast<unsigned>(get<1>(g0)));
    judge(static_cast<unsigned>(get<0>(g0)) == 7U, "GENCTRL0.SRC = 7 (DPLL96M, 16.8.3)");
    judge(static_cast<unsigned>(get<1>(g0)) == HW::ClockSettings::Tree::dpll.gclkDiv,
          "GENCTRL0.DIV");

    judge(Kvasir::XOSC::ready(), "STATUS.XOSCRDY");
    judge(Kvasir::DPLL::ready(), "DPLLSTATUS.CLKRDY");
    auto const rws = static_cast<unsigned>(get<0>(apply(read(Nvmc::CTRLB::rws))));
    UC_LOG_I("TREE|RWS|{}", rws);
    judge(rws == HW::ClockSettings::Tree::waitStates, "NVMCTRL.CTRLB.RWS = the Tree's WaitStates");

    // the clock gates, read back
    judge(Kvasir::PM::isEnabled<Nvmc::baseAddr>(),
          "NVMCTRL clocked (AHBMASK and APBBMASK, 17.8.6/17.8.8)");
    bool const offAtReset = !Kvasir::PM::isEnabled<Sercom::baseAddr>();
    apply(typename Kvasir::PM::Enable<Sercom::baseAddr>::action{});
    bool const on
      = Kvasir::PM::isEnabled<Sercom::baseAddr>() && Kvasir::PM::isEnabled(Sercom::baseAddr);
    apply(typename Kvasir::PM::Disable<Sercom::baseAddr>::action{});
    bool const offAgain = !Kvasir::PM::isEnabled<Sercom::baseAddr>();
    UC_LOG_I("TREE|GATE|sercom2|reset={}|enabled={}|disabled={}", !offAtReset, on, !offAgain);
    judge(offAtReset && on && offAgain, "SERCOM2 gate: off at reset, PM::enable, PM::disable");

    UC_LOG_I("TREE|DONE|ok={}|fail={}", ok, fail);

    // the CPU clock against the printer's: one line per 10 s of SysTick
    Kvasir::Every<Clock> tick{10s};
    std::uint32_t        ticks = 0;
    while(true) {
        if(tick.due()) { UC_LOG_I("TREE|TICK|{}", ++ticks); }
        Startup::run<Kvasir::Hook::MainLoop>();
    }
}

template struct Kvasir::Startup::Start<Startup>;
