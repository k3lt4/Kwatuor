// Kwatuor - an MPC instrument plugin by Kelta
//
// A four-track generative MIDI sequencer. It makes no sound: each track sends notes on its own
// MIDI channel through the plugin's ALSA port ("Kwatuor"), and other MPC tracks set their MIDI
// input to that port. The tracks are fixed: Drums, Bass, Chords, Melody (channels 2 to 5). Press a track's
// quadrant to re-roll that track, or the centre to re-roll all four. Variations (kAmount) says how different
// the new idea is; Style says what kind of music it is.
//
// Signal flow:
//   one mosaic of seeds per track + a shared harmony seed + the knobs
//     -> engine.h generateIdea()        four patterns of 1/16 steps (regenerated whenever a knob moves)
//   host transport (tempo, song position, playing)
//     -> step clock with swing          which step of each pattern starts in this audio block
//         -> alsa_out.h                 note-on / note-off on the track's MIDI channel
//
// A pattern is a pure function of its seeds and the settings, so a project only stores the seeds.
// A new idea requested while the transport runs is swapped in on the next bar line; the button
// stays lit until then.
//
// Variations: four keys. The first two keep the idea and change about one step in four, or half of them. The last
// two replace it: new patterns; new patterns and new shared chords (centre button only).
//
// Undo: one level. A copy of the state (what a Fav holds) is taken before a re-roll lands, before a randomise key
// and before a Fav is recalled. The Undo key swaps the current state with that copy, on the bar line like a recall,
// and then reads Redo until a setting is changed by hand.
//
// Fav: the star key keeps the current state (the idea and the settings that shape it) in one of ten slots.
// A row on the FAV page recalls it on the next bar line; with Edit lit the rows show a cross that removes one
// (and a row no longer recalls). The star is blue while the current state is a Fav and grey when all ten slots are full.
// A row shows the Fav's four figures, its style, key and scale, its length and swing, and when it was kept.
//
// Kit: each of the eight drum sounds goes out on its own note, set on the DRUMS page. A cell there selects
// a sound and plays it; + and - move it by a note; three keys fill all eight (in a row from 36, the MPC's default
// pad notes, General MIDI).
//
// Kwatuor is 4/4 only: a bar is 16 steps whatever the host says. In another time signature it keeps playing its
// own 4/4, and the position display shows the host's signature with a "!" instead.
//
// On bar: the five re-roll buttons always land on the next bar line. With On bar lit, so does everything
// else that changes what is played (the selectors, the Play and Setup knobs, randomise, Key in, recalling a Fav);
// with it out, those act at once. Swing, Velocity, Chan, Send and the Kit notes always act at once.
//
// Key in: while it is on, a note played into this track sets Key to that note's name, whatever its octave
// and channel. The MPC XL feeds our own port back into this track, and a plugin is not told which port a note came
// from, so a note that matches one we sent a moment ago (same channel, same note) is taken for our own echo and
// skipped. Other incoming MIDI is ignored.
// The ALSA calls in process() are non-blocking; measured on an MPC XL at about 20 microseconds.

#include "mpc_plugin.h"

#include "alsa_out.h"
#include "engine.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cctype>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

namespace {

using namespace kwatuor;

constexpr int kMinDrumPads = 4;   // kick, snare and the two hats always play; Pads adds percussion up to kDrumPads
constexpr int kFavSlots = 10;   // kept states
constexpr int kLiveSlots = 3;   // the slots A to C on MAIN: states stored and recalled while playing

// The chord strip has four cells: the bars of the pattern, or with eight bars the half that is playing.
constexpr int kChordCells = 4;
constexpr int kFirstSections = 4;   // Intro, Verse, Chorus, Break: the sections whose key lamps sit together among the parameters

// The note displays show the bar that plays: 16 columns, one per 1/16 step. A column of Drums has a bit per sound,
// a column of the other tracks a bit per row of 16 rows of pitch, low to high across the track's range. A film strip
// has 16 frames, so a column is sent four bits at a time: two parameters for Drums, four for the others.
constexpr int kGridCols = kStepsPerBar, kDrumNibs = 2, kPitchNibs = 4, kPitchRows = 4 * kPitchNibs;
constexpr int kGridParams = kGridCols * (kDrumNibs + (kTracks - 1) * kPitchNibs);

// The skin generator finds parameters by name. Projects depend on the order: new parameters go at the end.
enum ParamIndex
{
    kLevel = 0,     // % applied to every velocity. Parameter 0 is nudged by the host on load: harmless here.
    kGenAll,        // push button: re-roll all four tracks
    kAmount,        // choice I..IV: how different a re-roll is (two variations, two kinds of new idea)
    kKey,           // choice: C..B
    kScale,         // choice: 20 scales
    kStyle,         // choice: 10 genres
    kLengthOld,     // not used any more: the length when it was 1, 2, 4 or 8 bars (kLength took over); read once from older projects
    kSwing,         // 50..75 %, added to the style's own swing
    kGen,                               // x4 push button: re-roll this track
    kTrackSend = kGen + kTracks,        // x4 bool "On": off = this track sends nothing; while playing it is taken at once with Now, else on the bar line (onLive_)
    kChannel = kTrackSend + kTracks,    // x4 choice: 1..16 (index 0 = channel 1)
    kDensity = kChannel + kTracks,      // x4 %
    kComplexity = kDensity + kTracks,   // x4 %
    kGate = kComplexity + kTracks,      // x4 %: note length as a share of the gap to the next note (unused by Drums)
    kLong = kGate + kTracks,            // x4 %: chance a note is a long one (unused by Drums)
    kVoices = kLong + kTracks,          // x4 int: drum sounds in play 4..8 (Drums), stacked notes 1..4 (the others)
    kOctave = kVoices + kTracks,        // x4 int -3..3 (unused by Drums)
    kType = kOctave + kTracks,          // x4 choice: Loop, Drone (no longer read: every track loops)
    kStatus = kType + kTracks,          // display, the MIDI lens: 0 the ALSA port did not open, 1 sending, 2 switched off (kSend)
    kPos,                               // display: host song position in 1/16 steps, shown as bar.beat.step
    kClock,                             // display: the bar clock. 0 stopped; 1..16 step in the bar; 17..32 the same while a new idea waits; 33..48 count-in
    kArt,                               // x4 display: which pattern the track's pad shows
    kWait = kArt + kTracks,             // x4 display: 1 while the track's new idea waits for the bar line
    // Stepper keys: push buttons that move another parameter by one. The worker thread handles them.
    kChanUp = kWait + kTracks,          // x4
    kChanDown = kChanUp + kTracks,      // x4
    kVoicesUp = kChanDown + kTracks,    // x4
    kVoicesDown = kVoicesUp + kTracks,  // x4
    kOctUp = kVoicesDown + kTracks,     // x4 (unused by Drums)
    kOctDown = kOctUp + kTracks,        // x4 (unused by Drums)
    // All push buttons below are handled by the worker thread.
    kRand = kOctDown + kTracks,         // x4 push button: new random Play settings for this track (no key on screen since 0.7.0)
    kFavAdd = kRand + kTracks,          // push button: keep the current state in Fav
    kFavRecall,                        // x10 push button: recall this slot; stays lit until it lands on the bar line
    kFavDel = kFavRecall + kFavSlots, // x10 push button: remove this Fav
    kFavTile = kFavDel + kFavSlots,    // x40 display, slot * 4 + track: 0 empty, else 1 + that track's pad pattern
    kFavName = kFavTile + kFavSlots * kTracks,   // x10 display: its text is the first line of a Fav's row (style, key, scale); the number only counts changes
    kKitNote = kFavName + kFavSlots,    // x8 int 0..127: the note each drum sound is sent on (Kick, Snare, Hat, Open, Perc 1..4)
    kKitCell = kKitNote + kDrumPads,    // x8 push button, lit on the selected sound; a press selects it and plays it
    kKitUp = kKitCell + kDrumPads,      // push button: the selected sound one note up
    kKitDown,                           // push button: one note down
    kKitPreset,                         // x3 push button: fill all eight (see kKitPresets); lit while the notes are that preset's
    kKeyIn = kKitPreset + 3,            // switch: a note played in sets Key
    kKeyInLamp,                         // display: 0 off, 1 on, 2 a note has just come in
    kKitLook,                           // x8 display, how a Kit cell looks: +1 selected, +2 beyond the Pads count (not played)
    kOnBar = kKitLook + kDrumPads,      // switch: changes other than the re-rolls wait for the bar line too
    // The step strip on each track page
    kStrip,                             // x4 display, as kClock but for one track: its own waiting, not any track's
    kStripFlash = kStrip + kTracks,     // x4, no longer used (it lit a step lamp): kept so that what follows stays in place
    kHarmony = kStripFlash + kTracks,   // %: how much the shared chord progression moves (Bass, Chords and Melody read it)
    kUndo,                              // push button: swap the current state with the undo copy
    kUndoLook,                          // display: 0 nothing to undo, 1 Undo, 2 Redo
    kFavLook,                           // display, the star: 0 plain, 1 the current state is a Fav, 2 all slots full
    kFavEdit,                           // switch: the FAV page shows the crosses, and a tile no longer recalls
    kFavCross,                          // x10 display: 1 while this slot shows its cross
    kSend = kFavCross + kFavSlots,      // switch, the MIDI readout: off = nothing is sent and the clocks stay dark. Saved, not in a Fav
    kRollRate,                          // these three belonged to a hat roll that is gone: they do nothing, and are kept
    kRoll,                              // so that what follows stays in place
    kRollTap,
    kSection,                           // choice: Intro, Verse, Chorus, Break, Build, Drop: how the idea is read. Saved, not in a Fav
    kSecLook,                           // x4 display, how a section key looks: 0 plain, 1 playing, 2 chosen and waiting (it blinks between 2 and 0). The first four sections; the others are kSecLookMore
    kChord = kSecLook + kFirstSections, // x4 display: its text is the chord of a bar; the number is that chord's code (chordCode)
    kChordLook = kChord + kChordCells,  // display: how many cells of the chord strip are in use and which one is playing (chordLook)
    kOnPhrase,                          // switch: what waits, waits for the start of the pattern, not just the bar line (see waitMode)
    kWaitKey,                           // push button: the next of Now, On bar, On phrase
    kWaitLook,                          // display: 0 Now, 1 On bar, 2 On phrase
    kBarText,                           // display: its text is the bar that plays and how many there are ("2/4"); the number is bar * 16 + bars - 1
    kGrid,                              // x224 display: the bar that plays, as lit dots (see gridParam)
    kLength = kGrid + kGridParams,      // choice: 1, 2, 4, 6, 8, 16 bars; in a loop of the host, only those that go into it
    kOnLook,                            // x4 display, a track's On key: +1 the key is lit (it blinks while the switch waits), +2 the track is on
    kSlotStore = kOnLook + kTracks,     // push button, Store: the next slot key pressed takes the current state; pressed again, it lets go
    kSlotStoreLook,                     // display: 0 plain, 1 lit (it blinks while Store waits for a slot)
    kSlotKey,                           // x6 push button, A to F: recalls the slot, or fills it after Store
    kSlotLook = kSlotKey + kLiveSlots,  // x3 display: 0 holds a state, 1 it is the one that plays, 2 empty, 3 lit while it waits for its line
    kBpmLook = kSlotLook + kLiveSlots,  // display, the tempo window: style * 3 + (0 the tempo suits the style, 1 it is too slow, 2 too fast)
    kBpmFits,                           // display: its text is the host tempo while it suits the style, else blank (0)
    kBpmOff,                            // display: its text is the host tempo while it does not, else blank (0)
    kCounterOn,                         // switch: the Melody track also plays its counter-melody, on a channel of its own. Saved, not in a Fav
    kCounterCh,                         // choice: 1..16, the channel the counter-melody is sent on
    kCounterChUp,                       // stepper keys for it
    kCounterChDown,
    kCounterGrid,                       // x64 display: the counter-melody's notes in the Melody display, laid out as the Melody's own (kGrid)
    kSecLookMore = kCounterGrid + kGridCols * kPitchNibs,   // x2 display: kSecLook for Build and Drop
    kStrumOn = kSecLookMore + kNumSections - kFirstSections,   // switch: the Chords track also plays its strum, on a channel of its own. Saved, not in a Fav
    kStrumCh,                           // choice: 1..16, the channel the strum is sent on
    kStrumChUp,                         // stepper keys for it
    kStrumChDown,
    kStrumSpread,                       // 0..60 ms: how far apart the notes of a down stroke leave. Saved, not in a Fav
    kCounterDensity,                    // 0..100: how busy the counter-melody is, apart from the Melody's own Density. Saved, not in a Fav
    kSubOn,                             // switch: the Bass track also plays its sub, on a channel of its own. Saved, not in a Fav
    kSubCh,                             // choice: 1..16, the channel the sub is sent on
    kSubChUp,                           // stepper keys for it
    kSubChDown,
    kSubFollow,                         // 0..100: how much of the bass line the sub plays, from held roots to every note. Saved, not in a Fav
    kSubGrid,                           // x64 display: the sub's notes in the Bass display, laid out as the Bass's own (kGrid)
    kStrumTick = kSubGrid + kGridCols * kPitchNibs,   // x16 display: the strum's strokes along the foot of the Chords display: 0 none, 1 down, 2 up
    kFavInfo = kStrumTick + kGridCols,   // x10 display: its text is the second line of a Fav's row (length, swing); the number only counts changes
    kFavDate = kFavInfo + kFavSlots,    // x10 display: its text is the day the Fav was kept
    kFavTime = kFavDate + kFavSlots,    // x10 display: its text is the time of day it was kept
    kFavRing = kFavTime + kFavSlots,    // x10 display, the ring round a Fav's row: 0 none, 1 the current state is this Fav, 2 its recall waits for the bar line
    kNumParams = kFavRing + kFavSlots
};
inline int secLookParam(int section) { return section < kFirstSections ? kSecLook + section : kSecLookMore + section - kFirstSections; }

// Pad art: kArtHues patterns x kArtShapes sizes (the track's colour is fixed). A variation keeps the
// pattern and changes its size; a new idea changes the pattern. The skin generator draws the frames.
// A chord as a number: 0 none, else 1 + the root's pitch class + 12 * its kind (kChordKinds). A cell's number is
// the chord of its bar, plus 128 times the chord of the bar's second half when that is another one.
constexpr const char* kChordRoots[12] = {"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
constexpr const char* kChordKinds[7] = {"", "m", "dim", "aug", "sus2", "sus4", "5"};
inline int chordCode(int tonic, const uint8_t* tone)
{
    const int third = (tone[1] - tone[0] + 12) % 12, fifth = (tone[2] - tone[0] + 12) % 12;
    const int kind = third == 3 ? (fifth == 6 ? 2 : 1) : third == 4 ? (fifth == 8 ? 3 : 0) : third == 2 ? 4 : third == 5 ? 5 : 6;
    return 1 + (tonic + tone[0]) % 12 + 12 * kind;
}
inline std::string chordName(int code)
{
    if (code < 1 || code > 12 * 7) return "";
    return std::string(kChordRoots[(code - 1) % 12]) + kChordKinds[(code - 1) / 12];
}
// The strip's look as one number: cells in use (1, 2 or 4), with more than four bars which four show, and the cell
// that is playing (0 = none). The skin has one picture per value.
inline int chordPage(int bars, int playingBar) { return bars > kChordCells && playingBar >= kChordCells ? playingBar / kChordCells : 0; }
inline int chordLook(int bars, int playingBar)
{
    // The looks, in the skin's order: 1, 2, 4 bars, bars 5 to 8, 3 bars, then bars 5, 5 to 6, 5 to 7, bars 9 to 12 and
    // 13 to 16; each with no cell lit and then each of its cells.
    static const int kBase[2][kChordCells] = {{0, 2, 15, 5}, {19, 21, 24, 10}};
    const int page = chordPage(bars, playingBar);
    const int left = bars - page * kChordCells, cells = left < kChordCells ? left : kChordCells;
    const int lit = playingBar < 0 ? 0 : 1 + playingBar % kChordCells;
    return (page >= 2 ? 28 + 5 * (page - 2) : kBase[page][cells - 1]) + (lit > cells ? 0 : lit);
}
constexpr int kChordLooks = 38;
constexpr int kLengths = 6;
inline int lengthBars(int choice) { static const int kBars[kLengths] = {1, 2, 4, 6, 8, 16}; return kBars[choice < 0 ? 0 : (choice >= kLengths ? kLengths - 1 : choice)]; }
// A loop of the host only takes the lengths that go into it a whole number of times: any other would start again
// before the loop ends, and a recording of the loop would hold its first bars twice. loopBars 0: no loop, any length.
inline bool lengthFits(int choice, int loopBars) { return loopBars <= 0 || loopBars % lengthBars(choice) == 0; }
// The nearest choice that fits, looking down (dir < 0) or up; -1 when there is none that way. One bar always fits.
inline int lengthNear(int choice, int loopBars, int dir)
{
    for (int c = choice; c >= 0 && c < kLengths; c += dir < 0 ? -1 : 1) if (lengthFits(c, loopBars)) return c;
    return -1;
}
inline int lengthWithin(int bars) { int c = kLengths - 1; while (c > 0 && lengthBars(c) > bars) --c; return c; }   // the longest choice of at most so many bars
inline int gridParamOffset(int track, int col, int nib)
{
    return track == kDrums ? col * kDrumNibs + nib : kGridCols * kDrumNibs + (track - 1) * kGridCols * kPitchNibs + col * kPitchNibs + nib;
}

constexpr int kArtHues = 16, kArtShapes = 3;
constexpr int kArtFrames = kArtHues * kArtShapes;
constexpr int kNumSteppers = 3 * kTracks + 3;
constexpr float kDefSpread = 12.0f, kDefCounterDensity = 60.0f, kDefFollow = 50.0f;
constexpr int kVoiceSets = kTracks + 2, kCounter = kTracks, kSubVoice = kTracks + 1;   // who holds notes: the four tracks, the counter-melody and the sub
constexpr int64_t kNoStep = INT64_MIN;
constexpr double kNever = 1e300;
constexpr uint32_t kAllTracks = (1u << kTracks) - 1u;
constexpr uint32_t kAllButton = 1u << kTracks;

struct Held
{
    int note = -1, channel = 0;
    int left = 0;   // samples until the note-off
};

// A note that is sent a little later: the strings of a strum after the first.
struct Later
{
    int note = -1, channel = 0, velocity = 0;
    int wait = 0;   // samples from the start of the next block until the note-on
    int left = 0;   // samples the note then lasts
};

// Everything a track's pattern depends on. Compared every block to know when to regenerate.
struct TrackKey
{
    Settings settings;
    TrackSettings track;
    float second = 0.0f;               // Melody: the density of its counter-melody. Bass: how much its sub follows
    uint32_t version = 0;
    bool valid = false;

    bool same(const TrackKey& o) const
    {
        const Settings& a = settings; const Settings& b = o.settings;
        return valid && o.valid && version == o.version && second == o.second
            && a.tonic == b.tonic && a.scale == b.scale && a.style == b.style && a.type == b.type && a.bars == b.bars
            && a.density == b.density && a.complexity == b.complexity && a.gate == b.gate && a.longNotes == b.longNotes
            && a.harmonySeed == b.harmonySeed && a.section == b.section
            && a.harmonyComplexity == b.harmonyComplexity
            && track.role == o.track.role && track.voices == o.track.voices && track.octave == o.track.octave;
    }
};

// What a project stores.
struct IdeaState
{
    Idea     ideas[kTracks];
    uint32_t harmonySeed = 1;
    uint8_t  art[kTracks] = {};
};

// A state that can be recalled: the idea, the settings that shape it and the Kit. Channel and On are routing, not music.
constexpr int kNameSize = 16;
constexpr int kSnapShared = 7, kSnapPerTrack = 7, kSnapMusic = kSnapShared + kSnapPerTrack * kTracks, kSnapValues = kSnapMusic + kDrumPads;
constexpr int kUndoSlot = kFavSlots;   // pendingRecall_: the undo copy instead of a Fav
constexpr int kLiveBase = kUndoSlot + 1;   // pendingRecall_: from here on, a slot of MAIN
inline int snapParam(int i)
{
    static const int kShared[kSnapShared] = {kLevel, kKey, kScale, kStyle, kLength, kSwing, kHarmony};
    static const int kPerTrack[kSnapPerTrack] = {kDensity, kComplexity, kGate, kLong, kVoices, kOctave, kType};
    if (i >= kSnapMusic) return kKitNote + (i - kSnapMusic);
    return i < kSnapShared ? kShared[i] : kPerTrack[(i - kSnapShared) / kTracks] + (i - kSnapShared) % kTracks;
}
struct Snapshot
{
    IdeaState idea;
    float     values[kSnapValues] = {};
    char      name[kNameSize] = {};   // a Fav: '@' and the time it was kept, in seconds since 1970. Anything else (a name, as Favs once had): no date
};
struct Favs
{
    Snapshot fav[kFavSlots];   // newest first
    int      favCount = 0;
};
struct LiveSlots
{
    Snapshot slot[kLiveSlots];
    uint8_t  filled = 0;       // bit n: slot n holds a state
};
inline void pushFront(Snapshot* list, int& count, int capacity, const Snapshot& s)
{
    const int n = count < capacity ? count : capacity - 1;
    for (int i = n; i > 0; --i) list[i] = list[i - 1];
    list[0] = s;
    count = n + 1;
}
inline void removeAt(Snapshot* list, int& count, int at)
{
    for (int i = at; i + 1 < count; ++i) list[i] = list[i + 1];
    --count;
}
// What the three Kit keys fill in. The MPC row is a standard drum program's notes for pads A01..A08.
constexpr int kKitPresets[3][kDrumPads] = {
    {36, 37, 38, 39, 40, 41, 42, 43},      // in a row
    {37, 36, 42, 82, 40, 38, 46, 44},      // MPC default pad notes, A01..A08
    {36, 38, 42, 46, 39, 45, 56, 49}};     // General MIDI: kick, snare, closed hat, open hat, clap, low tom, cowbell, crash
// The Gate and Long Notes a style brings when it is chosen, for Bass, Chords and Melody (%). First settings, by ear.
struct StyleShape { float gate[kTracks - 1], longNotes[kTracks - 1]; };
// The tempi a style is at home in, in BPM, in the order of kStyles. Half and double time count too (tempoLook).
constexpr int kStyleBpm[kNumStyles][2] = {
    {125, 140}, {118, 128}, {80, 100}, {165, 178}, {130, 150}, {100, 128}, {65, 90},
    {95, 118}, {110, 160}, {60, 100}, {98, 116}, {88, 100}, {128, 136}, {132, 142}, {105, 122}};

// How a tempo sits with a style: 0 it suits it, as it is or read in half or double time; 1 too slow, 2 too fast,
// towards the nearest of those readings.
inline int tempoLook(int style, double bpm)
{
    const double lo = kStyleBpm[style][0], hi = kStyleBpm[style][1];
    int look = 0; double least = 1e9;
    for (const double reading : {1.0, 2.0, 0.5})
    {
        const double b = bpm * reading;
        if (b >= lo - 0.5 && b <= hi + 0.5) return 0;
        const double off = b < lo ? lo / b : b / hi;
        if (off < least) { least = off; look = b < lo ? 1 : 2; }
    }
    return look;
}

constexpr StyleShape kStyleShape[kNumStyles] = {
    {{ 35,  30, 40}, { 0,  0,  5}},   // Techno: a short rolling bass, chord stabs
    {{ 60, 100, 50}, {15,  0, 25}},   // House: held chords (these are the defaults)
    {{ 70,  85, 55}, {25, 10, 20}},   // Hip-hop
    {{ 90, 100, 50}, {40, 20, 15}},   // Drum+Bass: a long bass under pads
    {{ 95,  90, 40}, {50, 10, 10}},   // Trap: a sustained bass, a clipped tune
    {{ 55,  90, 60}, {10,  5, 25}},   // Dance/Pop
    {{ 85,  25, 60}, {30,  0, 30}},   // Reggae/Dub: a round bass, short chops
    {{ 40,  30, 45}, { 5,  0, 10}},   // Funk: everything tight
    {{ 50,  45, 50}, { 0,  0, 10}},   // Retro Game
    {{ 80, 100, 75}, {30, 20, 40}},   // Cinematic: long and flowing
    {{ 55,  35, 50}, {10,  0, 15}},   // Afrobeats: a bouncing bass, short chords
    {{ 70,  90, 50}, {20, 10, 15}},   // Reggaeton: a full bass, held chords
    {{ 55,  40, 50}, {15,  0, 15}},   // UK Garage: organ stabs
    {{ 40, 100, 50}, { 0, 10, 10}},   // Trance: a short bass under held chords, a plucked tune
    {{ 90, 100, 70}, {35, 30, 35}},   // Chill: everything long
};

// Requests from the worker thread (which watches the keys) to the audio thread (which owns the state).
constexpr uint64_t kReqRand = 1ull, kReqFav = 1ull << 4, kReqCancel = 1ull << 5, kReqRecall = 1ull << 6, kReqDel = 1ull << 16,
                   kReqPlay = 1ull << 26, kReqKitUp = 1ull << 34, kReqKitDown = 1ull << 35, kReqPreset = 1ull << 36, kReqUndo = 1ull << 39,
                   kReqSlotStore = 1ull << 40, kReqSlotRecall = 1ull << 46;   // x6 each

} // namespace

class Kwatuor : public mpc::Plugin
{
public:
    Kwatuor() : mpc::Plugin(makeInfo())
    {
        static const char* kTrackNames[kTracks] = {"Drums", "Bass", "Chords", "Melody"};
        static const int   kDefOctave[kTracks]  = {0, -2, 0, 1};
        static const float kDefDensity[kTracks] = {60.0f, 50.0f, 40.0f, 55.0f};
        static const float kDefGate[kTracks]    = {50.0f, kStyleShape[kHouse].gate[0], kStyleShape[kHouse].gate[1], kStyleShape[kHouse].gate[2]};
        static const float kDefLong[kTracks]    = {0.0f, kStyleShape[kHouse].longNotes[0], kStyleShape[kHouse].longNotes[1], kStyleShape[kHouse].longNotes[2]};
        static const int   kDefVoices[kTracks]  = {kDrumPads, 1, 3, 1};

        addParam(mpc::floatParam ("level",   "Velocity", 25.0f, 125.0f, 100.0f, "", 0));   // percentages carry their sign in the value text (formatValue)
        addParam(mpc::boolParam  ("gen_all", "Generate", false));
        addParam(mpc::choiceParam("amount",  "Variations",  {"QUARTER", "HALF", "NEW", "NEW+CHORDS"}, 3));   // as the skin's window shows them
        addParam(mpc::choiceParam("key",     "Key",     {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"}, 0));
        {
            std::vector<std::string> scales;
            for (const Scale& sc : kScales) scales.push_back(sc.name);
            addParam(mpc::choiceParam("scale", "Scale", scales, 0));   // Major
            std::vector<std::string> styles;
            for (const StyleDef& st : kStyles) styles.push_back(st.name);
            addParam(mpc::choiceParam("style", "Style", styles, kHouse));
        }
        addParam(mpc::choiceParam("length",  "Length Old", {"1 bar", "2 bars", "4 bars", "8 bars"}, 2));
        addParam(mpc::floatParam ("swing",   "Swing",   50.0f, 75.0f, 50.0f, "", 0));

        std::vector<std::string> channels;
        for (int c = 1; c <= 16; ++c) channels.push_back(std::to_string(c));
        // Per-track parameters are named "<Track> <Setting>", e.g. "Bass Gate".
        auto perTrack = [this](const char* id, const char* name, const std::function<mpc::Param(const char*, const char*, int)>& make)
        {
            for (int t = 0; t < kTracks; ++t)
            {
                const std::string pid = std::string("t") + std::to_string(t + 1) + "_" + id;
                // Drums: its Notes setting is the Pads count, and its Motion knob drives the fills.
                std::string setting = name;
                if (t == kDrums && std::string(id).rfind("voices", 0) == 0) setting = std::string("Pads") + (name + 5);
                if (t == kDrums && std::string(id) == "complexity") setting = "Fills";
                const std::string pname = std::string(kTrackNames[t]) + " " + setting;
                addParam(make(pid.c_str(), pname.c_str(), t));
            }
        };
        perTrack("gen",        "Gen",    [](const char* i, const char* n, int)   { return mpc::boolParam(i, n, false); });
        perTrack("send",       "On",     [](const char* i, const char* n, int)   { return mpc::boolParam(i, n, true); });
        perTrack("channel",    "Channel", [channels](const char* i, const char* n, int t)
        {
            return mpc::choiceParam(i, n, channels, t + 1);   // Drums 2, Bass 3, Chords 4, Melody 5: 1 is left to a keyboard
        });
        perTrack("density",    "Density", [](const char* i, const char* n, int t) { return mpc::floatParam(i, n, 0.0f, 100.0f, kDefDensity[t], "", 0); });
        perTrack("complexity", "Motion", [](const char* i, const char* n, int)   { return mpc::floatParam(i, n, 0.0f, 100.0f, 35.0f, "", 0); });
        perTrack("gate",       "Gate",   [](const char* i, const char* n, int t) { return mpc::floatParam(i, n, 5.0f, 100.0f, kDefGate[t], "", 0); });
        perTrack("long",       "Long Notes", [](const char* i, const char* n, int t) { return mpc::floatParam(i, n, 0.0f, 100.0f, kDefLong[t], "", 0); });
        perTrack("voices",     "Notes",  [](const char* i, const char* n, int t) { return mpc::intParam(i, n, t == kDrums ? kMinDrumPads : 1, t == kDrums ? kDrumPads : kMaxVoices, kDefVoices[t], ""); });
        perTrack("octave",     "Octave", [](const char* i, const char* n, int t) { return mpc::intParam(i, n, -3, 3, kDefOctave[t], ""); });
        perTrack("type",       "Mode",   [](const char* i, const char* n, int)   { return mpc::choiceParam(i, n, {"Loop", "Drone"}, 0); });

        addParam(mpc::intParam("status", "MIDI Out", 0, 2, 1, ""));
        addParam(mpc::floatParam("pos",  "Song Pos", -64.0f, 160000.0f, 0.0f, "", 0));
        addParam(mpc::intParam("clock",  "Clock",    0, 48, 0, ""));
        perTrack("art",  "Tile", [](const char* i, const char* n, int) { return mpc::intParam(i, n, 0, kArtFrames - 1, 0, ""); });
        perTrack("wait", "Wait", [](const char* i, const char* n, int) { return mpc::intParam(i, n, 0, 1, 0, ""); });
        auto key = [](const char* i, const char* n, int) { return mpc::boolParam(i, n, false); };
        perTrack("chan_up",   "Channel +", key);
        perTrack("chan_dn",   "Channel -", key);
        perTrack("voices_up", "Notes +", key);
        perTrack("voices_dn", "Notes -", key);
        perTrack("oct_up",    "Octave +", key);
        perTrack("oct_dn",    "Octave -", key);
        perTrack("rand",      "Rand",    key);
        addParam(mpc::boolParam("fav_add", "Fav Add", false));
        const auto slotName = [](int s) { return "F" + std::to_string(s + 1); };
        for (int s = 0; s < kFavSlots; ++s) addParam(mpc::boolParam(("fav" + std::to_string(s + 1) + "_recall").c_str(), (slotName(s) + " Recall").c_str(), false));
        for (int s = 0; s < kFavSlots; ++s) addParam(mpc::boolParam(("fav" + std::to_string(s + 1) + "_del").c_str(), (slotName(s) + " Remove").c_str(), false));
        for (int s = 0; s < kFavSlots; ++s)
            for (int t = 0; t < kTracks; ++t)
                addParam(mpc::intParam(("fav" + std::to_string(s + 1) + "_t" + std::to_string(t + 1)).c_str(), (slotName(s) + " " + kTrackNames[t]).c_str(), 0, kArtFrames, 0, ""));
        for (int s = 0; s < kFavSlots; ++s) addParam(mpc::intParam(("fav" + std::to_string(s + 1) + "_name").c_str(), (slotName(s) + " Name").c_str(), 0, 999, 0, ""));
        static const char* kSounds[kDrumPads] = {"Kick", "Snare", "Hat", "Open", "Perc 1", "Perc 2", "Perc 3", "Perc 4"};
        for (int n = 0; n < kDrumPads; ++n) addParam(mpc::intParam(("kit_note" + std::to_string(n + 1)).c_str(), (std::string("Kit ") + kSounds[n]).c_str(), 0, 127, kKitPresets[0][n], ""));
        for (int n = 0; n < kDrumPads; ++n) addParam(mpc::boolParam(("kit_cell" + std::to_string(n + 1)).c_str(), (std::string("Cell ") + kSounds[n]).c_str(), n == 0));
        addParam(mpc::boolParam("kit_up", "Kit +", false));
        addParam(mpc::boolParam("kit_down", "Kit -", false));
        addParam(mpc::boolParam("kit_chr", "Kit CHR", true));
        addParam(mpc::boolParam("kit_mpc", "Kit MPC", false));
        addParam(mpc::boolParam("kit_gm", "Kit GM", false));
        addParam(mpc::boolParam("key_in", "Key In", false));
        addParam(mpc::intParam("key_in_lamp", "Key In Lamp", 0, 2, 0, ""));
        for (int n = 0; n < kDrumPads; ++n) addParam(mpc::intParam(("kit_look" + std::to_string(n + 1)).c_str(), (std::string("Look ") + kSounds[n]).c_str(), 0, 3, n == 0 ? 1 : 0, ""));
        addParam(mpc::boolParam("on_bar", "On Bar", true));
        perTrack("strip", "Strip", [](const char* i, const char* n, int) { return mpc::intParam(i, n, 0, 48, 0, ""); });
        perTrack("flash", "Flash", [](const char* i, const char* n, int) { return mpc::intParam(i, n, 0, 16, 0, ""); });
        addParam(mpc::floatParam("harmony", "Harmony", 0.0f, 100.0f, 35.0f, "", 0));
        addParam(mpc::boolParam("undo", "Undo", false));
        addParam(mpc::intParam("undo_look", "Undo Look", 0, 2, 0, ""));
        addParam(mpc::intParam("fav_look", "Fav Look", 0, 2, 0, ""));
        addParam(mpc::boolParam("fav_edit", "Fav Edit", false));
        for (int s = 0; s < kFavSlots; ++s) addParam(mpc::intParam(("fav" + std::to_string(s + 1) + "_cross").c_str(), (slotName(s) + " Cross").c_str(), 0, 1, 0, ""));
        addParam(mpc::boolParam("midi_send", "MIDI Send", true));
        addParam(mpc::choiceParam("roll_rate", "Drums Roll", {"1/16T", "1/32", "1/32T", "1/64"}, 1));
        addParam(mpc::boolParam("roll", "Drums Roll On", false));
        addParam(mpc::boolParam("roll_tap", "Drums Roll Key", false));
        static const char* kSections[kNumSections] = {"Intro", "Verse", "Chorus", "Break", "Build", "Drop"};
        addParam(mpc::choiceParam("section", "Section", {kSections[0], kSections[1], kSections[2], kSections[3], kSections[4], kSections[5]}, kVerse));
        for (int n = 0; n < kFirstSections; ++n) addParam(mpc::intParam(("sec_look" + std::to_string(n + 1)).c_str(), (std::string("Look ") + kSections[n]).c_str(), 0, 2, n == kVerse ? 1 : 0, ""));
        for (int n = 0; n < kChordCells; ++n) addParam(mpc::intParam(("chord" + std::to_string(n + 1)).c_str(), ("Chord " + std::to_string(n + 1)).c_str(), 0, 16383, 0, ""));
        addParam(mpc::intParam("chord_look", "Chord Look", 0, kChordLooks - 1, 0, ""));
        addParam(mpc::boolParam("on_phrase", "On Phrase", false));
        addParam(mpc::boolParam("wait_key", "Wait Key", false));
        addParam(mpc::intParam("wait_look", "Wait Look", 0, 2, 1, ""));
        addParam(mpc::intParam("bar_text", "Bar Now", 0, 255, 3, ""));
        for (int t = 0; t < kTracks; ++t)
            for (int col = 0; col < kGridCols; ++col)
                for (int nib = 0; nib < (t == kDrums ? kDrumNibs : kPitchNibs); ++nib)
                {
                    char id[24], name[32];
                    std::snprintf(id, sizeof id, "t%d_g%02d%c", t + 1, col + 1, 'a' + nib);
                    std::snprintf(name, sizeof name, "%s Grid %d%c", kTrackNames[t], col + 1, 'a' + nib);
                    addParam(mpc::intParam(id, name, 0, 15, 0, ""));
                }
        addParam(mpc::choiceParam("bars", "Length", {"1 bar", "2 bars", "4 bars", "6 bars", "8 bars", "16 bars"}, 2));
        perTrack("on_look", "On Look", [](const char* i, const char* n, int) { return mpc::intParam(i, n, 0, 3, 3, ""); });
        addParam(mpc::boolParam("slot_store", "Slot Store", false));
        addParam(mpc::intParam("slot_store_look", "Slot Store Look", 0, 1, 0, ""));
        for (int n = 0; n < kLiveSlots; ++n) addParam(mpc::boolParam((std::string("slot_") + (char)('a' + n)).c_str(), (std::string("Slot ") + (char)('A' + n)).c_str(), false));
        for (int n = 0; n < kLiveSlots; ++n) addParam(mpc::intParam((std::string("slot_look_") + (char)('a' + n)).c_str(), (std::string("Slot Look ") + (char)('A' + n)).c_str(), 0, 3, 2, ""));
        addParam(mpc::intParam("bpm_look", "BPM Look", 0, kNumStyles * 3 - 1, 0, ""));
        addParam(mpc::intParam("bpm_fits", "BPM Fits", 0, 999, 0, ""));
        addParam(mpc::intParam("bpm_off", "BPM Off", 0, 999, 0, ""));
        addParam(mpc::boolParam("counter", "Counter On", false));
        addParam(mpc::choiceParam("counter_ch", "Counter Channel", channels, kTracks + 3));   // 8: the second voices follow the tracks in their order, Bass 6, Chords 7, Melody 8
        addParam(mpc::boolParam("counter_ch_up", "Counter Channel +", false));
        addParam(mpc::boolParam("counter_ch_down", "Counter Channel -", false));
        for (int col = 0; col < kGridCols; ++col)
            for (int nib = 0; nib < kPitchNibs; ++nib)
            {
                char id[24], name[32];
                std::snprintf(id, sizeof id, "cm_g%02d%c", col + 1, 'a' + nib);
                std::snprintf(name, sizeof name, "Counter Grid %d%c", col + 1, 'a' + nib);
                addParam(mpc::intParam(id, name, 0, 15, 0, ""));
            }
        for (int n = kFirstSections; n < kNumSections; ++n) addParam(mpc::intParam(("sec_look" + std::to_string(n + 1)).c_str(), (std::string("Look ") + kSections[n]).c_str(), 0, 2, 0, ""));
        addParam(mpc::boolParam("strum", "Strum On", false));
        addParam(mpc::choiceParam("strum_ch", "Strum Channel", channels, kTracks + 2));   // 7
        addParam(mpc::boolParam("strum_ch_up", "Strum Channel +", false));
        addParam(mpc::boolParam("strum_ch_down", "Strum Channel -", false));
        addParam(mpc::floatParam("strum_spread", "Strum Spread", 0.0f, 60.0f, kDefSpread, "", 0));
        addParam(mpc::floatParam("counter_density", "Counter Density", 0.0f, 100.0f, kDefCounterDensity, "", 0));
        addParam(mpc::boolParam("sub", "Sub On", false));
        addParam(mpc::choiceParam("sub_ch", "Sub Channel", channels, kTracks + 1));   // 6
        addParam(mpc::boolParam("sub_ch_up", "Sub Channel +", false));
        addParam(mpc::boolParam("sub_ch_down", "Sub Channel -", false));
        addParam(mpc::floatParam("sub_follow", "Sub Follow", 0.0f, 100.0f, kDefFollow, "", 0));
        for (int col = 0; col < kGridCols; ++col)
            for (int nib = 0; nib < kPitchNibs; ++nib)
            {
                char id[24], name[32];
                std::snprintf(id, sizeof id, "sub_g%02d%c", col + 1, 'a' + nib);
                std::snprintf(name, sizeof name, "Sub Grid %d%c", col + 1, 'a' + nib);
                addParam(mpc::intParam(id, name, 0, 15, 0, ""));
            }
        for (int col = 0; col < kGridCols; ++col)
            addParam(mpc::intParam(("strum_t" + std::to_string(col + 1)).c_str(), ("Strum Tick " + std::to_string(col + 1)).c_str(), 0, 2, 0, ""));
        for (const char* what : {"Info", "Date", "Time"})
            for (int s = 0; s < kFavSlots; ++s)
            {
                std::string id = "fav" + std::to_string(s + 1) + "_" + what;
                id[id.size() - 4] = (char)std::tolower((unsigned char)what[0]);
                addParam(mpc::intParam(id.c_str(), ("F" + std::to_string(s + 1) + " " + what).c_str(), 0, 999, 0, ""));
            }
        for (int s = 0; s < kFavSlots; ++s) addParam(mpc::intParam(("fav" + std::to_string(s + 1) + "_ring").c_str(), ("F" + std::to_string(s + 1) + " Ring").c_str(), 0, 2, 0, ""));
        for (int t = 0; t < kTracks; ++t)
        {
            steppers_[3 * t]     = {kChannel + t, kChanUp + t,   kChanDown + t,   0, 15};
            steppers_[3 * t + 1] = {kVoices + t,  kVoicesUp + t, kVoicesDown + t, t == kDrums ? kMinDrumPads : 1, t == kDrums ? kDrumPads : kMaxVoices};
            steppers_[3 * t + 2] = {kOctave + t,  kOctUp + t,    kOctDown + t,    -3, 3};
        }
        steppers_[3 * kTracks] = {kCounterCh, kCounterChUp, kCounterChDown, 0, 15};
        steppers_[3 * kTracks + 1] = {kStrumCh, kStrumChUp, kStrumChDown, 0, 15};
        steppers_[3 * kTracks + 2] = {kSubCh, kSubChUp, kSubChDown, 0, 15};

        // The one program: the defaults.
        auto program = []()
        {
            std::vector<float> v((size_t)kNumParams, 0.0f);
            v[kLevel] = 100.0f; v[kAmount] = 3.0f; v[kStyle] = (float)kHouse; v[kLengthOld] = 2.0f; v[kLength] = 2.0f; v[kSwing] = 50.0f;
            for (int t = 0; t < kTracks; ++t)
            {
                v[(size_t)(kTrackSend + t)] = 1.0f;
                v[(size_t)(kOnLook + t)] = 3.0f;
                v[(size_t)(kChannel + t)] = (float)(t + 1);
                v[(size_t)(kDensity + t)] = kDefDensity[t];
                v[(size_t)(kComplexity + t)] = 35.0f;
                v[(size_t)(kGate + t)] = kDefGate[t];
                v[(size_t)(kLong + t)] = kDefLong[t];
                v[(size_t)(kVoices + t)] = (float)kDefVoices[t];
                v[(size_t)(kOctave + t)] = (float)kDefOctave[t];
            }
            for (int n = 0; n < kDrumPads; ++n) v[(size_t)(kKitNote + n)] = (float)kKitPresets[0][n];
            v[kKitCell] = 1.0f;
            v[kKitPreset] = 1.0f;
            v[kOnBar] = 1.0f;
            v[kHarmony] = 35.0f;
            v[kStatus] = 1.0f;
            v[kSend] = 1.0f;
            v[kCounterCh] = (float)(kTracks + 3);
            v[kStrumCh] = (float)(kTracks + 2);
            v[kStrumSpread] = kDefSpread;
            v[kCounterDensity] = kDefCounterDensity;
            v[kSubCh] = (float)(kTracks + 1);
            v[kSubFollow] = kDefFollow;
            v[kSection] = (float)kVerse;
            v[kSecLook + kVerse] = 1.0f;
            v[kWaitLook] = 1.0f;
            v[kBarText] = 3.0f;
            for (int n = 0; n < kLiveSlots; ++n) v[(size_t)(kSlotLook + n)] = 2.0f;
            return v;
        };
        addProgram("Init", program());

        // A different idea for every new instance; a loaded project overwrites it.
        const uint64_t now = (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count();
        rngState_ = mix((uint32_t)now ^ (uint32_t)(now >> 32) ^ (uint32_t)(uintptr_t)this) | 1u;
        for (int t = 0; t < kTracks; ++t) { resetIdea(state_.ideas[t], nextRandom()); state_.art[t] = (uint8_t)(ideaHash(state_.ideas[t]) % kArtFrames); }
        state_.harmonySeed = nextRandom();
        shadow_ = state_;
        publishDisplays();
        publishFavs();
        for (auto& c : chordShown_) c.store(0);
        for (auto& track : gridShown_) for (auto& g : track) g.store(0);
        for (auto& g : counterShown_) g.store(0);
        for (auto& g : subShown_) g.store(0);
        for (auto& g : strumShown_) g.store(0);
        for (auto& l : lengthShown_) l.store(4 * kStepsPerBar);

        alsa_.open("Kwatuor");   // not in process(): this allocates and talks to the kernel
    }

    ~Kwatuor() override
    {
        stop_.store(true);
        if (worker_.joinable()) worker_.join();
        releaseAll();    // the audio thread has stopped by now: do not leave notes hanging on other tracks
        alsa_.flush();
    }

    void prepare(double sampleRate, int maxBlockSize) override
    {
        (void)maxBlockSize;
        sampleRate_ = sampleRate > 1000.0 ? sampleRate : 44100.0;
        echoWindow_ = (int64_t)(0.3 * sampleRate_);
        reset();
        // The worker talks to the host, and the framework only knows the host once the constructor has returned: it
        // starts here, the first time the host prepares the plugin (found with the thread sanitizer).
        if (!worker_.joinable()) worker_ = std::thread([this] { publishLoop(); });
    }

    // Every write to a parameter passes here, whoever makes it (the host, a loaded project, this plugin). The
    // framework's range check lets a value that is not a number through, and such a value would then pass every
    // later range check too: put the parameter back to its default instead.
    void parameterChanged(int index, float plainValue) override
    {
        // The stored value is tested, not plainValue: for a switch or a list the plain value is already rounded to
        // some whole number and looks fine. Nothing else happens here.
        (void)plainValue;
        if (!std::isfinite(getNormalised(index))) set(index, param(index).def);
    }

    // Runs on resume and after a state load, possibly off the audio thread: only raise a flag.
    void reset() override { resync_.store(true, std::memory_order_relaxed); }

    void process(mpc::ProcessContext& ctx) override
    {
        const int n = ctx.numFrames;
        for (int ch = 0; ch < ctx.numOutputs; ++ch) std::memset(ctx.outputs[ch], 0, sizeof(float) * (size_t)n);

        syncShadow();

        // After a load the buttons may hold any value: adopt it without rolling, and switch them off.
        if (resync_.exchange(false, std::memory_order_relaxed))
        {
            for (int b = 0; b <= kTracks; ++b) lastButton_[b] = getBool(buttonParam(b));
            clearButtons_.fetch_or(kAllTracks | kAllButton, std::memory_order_relaxed);
            releaseAll();
            lastStep_ = kNoStep;
            pendingMask_ = pendingNew_ = 0;
            pendingHarmony_ = false;
            pendingRecall_ = -1;
            requests_.store(0, std::memory_order_relaxed);
            stepResync_.store(true, std::memory_order_relaxed);
        }
        // The buttons are toggles on screen, so every flip by the user is a press. A flip to off that we
        // made ourselves (switching the light off once the idea landed) is not.
        for (int b = 0; b <= kTracks; ++b)
        {
            const bool on = getBool(buttonParam(b));
            if (on == lastButton_[b]) continue;
            lastButton_[b] = on;
            const bool ours = (selfCleared_.fetch_and(~(1u << b), std::memory_order_relaxed) & (1u << b)) != 0;
            if (on || !ours) request(b);
        }

        const mpc::Transport& t = ctx.transport;
        const bool running = t.valid && t.playing && t.ppqValid;
        if (t.valid) timeSig_.store(mpc::clamp(t.timeSigNumerator, 1, 99) * 100 + mpc::clamp(t.timeSigDenominator, 1, 99), std::memory_order_relaxed);
        if (t.valid && t.ppqValid) posStep_.store((int)std::floor(t.ppqPos * 4.0 + 1e-6), std::memory_order_relaxed);
        // The bars of the host's loop, which Length has to go into (lengthFits).
        // Stopped, the last answer stands unless the host still names a loop.
        if (t.valid)
        {
            const double loop = t.cycleEndPpq - t.cycleStartPpq;
            // To the nearest bar: at a tempo whose beats are not a whole number of samples the host's loop comes out a hair short.
            if (t.cycling && loop >= 3.9) loopBars_.store(mpc::clamp((int)std::lround(loop / 4.0), 1, 9999), std::memory_order_relaxed);
            else if (running) loopBars_.store(0, std::memory_order_relaxed);
        }

        // A setting moved and it was not us (our own changes are absorbed where they are made): the state is no longer
        // the Fav it was, and there is nothing to redo any more.
        followStyle();
        if (snapMoved()) { redo_ = false; saved_ = false; liveSlot_ = -1; }
        handleRequests();
        if (getBool(kKeyIn))
            for (int i = 0; i < ctx.numMidiEvents; ++i)
            {
                if (!ctx.midi[i].isNoteOn()) continue;
                bool echo = false;   // one of ours, come back
                for (const Sent& sent : sent_) echo = echo || (sent.note == ctx.midi[i].note() && sent.channel == ctx.midi[i].channel() && sampleClock_ - sent.at < echoWindow_);
                if (echo) continue;
                set(kKey, (float)(ctx.midi[i].note() % 12));   // the note's name; its octave does not matter
                keyHit_.store(true, std::memory_order_relaxed);
            }
        sampleClock_ += n;
        const bool atOnce = !running || waitMode() == 0;   // changes other than the re-rolls need not wait
        if (pendingRecall_ >= 0 && atOnce) recall();
        else if (pendingMask_ && !running) commit();
        staleMask_ = refreshPatterns(atOnce || !current_[0].valid);
        if (atOnce || !onKnown_) takeOn();

        // Note-offs that fall inside this block, and tracks that were switched off.
        for (int tr = 0; tr < kVoiceSets; ++tr)
        {
            const bool off = !getBool(kSend) || (tr == kCounter ? !onLive_[kMelody] || !getBool(kCounterOn) : tr == kSubVoice ? !onLive_[kBass] || !getBool(kSubOn) : !onLive_[tr] && !(tr == kDrums && auditioned_));
            for (Held& h : held_[tr])
            {
                if (h.note < 0) continue;
                if (off || h.left <= n) noteOff(h);
                else h.left -= n;
            }
        }

        // The strum: the same for its notes, and the notes of a stroke whose turn comes in this block.
        {
            const bool off = !getBool(kSend) || !onLive_[kChords] || !getBool(kStrumOn);
            for (Held& h : strumHeld_)
            {
                if (h.note < 0) continue;
                if (off || h.left <= n) noteOff(h);
                else h.left -= n;
            }
            for (Later& l : strumLater_)
            {
                if (l.note < 0) continue;
                if (off) l.note = -1;
                else if (l.wait < n) { strumStrike(l.channel, l.note, l.velocity, l.left); l.note = -1; }
                else l.wait -= n;
            }
        }

        if (auditioned_ && std::all_of(std::begin(held_[kDrums]), std::end(held_[kDrums]), [](const Held& h) { return h.note < 0; })) auditioned_ = false;
        if (!running)
        {
            if (wasRunning_) releaseAll();
            wasRunning_ = false;
            alsa_.flush();
            publishClock(t);
            return;
        }
        const bool started = !wasRunning_;
        if (started) { lastStep_ = kNoStep; havePrevEnd_ = false; playedPrev_ = false; }
        wasRunning_ = true;

        const double bpm = mpc::clamp(t.tempoValid ? t.bpm : 120.0, 20.0, 999.0);
        const double ppqPerSample = bpm / (60.0 * sampleRate_);
        const double start = t.ppqPos;
        const double end = start + n * ppqPerSample;
        const double stepSamples = 0.25 / ppqPerSample;
        // Swing delays every second 1/16: 50 % = straight, 75 % = dotted. The knob adds to the style's own swing.
        const double swing = mpc::clamp((double)get(kSwing) + kStyles[mpc::clamp(getInt(kStyle), 0, kNumStyles - 1)].swing, 50.0, 75.0);
        const double swingPpq = (swing - 50.0) / 100.0 * 2.0 * 0.25;

        // The song position jumped (loop, locate): forget which step was last played.
        // Only a real jump counts: the MPC's position does not continue exactly where the tempo says the last block
        // ended, and a tight test here reset the sequencer on almost every block (the clock stuck on step 1).
        // Small overlaps are harmless, a step is never played twice (k <= lastStep_).
        const bool back = havePrevEnd_ && start < prevEnd_ - 0.125;
        const bool jumped = back || (havePrevEnd_ && start > prevEnd_ + 0.25);
        // A step already sent in the block the jump happened in is the one the position has just landed on.
        const bool landedOnPlayed = back && playedPrev_;
        const double oneBlock = n * ppqPerSample + 0.01;
        // The loop usually wraps in the middle of a block. The step on the loop point belongs after the wrap: sent
        // before it, the MPC records it in front of the loop end and the note at 1.1.1 is lost when overdubbing.
        // The MPC reports its loop points; a host that does not has the end learned from the first wrap.
        const double hostEnd = (t.cycling && t.cycleEndPpq > t.cycleStartPpq + 0.25) ? t.cycleEndPpq : kNever;
        const bool wrapped = back && hostEnd < kNever && std::fabs(prevEnd_ - hostEnd) <= 2.0 * oneBlock;
        if (back && !countIn_ && hostEnd == kNever)
        {
            // Where the loop ends: the 1/16 boundary inside the block the position jumped back from.
            const double boundary = std::floor(prevEnd_ * 4.0 + 1e-6) * 0.25;
            learnedEnd_ = boundary >= prevStart_ - 1e-6 ? boundary : kNever;
        }
        const double loopEnd = hostEnd < kNever ? hostEnd : learnedEnd_;

        // Count-in. Seen on the MPC XL (transport logs): during a count-in, in Play or Record,
        // the host says "playing" and the position is a free-running clock that kept going while stopped: it starts
        // anywhere and wraps at the loop end. When the count-in ends the position jumps (back, forward, or by next
        // to nothing) to where play really starts. Every real start is exactly on a 1/16 line, whether from the top,
        // from a located bar or continuing after a stop; the free clock practically never is.
        // So: a start off the 1/16 grid is a count-in, and it ends when the position lands on the grid with a break
        // in it. The free clock wrapping at the loop end is not that. Two bars is the longest count-in.
        const double barPpq = 4.0 * mpc::clamp(t.timeSigNumerator, 1, 32) / (double)mpc::clamp(t.timeSigDenominator, 1, 32);
        const auto onGrid = [](double ppq) { return std::fabs(ppq * 4.0 - std::round(ppq * 4.0)) < 0.002; };
        if (started) { countIn_ = !onGrid(start); countInSamples_ = 0.0; }
        else if (countIn_)
        {
            const bool broke = havePrevEnd_ && std::fabs(start - prevEnd_) > 0.003;
            const bool timedOut = (countInSamples_ += n) > (2.0 * barPpq + 0.5) / ppqPerSample;
            if ((broke && onGrid(start) && !wrapped) || timedOut) { countIn_ = false; lastStep_ = kNoStep; releaseAll(); }
        }
        if (jumped) { lastStep_ = kNoStep; releaseAll(); }
        bool played = false;
        prevStart_ = start; prevEnd_ = end; havePrevEnd_ = true;

        for (int64_t k = (int64_t)std::floor(start * 4.0) - 1; ; ++k)
        {
            const double when = (double)k * 0.25 + ((k & 1) ? swingPpq : 0.0);
            if (when >= end) break;
            if (k <= lastStep_) continue;
            // A step just before this block: with a known last step it fell in a gap between two blocks and is
            // played now, a few samples late, instead of being lost. After a start or a jump it is played only if
            // the position landed within a block of it (a loop wrapping mid-block lands just past its first step).
            if (lastStep_ == kNoStep && when < start - 1e-9 && start - when > oneBlock) continue;
            if (landedOnPlayed && lastStep_ == kNoStep && std::fabs(when - start) <= oneBlock) { lastStep_ = k; continue; }   // it went out just before the wrap
            if (when >= loopEnd - 1e-9 && start < loopEnd - 1e-9) break;   // on the loop point: after the wrap
            if (k < 0) continue;   // the position is before the song start
            lastStep_ = k;
            if (countIn_) continue;
            const int offset = mpc::clamp((int)((when - start) / ppqPerSample), 0, n - 1);
            playStep(k, offset, n, stepSamples);
            played = true;
        }
        playedPrev_ = played;

        alsa_.flush();
        publishClock(t);
    }

    bool formatValue(int index, float plainValue, std::string& out) override
    {
        if (index == kStatus)
        {
            switch (alsa_.status())
            {
                case kPortOpen:   out = "Open"; break;
                case kOpenFailed: out = "Seq fail"; break;
                case kPortFailed: out = "Port fail"; break;
                default:          out = "No ALSA"; break;
            }
            return true;
        }
        // A Fav's row on the FAV page, four texts; UI thread. Style, key and scale; length and swing; the day and
        // the time it was kept, which give way to the cross while Edit is lit.
        const int favLine = index >= kFavName && index < kFavName + kFavSlots ? 0 : (index >= kFavInfo && index < kFavTime + kFavSlots ? 1 + (index - kFavInfo) / kFavSlots : -1);
        if (favLine >= 0)
        {
            static const char* kKeys[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
            static const char* kMonths[12] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
            const int slot = favLine ? (index - kFavInfo) % kFavSlots : index - kFavName;
            const auto value = [](const Snapshot& sn, int param) { for (int i = 0; i < kSnapShared; ++i) if (snapParam(i) == param) return sn.values[i]; return 0.0f; };
            char line[48] = " ";
            {
                std::lock_guard<std::mutex> lock(shadowMutex_);
                if (slot < shadowFavs_.favCount)
                {
                    const Snapshot& sn = shadowFavs_.fav[slot];
                    if (favLine == 0)
                        std::snprintf(line, sizeof line, "%s  %s %s", kStyles[mpc::clamp((int)std::lround(value(sn, kStyle)), 0, kNumStyles - 1)].name,
                                      kKeys[mpc::clamp((int)std::lround(value(sn, kKey)), 0, 11)], kScales[mpc::clamp((int)std::lround(value(sn, kScale)), 0, 19)].name);
                    else if (favLine == 1)
                    {
                        const int bars = mpc::clamp((int)std::lround(value(sn, kLength)), 1, 16);
                        std::snprintf(line, sizeof line, "%d %s  SWING %d", bars, bars == 1 ? "BAR" : "BARS", mpc::clamp((int)std::lround(value(sn, kSwing)), 50, 75));
                    }
                    else if (sn.name[0] == '@' && !getBool(kFavEdit))
                    {
                        const std::time_t when = (std::time_t)std::strtoll(sn.name + 1, nullptr, 10);
                        std::tm tm{};
                        if (when > 0 && localtime_r(&when, &tm))
                        {
                            if (favLine == 2) std::snprintf(line, sizeof line, "%d %s %d", tm.tm_mday, kMonths[tm.tm_mon % 12], 1900 + tm.tm_year);
                            else std::snprintf(line, sizeof line, "%02d:%02d", tm.tm_hour, tm.tm_min);
                        }
                    }
                }
            }
            for (char* c = line; *c; ++c) *c = (char)std::toupper((unsigned char)*c);
            out = line;
            return true;
        }
        if (index >= kChord && index < kChord + kChordCells)   // a bar's chord, or its two
        {
            const int code = (int)std::lround(plainValue);
            out = chordName(code % 128);
            if (code / 128) out += " " + chordName(code / 128);
            if (out.empty()) out = " ";
            return true;
        }
        if (index == kBpmFits || index == kBpmOff)
        {
            const int bpm = (int)std::lround(plainValue);
            out = bpm > 0 ? std::to_string(bpm) : std::string(" ");
            return true;
        }
        if (index == kBarText)
        {
            const int code = mpc::clamp((int)std::lround(plainValue), 0, 255);
            out = std::to_string(code / 16 + 1) + "/" + std::to_string(code % 16 + 1);
            return true;
        }
        if (index == kPos)   // bar:beat:step, assuming 4/4; bars before the song start (a count-in) are negative
        {
            if (alsa_.failed() || sendTrouble_.load(std::memory_order_relaxed)) { out = "ERR"; return true; }
            if (!getBool(kSend)) { out = "OFF"; return true; }
            const int sig = timeSig_.load(std::memory_order_relaxed);
            if (sig != 404) { out = std::to_string(sig / 100) + "/" + std::to_string(sig % 100) + " !"; return true; }   // not 4/4: say so
            const int step = (int)std::lround(plainValue);
            const int bar = (int)std::floor((double)step / kStepsPerBar);
            const int in = step - bar * kStepsPerBar;
            out = std::to_string(bar >= 0 ? bar + 1 : bar) + ":" + std::to_string(in / 4 + 1) + ":" + std::to_string(in % 4 + 1);
            return true;
        }
        if (index == kLevel || index == kSwing || index == kHarmony || (index >= kDensity && index < kLong + kTracks))   // a percentage
        {
            out = std::to_string((int)std::lround(plainValue)) + "%";
            return true;
        }
        return false;
    }

    // "TSR8": the current idea (the shared harmony seed, and per track eight seeds, the anchor, a step map and a tile number),
    // then the Favs: how many values a snapshot has, how many Favs, and per Fav its idea, its values and the time it was kept.
    // After the Favs, the slots of MAIN: 'S', how many there are, which of them hold a state (one bit each), and those
    // states as a Fav's. A project saved before the slots existed ends with the Favs; an earlier version skips them.
    // "TSR7" is the same with a step map of eight bars: it is read, and the map repeats for the bars after them.
    // "TSR6" is that with the length as it was then (1, 2, 4, 8 bars): it is read and brought over.
    // Anything else, earlier formats included, is ignored.
    void saveExtraState(std::vector<uint8_t>& out) override
    {
        // Too big for the stack of a host thread we know nothing about.
        std::unique_ptr<Favs> h(new Favs);
        std::unique_ptr<LiveSlots> live(new LiveSlots);
        IdeaState s;
        { std::lock_guard<std::mutex> lock(shadowMutex_); s = shadow_; *h = shadowFavs_; *live = shadowSlots_; }
        out.assign({'T', 'S', 'R', '8'});
        auto put = [&out](uint32_t v) { for (int i = 0; i < 4; ++i) out.push_back((uint8_t)(v >> (8 * i))); };
        auto putIdea = [&](const IdeaState& st)
        {
            put(st.harmonySeed);
            for (int t = 0; t < kTracks; ++t)
            {
                for (int q = 0; q < kSlots; ++q) put(st.ideas[t].seeds[q]);
                put(st.ideas[t].anchor);
                out.insert(out.end(), st.ideas[t].owner, st.ideas[t].owner + kMaxSteps);
                out.push_back(st.art[t]);
            }
        };
        auto putSnap = [&](const Snapshot& sn)
        {
            putIdea(sn.idea);
            for (float v : sn.values) { uint32_t bits; std::memcpy(&bits, &v, 4); put(bits); }
            out.insert(out.end(), sn.name, sn.name + kNameSize);
        };
        putIdea(s);
        out.push_back((uint8_t)kSnapValues); out.push_back((uint8_t)h->favCount);
        for (int i = 0; i < h->favCount; ++i) putSnap(h->fav[i]);
        out.push_back((uint8_t)'S'); out.push_back((uint8_t)kLiveSlots); out.push_back(live->filled);
        for (int n = 0; n < kLiveSlots; ++n) if (live->filled & (1u << n)) putSnap(live->slot[n]);
    }
    void loadExtraState(const uint8_t* data, size_t size) override
    {
        const bool older = size >= 4 && std::memcmp(data, "TSR6", 4) == 0, eight = older || (size >= 4 && std::memcmp(data, "TSR7", 4) == 0);
        const int mapSteps = eight ? kEarlySteps : kMaxSteps;
        const size_t ideaSize = 4 + kTracks * (4 * kSlots + 4 + mapSteps + 1), snapSize = ideaSize + 4 * kSnapValues + kNameSize;
        if (size < 4 + ideaSize || (!eight && std::memcmp(data, "TSR8", 4) != 0)) return;
        const auto fromOld = [](float choice) { return (float)lengthWithin(1 << mpc::clamp((int)std::lround(choice), 0, 3)); };
        if (older) set(kLength, fromOld(get(kLengthOld)));
        auto get32 = [](const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); };
        auto getIdea = [&](const uint8_t* p, IdeaState& st)
        {
            st.harmonySeed = get32(p);
            p += 4;
            for (int t = 0; t < kTracks; ++t)
            {
                for (int q = 0; q < kSlots; ++q, p += 4) st.ideas[t].seeds[q] = get32(p);
                st.ideas[t].anchor = get32(p);
                p += 4;
                for (int i = 0; i < mapSteps; ++i) st.ideas[t].owner[i] = (uint8_t)(*p++ % kSlots);
                for (int i = mapSteps; i < kMaxSteps; ++i) st.ideas[t].owner[i] = st.ideas[t].owner[i - mapSteps];
                st.art[t] = (uint8_t)(*p++ % kArtFrames);
            }
            return p;
        };
        IdeaState s;
        const uint8_t* p = getIdea(data + 4, s);
        std::unique_ptr<Favs> h(new Favs);
        std::unique_ptr<LiveSlots> live(new LiveSlots);
        if (size >= 4 + ideaSize + 2 && p[0] == kSnapValues && p[1] <= kFavSlots
            && size >= 4 + ideaSize + 2 + (size_t)p[1] * snapSize)
        {
            h->favCount = p[1];
            p += 2;
            auto getSnap = [&](Snapshot& sn)
            {
                p = getIdea(p, sn.idea);
                // A project file is outside input. A value that is not a number would pass every range check on its
                // way to the engine, so it is dropped here; set() clamps the rest to the parameter's range on recall.
                for (float& v : sn.values) { const uint32_t bits = get32(p); std::memcpy(&v, &bits, 4); if (!std::isfinite(v)) v = 0.0f; p += 4; }
                for (int c = 0; c < kNameSize - 1 && p[c] >= 32 && p[c] < 127; ++c) sn.name[c] = (char)p[c];   // printable ASCII, cut at anything else
                p += kNameSize;
            };
            for (int i = 0; i < h->favCount; ++i) getSnap(h->fav[i]);
            if (older)
                for (int v = 0; v < kSnapShared; ++v)
                    if (snapParam(v) == kLength) for (int i = 0; i < h->favCount; ++i) h->fav[i].values[v] = fromOld(h->fav[i].values[v]);
            const size_t left = (size_t)(data + size - p);
            if (left >= 3 && p[0] == 'S' && p[1] <= 8)   // a project may hold more slots than there are now: the first ones are kept
            {
                const int held = p[1];
                const uint8_t filled = (uint8_t)(p[2] & ((1u << held) - 1u));
                size_t count = 0;
                for (int n = 0; n < held; ++n) count += (filled >> n) & 1u;
                if (left >= 3 + count * snapSize)
                {
                    p += 3;
                    live->filled = (uint8_t)(filled & ((1u << kLiveSlots) - 1u));
                    Snapshot spare;
                    for (int n = 0; n < held; ++n) if (filled & (1u << n)) getSnap(n < kLiveSlots ? live->slot[n] : spare);
                }
            }
        }
        std::lock_guard<std::mutex> lock(shadowMutex_);
        shadow_ = s;
        shadowFavs_ = *h;
        shadowSlots_ = *live;
        loaded_.store(true, std::memory_order_relaxed);
    }

private:
    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name         = "Kwatuor";
        info.vendor       = "Kelta";   // must match plugin.json "manufacturer"
        info.uniqueId     = MPC_FOURCC(kUid[0], kUid[1], kUid[2], kUid[3]);   // must match plugin.json "uid"
        info.version      = 1100;   // 1.1.0
        info.isInstrument = true;
        info.numInputs    = 0;
        info.numOutputs   = 2;
        info.tailSamples  = 1;      // silent
        return info;
    }

    static constexpr char kUid[5] = "KBK6";

    static int buttonParam(int b) { return b < kTracks ? kGen + b : kGenAll; }

    // When a change is taken: 0 now, 1 on the bar line, 2 at the start of the pattern. The key on MAIN steps through
    // them; On Bar is lit in both waiting modes, so a project saved before On Phrase existed means what it meant.
    int waitMode() const { return getBool(kOnPhrase) ? 2 : (getBool(kOnBar) ? 1 : 0); }

    uint32_t nextRandom()   // audio thread (and the constructor)
    {
        rngState_ ^= rngState_ << 13; rngState_ ^= rngState_ >> 17; rngState_ ^= rngState_ << 5;
        return rngState_;
    }

    // ---- ideas -------------------------------------------------------------------------------
    // The audio thread owns state_. shadow_ is the copy that save and load use; the audio thread
    // only ever try-locks it.
    void syncShadow()
    {
        if (!loaded_.load(std::memory_order_relaxed) && !shadowDirty_) return;
        std::unique_lock<std::mutex> lock(shadowMutex_, std::try_to_lock);
        if (!lock.owns_lock()) return;   // next block
        if (loaded_.exchange(false, std::memory_order_relaxed))
        {
            state_ = shadow_;
            favs_ = shadowFavs_;
            slots_ = shadowSlots_;
            liveSlot_ = -1;
            ++version_;
            pendingMask_ = pendingNew_ = 0;
            pendingHarmony_ = false;
            pendingRecall_ = -1;
            haveUndo_ = redo_ = saved_ = haveLast_ = false;   // another project: nothing of the old one to go back to
            lastStyle_ = -1;                                  // and its Style comes with its own knob values
            publishDisplays();
            publishFavs();
        }
        else { shadow_ = state_; shadowFavs_ = favs_; shadowSlots_ = slots_; }
        shadowGen_.fetch_add(1, std::memory_order_relaxed);   // the names on screen are read from the shadow
        shadowDirty_ = false;
    }

    // Button b (0..3 = a track, 4 = all) was pressed.
    void request(int b)
    {
        // 1 and 2 vary the idea, 3 and 4 replace it; 4 also renews what the tracks share.
        static const float kVary[2] = {0.25f, 0.5f};
        const int amount = mpc::clamp(getInt(kAmount), 0, 3) + 1;
        const uint32_t mask = b < kTracks ? (1u << b) : kAllTracks;
        for (int t = 0; t < kTracks; ++t)
        {
            if (!(mask & (1u << t))) continue;
            if (!(pendingMask_ & (1u << t))) pendingIdeas_[t] = state_.ideas[t];   // a second press builds on the first
            if (amount >= 3) { resetIdea(pendingIdeas_[t], nextRandom()); pendingNew_ |= 1u << t; }
            else varyIdea(pendingIdeas_[t], nextRandom(), kVary[amount - 1]);
        }
        pendingMask_ |= mask;
        if (b == kTracks)   // only the centre button touches what the tracks share
        {
            pendingHarmony_ = pendingHarmony_ || amount == 4;
        }
        litButtons_ |= 1u << b;
    }

    // ---- Fav ---------------------------------------------------------------------------------------------------
    Snapshot snapshotNow() const
    {
        Snapshot s;
        s.idea = state_;
        for (int i = 0; i < kSnapValues; ++i) s.values[i] = get(snapParam(i));
        return s;
    }
    void favsChanged() { shadowDirty_ = true; publishFavs(); }

    // ---- Style -------------------------------------------------------------------------------------------------
    // A style changed by hand brings its own Gate and Long Notes: those two are absolute, so unlike Density and
    // Motion they do not adapt to the style by themselves. A recall or a load sets Style too and must not do this.
    void followStyle()
    {
        const int style = mpc::clamp(getInt(kStyle), 0, kNumStyles - 1);
        if (style == lastStyle_) return;
        const bool had = lastStyle_ >= 0;
        lastStyle_ = style;
        if (!had) return;
        for (int t = kDrums + 1; t < kTracks; ++t)
        {
            set(kGate + t, kStyleShape[style].gate[t - 1]);
            set(kLong + t, kStyleShape[style].longNotes[t - 1]);
        }
        notifySnap_.store(true, std::memory_order_relaxed);
    }

    // ---- Undo ---------------------------------------------------------------------------------------------------
    void markUndo() { undo_ = snapshotNow(); haveUndo_ = true; redo_ = false; }
    // Takes the settings as they are now for the baseline that snapMoved() compares with.
    void absorb() { for (int i = 0; i < kSnapValues; ++i) lastSnap_[i] = get(snapParam(i)); haveLast_ = true; }
    bool snapMoved()
    {
        bool moved = false;
        for (int i = 0; i < kSnapValues; ++i) moved = moved || lastSnap_[i] != get(snapParam(i));
        const bool had = haveLast_;
        if (moved || !had) absorb();
        return moved && had;
    }
    void publishFavs()   // audio thread (and the constructor): what the FAV page shows
    {
        for (int s = 0; s < kFavSlots; ++s)
        {
            const bool filled = s < favs_.favCount;
            const Snapshot& sn = favs_.fav[s];
            for (int t = 0; t < kTracks; ++t) favShown_[s][t].store(filled ? (uint8_t)(1 + sn.idea.art[t]) : (uint8_t)0, std::memory_order_relaxed);
        }
    }

    // New random Play settings for a track, inside a window that never empties it or turns it to mush.
    void randomise(int t)
    {
        const auto pick = [this](int lo, int hi) { return (float)(lo + (int)(nextRandom() % (uint32_t)(hi - lo + 1))); };
        set(kDensity + t, pick(25, 85));
        set(kComplexity + t, pick(10, 90));
        if (t != kDrums) { set(kGate + t, pick(20, 100)); set(kLong + t, pick(0, 50)); }
    }

    // What the keys asked for since the last block.
    void handleRequests()
    {
        const uint64_t req = requests_.exchange(0, std::memory_order_relaxed);
        if (!req) return;
        if (req & (kReqRand * kAllTracks))
        {
            markUndo();
            for (int t = 0; t < kTracks; ++t) if (req & (kReqRand << t)) randomise(t);
            notifySnap_.store(true, std::memory_order_relaxed);
            saved_ = false;
            liveSlot_ = -1;
            absorb();
        }
        if ((req & kReqFav) && favs_.favCount < kFavSlots)   // full: the star is greyed and keeps nothing
        {
            Snapshot sn = snapshotNow();
            std::snprintf(sn.name, kNameSize, "@%lld", (long long)std::time(nullptr));   // when it was kept
            pushFront(favs_.fav, favs_.favCount, kFavSlots, sn);
            saved_ = true;
            favNow_ = 0;
            favsChanged();
        }
        const bool edit = getBool(kFavEdit);
        for (int i = kFavSlots - 1; i >= 0; --i)
            if ((req & (kReqDel << i)) && i < favs_.favCount && edit)   // the crosses only show, and only work, with Edit lit
            {
                removeAt(favs_.fav, favs_.favCount, i);
                saved_ = false;        // it may have been the one the star stood for
                pendingRecall_ = -1;   // the slots moved under it
                favsChanged();
            }
        if (req & kReqCancel) pendingRecall_ = -1;
        for (int s = 0; s < kFavSlots; ++s)
            if ((req & (kReqRecall << s)) && s < favs_.favCount && !edit) pendingRecall_ = s;
        if ((req & kReqUndo) && haveUndo_) pendingRecall_ = kUndoSlot;
        // The slots of MAIN. Store fills one with the state as it is, over what it held; a filled one is recalled like
        // a Fav, and pressed again while it waits it is let go.
        for (int n = 0; n < kLiveSlots; ++n)
        {
            if (req & (kReqSlotStore << n))
            {
                slots_.slot[n] = snapshotNow();
                slots_.filled |= (uint8_t)(1u << n);
                liveSlot_ = n;
                if (pendingRecall_ == kLiveBase + n) pendingRecall_ = -1;
                shadowDirty_ = true;
            }
            else if ((req & (kReqSlotRecall << n)) && (slots_.filled & (1u << n)))
                pendingRecall_ = pendingRecall_ == kLiveBase + n ? -1 : kLiveBase + n;
        }
        recallShown_.store(pendingRecall_, std::memory_order_relaxed);

        // Kit.
        for (int p = 0; p < 3; ++p)
            if (req & (kReqPreset << p))
            {
                for (int n = 0; n < kDrumPads; ++n) set(kKitNote + n, (float)kKitPresets[p][n]);
                notifyKit_.store(true, std::memory_order_relaxed);
            }
        const int cell = mpc::clamp(kitSel_.load(std::memory_order_relaxed), 0, kDrumPads - 1);
        if (req & (kReqKitUp | kReqKitDown))
        {
            set(kKitNote + cell, (float)mpc::clamp(getInt(kKitNote + cell) + ((req & kReqKitUp) ? 1 : 0) - ((req & kReqKitDown) ? 1 : 0), 0, 127));
            notifyKit_.store(true, std::memory_order_relaxed);
            audition(cell);
        }
        for (int n = 0; n < kDrumPads; ++n) if (req & (kReqPlay << n)) audition(n);
    }

    // Plays a drum sound once so that it can be found by ear.
    void audition(int sound)
    {
        if (!getBool(kSend)) return;
        const int note = mpc::clamp(getInt(kKitNote + sound), 0, 127), channel = mpc::clamp(getInt(kChannel + kDrums), 0, 15);
        Held* slot = nullptr;
        for (Held& h : held_[kDrums]) if (h.note == note) { noteOff(h); slot = &h; break; }
        if (!slot) for (Held& h : held_[kDrums]) if (h.note < 0) { slot = &h; break; }
        if (!slot) { slot = &held_[kDrums][0]; noteOff(*slot); }
        alsa_.note(true, channel, note, 100);
        remember(channel, note);
        slot->note = note; slot->channel = channel; slot->left = (int)(0.15 * sampleRate_);
        auditioned_ = true;
    }

    void land() { if (pendingRecall_ >= 0) recall(); else if (pendingMask_) commit(); }

    // The On switches as they are now become what plays. Stopped or with the wait key on Now that is every block;
    // with On bar on the bar line, with On phrase every four bars of the pattern (a shorter pattern: at its start).
    void takeOn()
    {
        uint32_t mask = 0;
        for (int tr = 0; tr < kTracks; ++tr) { onLive_[tr] = getBool(kTrackSend + tr); if (onLive_[tr]) mask |= 1u << tr; }
        onKnown_ = true;
        onShown_.store(mask, std::memory_order_relaxed);
    }

    // Brings a Fav (or the undo copy) back. What it replaces becomes the undo copy.
    void recall()
    {
        const int s = pendingRecall_;
        pendingRecall_ = -1;
        recallShown_.store(-1, std::memory_order_relaxed);
        const int live = s >= kLiveBase ? s - kLiveBase : -1;
        if (live >= 0 ? !(live < kLiveSlots && (slots_.filled & (1u << live))) : (s == kUndoSlot ? !haveUndo_ : s >= favs_.favCount)) return;
        const Snapshot before = snapshotNow();
        const Snapshot target = live >= 0 ? slots_.slot[live] : (s == kUndoSlot ? undo_ : favs_.fav[s]);   // a copy: the undo copy is replaced below
        state_ = target.idea;
        for (int i = 0; i < kSnapValues; ++i) set(snapParam(i), target.values[i]);
        notifySnap_.store(true, std::memory_order_relaxed);
        // What was playing becomes the undo copy: Undo after a recall goes back to it, and Undo after Undo comes forward.
        undo_ = before; haveUndo_ = true;
        redo_ = s == kUndoSlot && !redo_;
        saved_ = s < kUndoSlot;
        favNow_ = s;
        liveSlot_ = live;
        lastStyle_ = mpc::clamp(getInt(kStyle), 0, kNumStyles - 1);   // the recalled knob values stand
        absorb();
        pendingMask_ = pendingNew_ = 0;      // a re-roll that was waiting too is dropped
        pendingHarmony_ = false;
        clearButtons_.fetch_or(litButtons_, std::memory_order_relaxed);
        litButtons_ = 0;
        ++version_;
        shadowDirty_ = true;
        publishDisplays();
    }

    void commit()
    {
        markUndo();
        saved_ = false;
        liveSlot_ = -1;
        for (int t = 0; t < kTracks; ++t)
        {
            if (!(pendingMask_ & (1u << t))) continue;
            state_.ideas[t] = pendingIdeas_[t];
            int hue = state_.art[t] / kArtShapes, shape = state_.art[t] % kArtShapes;
            if (pendingNew_ & (1u << t)) { hue = (hue + 1 + (int)(nextRandom() % (uint32_t)(kArtHues - 1))) % kArtHues; shape = (int)(nextRandom() % (uint32_t)kArtShapes); }
            else shape = (shape + 1 + (int)(nextRandom() % (uint32_t)(kArtShapes - 1))) % kArtShapes;
            state_.art[t] = (uint8_t)(hue * kArtShapes + shape);
        }
        if (pendingHarmony_) state_.harmonySeed = nextRandom();
        pendingMask_ = pendingNew_ = 0;
        pendingHarmony_ = false;
        ++version_;
        shadowDirty_ = true;
        clearButtons_.fetch_or(litButtons_, std::memory_order_relaxed);
        litButtons_ = 0;
        publishDisplays();
    }

    void publishDisplays()   // audio thread (and the constructor): what the worker shows
    {
        for (int t = 0; t < kTracks; ++t) artShown_[t].store(state_.art[t], std::memory_order_relaxed);
    }

    // Audio thread, end of every block: where the bar clock stands and which tracks wait for the bar line.
    // The step comes straight from the host position, not from the sequencer's own bookkeeping (lastStep_, running),
    // which is reset on position jumps and standstills: on the device that made the clock flicker.
    void publishClock(const mpc::Transport& t)
    {
        const bool playing = t.valid && t.playing && t.ppqValid;
        bpmShown_.store(t.valid && t.tempoValid ? (int)std::lround(mpc::clamp(t.bpm, 20.0, 999.0)) : 0, std::memory_order_relaxed);
        int step = !playing ? -1 : (int)wrap((int64_t)std::floor(t.ppqPos * 4.0 + 1e-6), kStepsPerBar);
        // During a count-in the host position means nothing: count the bar from when it began, in its own colour.
        if (playing && countIn_)
        {
            const double bpm = mpc::clamp(t.tempoValid ? t.bpm : 120.0, 20.0, 999.0);
            step = 2 * kStepsPerBar + (int)wrap((int64_t)std::floor(countInSamples_ * bpm / (60.0 * sampleRate_) * 4.0), kStepsPerBar);
        }
        clockStep_.store(step, std::memory_order_relaxed);
        waitShown_.store((pendingRecall_ >= 0 ? kAllTracks : pendingMask_) | staleMask_, std::memory_order_relaxed);
        undoShown_.store(!haveUndo_ ? 0 : (redo_ ? 2 : 1), std::memory_order_relaxed);
        starShown_.store(favs_.favCount >= kFavSlots ? 2 : (saved_ ? 1 : 0), std::memory_order_relaxed);
        favNowShown_.store(saved_ ? favNow_ : -1, std::memory_order_relaxed);
        slotShown_.store((uint32_t)slots_.filled | ((uint32_t)(liveSlot_ + 1) << 8) | ((uint32_t)(pendingRecall_ >= kLiveBase ? pendingRecall_ - kLiveBase + 1 : 0) << 12), std::memory_order_relaxed);
    }

    // Reads the knobs and regenerates the patterns whose inputs changed.
    // Returns the tracks whose pattern no longer matches the knobs (none when `apply`).
    uint32_t refreshPatterns(bool apply = true)
    {
        Settings shared;
        shared.tonic = mpc::clamp(getInt(kKey), 0, 11);
        shared.style = mpc::clamp(getInt(kStyle), 0, kNumStyles - 1);
        shared.scale = mpc::clamp(getInt(kScale), 0, 19);
        shared.bars = lengthBars(lengthNear(mpc::clamp(getInt(kLength), 0, kLengths - 1), loopBars_.load(std::memory_order_relaxed), -1));
        shared.harmonySeed = state_.harmonySeed;
        // How much the shared chords move has its own knob; a track's Complexity is that track's business only.
        shared.harmonyComplexity = mpc::clamp(get(kHarmony), 0.0f, 100.0f) * 0.01f;
        shared.section = mpc::clamp(getInt(kSection), 0, kNumSections - 1);

        uint32_t stale = 0;
        for (int t = 0; t < kTracks; ++t)
        {
            TrackKey now;
            now.settings = shared;
            now.settings.type = kLoop;   // there is no Mode any more: a project that saved a track as Drone plays it as a loop
            now.settings.density = mpc::clamp(get(kDensity + t), 0.0f, 100.0f) * 0.01f;
            now.settings.complexity = mpc::clamp(get(kComplexity + t), 0.0f, 100.0f) * 0.01f;
            now.settings.gate = mpc::clamp(get(kGate + t), 5.0f, 100.0f) * 0.01f;
            now.settings.longNotes = mpc::clamp(get(kLong + t), 0.0f, 100.0f) * 0.01f;
            now.track.role = t;   // the tracks are fixed: Drums, Bass, Chords, Melody
            if (t == kDrums)      // drums have no pitch: a new key, scale or chord movement is no change for them
            { now.settings.tonic = 0; now.settings.scale = 0; now.settings.harmonyComplexity = 0.0f; }   // they keep the harmony seed: it holds the shared form and the kick
            now.track.voices = mpc::clamp(getInt(kVoices + t), t == kDrums ? kMinDrumPads : 1, t == kDrums ? kDrumPads : kMaxVoices);
            now.track.octave = mpc::clamp(getInt(kOctave + t), -3, 3);
            if (t == kMelody) now.second = mpc::clamp(get(kCounterDensity), 0.0f, 100.0f) * 0.01f;
            if (t == kBass) now.second = mpc::clamp(get(kSubFollow), 0.0f, 100.0f) * 0.01f;
            now.version = version_;
            now.valid = true;
            if (now.same(current_[t])) continue;
            if (!apply) { stale |= 1u << t; continue; }
            generateIdea(patterns_[t], scratch_, state_.ideas[t], now.settings, now.track);
            if (t == kMelody)
            {
                Settings own = now.settings;   // the counter-melody has a Density of its own
                own.density = now.second;
                generateCounter(counter_, patterns_[t], own, now.track, state_.ideas[t].anchor, counterPlan_);
            }
            if (t == kBass) generateSub(sub_, patterns_[t], now.settings, now.track, now.second, counterPlan_);
            if (t == kChords) generateStrum(strum_, patterns_[t], now.settings, now.track, state_.ideas[t].anchor, counterPlan_);
            current_[t] = now;
            publishGrid(t);
            if (t == kChords) publishChords(now.settings);
            if (t == kDrums) sectionShown_.store(now.settings.section, std::memory_order_relaxed);
        }
        const bool counterOn = getBool(kCounterOn);   // the Melody display shows the counter-melody only while it plays
        if (counterOn != counterDrawn_) publishGrid(kMelody);
        if (getBool(kSubOn) != subDrawn_) publishGrid(kBass);       // likewise the sub in the Bass display
        if (getBool(kStrumOn) != strumDrawn_) publishGrid(kChords); // and the strum's strokes in the Chords display
        return stale;
    }

    // Audio thread: the chords the tracks now play, bar by bar, for the chord strip.
    void publishChords(const Settings& s)
    {
        static Plan plan;   // too big for the audio thread's stack to carry twice; only this thread uses it
        makePlan(s, true, plan);
        const int bars = mpc::clamp(s.bars, 1, kMaxBars);
        for (int b = 0; b < kMaxBars; ++b)
        {
            int code = 0;
            if (b < bars)
            {
                const int first = chordCode(s.tonic, plan.chord.tone[2 * b]), second = chordCode(s.tonic, plan.chord.tone[2 * b + 1]);
                code = first + (second != first ? 128 * second : 0);
            }
            chordShown_[b].store(code, std::memory_order_relaxed);
        }
        barsShown_.store(bars, std::memory_order_relaxed);
    }

    // Audio thread: a track's pattern as lit dots, a mask per step, for the note displays. Drums: a bit per sound.
    // The others: a bit per row, the track's lowest note on row 0 and its highest on the top row (or lower, when the
    // track spans less than the rows there are); a note lights its row for as long as it sounds. A second voice that
    // plays (the sub, the counter-melody) shares the rows, so the display spans both. While the strum plays, the
    // Chords display keeps its foot row for the strokes and the chords take the rows above it.
    void publishGrid(int t)
    {
        const Pattern& p = patterns_[t];
        const int length = mpc::clamp(p.length, kStepsPerBar, kMaxSteps);
        const bool counter = t == kMelody && getBool(kCounterOn), sub = t == kBass && getBool(kSubOn), strum = t == kChords && getBool(kStrumOn);
        if (t == kMelody) counterDrawn_ = counter;
        if (t == kBass) subDrawn_ = sub;
        if (t == kChords) strumDrawn_ = strum;
        const Pattern* second = counter ? &counter_ : sub ? &sub_ : nullptr;
        uint16_t rows[kMaxSteps] = {}, under[kMaxSteps] = {};
        int lo = 127, hi = 0;
        for (int i = 0; i < length; ++i) for (int v = 0; v < p.steps[i].count; ++v) { lo = std::min(lo, (int)p.steps[i].note[v]); hi = std::max(hi, (int)p.steps[i].note[v]); }
        if (second) for (int i = 0; i < length; ++i) if (second->steps[i].count) { lo = std::min(lo, (int)second->steps[i].note[0]); hi = std::max(hi, (int)second->steps[i].note[0]); }
        const int foot = strum ? 1 : 0, top = kPitchRows - 1 - foot;
        const int span = std::max(top, hi - lo);
        const auto draw = [&](const Step& st, int i, uint16_t* into)
        {
            for (int v = 0; v < st.count; ++v)
            {
                if (t == kDrums) { into[i] |= (uint16_t)(1u << mpc::clamp(st.note[v] - kDrumBaseNote, 0, kDrumPads - 1)); continue; }
                const uint16_t bit = (uint16_t)(1u << (foot + mpc::clamp(((int)st.note[v] - lo) * top / span, 0, top)));
                const int steps = mpc::clamp((int)std::floor(st.gate + 0.2f), 1, length);
                for (int k = 0; k < steps; ++k) into[(i + k) % length] |= bit;
            }
        };
        for (int i = 0; i < length; ++i) draw(p.steps[i], i, rows);
        if (second) for (int i = 0; i < length; ++i) draw(second->steps[i], i, under);
        for (int i = 0; i < kMaxSteps; ++i) gridShown_[t][i].store(i < length ? rows[i] : (uint16_t)0, std::memory_order_relaxed);
        if (t == kMelody || t == kBass)
        {
            std::atomic<uint16_t>* shown = t == kMelody ? counterShown_ : subShown_;
            for (int i = 0; i < kMaxSteps; ++i) shown[i].store(i < length ? (uint16_t)(under[i] & ~rows[i]) : (uint16_t)0, std::memory_order_relaxed);
        }
        if (t == kChords)
            for (int i = 0; i < kMaxSteps; ++i)
            {
                const Stroke& st = strum_.steps[wrap(i, strum_.length)];
                strumShown_[i].store(strum && i < length && st.count ? (uint8_t)(st.up ? 2 : 1) : (uint8_t)0, std::memory_order_relaxed);
            }
        lengthShown_[t].store(length, std::memory_order_relaxed);
    }

    // ---- playback ----------------------------------------------------------------------------
    static int64_t wrap(int64_t k, int64_t length) { const int64_t m = k % length; return m < 0 ? m + length : m; }

    void playStep(int64_t k, int offset, int blockFrames, double stepSamples)
    {
        // The bar line, or with On phrase the start of the pattern: what was waiting lands.
        const int64_t every = waitMode() == 2 ? (int64_t)patterns_[kDrums].length : (int64_t)kStepsPerBar;
        if (wrap(k, every) == 0) { land(); staleMask_ = refreshPatterns(); }
        // The On switches: the bar line, or with On phrase every four bars of the pattern (all of it when shorter).
        const int64_t onEvery = waitMode() == 2 ? std::min<int64_t>(patterns_[kDrums].length, 4 * kStepsPerBar) : (int64_t)kStepsPerBar;
        if (wrap(wrap(k, (int64_t)patterns_[kDrums].length), onEvery) == 0) takeOn();

        const float level = mpc::clamp(get(kLevel), 25.0f, 125.0f) * 0.01f;
        for (int tr = 0; tr < kTracks; ++tr)
        {
            const int channel = mpc::clamp(getInt(kChannel + tr), 0, 15);
            if (!onLive_[tr] || !getBool(kSend)) continue;
            const Pattern& p = patterns_[tr];
            const Step& st = p.steps[wrap(k, p.length)];
            if (!st.count) continue;

            if (tr != kDrums) for (Held& h : held_[tr]) noteOff(h);   // a new hit replaces what the track was holding
            uint8_t notes[kMaxVoices];
            for (int v = 0; v < st.count; ++v)   // a drum step names its sounds; the kit says which notes they are
                notes[v] = tr == kDrums ? (uint8_t)mpc::clamp(getInt(kKitNote + mpc::clamp(st.note[v] - kDrumBaseNote, 0, kDrumPads - 1)), 0, 127) : st.note[v];
            int left = (int)((double)st.gate * stepSamples) - (blockFrames - offset);   // counted from the next block on
            if (left < 1) left = 1;
            for (int v = 0; v < st.count; ++v)
            {
                strike(tr, channel, notes[v], (int)std::lround((float)st.vel[v] * level), left);   // every note has its own loudness
            }
        }
        // The counter-melody goes with the Melody track: its On key, its Level, a channel of its own.
        if (onLive_[kMelody] && getBool(kSend) && getBool(kCounterOn))
        {
            const Step& st = counter_.steps[wrap(k, counter_.length)];
            if (st.count)
            {
                for (Held& h : held_[kCounter]) noteOff(h);
                int left = (int)((double)st.gate * stepSamples) - (blockFrames - offset);
                if (left < 1) left = 1;
                strike(kCounter, mpc::clamp(getInt(kCounterCh), 0, 15), st.note[0], (int)std::lround((float)st.vel[0] * level), left);
            }
        }
        // The sub goes with the Bass track in the same way.
        if (onLive_[kBass] && getBool(kSend) && getBool(kSubOn))
        {
            const Step& st = sub_.steps[wrap(k, sub_.length)];
            if (st.count)
            {
                for (Held& h : held_[kSubVoice]) noteOff(h);
                int left = (int)((double)st.gate * stepSamples) - (blockFrames - offset);
                if (left < 1) left = 1;
                strike(kSubVoice, mpc::clamp(getInt(kSubCh), 0, 15), st.note[0], (int)std::lround((float)st.vel[0] * level), left);
            }
        }
        // The strum goes with the Chords track too. The notes of a stroke follow one another a few
        // milliseconds apart, closer when the steps are short: the first leaves now, the others wait their turn.
        if (onLive_[kChords] && getBool(kSend) && getBool(kStrumOn))
        {
            const Stroke& st = strum_.steps[wrap(k, strum_.length)];
            if (st.count)
            {
                for (Held& h : strumHeld_) noteOff(h);
                for (Later& l : strumLater_) l.note = -1;
                const int channel = mpc::clamp(getInt(kStrumCh), 0, 15);
                const double spread = (double)mpc::clamp(get(kStrumSpread), 0.0f, 60.0f) * 0.001;   // an up stroke is the quicker of the two
                const double apart = std::min((st.up ? 0.75 : 1.0) * spread * sampleRate_, 0.8 * stepSamples / (double)st.count);
                const int rest = blockFrames - offset, whole = (int)((double)st.gate * stepSamples);
                for (int v = 0; v < st.count; ++v)
                {
                    const int wait = (int)(apart * v) - rest, velocity = (int)std::lround((float)st.vel[v] * level);
                    const int left = std::max(1, whole - (int)(apart * v) - (wait < 0 ? -wait : 0));
                    if (wait < 0) strumStrike(channel, st.note[v], velocity, left);
                    else strumLater_[v] = {st.note[v], channel, velocity, wait, left};
                }
            }
        }
    }

    // A note of the strum: as strike(), among the strum's own notes.
    void strumStrike(int channel, int note, int velocity, int left)
    {
        Held* slot = nullptr;
        for (Held& h : strumHeld_) if (h.note == note) { noteOff(h); slot = &h; break; }
        if (!slot) for (Held& h : strumHeld_) if (h.note < 0) { slot = &h; break; }
        if (!slot) { slot = &strumHeld_[0]; noteOff(*slot); }
        alsa_.note(true, channel, note, mpc::clamp(velocity, 1, 127));
        remember(channel, note);
        slot->note = note; slot->channel = channel; slot->left = left;
    }

    // Sends a note-on and books its note-off `left` samples after this block.
    void strike(int tr, int channel, int note, int velocity, int left)
    {
        Held* slot = nullptr;
        for (Held& h : held_[tr]) if (h.note == note) { noteOff(h); slot = &h; break; }   // retrigger
        if (!slot) for (Held& h : held_[tr]) if (h.note < 0) { slot = &h; break; }
        if (!slot) { slot = &held_[tr][0]; for (Held& h : held_[tr]) if (h.left < slot->left) slot = &h; noteOff(*slot); }
        alsa_.note(true, channel, note, mpc::clamp(velocity, 1, 127));
        remember(channel, note);
        slot->note = note; slot->channel = channel; slot->left = left;
    }

    void remember(int channel, int note) { sent_[sentNext_] = {note, channel, sampleClock_}; sentNext_ = (sentNext_ + 1) % kSentSize; }

    void noteOff(Held& h)
    {
        if (h.note < 0) return;
        alsa_.note(false, h.channel, h.note, 0);
        h.note = -1;
    }
    void releaseAll() { for (auto& track : held_) for (Held& h : track) noteOff(h); for (Held& h : strumHeld_) noteOff(h); for (Later& l : strumLater_) l.note = -1; }

    // Worker thread: switches the buttons back off once their idea has landed, and updates the displays.
    void publishLoop()
    {
        while (!stop_.load())
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            const uint32_t clear = clearButtons_.exchange(0, std::memory_order_relaxed);
            for (int b = 0; b <= kTracks; ++b)
                if ((clear & (1u << b)) && getBool(buttonParam(b)))
                {
                    selfCleared_.fetch_or(1u << b, std::memory_order_relaxed);   // tell the audio thread this flip is ours
                    set(buttonParam(b), 0.0f);
                    notifyHostParameterChanged(buttonParam(b));
                }
            // Stepper keys: a lit key is a press. Move the target by one and put the key out again.
            const bool skip = stepResync_.exchange(false, std::memory_order_relaxed);   // after a load: only clear them
            for (const Stepper& sp : steppers_)
                for (int dir = 1; dir >= -1; dir -= 2)
                {
                    const int keyParam = dir > 0 ? sp.up : sp.down;
                    if (!getBool(keyParam)) continue;
                    const int now = getInt(sp.target), next = mpc::clamp(now + dir, sp.lo, sp.hi);
                    if (!skip && next != now) { set(sp.target, (float)next); notifyHostParameterChanged(sp.target); }
                    set(keyParam, 0.0f);
                    notifyHostParameterChanged(keyParam);
                }

            // The other keys. A lit key is a press: pass it to the audio thread and put the key out again.
            const auto pressed = [&](int keyParam)
            {
                if (!getBool(keyParam)) return false;
                set(keyParam, 0.0f);
                notifyHostParameterChanged(keyParam);
                return !skip;
            };
            uint64_t req = 0;
            for (int t = 0; t < kTracks; ++t) if (pressed(kRand + t)) req |= kReqRand << t;
            if (pressed(kFavAdd)) req |= kReqFav;
            if (pressed(kUndo)) req |= kReqUndo;
            show(kUndoLook, (float)undoShown_.load(std::memory_order_relaxed), 0.5f);
            show(kFavLook, (float)starShown_.load(std::memory_order_relaxed), 0.5f);
            // Edit: a loaded project never opens with the crosses showing.
            if (skip && getBool(kFavEdit)) { set(kFavEdit, 0.0f); notifyHostParameterChanged(kFavEdit); }
            const bool edit = getBool(kFavEdit);
            for (int i = 0; i < kFavSlots; ++i)
            {
                if (pressed(kFavDel + i) && edit) req |= kReqDel << i;
                show(kFavCross + i, edit && favShown_[i][0].load(std::memory_order_relaxed) ? 1.0f : 0.0f, 0.5f);
            }
            // A recall key stays lit while its state waits for the bar line. Pressing it again cancels.
            const int waitingSlot = recallShown_.load(std::memory_order_relaxed), favNow = favNowShown_.load(std::memory_order_relaxed);
            for (int s = 0; s < kFavSlots; ++s)
            {
                const uint32_t bit = 1u << s;
                show(kFavRing + s, waitingSlot == s ? 2.0f : (favNow == s ? 1.0f : 0.0f), 0.5f);
                const bool on = getBool(kFavRecall + s);
                const auto putOut = [&] { set(kFavRecall + s, 0.0f); notifyHostParameterChanged(kFavRecall + s); recallLit_ &= ~bit; };
                if (skip) { if (on) putOut(); recallLit_ &= ~bit; }
                else if (on && edit) putOut();                                       // Edit is lit: a tile does nothing
                else if (on && !(recallLit_ & bit)) { req |= kReqRecall << s; recallLit_ |= bit; recallAge_[s] = 0; }
                else if (on && waitingSlot != s && ++recallAge_[s] > 4) putOut();     // it landed, was refused, or another took over
                else if (!on && (recallLit_ & bit)) { recallLit_ &= ~bit; if (waitingSlot == s) req |= kReqCancel; }
            }
            // Kit. A cell's key is lit while its sound is selected, so a press shows as a change either way.
            int sel = mpc::clamp(kitSel_.load(std::memory_order_relaxed), 0, kDrumPads - 1);
            if (skip) { sel = 0; for (int n = kDrumPads - 1; n >= 0; --n) if (getBool(kKitCell + n)) sel = n; }   // a loaded project: adopt its selection
            else
                for (int n = 0; n < kDrumPads; ++n)
                    if (getBool(kKitCell + n) != (n == sel)) { sel = n; req |= kReqPlay << n; break; }
            kitSel_.store(sel, std::memory_order_relaxed);
            for (int n = 0; n < kDrumPads; ++n)
                if (getBool(kKitCell + n) != (n == sel)) { set(kKitCell + n, n == sel ? 1.0f : 0.0f); notifyHostParameterChanged(kKitCell + n); }
            const int padsInPlay = mpc::clamp(getInt(kVoices + kDrums), kMinDrumPads, kDrumPads);
            for (int n = 0; n < kDrumPads; ++n) show(kKitLook + n, (float)((n == sel ? 1 : 0) + (n >= padsInPlay ? 2 : 0)), 0.5f);
            if (pressed(kKitUp)) req |= kReqKitUp;
            if (pressed(kKitDown)) req |= kReqKitDown;
            // A preset's key is lit while the eight notes are that preset's, so it goes out when a note is moved.
            // Like a cell's key, a press shows as a change either way. After a press the key is held lit for a few
            // ticks, until the audio thread has written the notes.
            int preset = -1;
            for (int p = 2; p >= 0; --p)
            {
                bool same = true;
                for (int n = 0; n < kDrumPads; ++n) same = same && getInt(kKitNote + n) == kKitPresets[p][n];
                if (same) preset = p;
            }
            if (presetHold_ > 0 && --presetHold_ > 0) preset = presetHeld_;
            if (!skip)
                for (int p = 0; p < 3; ++p)
                    if (getBool(kKitPreset + p) != (p == presetLit_)) { req |= kReqPreset << p; preset = presetHeld_ = p; presetHold_ = 6; break; }
            presetLit_ = preset;
            for (int p = 0; p < 3; ++p)
                if (getBool(kKitPreset + p) != (p == preset)) { set(kKitPreset + p, p == preset ? 1.0f : 0.0f); notifyHostParameterChanged(kKitPreset + p); }
            if (notifyKit_.exchange(false, std::memory_order_relaxed))
                for (int n = 0; n < kDrumPads; ++n) notifyHostParameterChanged(kKitNote + n);
            // Key in: tell the host that Key moved, and flash the lens for a fifth of a second.
            if (keyHit_.exchange(false, std::memory_order_relaxed)) { notifyHostParameterChanged(kKey); keyFlash_ = 8; }
            else if (keyFlash_ > 0) --keyFlash_;
            show(kKeyInLamp, !getBool(kKeyIn) ? 0.0f : (keyFlash_ > 0 ? 2.0f : 1.0f), 0.5f);
            if (req) requests_.fetch_or(req, std::memory_order_relaxed);
            // A Fav's row is the text of four parameters: move their number so that the host asks for the text again,
            // when the Favs changed and when Edit did (the date and the time make room for the cross).
            const uint32_t gen = shadowGen_.load(std::memory_order_relaxed);
            const bool editNow = getBool(kFavEdit);
            if (gen != shownGen_ || editNow != editShown_)
            {
                shownGen_ = gen;
                editShown_ = editNow;
                textTick_ = (textTick_ + 1u) % 1000u;
                for (int first : {(int)kFavName, (int)kFavInfo, (int)kFavDate, (int)kFavTime})
                    for (int i = 0; i < kFavSlots; ++i) { set(first + i, (float)textTick_); notifyHostParameterChanged(first + i); }
            }
            if (notifySnap_.exchange(false, std::memory_order_relaxed))   // the audio thread changed settings: tell the host
                for (int i = 0; i < kSnapValues; ++i) notifyHostParameterChanged(snapParam(i));
            for (int s = 0; s < kFavSlots; ++s)
                for (int t = 0; t < kTracks; ++t) show(kFavTile + s * kTracks + t, (float)favShown_[s][t].load(std::memory_order_relaxed), 0.5f);

            const uint32_t waiting = waitShown_.load(std::memory_order_relaxed);
            for (int t = 0; t < kTracks; ++t)
            {
                show(kArt + t, (float)artShown_[t].load(std::memory_order_relaxed), 0.5f);
                show(kWait + t, (waiting & (1u << t)) ? 1.0f : 0.0f, 0.5f);
            }
            int step = clockStep_.load(std::memory_order_relaxed);
            // A single "stopped" reading does not blank the clock: it has to last four ticks (100 ms).
            if (step >= 0) { clockHeld_ = step; clockIdle_ = 0; }
            else if (++clockIdle_ < 4) step = clockHeld_;
            else clockHeld_ = -1;
            // A note that was lost or sent late shows as an error for two seconds.
            const unsigned trouble = alsa_.trouble();
            if (trouble != troubleSeen_) { troubleSeen_ = trouble; troubleTicks_ = 80; }
            else if (troubleTicks_ > 0) --troubleTicks_;
            sendTrouble_.store(troubleTicks_ > 0, std::memory_order_relaxed);
            // The MIDI lens: red when the port did not open or a note did not get through, grey when sending is
            // switched off; then the clocks stay dark.
            const int lens = (alsa_.failed() || troubleTicks_ > 0) ? 0 : (getBool(kSend) ? 1 : 2);
            show(kStatus, (float)lens, 0.5f);
            if (lens != 1) step = -1;
            show(kClock, step < 0 ? 0.0f : (float)(1 + step + (waiting && step < 2 * kStepsPerBar ? kStepsPerBar : 0)), 0.5f);
            for (int t = 0; t < kTracks; ++t)
            {
                const bool waits = (waiting & (1u << t)) != 0;
                show(kStrip + t, step < 0 ? 0.0f : (float)(1 + step + (waits && step < 2 * kStepsPerBar ? kStepsPerBar : 0)), 0.5f);
            }
            // The slots of MAIN. Store, then a slot: that slot takes the state. A slot alone: it is recalled.
            {
                blink_ = (blink_ + 1) % kBlinkTicks;
                uint64_t ask = 0;
                if (skip) storeArmed_ = false;
                if (pressed(kSlotStore)) storeArmed_ = !storeArmed_;
                for (int n = 0; n < kLiveSlots; ++n)
                    if (pressed(kSlotKey + n)) { ask |= (storeArmed_ ? kReqSlotStore : kReqSlotRecall) << n; storeArmed_ = false; }
                if (ask) requests_.fetch_or(ask, std::memory_order_relaxed);
                const uint32_t shown = slotShown_.load(std::memory_order_relaxed);
                const int plays = (int)((shown >> 8) & 15u) - 1, waits = (int)((shown >> 12) & 15u) - 1;
                show(kSlotStoreLook, storeArmed_ && blinkLit() ? 1.0f : 0.0f, 0.5f);
                for (int n = 0; n < kLiveSlots; ++n)
                {
                    const int look = !(shown & (1u << n)) ? 2 : (n == waits ? (blinkLit() ? 3 : 0) : (n == plays ? 1 : 0));
                    show(kSlotLook + n, (float)look, 0.5f);
                }
            }
            // The On keys: lit while the track is on, blinking while the switch waits for its line.
            {
                const uint32_t on = onShown_.load(std::memory_order_relaxed);
                for (int t = 0; t < kTracks; ++t)
                {
                    const bool want = getBool(kTrackSend + t), live = (on & (1u << t)) != 0;
                    const bool lit = want == live ? want : blinkLit();
                    show(kOnLook + t, (float)((lit ? 1 : 0) + (live ? 2 : 0)), 0.5f);
                }
            }
            // The wait key steps through Now, On bar, On phrase.
            if (pressed(kWaitKey))
            {
                const int next = (waitMode() + 1) % 3;
                set(kOnBar, next >= 1 ? 1.0f : 0.0f); notifyHostParameterChanged(kOnBar);
                set(kOnPhrase, next == 2 ? 1.0f : 0.0f); notifyHostParameterChanged(kOnPhrase);
            }
            show(kWaitLook, (float)waitMode(), 0.5f);
            // The tempo window: the host tempo, and whether it suits the style.
            {
                const int bpm = bpmShown_.load(std::memory_order_relaxed), style = mpc::clamp(getInt(kStyle), 0, kNumStyles - 1);
                const int look = bpm > 0 ? tempoLook(style, (double)bpm) : 0;
                show(kBpmLook, (float)(style * 3 + look), 0.5f);
                show(kBpmFits, look == 0 ? (float)bpm : 0.0f, 0.5f);
                show(kBpmOff, look != 0 ? (float)bpm : 0.0f, 0.5f);
            }
            // Length only stands on a value that goes into the host's loop. Moved onto one that does not, it goes on
            // the way it was moved, to the next that does; at the top it comes back down. The value it was last
            // moved to is kept: a loop that does not take it lowers Length, and one that takes it again brings it back.
            {
                const int loop = loopBars_.load(std::memory_order_relaxed), now = mpc::clamp(getInt(kLength), 0, kLengths - 1);
                int want = now;
                if (lengthWanted_ < 0) lengthWanted_ = now;
                if (lengthSeen_ >= 0 && now != lengthSeen_)
                {
                    if (!lengthFits(now, loop))
                    {
                        if (now > lengthSeen_) want = lengthNear(now, loop, 1);
                        if (want == now || want < 0) want = lengthNear(now, loop, -1);
                    }
                    lengthWanted_ = want;
                }
                else want = lengthNear(lengthWanted_, loop, -1);
                if (want != now) { set(kLength, (float)want); notifyHostParameterChanged(kLength); }
                lengthSeen_ = want;
            }
            // The note displays: the bar that plays (the first one while stopped), four bits to a parameter.
            const int64_t posNow = (int64_t)posStep_.load(std::memory_order_relaxed);
            for (int t = 0; t < kTracks; ++t)
            {
                const int length = mpc::clamp(lengthShown_[t].load(std::memory_order_relaxed), kStepsPerBar, kMaxSteps);
                const int bar = step >= 0 && step < kStepsPerBar ? (int)(wrap(posNow, length) / kStepsPerBar) : 0;
                for (int col = 0; col < kGridCols; ++col)
                {
                    const unsigned mask = gridShown_[t][bar * kStepsPerBar + col].load(std::memory_order_relaxed);
                    for (int nib = 0; nib < (t == kDrums ? kDrumNibs : kPitchNibs); ++nib)
                        show(kGrid + gridParamOffset(t, col, nib), (float)((mask >> (4 * nib)) & 15u), 0.5f);
                    if (t == kChords) show(kStrumTick + col, (float)strumShown_[bar * kStepsPerBar + col].load(std::memory_order_relaxed), 0.5f);
                    if (t != kMelody && t != kBass) continue;
                    const unsigned under = (t == kMelody ? counterShown_ : subShown_)[bar * kStepsPerBar + col].load(std::memory_order_relaxed);
                    for (int nib = 0; nib < kPitchNibs; ++nib) show((t == kMelody ? kCounterGrid : kSubGrid) + col * kPitchNibs + nib, (float)((under >> (4 * nib)) & 15u), 0.5f);
                }
                if (t == kDrums) show(kBarText, (float)(bar * 16 + length / kStepsPerBar - 1), 0.5f);
            }
            // The section keys: the one that plays, and the one that was chosen, blinking until it lands.
            const int playing = sectionShown_.load(std::memory_order_relaxed), chosen = mpc::clamp(getInt(kSection), 0, kNumSections - 1);
            for (int n = 0; n < kNumSections; ++n) show(secLookParam(n), n == playing ? 1.0f : (n == chosen && blinkLit() ? 2.0f : 0.0f), 0.5f);
            // The chord strip: the bars of the pattern, and the one the song is in.
            const int bars = mpc::clamp(barsShown_.load(std::memory_order_relaxed), 1, kMaxBars);
            const int barNow = step >= 0 && step < kStepsPerBar ? (int)wrap((int64_t)posStep_.load(std::memory_order_relaxed), (int64_t)bars * kStepsPerBar) / kStepsPerBar : -1;
            const int firstBar = chordPage(bars, barNow) * kChordCells;
            for (int n = 0; n < kChordCells; ++n) show(kChord + n, (float)chordShown_[firstBar + n].load(std::memory_order_relaxed), 0.5f);
            show(kChordLook, (float)chordLook(bars, barNow), 0.5f);
            // The position's text also carries the time-signature warning: when the signature changes, move the
            // number so that the host asks for the text again, even while stopped.
            const int sig = timeSig_.load(std::memory_order_relaxed);
            if (sig != sigShown_ || lens != lensShown_) { sigShown_ = sig; lensShown_ = lens; set(kPos, -64.0f); notifyHostParameterChanged(kPos); }
            else show(kPos, (float)mpc::clamp(posStep_.load(std::memory_order_relaxed), -63, 160000), 0.5f);
        }
    }
    void show(int param, float value, float tolerance)
    {
        if (std::fabs(get(param) - value) > tolerance) { set(param, value); notifyHostParameterChanged(param); }
    }

    AlsaOut  alsa_;
    double   sampleRate_ = 44100.0;
    std::atomic<int> loopBars_{0};      // audio -> worker: the bars the host's loop holds (0 when it does not loop)
    int      lengthSeen_ = -1;          // worker: Length as it last stood, to tell which way it was moved
    int      lengthWanted_ = -1;        // worker: Length as it was last moved to, kept while the loop does not take it
    std::atomic<int> posStep_{0};       // host song position in 1/16 steps
    std::atomic<int> timeSig_{404};     // the host's time signature, numerator * 100 + denominator
    int sigShown_ = 404;                // worker thread only
    int lensShown_ = 1;                 // worker thread only
    int clockHeld_ = -1, clockIdle_ = 0;   // worker thread only
    std::atomic<int> clockStep_{-1};    // step in the bar that last played; -1 when stopped
    std::atomic<uint32_t> waitShown_{0};
    bool     onLive_[kTracks] = {true, true, true, true};   // audio: the tracks that play, the On switches as last taken (takeOn)
    bool     onKnown_ = false;                              // audio: they have been taken once
    std::atomic<uint32_t> onShown_{kAllTracks};             // audio -> worker: onLive_ as bits
    static constexpr int kBlinkTicks = 32;                  // a blink lasts 800 ms, half of it lit
    bool     blinkLit() const { return blink_ < kBlinkTicks / 2; }
    int      blink_ = 0;                                    // worker: the phase of a key that waits (an On key, Store, a slot), kBlinkTicks to a blink

    struct Stepper { int target, up, down, lo, hi; };
    Stepper  steppers_[kNumSteppers];
    std::atomic<bool> stepResync_{true};

    IdeaState state_;                    // audio thread
    IdeaState shadow_;                   // guarded by shadowMutex_
    Favs      favs_;                     // audio thread
    Favs      shadowFavs_;               // guarded by shadowMutex_
    LiveSlots slots_;                    // audio thread: the slots A to F of MAIN
    LiveSlots shadowSlots_;              // guarded by shadowMutex_
    int       liveSlot_ = -1;            // audio thread: the slot the current state is, -1 once it has been changed
    std::atomic<int> bpmShown_{0};       // audio -> worker: the host tempo, rounded; 0 when the host gives none
    std::atomic<uint32_t> slotShown_{0}; // audio -> worker: bits 0..5 filled, 8..11 the slot that plays + 1, 12..15 the one that waits + 1
    bool      storeArmed_ = false;       // worker: Store was pressed, the next slot key takes the state
    int       pendingRecall_ = -1;       // audio thread: the Fav (or kUndoSlot) that lands on the next bar line
    Snapshot  undo_;                     // audio thread: the state to go back to
    bool      haveUndo_ = false, redo_ = false;   // redo_: the last thing that landed was an Undo
    bool      saved_ = false;            // the current state is a Fav (the star is blue)
    int       favNow_ = -1;              // audio thread: which Fav that is, while saved_
    float     lastSnap_[kSnapValues] = {};   // the settings as last seen, to notice a change made by hand
    bool      haveLast_ = false;
    int       lastStyle_ = -1;           // audio thread: the Style last seen, -1 = adopt whatever is set
    std::atomic<int> undoShown_{0}, starShown_{0}, favNowShown_{-1};
    std::atomic<uint64_t> requests_{0};  // worker -> audio thread: kReq... bits
    std::atomic<int>      recallShown_{-1};
    std::atomic<bool>     notifySnap_{false};
    std::atomic<uint8_t>  favShown_[kFavSlots][kTracks];
    std::atomic<uint32_t> shadowGen_{0};  // counts shadow updates
    uint32_t shownGen_ = 0;              // worker thread only
    uint32_t textTick_ = 0;              // worker thread only: the number the Favs' text parameters carry
    bool     editShown_ = false;         // worker thread only
    std::atomic<int>  kitSel_{0};        // the selected drum sound
    int presetLit_ = -1, presetHeld_ = -1, presetHold_ = 0;   // worker thread: the lit Kit preset key
    std::atomic<bool> keyHit_{false};    // audio -> worker: Key in took a note
    // The notes sent last, so that Key in can tell our own echo. 64 covers well over the window at any density.
    struct Sent { int note = -1, channel = -1; int64_t at = 0; };
    static constexpr int kSentSize = 64;
    Sent     sent_[kSentSize];
    int      sentNext_ = 0;
    int64_t  sampleClock_ = 0;           // samples processed since the plugin started
    int64_t  echoWindow_ = 13230;        // 0.3 s at 44.1 kHz; set in prepare()
    int      keyFlash_ = 0;              // worker thread only: ticks the lens still flashes
    std::atomic<bool> notifyKit_{false};
    bool     auditioned_ = false;        // audio thread: a sound played from the Kit panel is still sounding
    uint32_t recallLit_ = 0;             // worker thread only: recall keys it has passed on
    int      recallAge_[kFavSlots] = {};
    std::mutex shadowMutex_;
    std::atomic<bool> loaded_{false};    // shadow_ holds a loaded project the audio thread has not taken yet
    bool     shadowDirty_ = false;
    uint32_t version_ = 1;               // bumped whenever state_ changes

    Idea     pendingIdeas_[kTracks];
    uint32_t pendingMask_ = 0;
    uint32_t staleMask_ = 0;             // tracks whose changed settings wait for the bar line (On bar)
    uint32_t pendingNew_ = 0;            // pending tracks that get a whole new idea, not a variation
    bool     pendingHarmony_ = false;
    uint32_t litButtons_ = 0;            // buttons to switch off at the next commit
    bool     lastButton_[kTracks + 1] = {};
    uint32_t rngState_ = 1;

    Pattern  patterns_[kTracks];
    Pattern  scratch_;
    Pattern  counter_;                              // the counter-melody of patterns_[kMelody] (generateCounter)
    Pattern  sub_;                                  // the sub of patterns_[kBass] (generateSub)
    Plan     counterPlan_;                          // working memory for it, for the sub and for the strum
    Strum    strum_;                                // the strum of patterns_[kChords] (generateStrum)
    bool     counterDrawn_ = false;                 // whether the Melody display now holds it
    bool     subDrawn_ = false, strumDrawn_ = false;   // likewise the sub in the Bass display and the strokes in the Chords display
    TrackKey current_[kTracks];

    Held     held_[kVoiceSets][kMaxVoices];
    Held     strumHeld_[kStrumNotes];               // the strum's notes that sound
    Later    strumLater_[kStrumNotes];              // and those of the stroke in hand still to come
    int64_t  lastStep_ = kNoStep;
    bool     wasRunning_ = false;
    bool     countIn_ = false;           // muted: the host is counting in
    double   countInSamples_ = 0.0;
    bool     havePrevEnd_ = false;
    double   prevEnd_ = 0.0;
    double   prevStart_ = 0.0;
    double   learnedEnd_ = kNever;       // where the host's loop was last seen to wrap
    bool     playedPrev_ = false;        // a step went out in the previous block
    std::atomic<int>  sectionShown_{kVerse};       // audio -> worker: the section the tracks play
    std::atomic<int>  chordShown_[kMaxBars];        // audio -> worker: the chord code of each bar (see kChord)
    std::atomic<int>  barsShown_{4};                // audio -> worker: the bars those chords cover
    std::atomic<uint16_t> gridShown_[kTracks][kMaxSteps];   // audio -> worker: each track's pattern as lit dots (publishGrid)
    std::atomic<uint16_t> counterShown_[kMaxSteps];         // audio -> worker: the counter-melody in the Melody display, where the Melody itself shows nothing
    std::atomic<uint16_t> subShown_[kMaxSteps];             // audio -> worker: the sub in the Bass display, likewise
    std::atomic<uint8_t>  strumShown_[kMaxSteps];           // audio -> worker: the strum's stroke on each step (kStrumTick)
    std::atomic<int>  lengthShown_[kTracks];        // audio -> worker: the steps those cover
    std::atomic<bool> sendTrouble_{false};    // worker -> UI: the MIDI readout says ERR
    unsigned troubleSeen_ = 0;                // worker: the port's trouble count last seen
    int troubleTicks_ = 0;                    // worker: ticks the error stays shown

    std::atomic<uint32_t> clearButtons_{0};
    std::atomic<uint32_t> selfCleared_{0};
    std::atomic<int>      artShown_[kTracks];
    std::atomic<bool>     resync_{true};
    std::atomic<bool>     stop_{false};
    std::thread           worker_;
};

// This macro creates the exported VSTPluginMain entry point. Keep it last.
MPC_PLUGIN_ENTRY(Kwatuor)
