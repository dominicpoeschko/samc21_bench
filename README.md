# samc21_bench

Bench firmware for the ATSAMC21G17A (chip_atsamc21's G variant), on the PSU front panel board (psu_hmi's hardware:
8 MHz ceramic resonator on XIN/XOUT, no MCU-driven LED - the RTT log is the output). The examples of chip_atsamc21
features that test_examples (RP boards) and samd21_bench (a D21) cannot carry.

| main | what it shows |
|------|---------------|
| `clock_tree` | `Kvasir::Clocks::Sam::Tree` on the C21: XOSC -> DPLL96M -> GCLK0 at 48 MHz with bounded waits, read back; `Kvasir::XOSC`; `PM::isEnabled` |
| `eeprom_ring` | `Kvasir::EepromEmulator` over three rows of the RWWEE array (the row count is free): one valid page after every write, every row visited |
| `spi` | the queued SPI master on the C21's SERCOM_SPIM (`Sam::Package::SercomSpi`), `loopBack` through the PA22 pad: every length 1..64 in every mode, a frame's time |
| `usart` | the USART on the C21's SERCOM_USART_INT (`Sam::Package::SercomUsart`), `loopBack` through the PB22 pad (J1 TX): DMA transmit, interrupt receive, a SERCOM reset under a transfer recovered |
| `can_overrun` | the CAN driver's lost-frame counter `CANBehavior::rxOverruns()` on CAN0 in internal loop back (no bus, no wiring): five frames into a two-element RX FIFO 0, three counted lost by the interrupt |

```
just build-all             # every main, all four variants, warning-free
just flash clock_tree      # J-Link, SWD (just probe=<nickname or serial> ... names it once)
just log clock_tree        # uc_log over RTT
```

Dependencies (Kvasir_SDK, chip_atsamc21, kvasir_devices) are sibling checkouts, or cloned by FetchContent without
them.

## clock_tree

**What it shows.** chip_atsamc21's clock tree (`chip/ClockTree.hpp`, the skeleton in chip_atsam_common
`ClockTree.hpp`), which replaces the hand-written XOSC/DPLL sequence of psu_hmi and rgb_rotary:
- `Tree<{.cpu = 48'000'000, .source = {.hz = 8'000'000}}>`: the solver's DPLL (8 MHz / (2 (3 + 1)) = 1 MHz x 48, DIV 3,
  LDR 47, inside f_IN 32 kHz..2 MHz of DS60001479M Table 45-52), 2 wait states at 2.7 V (Table 45-41), f_CPU checked
  against the part's speed grade (Tables 45-8/45-9, `.speed`).
- `Kvasir::XOSC::configure` (new on the C21, `chip/Dpll.hpp` over chip_atsam_common `Xosc.hpp`): GAIN for 8 MHz (20.8.5),
  STARTUP 0x6 = 64 OSCULP32K cycles, ~1953 us (Table 20-5), XOSC on demand off. Then `DPLL::configure` with LBYPASS
  (errata DS80000740T 1.25.1), CLKRDY, RWS, generator 0 on the DPLL. Every wait is bounded (`XoscReadyBound`,
  `DpllLockBound`: tLOCK max 1.5 ms, Table 45-52); the hand-written trees looped for ever and raised RWS before CLKRDY
  (both orders are legal: RWS must be up before the AHB clock, 27.5.2).
- `Provides`: `Hal::Clk<ClkMain, 48 MHz>` and `Startup::ProcessorClock<48 MHz>`, which SysTick claims.
- `PM::isEnabled<Base>()` on the C21 (chip_atsam_common `ClockGate.hpp`): SERCOM2 off after a reset (MCLK.APBCMASK
  resets to 0, 17.8.9), on after `PM::enable`, off after `PM::disable`; NVMCTRL's two gates (AHBMASK, APBBMASK) set.
- A `TREE|TICK|n` line every 10 s of SysTick; the printer's receive times over 60 s give the real f_CPU (the
  resonator's tolerance).
- **Refused at compile time**: the Tree's refusals (64 MHz on the default 48 MHz speed grade, a DFLL kind, a crystal or
  XIN clock out of range, no DPLL setting) and the E17A's missing SERCOM4 gate are must-fail cases of chip_atsamc21
  (`tests/conformance/tree_must_fail.cpp`, its conformance tree's ctest).

**Expected log** (`clock_tree_sanitize`, then `kvasir_bench.py ub` = 0). Expected, not yet run on hardware:

```
boot: ... reset cause: ...
samc21_bench clock_tree on PSU front panel (ATSAMC21G17A): 48000000 Hz from XOSC 8000000 Hz, DIV 3 LDR 47, 2 wait states
TREE|GCLK0|src=7|div=1
TREE|CHECK|GENCTRL0.SRC = 7 (DPLL96M, 16.8.3)|ok
TREE|CHECK|GENCTRL0.DIV|ok
TREE|CHECK|STATUS.XOSCRDY|ok
TREE|CHECK|DPLLSTATUS.CLKRDY|ok
TREE|RWS|2
TREE|CHECK|NVMCTRL.CTRLB.RWS = the Tree's WaitStates|ok
TREE|CHECK|NVMCTRL clocked (AHBMASK and APBBMASK, 17.8.6/17.8.8)|ok
TREE|GATE|sercom2|reset=false|enabled=true|disabled=false
TREE|CHECK|SERCOM2 gate: off at reset, PM::enable, PM::disable|ok
TREE|DONE|ok=8|fail=0
TREE|TICK|1                     (every 10 s)
```

Built, not run: the board is psu_hmi's, and runs wait for its hand-over (plans/refactor_analysis/sam_board_runs.md,
step 79).

## eeprom_ring

**What it shows.** chip_atsam_common's `EepromEmulator` (`NVMCTRL.hpp`) on a row count other than two, which the store
takes since its `.eeprom` layout is free: `Kvasir::EepromEmulator<Clock, std::uint32_t, 3, Kvasir::Nvm::Array::rwwee>`
- three rows of four 64-byte pages (DS60001479M 27.6.2, md l.19072: four 64-byte pages a row), seven slots of
value + CRC-16 per page.
- Each `writeValue()` puts the value into the next slot of the valid page; a full page moves on to the next page, and
  the first page of a row erases the row before it once the value is in. After every write the bench checks that
  exactly one of the twelve pages is valid, that `readFlashValue()` gives the value back and that `writeValue()` said
  the flash holds it; three times round the ring (252 writes) the valid page has been in every row.
- The store is in the Startup list (its `Hook::MainLoop` retry), nothing stays pending.
- The boot line names the value the run before left: run it twice (a reset in between) and the second `stored=` is the
  first run's `last=`; 0 on an erased RWWEE array.

**Expected log** (`eeprom_ring_sanitize`, then `kvasir_bench.py ub` = 0). Expected, not yet run on hardware:

```
boot: ... reset cause: ...
RING|BOOT|stored=0|rows=3|pages=12|slots=7|at=0x400000
RING|WALK|writes=252|rowEnters=9|rowsSeen=0x7|last=252
RING|DONE|ok=759|fail=0
RING|IDLE|stored=252            (every 10 s)
```

(`rowEnters` counts the first row too: nine from an erased ring; `at=` is where the linker put the ring in
`.eeprom`.) Built, not run: the board is psu_hmi's (plans/refactor_analysis/sam_board_runs.md, step 127b).

## spi

**What it shows.** chip_atsam_common's queued SPI master (`Sercom_SPIQueued.hpp`, kvasir_devices' `SPI::QueueCore`
behind `SPI::QueuedFront`) on the C21, whose SERCOM in SPI host mode is SERCOM_SPIM: the drivers take the register set
from the chip package (`Sam::Package::SercomSpi<3>`), DOPO from its pad table (`Sam::Package::SercomPads`), and the
C21 SVD's enumerated DOPO/DIPO/CPOL/CPHA fields through `Sercom::fieldValue`.
- SERCOM3 with `loopBack = true`: MOSI = MISO = PA22 (PAD[0], function C), SCK PA23 (PAD[1]), DOPO 0, DIPO 0; the
  receiver reads the MOSI pad (DS60001479M 32.6.3.4, md l.25188: "the loop-back is through the pad, so the signal is
  also available externally"). Neither pin is connected on the board (psu_hmi `src/HWConfig.hpp`, the pin list), so
  the main needs no wiring; the pin is configured once.
- Every frame length 1..64 in each of the four clock modes at 4 MHz (`Spi::setup(mode, hz)` per request): the bytes
  that come back are the bytes sent (`SPI|MODE|n|...|bad=0`, one check per mode).
- An empty request is refused at `submit()` (`Spi::refused()` + 1, no callback).
- 4096 repeats of one byte at 1 MHz (`repeat`, nothing received into memory): at least the 32768 us on the wire and
  less than the core's timeout (2 x wire time + 1 ms), measured with SysTick from submit to the callback.
- No timeout, no overrun (the DMAC completion is polled by `turn()`, through Startup's MainLoop hook).
- Routes generator 0 to GCLK_SERCOM3_CORE itself and provides `ClkSercomCore<3>` (the SPI's claim).

**Expected log** (`spi_sanitize`, then `kvasir_bench.py ub` = 0). Expected, not yet run on hardware:

```
boot: ... reset cause: ...
samc21_bench spi on PSU front panel (ATSAMC21G17A): SERCOM3 SPIM, MOSI = MISO PA22 (loop-back through the pad), SCK PA23, 4000000 Hz
SPI|MODE|0|cpol=0|cpha=0|bad=0
SPI|CHECK|every length 1..64 in this mode: received = sent|ok
SPI|MODE|1|cpol=0|cpha=1|bad=0
SPI|CHECK|every length 1..64 in this mode: received = sent|ok
SPI|MODE|2|cpol=1|cpha=0|bad=0
SPI|CHECK|every length 1..64 in this mode: received = sent|ok
SPI|MODE|3|cpol=1|cpha=1|bad=0
SPI|CHECK|every length 1..64 in this mode: received = sent|ok
SPI|CHECK|an empty request is refused at submit, no callback|ok
SPI|TIME|4096 frames at 1000000 Hz: <32768..34000> us, on the wire 32768 us
SPI|CHECK|a long frame takes its wire time, inside the timeout|ok
SPI|COUNTERS|timeouts=0|overruns=0|transfers=257
SPI|CHECK|no timeout, no overrun|ok
SPI|DONE|ok=7|fail=0
```

Built, not run: the board is psu_hmi's (plans/refactor_analysis/sam_board_runs.md, step 141 P3c).

## usart

**What it shows.** chip_atsam_common's USART (`Sercom_Usart.hpp`, `UartBehavior`) on the C21, whose SERCOM in USART mode
is SERCOM_USART_INT (`Sam::Package::SercomUsart<5>`, its `DATA8` a Kvasir addition to chip.svd like the D21's), TXPO
from the chip's pad table.
- SERCOM5 with `loopBack = true`: TxD = RxD = PB22 (PAD[2], function D; TXPO 0x1, RXPO 0x2), the "TX" pin of J1 (the
  board's unused UART header, psu_hmi `src/HWConfig.hpp`): the frames are visible there; the receiver reads the TxD pad
  (DS60001479M 31.6.3.8, md l.23524).
- A 6-byte frame goes out by DMA and comes back through the receive interrupt byte for byte, twice; `txTimeouts()` 0.
- SERCOM5's line pended by hand three times: three entries with nothing to do, counted in `spuriousInterrupts()`, the
  receive path unharmed (as samd21_bench `usart`).
- `CTRLA.SWRST` right after a 32-byte send starts: the DMA waits for a trigger that never comes, the driver gives the
  transfer up after its timeout (2 x its wire time + 1 ms), says `failed` once (`txTimeouts()` 1), sets the SERCOM up
  again, and the next frame comes back byte for byte.
- Routes generator 0 to GCLK_SERCOM5_CORE itself and provides `ClkSercomCore<5>` (the USART's claim).

**Expected log** (`usart_sanitize`, then `kvasir_bench.py ub` = 0). Expected, not yet run on hardware:

```
boot: ... reset cause: ...
samc21_bench usart on PSU front panel (ATSAMC21G17A): SERCOM5 USART_INT, TxD = RxD PB22 (J1 TX, loop-back through the pad)
USART|CHECK|no entry without a flag so far|ok
USART|loopback: 6 of 6 bytes back, 0 marks
USART|CHECK|a frame through the PB22 pad, byte for byte|ok
USART|loopback: 6 of 6 bytes back, 0 marks
USART|CHECK|a second frame, no transmit timeout|ok
USART|spurious interrupts: 3
USART|CHECK|three entries with nothing to do: counted, no panic|ok
USART|loopback: 6 of 6 bytes back, 0 marks
USART|CHECK|the receive path works on after them|ok
USART|CHECK|a 32-byte send starts|ok
USART|tx timeout 6555 us, given up: true, state failed: true, tx timeouts 1
USART|CHECK|a transfer under a SERCOM reset: given up after its timeout, failed once|ok
USART|loopback: 6 of 6 bytes back, 0 marks
USART|CHECK|the SERCOM set up again: the next frame byte for byte|ok
USART|DONE|ok=8|fail=0
```

Built, not run: the board is psu_hmi's (plans/refactor_analysis/sam_board_runs.md, step 141 P3c).

## can_overrun

**What it shows.** chip_atsam_common's CAN driver (`CAN.hpp`, `CANBehavior`) counting the frames RX FIFO 0 lost, in its
interrupt, for thread code to read: `rxOverruns()` (no log line from the interrupt).
- CAN0 in Internal Loop Back Mode (DS60001479M 34.6.2.8 "Test Modes", md l.29091: CAN_RX disconnected, CAN_TX held
  recessive - the board's TCAN332 and J3 see nothing), set through the config's `userConfigOverride`: CCCR.TEST and
  CCCR.MON (writable with INIT and CCE set, md l.28891), then TEST.LBCK (md l.29063).
- `rxSize = 2` in blocking mode (RXF0C.F0OM 0, md l.29304): five frames sent with nobody calling `recv()` - two are
  kept, three lost; each loss sets IR.RF0L (md l.31117), the interrupt counts it and clears the flag.
- The two kept frames are the first two, in order; a frame sent after the FIFO was emptied comes back with its data
  and the count stays 3.
- No `rejectNonMatching`: `filterSize` defaults to 0 (the default follows the value of `rejectNonMatching` - all 128
  filter elements when it is true), GFC's reset value takes every frame into FIFO 0.
- Routes generator 4 (XOSC / 1, 8 MHz) to GCLK_CAN0 itself and provides `ClkCan<0>` (the CAN's claim), as psu_hmi.

**Expected log** (`can_overrun_sanitize`, then `kvasir_bench.py ub` = 0). Expected, not yet run on hardware:

```
boot: ... reset cause: ...
samc21_bench can_overrun on PSU front panel (ATSAMC21G17A): CAN0 in internal loop back, RX FIFO 0 of 2 elements
CAN|CHECK|no frame lost so far|ok
CAN|CHECK|five frames queued|ok
CAN|lost frames: 3
CAN|CHECK|three frames lost, counted by the interrupt|ok
CAN|CHECK|the two that fit are the first two, in order|ok
CAN|CHECK|one more frame|ok
CAN|CHECK|a frame after the FIFO was emptied: back with its data|ok
CAN|CHECK|the count unchanged|ok
CAN|DONE|ok=7|fail=0
```

Built, not run: the board is psu_hmi's (plans/refactor_analysis/sam_board_runs.md, step 143 P10).

## License

MIT, see [LICENSE](LICENSE).
