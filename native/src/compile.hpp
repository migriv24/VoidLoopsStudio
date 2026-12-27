/*
 * native/src/compile.hpp — the patch → render snapshot compile, native.
 *
 * Native milestone 3's first slice: voidloops/render.py `compile_render`,
 * ported for what the native shell can hold today — clocks, sequencers /
 * sequences / midi nodes (their note runes, arr merges, length / offset /
 * repeat / transpose), oscillators, samplers and sample-ins, effects and mixes,
 * outputs, the control graph (value / math / map / compare / time-of-day /
 * world-in, folded to defaults AND emitted as live bindings), event-in
 * triggers, and tag-routed FX rules (config.fx_rules).
 *
 * Refused with a sentence rather than guessed: Loop nodes (expansion stays in
 * the Python reference until this port grows it) and midi-in (no SMF reader
 * native-side yet). VST voices compile and the engine says why they are silent.
 *
 * Pure: reads a state document (Core's export), writes the snapshot JSON the
 * audio library loads. The Python reference is the spec; when they disagree,
 * it wins.
 */
#pragma once

#include <string>

namespace vls {

struct CompileResult {
    bool ok = false;
    std::string snapshot;   // JSON, when ok
    std::string error;      // one sentence, when not
    std::string patch;      // the mantle compiled
};

/* Compile `patch` (empty: the active mantle) of a Void Core state document. */
CompileResult compile_snapshot(const std::string& state_json, const std::string& patch = "");

} // namespace vls
