# Kwatuor (Kelta)

A four-track generative MIDI sequencer for the MPC. It makes no sound: each track sends notes
on its own MIDI channel through the plugin's MIDI port, and other MPC tracks play them.
The tracks are fixed: **Drums, Bass, Chords, Melody**. Press a track's K to re-roll that track, or the
big K in the middle to re-roll all four. An idea can be played as an intro, a verse, a build, a chorus, a drop or a break.

Needs MPC OS 3.10.1 or later with External plugins enabled (Preferences, Enhancements (Beta)).
Tested on an MPC XL (the 64-bit build) and an MPC Key 37 (the 32-bit build). **4/4 only.**

![Main page](docs/kwatuor-main-03c2128d.png)

![Drums page](docs/kwatuor-drums-af8e6a5c.png)

## Setup on the MPC

1. Put Kwatuor on a plugin track. The tracks send on channels 2 to 5 (Drums, Bass, Chords, Melody), which leaves channel 1 to a keyboard; change **Channel** on a track's page if needed.
2. For each receiving track: MIDI input **Kwatuor**, the matching channel, Monitor on **Merge**.
   Channel 2 a drum program, 3 a bass, 4 a pad or keys, 5 a lead sound. With **Sub** on (Bass page), channel 6 a sub bass. With **Strum** on (Chords page), channel 7 a guitar, a harp or any plucked sound. With **Counter** on (Melody page), channel 8 a second, softer lead.
3. On the DRUMS page, set the **Kit** to match the drum program: **MPC** for a standard MPC drum program, **GM** for a
   General MIDI kit, **CHR** for notes in a row from 36 (the default). Touch a pad to hear where a sound lands.
4. Press play, then press the big K in the middle of the square. The new idea starts on the next bar line;
   the K stays lit until then.

## Controls

**MAIN**: the square on the left, the shared settings on the right.

| Control | Values | Purpose |
|---|---|---|
| Big K | push | In the middle of the square: re-roll all four tracks. Lit until the change lands |
| Tile | display, push | One per track: the bar that plays as lit dots, 16 steps across, the drum sounds or the pitches up the side, with a bright line on the step that plays. Outlined in the track's colour while a new idea waits. A touch re-rolls the track |
| Corner K | push | In each tile's outer corner: re-roll that track. Lit in the track's colour until the new idea lands. It never changes the chords |
| Track name | switch | DRUMS, BASS, CHORDS, MELODY: that track On or off. Off = the track sends nothing, and its tile goes dark |
| Intro, Verse, Build, Chorus, Drop, Break | six keys | How the idea is played (see Sections). The lit key is the section that plays; a blinking one has been chosen and waits. Saved with the project, not in a Fav |
| Store, A to C | four keys | Three slots to play with. STORE (it blinks), then a slot: the slot takes the current state, what a Fav holds, over anything it held. A slot alone brings its state back, as the wait key says, blinking until it lands. The lit slot is the one that plays, a greyed one is empty. The section is not stored. Saved with the project |
| Style | Techno, House, Hip-hop, Drum+Bass, Trap, Dance/Pop, Reggae/Dub, Funk, Retro Game, Cinematic, Afrobeats, Reggaeton, UK Garage, Trance, Chill | Where each track tends to play, how often chords change, swing. Choosing a style also sets Gate and Long Notes on Bass, Chords and Melody to that style's values (a recalled Fav keeps its own) |
| Length | 1, 2, 4, 6, 8, 16 bars | Pattern length. In a sequence that loops, only the lengths that go into it a whole number of times: a 6-bar sequence offers 1, 2 and 6, an 8-bar one 1, 2, 4 and 8, a 16-bar one all but 6. The pattern then never starts again before the loop ends. Sixteen bars are four phrases, not eight bars twice: a statement, its answer, a contrast (other chords, another rhythm, the tune at its highest) and the statement's return with new endings; how far they differ follows each track's Complexity |
| Key | C..B | Root note. Touch the KEY cap to switch **Key in** on: a note played into Kwatuor's track then sets Key (any octave, any channel) and the lamp on the cap flashes |
| Scale | 20 scales | Major by default |
| Chords | display | The chord of each bar by name, the bar that plays outlined. Past four bars it shows the half that plays |
| Star | push | Keep the current state as a Fav. Lit while the current state is a Fav, plain once anything changes, grey (and inactive) when all ten slots are full |
| UNDO | push | Back to the state before the last re-roll or Fav recall (one level). It then reads REDO and comes forward again; a setting changed by hand turns it back to UNDO. It restores what a Fav holds |
| BPM | display | The tempo of the MPC and the range the style is at home in. Green when the tempo suits the style, as it is or in half or double time; amber otherwise, with an arrow up to go faster or down to go slower. A hint only |
| MIDI, position | key, display | The window shows the song position as bar:beat:step. Touch the MIDI key to stop sending, at once: its lamp goes out, the window reads OFF, the notes that sound are ended and the play lines stay dark; the re-rolls still work. Touch it again to send (saved with the project, not in a Fav). When the MPC is not in 4/4 it shows the MPC's time signature with a "!". ERR and a red lamp: the MIDI port did not open, or a note could not be sent |
| NOW / ON BAR / ON PHRASE | one key, two lamps | When a change is taken: straight away, on the next bar line (the default), or at the start of the pattern. Each touch moves on. The re-rolls always wait at least for the bar line |
| Variations | QUARTER, HALF, NEW, NEW+CHORDS | How different a re-roll is: two variations, two kinds of new idea |
| Harmony | 0..100 % | How much the shared chords move: one chord held at 0, more of the progression and passing chords as it rises. Bass, Chords and Melody follow it |
| Swing | 50..75 % | Delays every second 1/16; added to the style's own swing |
| Velocity | 25..125 % | Scales every velocity |

| Variations | Patterns | Shared harmony (big K only) |
|---|---|---|
| QUARTER | About one step in four changes | Kept |
| HALF | About half the steps change | Kept |
| NEW | New | Kept |
| NEW+CHORDS (the default) | New | New chord progression |

A single track's re-roll never changes the harmony, whatever Variations says.

**Sections**: six readings of the same idea. The seeds, the key and the chords are the same in all six.

| Section | Drums | Bass | Chords | Melody |
|---|---|---|---|---|
| Intro | Hats and a soft kick; the fill of the last bar stays | Silent | Sparse | Silent |
| Verse | Lighter, without the last two percussion sounds | As written | One voice fewer | Sparser |
| Build | A snare roll over the whole pattern, from 1/4 notes to 1/8s to 1/16s, ever louder; the kick thins out and stops, hats stay | Holds its root | Held, one voice more | Sparser, climbing, ends open |
| Chorus | Fuller and louder, a second sound on the snare, a crash every fourth bar | Busier, louder | One voice more | Doubled an octave up |
| Drop | As in the Chorus | Busier, louder | Short stabs | Silent |
| Break | No kick or snare; a snare build into the next bar where the style builds | Silent | Held | Sparse, long notes |

To build a song, record each section into its own MPC sequence and chain them in Song mode, or play the section keys
while the MPC records.

**DRUMS, BASS, CHORDS, MELODY**: one page per track, laid out alike: Shape and Setup on top, the bar that plays across the foot.

| Control | On | Values | Purpose |
|---|---|---|---|
| Density | all | 0..100 % | How many of the style's possible steps play |
| Motion (Fills on Drums) | all | 0..100 % | Variation between bars, leaps, fills, extra percussion. That track only: chord movement is Harmony on MAIN |
| Gate | Bass, Chords, Melody | 5..100 % | Note length as a share of the gap to the next note; 100 % is legato |
| Long Notes | Bass, Chords, Melody | 0..100 % | The chance a note is a long one that swallows the notes inside it |
| Channel | all | 1..16 | The MIDI channel the track sends on |
| Pads | Drums | 4..8 | How many drum sounds play: kick, snare and the two hats always, plus up to four percussion |
| Kit | Drums | a note per sound | Eight pads laid out as on the MPC. Touch a pad to select and hear it, + and − move its note, CHR, MPC and GM fill all eight. Pads beyond the Pads count are greyed |
| Octave, Notes | Bass, Chords, Melody | −3..+3, 1..4 | Register; chord size or stacked notes |
| Sub | Bass | switch, 1..16, fader 0..100 | The bass line again an octave down, never below C1, sent on the channel below the key (6 at first). It shows dimmer in the Bass's display. The fader is Follow: at 0 it holds the root of each chord, at 100 it plays every note of the line, in between the strong beats first (50 at first). For a drone alone, set Follow to 0 and point the track at the Sub's channel. It follows the Bass's On key and sections |
| Counter | Melody | switch, 1..16, fader 0..100 | A counter-melody: a second voice under the tune, sent on the channel below the key (8 at first). It plays chord notes where the tune holds or rests, follows the Melody's On key and sections, and shows dimmer in the Melody's display. The fader is its own Density: from about a note a bar to about three |
| Strum | Chords | switch, 1..16 | The chords again as a strummed part, sent on the channel below the key (7 at first): down strokes from the low root up, lighter up strokes on the top three notes, the notes of a stroke a few milliseconds apart. Its strokes show as ticks along the foot of the Chords' display, bright going down and dim coming up. The fader is the Spread, that time in milliseconds for a down stroke (0 to 60, 12 at first; 0 is a plain stab; up strokes are a quarter quicker). The style sets the rhythm; the Chords page's Density sets how many strokes, Motion how much the bars differ, Gate how long they ring. It follows the Chords' On key, Octave and sections |
| Phrase | all | display | The bar that plays: 16 steps from left to right, the eight sounds stacked with the kick lowest on Drums, pitch from low to high on the others |
| K | all | push | Re-roll this track. Lit, in the track's colour, until the new idea lands |
| Bar | all | display | The bar that plays and how many there are, as 2/4 |
| On | all | switch | This track On or off, as its name on MAIN. While playing it is taken at once with Now, on the next bar line with On bar, and with On phrase every four bars of the pattern (every two in a two-bar pattern); the key blinks until then |

For bar-long pads: Chords with Gate 100 % and low Density; with Strum on, that is a pad under a strummed rhythm.
To play back what you recorded from Kwatuor without doubled notes, touch the MIDI key on MAIN (or switch tracks off).

**FAVORITES**: ten kept states, each called a Fav below. The star on MAIN keeps the current one: the four ideas, the harmony, Style, Key, Scale,
Length, Harmony, Swing, Velocity, every track's Shape and Setup values and the Kit (not Channel, On or the section). Each Fav is
a row: four small figures of dots, one per track (a variation of an idea keeps its figure, a new idea gets another), then
its style, key and scale, its length and swing, and the day and time it was kept, by the MPC's clock.
Touch a Fav to recall it: a thin blue ring waits with it for the bar line, then a full ring stays round it for as long as
it is what plays. UNDO on MAIN takes a recall back. EDIT shows a remove key on each Fav in place of the date: it
removes it, for good, and while EDIT is lit a Fav does not recall. Favs are saved with the project. The version is printed small at the foot of this page.

**Q-Links on MAIN** (MPC XL, four banks left to right): Style, Length, Key, Scale / the big K, Harmony, Swing, Velocity /
the four re-rolls / the four On switches. The MPC keeps Q-Link assignments it has seen before: after a
change of this map an old project may show a mix until Kwatuor is added afresh.

## How it works

- A pattern is a pure function of seeds and settings (`src/engine.h`). Each track is a mosaic: every
  step belongs to one of up to eight seeds. A new idea gives all steps to one seed; a variation hands
  a share of the steps to a fresh seed. A project stores the seeds and the step maps.
- A style is a table (`kStyles`): weights for each 1/16 step of a bar (always, likely, unlikely, never) for
  three kick and snare variants, hats, three bass rows, chords and lead, plus how the bass relates to the kick,
  its note palette and lengths, which progressions the style likes and how its chords are voiced. Density turns
  weights into hits. These are rules written from what defines each genre, not patterns learned from recordings.
- All four tracks compute one shared plan from the harmony seed, the style and the length: the phrase form, a
  cadence weight per bar, who plays the turnaround, a chord per half bar, the kick skeleton. So the bass plays
  the chord's root on a change and locks to the kick, the tune puts chord tones on the beat and resolves at the
  end, and fills land where the phrase ends. A variation changes the same positions in every bar, so the form
  survives it.
- A section is a reading of the pattern, not another pattern: the same seeds are generated with other settings
  (less or more Density, one voice fewer or more) and then filtered (sounds left out, a note doubled, a crash added).
- The counter-melody is made from the finished tune: it takes the 1/8 notes the tune leaves free and plays notes
  of the chord of the moment below it; its only controls are its switch, its channel and its Density.
- The sub is made from the finished bass line and the chords: a root where the chord changes and on every other
  bar line, and the line's own notes as Follow asks for them. It draws no dice.
- The strum is made the same way from the chords: the style's stroke rhythm over the chord of the moment, laid out
  over two octaves from a low root. The plugin sends the notes of a stroke one audio block or more apart.
- At 16 bars the pattern is four phrases of four bars: the first eight bars are the 8-bar pattern, bars 9 to 12
  use other dice, other chords and a higher line, bars 13 to 16 return to the start, varied. Up to 8 bars, the
  length changes nothing in the bars that were already there.
- The kick skeleton belongs to that plan: a Drums re-roll changes snare, hats, percussion, fills and extra
  kicks; the big K at NEW+CHORDS changes the main kick line too.
- MIDI leaves through an ALSA sequencer port, because the MPC discards a plugin's own MIDI output (`src/alsa_out.h`).
- The plugin (`src/Kwatuor.cpp`) has two threads of its own concern: the audio thread owns the ideas and plays
  them; a worker thread watches the keys, 40 times a second, and updates the displays. Keys and displays are
  hidden parameters, which is the only way a plugin's skin can talk to it. A note display is 16 columns of small
  film strips, each fed four bits of the bar that plays.

## Building and testing

The skin is in `skins/` (images, `TUI.json`, `Q-Links.json`); the SDK build copies it verbatim. The fonts drawn
into the images are Bungee and Rubik (OFL).
To build you need inMusic's MPC plugin builder SDK (a separate download; clone it anywhere). Point `SDK` at it and
run from this folder:

    SDK=/path/to/mpc-plugin-builder-sdk
    python3 "$SDK/tools/build.py" .
    python3 "$SDK/tools/validate.py" .

The build also makes `Presets/000-Default.xpl` from `presets/presets.json` (SDK 1.2 or later): the preset that the
browser tile opens (Sounds > Instruments). It names the plugin, not a path, so it works wherever the folder is copied.

Tests, all on the Mac against the native build:

| Test | Checks |
|---|---|
| `tests/dump.cpp` | About 900,000 generated patterns: in scale, voice limit, non-empty, how each knob behaves (Dens only adds notes, Gate only lengthens, Notes nest, a re-roll of one track leaves the others alone), and what each section leaves out or adds |
| `tests/metrics.cpp` | Musical measures per style with thresholds: chord tones on the beat, bass on the root at a chord change, kick and bass together, distinct bars, voice leading, cost |
| `tests/histhost.cpp` | A small VST host: Fav (keep, its row of text, recall, Edit and remove, the star's states, save and load, the Kit in a Fav), Undo and Redo, Variations, Gate and Long Notes following Style, Kit, Pads, Key in and its echo filter, the wait key and its three modes, sections, the chord strip, the note displays, the 4/4 warning, MIDI Send |
| SDK `host_sim ... test --playing` | Every note-on gets its note-off |

## Limits

- 4/4 only. In another time signature Kwatuor keeps its 16-step bar and the position window shows a warning.
- Timing: notes leave once per audio block (about 3.7 ms of jitter on an MPC XL).
- Count-in: nothing is sent, and a note at the very start can occasionally be missed.
- The note displays show one bar at a time in 1/16 steps; a held note is one unbroken run of dots.
- The crash of the Chorus is the eighth drum sound: a crash with the GM kit, whatever is on that pad with another.
- Not implemented: per-pad drum velocity, more than one level of undo, naming a Fav by
  hand (the MPC's keyboard does not open for a plugin).
- Three parameters named Drums Roll are left over from a removed feature. They do nothing and stay so that saved
  projects load.
- The MIDI port is outside the SDK's host contract: a firmware update could break it.

## Licence

[PolyForm Noncommercial 1.0.0](LICENSE.md): you may use, change and share Kwatuor, source and graphics, for non-commercial purposes only. For anything commercial, ask Kelta.

Required Notice: Copyright 2026 Kelta (https://kwatuor.kelta.net)
