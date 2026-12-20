#pragma once

#include "midiseq/Song.hpp"

namespace midiseq {

// Shared 3-step, 12-bar demo song showcasing linked MidiBlock aliases,
// Clone Unique variations, and non-destructive ChordGenerator / Arpeggiator chains.
Song buildDefaultDemoSong(double bpm = 120.0);

}  // namespace midiseq
