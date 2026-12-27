cmake_minimum_required(VERSION 3.28)

# Kvasir_SDK: KVASIR_ROOT (variable or environment), else the checkout next to this repository, else fetched; the chip
# package and kvasir_devices the same way (kvasir_locate: Kvasir_SDK cmake/kvasir_locate.cmake)
if(NOT KVASIR_ROOT AND DEFINED ENV{KVASIR_ROOT})
    set(KVASIR_ROOT "$ENV{KVASIR_ROOT}")
endif()
if(NOT KVASIR_ROOT AND EXISTS "${CMAKE_CURRENT_LIST_DIR}/../Kvasir_SDK/cmake/kvasir_locate.cmake")
    get_filename_component(KVASIR_ROOT "${CMAKE_CURRENT_LIST_DIR}/../Kvasir_SDK" ABSOLUTE)
elseif(NOT KVASIR_ROOT)
    include(FetchContent)
    FetchContent_Declare(
        kvasir_sdk
        GIT_REPOSITORY https://github.com/kvasir-io/Kvasir_SDK.git
        GIT_TAG master
        GIT_SHALLOW TRUE
        GIT_SUBMODULES "" SOURCE_SUBDIR fetch-only)
    FetchContent_MakeAvailable(kvasir_sdk)
    set(KVASIR_ROOT "${kvasir_sdk_SOURCE_DIR}")
endif()
include("${KVASIR_ROOT}/cmake/kvasir_locate.cmake")
kvasir_locate(USE_ENVIRONMENT SDK_SUBMODULES ALL CHIP chip_atsamc21 DEVICES)

# The 48-pin part of the PSU front panel board (psu_hmi); chip_atsamc21's default is the 32-pin ATSAMC21E17A.
set(KVASIR_ATSAMC21_MPU ATSAMC21G17A)

include(${KVASIR_ROOT}/cmake/kvasir.cmake)

project(
    "samc21_bench"
    VERSION 0.1.0
    DESCRIPTION "Bench firmware for the ATSAMC21G17A: the chip package's clock tree, clock gates, SPI and USART")

include(${KVASIR_ROOT}/cmake/util.cmake)

# clock_tree: Kvasir::Clocks::Sam::Tree, XOSC 8 MHz -> DPLL96M -> GCLK0 at 48 MHz with bounded waits, read back; the
# clock gates' isEnabled; a tick every 10 s of SysTick against the printer's clock.
kvasir_executable_variants(clock_tree SOURCES src/clock_tree_main.cpp OPTIMIZATION size)

# eeprom_ring: Kvasir::EepromEmulator over three rows of the RWWEE array, three times round the ring; one valid page
# after every write, every row visited.
kvasir_executable_variants(eeprom_ring SOURCES src/eeprom_ring_main.cpp OPTIMIZATION size)

# spi: the queued SPI master on the C21's SERCOM_SPIM (Sam::Package::SercomSpi), SERCOM3 in loop-back through the pad
# (PA22 MOSI = MISO, PA23 SCK; neither pin is connected on the board): every length 1..64 in every mode, a frame's time.
kvasir_executable_variants(
    spi
    SOURCES
    src/spi_main.cpp
    OPTIMIZATION
    size
    LIBRARIES
    kvasir::devices)

# usart: the USART on the C21's SERCOM_USART_INT (Sam::Package::SercomUsart), SERCOM5 in loop-back through the pad
# (PB22, J1 TX): DMA transmit, interrupt receive, the spurious-entry count, a SERCOM reset under a transfer recovered.
kvasir_executable_variants(
    usart
    SOURCES
    src/usart_main.cpp
    OPTIMIZATION
    size
    LIBRARIES
    kvasir::bus)

# can_overrun: the CAN driver's lost-frame counter (CANBehavior::rxOverruns()) on CAN0 in internal loop back (no bus, no
# wiring): five frames into a two-element RX FIFO 0, three counted lost by the interrupt.
kvasir_executable_variants(can_overrun SOURCES src/can_overrun_main.cpp OPTIMIZATION size)

foreach(main clock_tree eeprom_ring spi usart can_overrun)
    add_custom_target(${main})
    foreach(variant debug release release_log sanitize)
        target_include_directories(${main}_${variant} PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src)
        add_dependencies(${main} ${main}_${variant})
    endforeach()
endforeach()
