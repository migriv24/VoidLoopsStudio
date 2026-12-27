/*
 * vls/processor.hpp — the unit of sound processing, and the registry of kinds.
 *
 * A patch compiles to a GRAPH of processors (okf/concepts/processor-graph.md):
 * named nodes with input ports, joined by edges, run once per block in
 * topological order. A node's input on each port is the sum of every edge into
 * that port; its output feeds every edge out of it. Fan-in is a bus, fan-out is
 * a split, and a second port (a compressor's `side`) is a sidechain — no special
 * cases in the engine, only nodes and edges.
 *
 * New functionality enters here: implement Processor, describe it with a
 * ProcessorInfo, and register it (before the first `load`). Every snapshot can
 * then name the kind; `describe` lists it; bindings reach its params by name.
 *
 * Audio-thread rules for implementers: `process` must not allocate, lock, or
 * throw. Allocate in the factory or in `prepare` (host thread).
 */
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace vls {

/* A node's parameters as the snapshot gave them: numbers and words. `num`
 * follows the reference's rule: unset ("" / null / missing) → the default, a
 * set 0 is 0. */
struct Params {
    std::map<std::string, double> numbers;
    std::map<std::string, std::string> words;
    double num(const std::string& k, double dflt) const {
        auto it = numbers.find(k);
        return it == numbers.end() ? dflt : it->second;
    }
    std::string word(const std::string& k, const std::string& dflt = "") const {
        auto it = words.find(k);
        return it == words.end() || it->second.empty() ? dflt : it->second;
    }
};

class Processor {
public:
    virtual ~Processor() = default;
    /* Host thread, before the first block: size buffers for `sr`. */
    virtual void prepare(double sr) { (void)sr; }
    /* Audio thread. In place on stereo `L`/`R` (`n` ≤ the engine's block).
     * `side` is port 1's summed input (nullptr when nothing is wired to it). */
    virtual void process(float* L, float* R, int n, const float* sideL, const float* sideR) = 0;
    /* A live parameter, for bindings (a world control moving a cutoff). The
     * pointer stays valid for the processor's life. nullptr: not bindable. */
    virtual double* param(const std::string& name) { (void)name; return nullptr; }
    /* Audio thread: forget all memory (an instance coming back from virtual
     * should not replay echoes from before). No allocation. */
    virtual void reset() {}
};

struct ProcessorInfo {
    std::string kind;
    std::vector<std::string> ports = {"in"};   // port 0 first; edges name the port (default "in")
    std::vector<std::string> params;           // what `describe` lists and bindings may reach
    std::string summary;
    bool rings = false;                        // produces a tail after its input stops (delay, reverb)
    std::function<std::unique_ptr<Processor>(const Params&)> make;
};

/* Every registered kind, built-ins first. */
const std::vector<ProcessorInfo>& processor_kinds();
const ProcessorInfo* find_processor(const std::string& kind);
/* Add (or replace) a kind. Host thread, before the snapshots that use it load. */
void register_processor(ProcessorInfo info);

} // namespace vls
