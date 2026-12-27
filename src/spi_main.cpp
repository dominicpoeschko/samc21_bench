// samc21_bench spi: the queued SPI master (chip_atsam_common Sercom_SPIQueued.hpp) on the C21, whose SERCOM in SPI host
// mode is SERCOM_SPIM - the chip package's register set (`Sam::Package::SercomSpi`) - in loop-back through the pad:
// SERCOM3, MOSI = MISO = PA22 (PAD[0]), SCK PA23 (PAD[1]), DOPO 0 and DIPO 0 (SercomPads.hpp). Both pins reach nothing
// on the PSU front panel (psu_hmi src/HWConfig.hpp, the pin list: "PA21..PA23 ... are not connected"), so no wiring.
// Judges itself: SPI|DONE|ok=..|fail=..
//
// What it shows
//   - `loopBack = true` in the SPI config: the receive pin is the transmit pin and the receiver reads the MOSI pad
//     (DS60001479M 32.6.3.4, md l.25188: "the loop-back is through the pad, so the signal is also available
//     externally"); the pin is configured once
//   - every frame length 1..64 in every clock mode (`Spi::setup(mode, hz)` per request): the received bytes are the
//     sent ones
//   - an empty request is refused at submit (`Core::refused()` + 1, no callback)
//   - a frame's time against SysTick: 4096 repeats of one byte at 1 MHz take at least their 32768 us on the wire and
//     end well inside the core's timeout (2 x the wire time + 1 ms)
//   - no timeout, no overrun, the DMAC's completion polled by `turn()` (Startup's MainLoop hook)
#include "HWConfig.hpp"
//
#include <algorithm>
#include <array>
#include <chip/atsam_common/Sercom_SPIQueued.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <kvasir/Devices/Quantities.hpp>
#include <kvasir/Hal/Clocks.hpp>
#include <kvasir/Hal/Spi.hpp>
#include <kvasir/Runtime/BootReport.hpp>
#include <kvasir/Runtime/FaultHandler.hpp>
#include <kvasir/Runtime/StackProtector.hpp>
#include <kvasir/StartUp/StartUp.hpp>
#include <span>
#include <string_view>

using namespace std::chrono_literals;

using StackProtector = Kvasir::StackProtector<>;
using FaultHandler   = Kvasir::Fault::HandlerFor<>;

// The bench's clock settings plus SERCOM3's core clock: generator 0 (the DPLL at 48 MHz) to GCLK_SERCOM3_CORE, and the
// same as a Startup resource (the SPI claims ClkSercomCore<3> at its clockSpeed). PCHCTRL comes out of a reset with
// CHEN = 0 (DS60001479M 16.8.4, md l.6518), so the main routes it.
struct ClockSettings : HW::ClockSettings {
    using Provides = brigand::append<
      HW::ClockSettings::Provides,
      brigand::list<Kvasir::Hal::Clk<Kvasir::Clocks::ClkSercomCore<3>, HW::clockSpeedValue>>>;

    static void peripheryClockInit() {
        using namespace Kvasir::GCLK;
        HW::ClockSettings::peripheryClockInit();
        apply(PeripheralChannelController<0, Peripheral::sercom3Core>::enable());
    }
};

struct SpiConfig {
    static constexpr auto clockSpeed
      = HW::clockSpeedValue;   // claims ClkSercomCore<3> at this rate
    static constexpr auto instance = 3;
    static constexpr auto mosiPinLocation
      = makePinLocation(Kvasir::Io::portA, Kvasir::Io::pin22);   // PAD[0]
    static constexpr auto misoPinLocation = mosiPinLocation;     // loop-back: the same pad
    static constexpr auto sclkPinLocation
      = makePinLocation(Kvasir::Io::portA, Kvasir::Io::pin23);   // PAD[1]
    static constexpr auto csPinLocation = Kvasir::Io::NotUsed<>{};
    static constexpr auto baudRate      = 4'000'000;   // the bus ceiling: 48 MHz / (2 (5 + 1))
    static constexpr auto mode          = Kvasir::Hal::ClockMode::mode0;
    static constexpr auto isrPriority   = 1;
    static constexpr bool loopBack      = true;
};

struct DmacConfig {
    static constexpr auto numberOfChannels = 2;
};

// counters on: the judge reads refused(), timeouts(), overruns() and transfers() (off by default)
struct SpiTiming : Kvasir::SPI::QueueCoreDefaults {
    static constexpr Kvasir::Bus::QueueFeatures queueFeatures{.counters = true};
};

using Dma = Kvasir::DMAC::DmaBase<DmacConfig>;
using Spi = Kvasir::Sercom::SPI::SPIQueued<SpiConfig,
                                           Clock,
                                           Dma,
                                           Kvasir::DMAC::DMAChannel::ch0,
                                           Kvasir::DMAC::DMAChannel::ch1,
                                           Kvasir::DMAC::DMAPriority::p0,
                                           8,
                                           16,
                                           SpiTiming>;

using Startup = Kvasir::Startup::Startup<ClockSettings,
                                         Clock,
                                         FaultHandler,
                                         HW::ComBackend,
                                         Kvasir::Boot::Report<>,
                                         StackProtector,
                                         Dma,
                                         Spi>;

namespace {
constexpr std::uint32_t fastHz = 4'000'000;
constexpr std::uint32_t slowHz = 1'000'000;

constexpr std::array<Spi::Setup, 4> modes{
  Spi::setup(Kvasir::Hal::ClockMode::mode0, Kvasir::Units::hertz(fastHz)),
  Spi::setup(Kvasir::Hal::ClockMode::mode1, Kvasir::Units::hertz(fastHz)),
  Spi::setup(Kvasir::Hal::ClockMode::mode2, Kvasir::Units::hertz(fastHz)),
  Spi::setup(Kvasir::Hal::ClockMode::mode3, Kvasir::Units::hertz(fastHz)),
};
constexpr auto slow = Spi::setup(Kvasir::Hal::ClockMode::mode0, Kvasir::Units::hertz(slowHz));
static_assert(modes[0].hz == fastHz && slow.hz == slowHz,
              "48 MHz divides to both rates exactly");

std::uint32_t ok   = 0;
std::uint32_t fail = 0;

void judge(bool             good,
           std::string_view what) {
    if(good) {
        ++ok;
    } else {
        ++fail;
    }
    UC_LOG_I("SPI|CHECK|{}|{}", what, std::string_view{good ? "ok" : "FAIL"});
}

// one frame's verdict, set by its callback
struct Verdict {
    bool        done{};
    Spi::Result result{};
};

/// Submits r with a callback into `v` and turns the loop until it ran (or `limit` passed); false when refused or
/// not done in time.
bool run(Spi::Request              r,
         Verdict&                  v,
         std::chrono::milliseconds limit) {
    v          = {};
    r.callback = [p = &v](Spi::Result res) {
        p->result = res;
        p->done   = true;
    };
    if(!Spi::submit(r)) { return false; }
    auto const until = Clock::now() + limit;
    while(!v.done && Clock::now() < until) { Startup::run<Kvasir::Hook::MainLoop>(); }
    return v.done;
}

std::array<std::byte, 64> tx{};
std::array<std::byte, 64> rx{};

/// Every length 1..64 in one mode: how many frames came back other than sent (or failed)
std::uint32_t lengths(std::size_t mode) {
    std::uint32_t bad = 0;
    for(std::size_t len = 1; len <= tx.size(); ++len) {
        for(std::size_t i = 0; i != len; ++i) {
            tx[i] = static_cast<std::byte>((mode * 64U + len * 7U + i * 13U) & 0xFFU);
        }
        rx.fill(std::byte{0});
        Spi::Request r{};
        r.setup = modes[mode];
        r.tx    = std::span<std::byte const>{tx}.first(len);
        r.rx    = std::span{rx}.first(len);
        Verdict    v{};
        bool const ran  = run(r, v, 10ms);
        bool const same = ran && v.result == Spi::Result::ok
                       && std::ranges::equal(r.tx, std::span{rx}.first(len));
        if(!same) {
            ++bad;
            UC_LOG_W("SPI|FRAME|mode {} length {}: ran {}, result {}, sent {:#04x} got {:#04x}",
                     mode,
                     len,
                     ran,
                     v.result == Spi::Result::ok,
                     static_cast<unsigned>(tx[0]),
                     static_cast<unsigned>(rx[0]));
        }
    }
    return bad;
}
}   // namespace

int main() {
    // the boot line (version, reset cause, what the run before ended in) came from Boot::Report before main
    UC_LOG_I(
      "samc21_bench spi on {}: SERCOM3 SPIM, MOSI = MISO PA22 (loop-back through the pad), SCK "
      "PA23, {} Hz",
      HW::Board::name,
      fastHz);

    for(std::size_t mode = 0; mode != modes.size(); ++mode) {
        auto const bad = lengths(mode);
        UC_LOG_I("SPI|MODE|{}|cpol={}|cpha={}|bad={}",
                 mode,
                 modes[mode].cpol,
                 modes[mode].cpha,
                 bad);
        judge(bad == 0, "every length 1..64 in this mode: received = sent");
    }

    auto const refusedBefore = Spi::refused();
    judge(!Spi::submit(Spi::Request{}) && Spi::refused() == refusedBefore + 1,
          "an empty request is refused at submit, no callback");

    // 4096 repeats of one byte at 1 MHz, nothing received into memory: 32768 us on the wire
    static constexpr std::array<std::byte, 1> one{std::byte{0xA5}};
    Spi::Request                              longFrame{};
    longFrame.setup  = slow;
    longFrame.tx     = one;
    longFrame.repeat = 4096;
    Verdict    v{};
    auto const t0  = Clock::now();
    bool const ran = run(longFrame, v, 100ms);
    auto const tookUs
      = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - t0).count();
    constexpr auto wireUs = 4096LL * 8LL * 1'000'000LL / slowHz;
    UC_LOG_I("SPI|TIME|4096 frames at {} Hz: {} us, on the wire {} us", slowHz, tookUs, wireUs);
    judge(ran && v.result == Spi::Result::ok && tookUs >= wireUs && tookUs < 2 * wireUs + 1000,
          "a long frame takes its wire time, inside the timeout");

    UC_LOG_I("SPI|COUNTERS|timeouts={}|overruns={}|transfers={}",
             Spi::timeouts(),
             Spi::overruns(),
             Spi::transfers());
    judge(Spi::timeouts() == 0 && Spi::overruns() == 0, "no timeout, no overrun");

    UC_LOG_I("SPI|DONE|ok={}|fail={}", ok, fail);
    while(true) { Startup::run<Kvasir::Hook::MainLoop>(); }
}

template struct Kvasir::Startup::Start<Startup>;
