/*
 * vls/rules.hpp — world rules: when something about the world is so, do these verbs.
 *
 * The author (2026-11-22): "world rules live with whatever is using the
 * library. our gui should have a way of actually making those rules as well.
 * however, we should have some basic default rules that can be overriden by
 * whatever client uses the library."
 *
 * A rule is DATA (okf/concepts/world-rules.md):
 *   on      rise | fall | edge | change | while | event
 *   when    a condition: the control-graph expression language patches already
 *           use ({"op":"compare","fn":"gt","a":{"op":"world","name":"world:tension"},
 *           "b":{"op":"const","value":0.7}}), plus `group` (a group's level),
 *           `and`/`or`/`not`, `time-of-day`
 *   watch   for `change`: the controls whose change fires it
 *   event   for `event`: the event name (`chime`, `land`, `parade-start`)
 *   do      verbs, the same table every client speaks ({"verb": "music.motif",
 *           "args": {"motif": "chime", "velocity": "$event.velocity"}})
 *   undo    for `edge`: the verbs to run when the condition falls again
 * Templates in args: "$value" (the condition's value), "$event.name",
 * "$event.velocity", "$event.pitch", and "$<control>" (any control's value).
 *
 * DEFAULTS ship with the library and carry music theory (mood music, chimes in
 * key, stings). A client's rule of the same name OVERRIDES a default; removing
 * it brings the default back; `reset` does too; any rule can be disabled.
 *
 * Host side, model rate: ticked by the session (~50 Hz). Actions dispatch on
 * the ticking thread through the session's verb table.
 */
#pragma once

#include <string>
#include <vector>

struct cJSON;

namespace vls {

class Session;

struct RuleSpec {
    std::string name, summary;
    std::string on = "rise";
    std::string when;                       // JSON (an expression); "" = always true
    std::vector<std::string> watch;
    std::string event;
    struct Action { std::string verb, args = "{}"; };
    std::vector<Action> act, undo;
    double cooldown = 0;                    // seconds between firings (`change`: coalesced, not lost)
    bool enabled = true;
};

struct RuleStatus {
    RuleSpec spec;
    std::string source;                     // "default" | "client" | "client (overrides a default)"
    int fired = 0;
    bool state = false;
    std::string last_error;
};

class Rules {
public:
    explicit Rules(Session& session);
    ~Rules();
    Rules(const Rules&) = delete;
    Rules& operator=(const Rules&) = delete;

    bool define(const RuleSpec& rule, std::string& err);   // a client rule (overrides a default of its name)
    bool remove(const std::string& name);                  // a client rule; a default it overrode returns
    bool reset(const std::string& name);                   // back to the default
    bool enable(const std::string& name, bool on);
    bool fire(const std::string& name, std::string& err);  // run its actions now
    /* An event happened in the world. Returns how many rules it fired. */
    int on_event(const std::string& name, float velocity, float pitch);
    void tick(double dt);
    std::vector<RuleStatus> list() const;

    static const std::vector<RuleSpec>& defaults();
    static bool from_json(const cJSON* j, RuleSpec& out, std::string& err);
    static cJSON* to_json(const RuleSpec& r);

    struct Impl;
private:
    Impl* impl_;
};

} // namespace vls
