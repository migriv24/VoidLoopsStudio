---
type: Concept
title: Music theory, as a library
description: Keys, modes, Roman-numeral progressions, moods as points on a valence/energy plane, and generated arpeggios, melodies, basslines, pads and motifs — pure (notes, never sound), deterministic per seed, reachable as `theory.*` verbs and played by mood through `music.*`.
tags: [status:current, audience:dev, confidence:asserted]
timestamp: 2026-11-22T00:00:00Z
resource: native/audio/include/vls/theory.hpp
---

# Pure, and where it sits

`vls/theory.hpp` makes **notes**, never sound — the compute boundary holds: it
is structure, like the model. Three ways it reaches music:

1. **Into the model**: the studio's Theory panel writes a generated melody,
   arpeggio, bassline or chords into the selected sequence node as ordinary note
   runes. Nothing new for the compile or the reference — they are notes.
2. **As a patch**: `theory.patch` returns a playable render snapshot (each part →
   a gain → a mix → a small room → an output).
3. **Live, by mood**: `music.mood` composes and brings a piece in on the bar;
   `music.motif` plays a short phrase in the current key. The default
   [world rules](/concepts/world-rules.md) speak through these.

# Moods are a plane, not a list

A mood is two numbers (Russell's circumplex of affect): **valence** −1 sad .. +1
happy, and **energy** 0 calm .. 1 urgent. The words are named points:

| mood | valence, energy | mode | progression | feel |
|---|---|---|---|---|
| happy | 0.8, 0.6 | major | I V vi IV | arch melody, rising arpeggios |
| sad | −0.7, 0.25 | minor | i VI III VII | falling melody, descending arpeggios |
| calm | 0.4, 0.1 | major | I IV I V | sparse, legato |
| tense | −0.5, 0.85 | harmonic minor | i iv V i | dense, short, rising |
| heroic | 0.6, 0.9 | major | I IV V I | rising, bright |
| mysterious | −0.2, 0.35 | dorian | i IV i VII | wave contour |
| playful | 0.7, 0.75 | mixolydian | I VII IV I | Alberti bass, staccato |
| dreamy | 0.3, 0.2 | lydian | I II I II | slow arch |

Any point between is a mood too: the nearest name gives the discrete choices
(mode, progression, contour, arpeggio shape); energy and valence set the
continuous ones (tempo 60–145 BPM, density, articulation, velocity).

# The generators

- **Keys** — 16 scales and modes; degrees wrap into octaves; `contains`,
  `degree_of`.
- **Progressions** — Roman numerals (`I V vi IV`, `ii7 V7 I`) or degrees
  (`1 5 6 4`), read diatonically: the key decides each chord's quality.
- **Arpeggio** — up, down, updown, downup, broken, Alberti, random; any rate and
  span of octaves.
- **Melody** — the way a person sketches one: onsets on an eighth grid by density
  (the downbeat always); **chord tones on the beats**, steps toward the mood's
  contour (arch, rise, fall, wave) between; ends **home on the tonic**, held.
- **Bassline** (density by energy) and **pad** (the chords, held).
- **Motifs** — chime, fanfare, sad-sting (sad in any key), question (ends on the
  fifth), answer, rise, fall.

Deterministic: the same spec and seed give the same notes everywhere.

# Music by mood (`music.*`)

`music.mood` composes, defines the piece as a patch, spawns it in group `music`
on the transport, and **cues it on the bar** — the old piece stops on the same
bar, and the transport takes the new piece's tempo there (its beat grid restarts),
so later motifs land on the new music's beat. `music.motif` plays in the current
key (the piece's, or `music.key`'s), on the beat while music runs and at once when
it does not, exactly once. Finished instances are cleaned up.

# Not yet

Voice leading between chords (the pads are root position), borrowed chords and
modulation, rhythmic styles beyond density (swing, syncopation), and a
`theory`/arpeggiator node in the model that generates at compile time.
