// samc21_bench usart: the SERCOM USART (chip_atsam_common Sercom_Usart.hpp) on the C21, whose SERCOM in USART mode is
// SERCOM_USART_INT - the chip package's register set (`Sam::Package::SercomUsart`) - in loop-back through the pad:
// SERCOM5, TxD = RxD = PB22 (PAD[2], function D; TXPO 0x1, RXPO 0x2), J1 pin 3 "TX" of the PSU front panel (psu_hmi
// src/HWConfig.hpp; J1 is otherwise unused), so the frames are also visible there. No wiring.
// Judges itself: USART|DONE|ok=..|fail=..
//
// What it shows
//   - `loopBack = true` in the USART config: the receive pin is the transmit pin and the receiver reads the TxD pad
//     (DS60001479M 31.6.3.8, md l.23524: "the loop-back is through the pad, so the signal is also available
//     externally"); the pin is configured once
//   - transmit by DMA, receive by the SERCOM interrupt into the queue: a frame comes back byte for byte;
//     `txTimeouts()` stays 0 while every transfer completes
//   - three interrupt entries with nothing to do (SERCOM5's line pended by hand): counted in `spuriousInterrupts()`,
//     the receive path unharmed (as samd21_bench `usart`)
//   - a SERCOM reset (CTRLA.SWRST) right after a 32-byte send starts: the DMA waits for a trigger that never comes, the
//     driver gives the transfer up after its timeout (twice its wire time + 1 ms), says `failed` once, sets the SERCOM
//     up again, and the next frame comes back byte for byte
#include "HWConfig.hpp"
//
#include <algorithm>
#include <array>
#include <chip/atsam_common/Sercom_Usart.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <kvasir/Hal/Clocks.hpp>
#include <kvasir/Hal/Uart.hpp>
#include <kvasir/Runtime/BootReport.hpp>
#include <kvasir/Runtime/FaultHandler.hpp>
#include <kvasir/Runtime/StackProtector.hpp>
#include <kvasir/StartUp/StartUp.hpp>
#include <optional>
#include <span>
#include <string_view>

using namespace std::chrono_literals;

using StackProtector = Kvasir::StackProtector<>;
using FaultHandler   = Kvasir::Fault::HandlerFor<>;

// The bench's clock settings plus SERCOM5's core clock: generator 0 (the DPLL at 48 MHz) to GCLK_SERCOM5_CORE, and the
// same as a Startup resource (the USART claims ClkSercomCore<5> at its clockSpeed). PCHCTRL comes out of a reset with
// CHEN = 0 (DS60001479M 16.8.4, md l.6518), so the main routes it.
struct ClockSettings : HW::ClockSettings {
    using Provides = brigand::append<
      HW::ClockSettings::Provides,
      brigand::list<Kvasir::Hal::Clk<Kvasir::Clocks::ClkSercomCore<5>, HW::clockSpeedValue>>>;

    static void peripheryClockInit() {
        using namespace Kvasir::GCLK;
        HW::ClockSettings::peripheryClockInit();
        apply(PeripheralChannelController<0, Peripheral::sercom5Core>::enable());
    }
};

struct UartConfig {
    static constexpr auto clockSpeed
      = HW::clockSpeedValue;   // claims ClkSercomCore<5> at this rate
    static constexpr auto instance = 5;
    static constexpr auto txPinLocation
      = makePinLocation(Kvasir::Io::portB, Kvasir::Io::pin22);   // PAD[2]
    static constexpr auto rxPinLocation = txPinLocation;         // loop-back: the same pad
    static constexpr auto baudRate      = 115'200;
    static constexpr auto dataBits      = Kvasir::Hal::Uart::DataBits::bits8;
    static constexpr auto parity        = Kvasir::Hal::Uart::Parity::none;
    static constexpr auto stopBits      = Kvasir::Hal::Uart::StopBits::stop1;
    static constexpr auto isrPriority
      = 0;   // the level SysTick logs from: one ISR context for the log backend
    static constexpr bool loopBack = true;
};

struct DmacConfig {
    static constexpr auto numberOfChannels = 1;
};

using Dma  = Kvasir::DMAC::DmaBase<DmacConfig>;
using Uart = Kvasir::Sercom::Usart::UartBehavior<UartConfig,
                                                 Clock,
                                                 Dma,
                                                 Kvasir::DMAC::DMAChannel::ch0,
                                                 Kvasir::DMAC::DMAPriority::p0,
                                                 32>;

using Startup = Kvasir::Startup::Startup<ClockSettings,
                                         Clock,
                                         FaultHandler,
                                         HW::ComBackend,
                                         Kvasir::Boot::Report<>,
                                         StackProtector,
                                         Dma,
                                         Uart>;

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
    UC_LOG_I("USART|CHECK|{}|{}", what, std::string_view{good ? "ok" : "FAIL"});
}

// the bytes that came back within `timeout`; a frame error counts as a mark
std::size_t receiveFor(std::span<std::byte> out,
                       Clock::duration      timeout,
                       std::uint32_t&       marks) {
    auto const               end = Clock::now() + timeout;
    std::size_t              n   = 0;
    std::optional<std::byte> b;
    while(n < out.size() && Clock::now() < end) {
        if(!Uart::receive(b)) { continue; }
        if(b) {
            out[n++] = *b;
        } else {
            ++marks;
        }
    }
    return n;
}

bool loopback(std::span<std::byte const> frame) {
    std::uint32_t             marks = 0;
    std::array<std::byte, 32> back{};
    auto const                end = Clock::now() + 10ms;
    if(Uart::send(frame) != frame.size()) { return false; }
    while(!Uart::txIdle() && Clock::now() < end) {}
    auto const n = receiveFor(std::span{back}.first(frame.size()), 10ms, marks);
    UC_LOG_I("USART|loopback: {} of {} bytes back, {} marks", n, frame.size(), marks);
    return n == frame.size() && marks == 0 && std::ranges::equal(std::span{back}.first(n), frame);
}
}   // namespace

int main() {
    // the boot line (version, reset cause, what the run before ended in) came from Boot::Report before main
    UC_LOG_I(
      "samc21_bench usart on {}: SERCOM5 USART_INT, TxD = RxD PB22 (J1 TX, loop-back through the "
      "pad)",
      HW::Board::name);

    static constexpr std::array<std::byte, 6> frame{std::byte{'U'},
                                                    std::byte{'S'},
                                                    std::byte{'A'},
                                                    std::byte{'R'},
                                                    std::byte{'T'},
                                                    std::byte{0x5A}};
    std::array<std::byte, 32>                 stale{};
    std::uint32_t                             marks = 0;
    static_cast<void>(receiveFor(stale, 1ms, marks));

    judge(Uart::spuriousInterrupts() == 0, "no entry without a flag so far");
    judge(loopback(frame), "a frame through the PB22 pad, byte for byte");
    judge(loopback(frame) && Uart::txTimeouts() == 0, "a second frame, no transmit timeout");

    // SERCOM5's line pended by hand: the interrupt runs with neither ERROR nor RXC set
    for(int i = 0; i != 3; ++i) {
        apply(Kvasir::Nvic::makeSetPending(Kvasir::Interrupt::sercom5));
        auto const until = Clock::now() + 1ms;
        while(Clock::now() < until) {}
    }
    UC_LOG_I("USART|spurious interrupts: {}", Uart::spuriousInterrupts());
    judge(Uart::spuriousInterrupts() == 3, "three entries with nothing to do: counted, no panic");
    judge(loopback(frame), "the receive path works on after them");

    // a SERCOM reset under a transfer: the DMA's beats wait for a TX trigger that never comes
    static constexpr std::array<std::byte, 32> longFrame{};
    judge(Uart::send(longFrame) == longFrame.size(), "a 32-byte send starts");
    apply(set(Uart::Regs::CTRLA::swrst));
    auto const giveUp = Clock::now() + 50ms;
    while(!Uart::txIdle() && Clock::now() < giveUp) {}
    UC_LOG_I("USART|tx timeout {} us, given up: {}, state failed: {}, tx timeouts {}",
             std::chrono::microseconds{Uart::txTimeout(longFrame.size())}.count(),
             Uart::txIdle(),
             Uart::operationState() == Uart::OperationState::failed,
             Uart::txTimeouts());
    judge(Uart::txIdle() && Uart::operationState() == Uart::OperationState::failed
            && Uart::txTimeouts() == 1,
          "a transfer under a SERCOM reset: given up after its timeout, failed once");
    static_cast<void>(receiveFor(stale, 2ms, marks));
    judge(loopback(frame), "the SERCOM set up again: the next frame byte for byte");

    UC_LOG_I("USART|DONE|ok={}|fail={}", ok, fail);
    while(true) { Startup::run<Kvasir::Hook::MainLoop>(); }
}

template struct Kvasir::Startup::Start<Startup>;
