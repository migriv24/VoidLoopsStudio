/*
 * program.hpp — a render snapshot, compiled for one sample rate. Internal.
 *
 * The snapshot (JSON, okf/concepts/realtime-boundary.md) is the contract with
 * the compile step. A Program is the patch as the engine runs it: GENERATORS
 * (the voices: notes in samples, triggers, decoded samples) and a PROCESSOR
 * GRAPH (okf/concepts/processor-graph.md) in topological order. Built on a host
 * thread; immutable after; a template that any number of instances play.
 */
#pragma once

#include "dsp.hpp"
#include "vls/engine.hpp"
#include "vls/processor.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace vls {

struct Sample {
    std::vector<float> data;   // mono
    int rate = 0;
};

struct NoteEv {
    int64_t start = 0, len = 0;   // samples, within the cycle
    float pitch = 60, vel = 100;  // MIDI pitch, 0..127
};

/* A voice source: what plays into a generator node. */
struct SourceSpec {
    enum Kind : uint8_t { Osc, Sampler, SampleIn, Silent } kind = Osc;
    std::string generator, sequencer;
    int node = -1;                // its node in the graph
    double seq_transpose = 0;     // the sequence's compiled transpose (a live one applies the difference)
    dsp::Wave wave = dsp::Wave::Saw;
    double tuning = 0, pan = 0;
    dsp::EnvSpec env;
    std::vector<NoteEv> notes;    // sorted by start
    std::shared_ptr<const Sample> sample;
    double root = 60, sgain = 1;
    std::string sample_node;
    // event-in: the world plays this voice
    int trigger_event = -1;
    Quantize trigger_q = Quantize::Now;
    double trigger_pitch = 60;
    int64_t trigger_len = 0;
    float trigger_vel = 100;
};

/* One graph node. Generators have `source` ≥ 0 and no processor; an `input`
 * node (a bus's entry: what other instances SEND to this one) has neither. */
struct NodeSpec {
    std::string id, kind;
    int source = -1;
    bool input = false;
    Params params;
    const ProcessorInfo* info = nullptr;
    std::vector<int> in_main, in_side;   // predecessor node indices, by port
};

/* A control-graph expression, flattened (children by index). The same
 * semantics as voidloops/render.py _eval_control, evaluated per block. */
struct Expr {
    enum Op : uint8_t { Const, World, TimeOfDay, Math, Compare, Map } op = Const;
    std::string fn;
    int code = 0;                 // math add sub mul div min max pow mod = 0..7; compare lt le gt ge eq ne = 0..5
    double v = 0;                 // Const value, TimeOfDay override (NaN = live)
    double in_min = 0, in_max = 0, out_min = 0, out_max = 0;
    int a = -1, b = -1;
    int name = -1;                // World: index into Program::control_names (resolved per instance)
};

struct BindingSpec {
    std::string node, field;
    int expr = -1;
};

struct ControlDecl {
    std::string name;
    double initial = 0, min = 0, max = 1, smooth_s = 0.05;
};

struct Program {
    double sr = 48000, bpm = 120;
    int ppqn = 96, beats_per_bar = 4;
    int64_t cycle = 0;            // loop length in samples (0: nothing scheduled; events only)
    int64_t window = 0;           // a one-pass render's length, tail included (the reference's)
    std::vector<SourceSpec> sources;
    std::vector<NodeSpec> nodes;  // topological order
    std::vector<int> outputs;     // node indices of kind "output"
    bool has_input = false;       // a bus: it renders after the instances that send to it
    std::vector<Expr> exprs;
    std::vector<BindingSpec> bindings;
    std::vector<std::string> control_names;   // every name a World expr reads
    std::vector<ControlDecl> controls;        // the snapshot's declarations (defaults, ranges)
    std::vector<std::string> events;          // event names its triggers listen for
    std::vector<std::string> warnings;
};

/* Engine-side resolvers (host thread). */
struct Resolvers {
    std::function<int(const std::string&)> event;
    std::function<std::shared_ptr<const Sample>(const std::string& path, std::string& err)> sample;
};

/* Parse + compile. On failure returns null and sets `error` to one sentence. */
std::shared_ptr<const Program> build_program(const std::string& snapshot_json, double sr,
                                             const Resolvers& r, std::string& error);

} // namespace vls
