#pragma once
// The click sound exactly as main.cpp had it in v6.1.0-alpha (legacy_sound.cpp). Test-only.

#include <cstddef>
#include <cstdint>
#include <vector>

#include "speaker_log.hpp"

namespace legacy {

void reset(sound_test::Bench &bench); ///< Back to boot, playing on `bench`.
bool load(const std::vector<uint8_t> &wav, size_t &size, size_t &rate);
void set_sounds(bool on);
void click();
void refusal(bool warning);

} // namespace legacy
