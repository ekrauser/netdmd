// The chip's flash and CRC unit, by register: the bootloader has no HAL.
// Addresses and sector numbers are the reference manual's (RM0090, 3.4).
//
// Everything that writes to the flash goes through here. The HAL's functions
// leave the data cache on, which this chip does not stand while it runs from
// one bank and writes the other (flash.cpp).
#pragma once

#include <cstddef>
#include <cstdint>

namespace netdmd {
namespace slots {

// Whole words, at a word address.
bool flashProgram(std::uint32_t address, const std::uint8_t* data, std::size_t bytes);
bool flashErase(int sector);

// Erases in the background: start, then poll until it is not Busy.
enum class EraseState : std::uint8_t { Busy, Done, Failed };
void flashEraseStart(int sector);
EraseState flashErasePoll();

std::uint32_t crcUnit(std::uint32_t address, std::size_t bytes);

}  // namespace slots
}  // namespace netdmd
