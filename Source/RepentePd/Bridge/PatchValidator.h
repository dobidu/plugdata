/*
 // Copyright (c) 2026 Carlos Eduardo Batista (Bidu)
 // pd-repente — see LICENSE.txt
*/

#pragma once
#include <juce_core/juce_core.h>

namespace RepentePd {

// Pd's file loader does not bounds-check #X connect indices against what the
// referenced box actually supports. Connecting into a bare "#X array" entry
// (a non-patchable box — arrays only become connectable when properly wrapped
// in a "#N canvas ... #X restore ... graph;" subpatch) has been confirmed to
// corrupt canvas state and crash libpd during load, rather than failing the
// connection gracefully the way an out-of-range outlet/inlet does. Handwritten
// or LLM-generated patches are the main source of this — a well-formed export
// from plugdata itself never emits a bare top-level "#X array".
class PatchValidator {
public:
    // Returns patchText with any #X connect line referencing an array box
    // removed. outRemoved is set to how many connections were stripped (0 if
    // the patch was already clean — the overwhelmingly common case).
    static juce::String sanitizeConnections(juce::String const& patchText, int& outRemoved);
};

} // namespace RepentePd
