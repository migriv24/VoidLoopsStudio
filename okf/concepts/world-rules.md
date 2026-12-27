---
type: Concept
title: World rules — when the world is so, do
description: How a world tells its sound what to do. A rule is data (a trigger, a condition in the control-expression language, verbs to run); rules live with the client, the library ships defaults full of music theory (mood music, chimes in key, stings), and a client overrides, disables or resets any of them. The studio authors rules too.
tags: [status:current, audience:dev, confidence:asserted, foundation]
timestamp: 2026-11-22T00:00:00Z
resource: native/audio/include/vls/rules.hpp
---

> **The author, 2026-11-22 (developer question #26):** *"world rules live with
> whatever is using the library. our gui should have a way of actually making
> those rules as well. however, we should have some basic default rules that can
> be overriden by whatever client uses the library. but these basic things should
> just have some convenient music theory stuff with them. like generating certain
> 'happy' or 'sad' arpeggios and melodies, and having some default ones as well."*

# A rule is data

```json
{"name": "crowd-roar", "on": "edge",
 "when": {"op": "compare", "fn": "gt", "a": {"op": "world", "name": "crowd"}, "b": {"op": "const", "value": 0.5}},
 "do":   [{"verb": "world.group", "args": {"name": "music", "gain": 0.25}}],
 "undo": [{"verb": "world.group", "args": {"name": "music", "gain": 1}}]}
```

- **on** — `rise` (the condition becomes true), `fall`, `edge` (`do` on rise,
  `undo` on fall), `change` (any `watch`ed control changes; a burst is coalesced
  and fires once the `cooldown` has passed), `while` (every `cooldown`), `event`
  (a named event happened in the world: `land`, `parade-start`).
- **when** — the same expression language a patch's control graph uses (`const`,
  `world`, `math`, `compare`, `map`, `time-of-day`) plus `group` (a group's
  level) and `and` / `or` / `not`.
- **do / undo** — verbs: the one table every client speaks. A rule can do anything
  a client can: compose music, play a motif, duck a group, spawn an emitter, set
  a property. Args may carry templates: `$value`, `$event.name`,
  `$event.velocity`, `$event.pitch`, and `$<control>` for any control's value.

Rules are ticked by the session (~50 Hz) and hear every event, whether or not a
patch listens for it. A rule that triggers itself stops after four levels of
nesting and says so.

# Defaults, and who wins

The library ships these, all marked `source: default` (`rules.defaults`):

| rule | on | does |
|---|---|---|
| `mood-music` | change of `world:mood` (valence) or `world:energy` | composes music in that mood and brings it in on the bar |
| `chime` | event `chime` | a chime in the music's key, on the beat |
| `success` / `failure` | events of those names | a fanfare / a sad sting |
| `tension-presses-ambience` | edge: `world:tension` > 0.7 | the ambience group to 40%, back when it falls |

A client's rule **of the same name overrides** a default (`source: client
(overrides a default)`); removing the client rule brings the default back, as
does `rules.reset`; any rule can be disabled with `rules.enable`. A default is
never removed — it is disabled.

# Where rules live

With the client: a game's rules travel with the game, a park's with the park's
show control. The library holds them only while a session runs. The studio's
audio panel lists every rule (default or client, how often it fired, its last
error), fires, disables or restores them, and authors new ones from a form
(trigger, control, comparison, verb, args). Persisting a client's rules in its
project is the client's choice; for the studio it is the next step.

# Verbs

`rules.list`, `rules.define`, `rules.remove`, `rules.reset`, `rules.enable`,
`rules.fire`, `rules.defaults`.

See [music theory](/concepts/music-theory.md) for what the defaults stand on and
[the world mixer](/concepts/world-mixer.md) for the world they act on.
