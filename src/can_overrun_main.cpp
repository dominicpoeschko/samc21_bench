// samc21_bench can_overrun: the CAN driver's lost-frame counter (chip_atsam_common CAN.hpp, CANBehavior::rxOverruns())
// on the C21's CAN0, in Internal Loop Back Mode - no bus, no wiring: the controller receives what it sends, CAN_RX is
// disconnected and CAN_TX held recessive (DS60001479M 34.6.2.8 "Test Modes", md l.29091), so the board's TCAN332 and
// J3 see nothing. Judges itself: CAN|DONE|ok=..|fail=..
//
// What it shows
//   - `rxOverruns()`: RX FIFO 0 has two elements here (rxSize 2) and blocking mode (RXF0C.F0OM 0, the default: "Rx
//     FIFO Blocking Mode", md l.29302-29304), so of five frames sent with nobody calling recv() three are lost; each
//     loss sets IR.RF0L ("Rx FIFO 0 Message Lost", md l.31117), the interrupt counts it and clears the flag - no log
//     line from the interrupt, the count is read here in thread code
//   - the two frames that made it are the first two, in order; a frame sent after the FIFO was emptied comes back
//     with its data, the count unchanged
//   - the test mode through the config's `userConfigOverride`: CCCR.TEST and CCCR.MON (writable only with INIT and
//     CCE set, md l.28891 - initStepPeripheryConfig's state), then TEST.LBCK (writable once CCCR.TEST is set, md
//     l.29063)
//   - the default `filterSize` without `rejectNonMatching`: 0 filters, every frame goes to FIFO 0 (GFC's reset value
//     accepts non-matching frames)
#include "HWConfig.hpp"
//
#include <array>
#include <chip/atsam_common/CAN.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <kvasir/Hal/Clocks.hpp>
#include <kvasir/Runtime/BootReport.hpp>
#include <kvasir/Runtime/FaultHandler.hpp>
#include <kvasir/Runtime/StackProtector.hpp>
#include <kvasir/StartUp/StartUp.hpp>
#include <optional>
#include <string_view>

using namespace std::chrono_literals;

using StackProtector = Kvasir::StackProtector<>;
using FaultHandler   = Kvasir::Fault::HandlerFor<>;

// The bench's clock settings plus CAN0's clock: generator 4 on the XOSC (8 MHz, /1) to GCLK_CAN0, as psu_hmi routes it,
// and the same as a Startup resource (the CAN claims ClkCan<0> at its clockSpeed).
struct ClockSettings : HW::ClockSettings {
    using Provides = brigand::append<
      HW::ClockSettings::Provides,
      brigand::list<Kvasir::Hal::Clk<Kvasir::Clocks::ClkCan<0>, HW::Board::crystalHz>>>;

    static void peripheryClockInit() {
        using namespace Kvasir::GCLK;
        HW::ClockSettings::peripheryClockInit();
        apply(GenericClockGenerator<4, GeneratorSource::xosc, 1>::enable(),
              Kvasir::Register::sequencePoint,
              PeripheralChannelController<4, Peripheral::can0>::enable());
    }
};

using CanRegs = Kvasir::Peripheral::CAN::Registers<0>;

struct CANConfig {
    static constexpr auto clockSpeed    = HW::Board::crystalHz;
    static constexpr auto instance      = 0;
    static constexpr auto rxPinLocation = makePinLocation(Kvasir::Io::portA, Kvasir::Io::pin25);
    static constexpr auto txPinLocation = makePinLocation(Kvasir::Io::portA, Kvasir::Io::pin24);
    static constexpr auto baudRate      = 500'000;
    static constexpr auto isrPriority
      = 0;   // the level SysTick logs from: one ISR context for the log backend
    static constexpr std::uint32_t samplePointPermille
      = 812;   // psu_hmi's: 13 of 16 quanta of 8 MHz
    static constexpr auto rxSize             = 2;
    static constexpr auto txSize             = 8;
    static constexpr auto userConfigOverride = list(set(CanRegs::CCCR::test),
                                                    set(CanRegs::CCCR::mon),
                                                    Kvasir::Register::sequencePoint,
                                                    set(CanRegs::TEST::lbck));
};

using Can = Kvasir::CAN::CANBehavior<CANConfig, Clock>;
static_assert(Can::filterSize == 0,
              "no rejectNonMatching: no filters by default");

using Startup = Kvasir::Startup::Startup<ClockSettings,
                                         Clock,
                                         FaultHandler,
                                         HW::ComBackend,
                                         Kvasir::Boot::Report<>,
                                         StackProtector,
                                         Can>;

namespace {
std::uint32_t ok   = 0;
std::uint32_t fail = 0;

void judge(bool             good,
           std::string_view what) {
    if(good) {
        ++ok;
    } else {
        ++fail;
    }
    UC_LOG_I("CAN|CHECK|{}|{}", what, std::string_view{good ? "ok" : "FAIL"});
}

Kvasir::CAN::CanMessage frame(std::uint32_t id) {
    Kvasir::CAN::CanMessage m{};
    m.setId(id);
    m.setSize(2);
    m.data[0] = std::byte(id & 0xFFU);
    m.data[1] = std::byte{0xA5};
    return m;
}

void waitFor(Clock::duration d) {
    auto const until = Clock::now() + d;
    while(Clock::now() < until) {}
}
}   // namespace

int main() {
    // the boot line (version, reset cause, what the run before ended in) came from Boot::Report before main
    UC_LOG_I("samc21_bench can_overrun on {}: CAN0 in internal loop back, RX FIFO 0 of {} elements",
             HW::Board::name,
             Can::rxSize);

    judge(Can::rxOverruns() == 0, "no frame lost so far");

    // five frames, nobody receiving: two fit, three are lost (a frame is ~0.2 ms at 500 kbit/s)
    bool sent = true;
    for(std::uint32_t i = 0; i != 5; ++i) { sent = Can::send(frame(0x100 + i)) && sent; }
    judge(sent, "five frames queued");
    waitFor(5ms);
    UC_LOG_I("CAN|lost frames: {}", Can::rxOverruns());
    judge(Can::rxOverruns() == 3, "three frames lost, counted by the interrupt");

    auto const first  = Can::recv();
    auto const second = Can::recv();
    auto const third  = Can::recv();
    judge(first && first->id() == 0x100 && second && second->id() == 0x101 && !third,
          "the two that fit are the first two, in order");

    judge(Can::send(frame(0x1AB)), "one more frame");
    waitFor(2ms);
    auto const back = Can::recv();
    judge(back && back->id() == 0x1AB && back->size() == 2 && back->data[0] == std::byte{0xAB}
            && back->data[1] == std::byte{0xA5},
          "a frame after the FIFO was emptied: back with its data");
    judge(Can::rxOverruns() == 3, "the count unchanged");

    UC_LOG_I("CAN|DONE|ok={}|fail={}", ok, fail);
    while(true) { Startup::run<Kvasir::Hook::MainLoop>(); }
}

template struct Kvasir::Startup::Start<Startup>;
