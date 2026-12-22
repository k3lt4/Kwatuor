// Tiny VST2 host that checks randomise and Fav with the transport stopped, so every change lands at once:
// randomise, keeping a Fav, recalling it, removing it, and save / load.
//   histhost plugin.dylib        prints one line per check; exit code 1 if any failed
#include "mpc_vst2_abi.h"
#include <dlfcn.h>
#include <unistd.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
static VstTimeInfo ti;
static VstIntPtr host(AEffect*, VstInt32 op, VstInt32, VstIntPtr, void*, float)
{
    if (op == audioMasterVersion) return 2400;
    if (op == audioMasterGetTime) return (VstIntPtr)&ti;
    return 0;
}
static AEffect* e;
static std::map<std::string, int> ix;
static float* outs[2];
static int failures = 0;
static void run(int ms) { for (int i = 0; i < ms / 5; ++i) { e->processReplacing(e, nullptr, outs, 128); usleep(5000); } }
static float norm(const char* n) { return e->getParameter(e, ix.at(n)); }
static int tile(const char* n) { return (int)std::lround(norm(n) * 24.0f); }
static void press(const char* n) { e->setParameter(e, ix.at(n), 1.0f); run(250); }
static void check(bool ok, const char* what) { std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what); if (!ok) ++failures; }
int main(int, char** argv)
{
    void* lib = dlopen(argv[1], RTLD_NOW);
    if (!lib) { std::fprintf(stderr, "%s\n", dlerror()); return 1; }
    typedef AEffect* (*Main)(audioMasterCallback);
    e = ((Main)dlsym(lib, "VSTPluginMain"))(host);
    e->dispatcher(e, effOpen, 0, 0, nullptr, 0);
    e->dispatcher(e, effSetSampleRate, 0, 0, nullptr, 44100.0f);
    e->dispatcher(e, effSetBlockSize, 0, 128, nullptr, 0);
    e->dispatcher(e, effMainsChanged, 0, 1, nullptr, 0);
    std::vector<float> l(128), r(128); outs[0] = l.data(); outs[1] = r.data();
    ti.sampleRate = 44100; ti.tempo = 120; ti.flags = kVstTempoValid | kVstPpqPosValid;   // stopped
    for (int i = 0; i < e->numParams; ++i) { char name[64] = {}; e->dispatcher(e, effGetParamName, i, 0, name, 0); ix[name] = i; }
    run(200);
    const auto state = [] { return std::vector<float>{norm("Drums Tile"), norm("Bass Tile"), norm("Chords Tile"), norm("Melody Tile"), norm("Drums Density"), norm("Bass Gate"), norm("Style")}; };

    const auto text = [](const char* n) { char t[64] = {}; e->dispatcher(e, effGetParamDisplay, ix.at(n), 0, t, 0); return std::string(t); };
    const auto shows = [](const char* n, int max) { return (int)std::lround(norm(n) * (float)max); };   // a display parameter's value
    const auto setp = [](const char* n, float v) { e->setParameter(e, ix.at(n), v); run(120); };
    check(tile("F1 Drums") == 0, "Fav starts empty");
    check(shows("Undo Look", 2) == 0 && shows("Fav Look", 2) == 0, "nothing to undo yet, and the star is plain");
    const float dens0 = norm("Drums Density"), gate0 = norm("Bass Gate");
    press("Drums Rand"); press("Bass Rand");
    check(norm("Drums Rand") < 0.5f, "randomise key goes out again");
    check(norm("Drums Density") != dens0 || norm("Bass Gate") != gate0, "randomise moved the Play knobs");
    check(norm("Drums Density") >= 0.25f && norm("Drums Density") <= 0.85f, "Dens inside 25..85");
    check(tile("F1 Drums") == 0, "randomise keeps nothing by itself");

    const auto a = state();
    press("Fav Add");
    check(tile("F1 Drums") == 1 + (int)std::lround(a[0] * 23.0f), "Fav shows the current pattern");
    check(shows("Fav Look", 2) == 1, "the star is blue once the state is kept");
    press("Generate");
    const auto b = state();
    check(b != a, "Generate changed the idea");
    check(shows("Fav Look", 2) == 0, "and plain again after a re-roll");
    // ---- Undo ----
    check(shows("Undo Look", 2) == 1, "after a re-roll the key reads Undo");
    press("Undo");
    check(state() == a, "Undo brings back the idea from before the re-roll");
    check(shows("Undo Look", 2) == 2 && norm("Undo") < 0.5f, "the key then reads Redo, and has gone out");
    press("Undo");
    check(state() == b && shows("Undo Look", 2) == 1, "Redo comes forward again, and the key reads Undo");
    press("Undo");
    setp("Swing", 0.6f);
    check(shows("Undo Look", 2) == 1, "a setting changed by hand turns Redo back into Undo");
    press("Undo");
    check(state() == b, "which still swaps with the other state");
    {
        const float d0 = norm("Bass Density"), g0 = norm("Bass Gate");
        press("Bass Rand");
        const bool moved = norm("Bass Density") != d0 || norm("Bass Gate") != g0;
        press("Undo");
        check(moved && norm("Bass Density") == d0 && norm("Bass Gate") == g0, "Undo also takes back a randomise key");
    }
    check(tile("F2 Drums") == 0, "Generate keeps nothing by itself");
    press("Fav Add");
    check(tile("F1 Drums") == 1 + (int)std::lround(b[0] * 23.0f) && tile("F2 Drums") == 1 + (int)std::lround(a[0] * 23.0f), "a new Fav comes in at slot 1");
    check(shows("F1 Ring", 2) == 1 && shows("F2 Ring", 2) == 0, "the ring is round the Fav just kept");
    press("F2 Recall");
    check(state() == a, "recalling a Fav brings its state back");
    check(shows("F2 Ring", 2) == 1 && shows("F1 Ring", 2) == 0, "and the ring stays round the Fav that was recalled");
    press("Generate");
    check(shows("F2 Ring", 2) == 0, "until the state is no longer that Fav");
    press("Undo");
    check(norm("F2 Recall") < 0.5f, "the recall key goes out once it has landed");
    check(tile("F2 Drums") != 0 && tile("F3 Drums") == 0, "the Fav stays and nothing else is kept");

    void* chunk = nullptr;
    const VstIntPtr size = e->dispatcher(e, effGetChunk, 0, 0, &chunk, 0);
    std::vector<char> saved((char*)chunk, (char*)chunk + size);
    // ---- Edit ----
    check(norm("F1 Cross") < 0.5f, "without Edit no cross shows");
    press("F1 Remove");
    check(tile("F2 Drums") != 0, "and a press where the cross would be removes nothing");
    setp("Fav Edit", 1.0f);
    check(norm("F1 Cross") > 0.5f && norm("F2 Cross") > 0.5f && norm("F3 Cross") < 0.5f, "with Edit lit the filled slots show a cross");
    press("F1 Recall");
    check(state() == a && norm("F1 Recall") < 0.5f, "and a tile no longer recalls");
    press("F1 Remove");
    check(tile("F1 Drums") == 1 + (int)std::lround(a[0] * 23.0f) && tile("F2 Drums") == 0, "the cross removes a Fav and the next one moves up");
    press("Generate");
    e->dispatcher(e, effSetChunk, 0, (VstIntPtr)saved.size(), saved.data(), 0);
    run(300);
    check(tile("F2 Drums") != 0 && tile("F3 Drums") == 0 && state() == a, "a saved project brings the idea and the Favs back");

    // ---- a Fav's row: style, key and scale; length and swing; the day and the time it was kept ----
    const auto row = [&](int n) { const std::string f = "F" + std::to_string(n) + " "; return text((f + "Name").c_str()) + "|" + text((f + "Info").c_str()) + "|" + text((f + "Date").c_str()) + "|" + text((f + "Time").c_str()); };
    const std::string n1 = row(1), n2 = row(2);
    {
        const std::string name = text("F1 Name"), info = text("F1 Info"), date = text("F1 Date"), time = text("F1 Time");
        bool upper = true;
        for (char c : name + info + date) upper = upper && !(c >= 'a' && c <= 'z');
        check(name.find("  ") != std::string::npos && name.size() >= 8 && upper, ("a Fav's row names its style, key and scale: " + name).c_str());
        check(info.find("BAR") != std::string::npos && info.find("SWING") != std::string::npos, ("then its length and swing: " + info).c_str());
        check(date.size() >= 10 && date.size() <= 11 && time.size() == 5 && time[2] == ':', ("and when it was kept: " + date + " " + time).c_str());
        check(row(3) == " | | | ", "an empty slot shows no text");
    }
    const VstIntPtr size2 = e->dispatcher(e, effGetChunk, 0, 0, &chunk, 0);
    std::vector<char> saved2((char*)chunk, (char*)chunk + size2);
    setp("Fav Edit", 1.0f); run(20);
    check(text("F1 Date") == " " && text("F1 Time") == " " && text("F1 Name") != " ", "with Edit lit the date makes room for the cross");
    press("F1 Remove");
    setp("Fav Edit", 0.0f); run(20);
    check(row(1) == n2, "the row goes with its Fav");
    e->dispatcher(e, effSetChunk, 0, (VstIntPtr)saved2.size(), saved2.data(), 0);
    run(300);
    check(row(1) == n1 && row(2) == n2, "the rows are saved with the project");
    {
        // A Fav kept by a version that gave it a name instead: it has no date, and the rest of its row shows.
        std::vector<char> old = saved2;
        size_t at = 0;
        for (size_t i = 0; i + 10 < old.size() && !at; ++i)
        {
            bool stamp = old[i] == '@';
            for (size_t k = 1; k <= 9 && stamp; ++k) stamp = old[i + k] >= '0' && old[i + k] <= '9';
            if (stamp) at = i;
        }
        if (at) { std::memset(&old[at], 0, 16); std::memcpy(&old[at], "Deep Riff", 9); }
        e->dispatcher(e, effSetChunk, 0, (VstIntPtr)old.size(), old.data(), 0);
        run(300);
        check(at && text("F1 Date") == " " && text("F1 Time") == " " && text("F1 Name") == n1.substr(0, n1.find('|')) && text("F2 Date") != " ", "a Fav from before the date shows none");
        e->dispatcher(e, effSetChunk, 0, (VstIntPtr)saved2.size(), saved2.data(), 0);
        run(300);
    }
    char typed[64] = {};

    for (int i = 0; i < 12; ++i) press("Fav Add");
    check(tile("F10 Drums") != 0, "Fav fills up and stops at ten");
    check(shows("Fav Look", 2) == 2, "with ten Favs the star is greyed");
    {
        const std::string first = text("F1 Name"), last = text("F10 Name");
        press("Fav Add");
        check(text("F1 Name") == first && text("F10 Name") == last, "and keeps nothing more");
    }
    // ---- the drum kit ----
    const auto note = [](const char* n) { return (int)std::lround(norm(n) * 127.0f); };
    check(note("Kit Kick") == 36 && note("Kit Perc 4") == 43 && norm("Cell Kick") > 0.5f, "the kit starts in a row from 36 with Kick selected");
    press("Cell Snare");
    check(norm("Cell Snare") > 0.5f && norm("Cell Kick") < 0.5f, "tapping a cell selects it");
    e->setParameter(e, ix.at("Cell Snare"), 0.0f); run(250);          // a tap on the selected cell: plays it, stays selected
    check(norm("Cell Snare") > 0.5f, "tapping the selected cell keeps it selected");
    press("Kit +"); press("Kit +");
    check(note("Kit Snare") == 39 && note("Kit Kick") == 36, "+ moves the selected sound only");
    press("Kit -");
    check(note("Kit Snare") == 38, "- moves it back");
    press("Kit MPC");
    check(note("Kit Kick") == 37 && note("Kit Snare") == 36 && note("Kit Open") == 82, "MPC fills all eight");
    check(norm("Kit MPC") > 0.5f && norm("Kit CHR") < 0.5f && norm("Kit GM") < 0.5f, "the MPC key stays lit");
    press("Kit +");
    check(norm("Kit MPC") < 0.5f && norm("Kit CHR") < 0.5f, "it goes out when a note is moved");
    press("Kit -");
    check(norm("Kit MPC") > 0.5f, "and is lit again when the notes are the preset's again");
    // ---- the Kit is part of a Fav ----
    setp("Fav Edit", 1.0f);
    press("F1 Remove");
    setp("Fav Edit", 0.0f);
    press("Fav Add");                                                  // the kit is the MPC preset here
    press("Kit GM");
    check(note("Kit Kick") == 36 && note("Kit Snare") == 38, "GM fills all eight");
    press("F1 Recall");
    check(note("Kit Kick") == 37 && note("Kit Snare") == 36 && note("Kit Open") == 82, "recalling a Fav brings its Kit back");
    press("Undo");
    check(note("Kit Snare") == 38, "and Undo takes the recall back, Kit included");
    // ---- Variations ----
    {
        const auto knobs = [] { return std::vector<float>{norm("Drums Density"), norm("Bass Density"), norm("Chords Density"), norm("Melody Density"), norm("Drums Fills"), norm("Bass Motion")}; };
        const auto before = knobs();
        const auto tiles = [] { return std::vector<float>{norm("Drums Tile"), norm("Bass Tile"), norm("Chords Tile"), norm("Melody Tile")}; };
        setp("Variations", 2.0f / 3.0f);                               // the third key: new patterns, chords and knobs kept
        const auto t0 = tiles();
        press("Generate");
        check(knobs() == before && tiles() != t0, "the third Variations key gives new patterns and leaves the Shape knobs alone");
        setp("Variations", 0.0f);                                      // the first: a variation keeps each tile's colour family
        press("Generate");
        check(knobs() == before, "a variation leaves the Shape knobs alone");
        check(text("Variations") == "QUARTER", "Variations has four stops, named");
        setp("Variations", 1.0f);
        check(text("Variations") == "NEW+CHORDS", "and the last one is NEW+CHORDS");
    }
    check(text("Swing").back() == '%' && text("Bass Gate").back() == '%' && text("Velocity").back() == '%', ("percentages carry their sign: " + text("Swing")).c_str());
    // ---- Pads ----
    const auto look = [](const char* n) { return (int)std::lround(norm(n) * 3.0f); };
    e->setParameter(e, ix.at("Drums Pads"), 0.0f); run(100);          // the lowest setting
    check(e->dispatcher(e, effGetParamDisplay, ix.at("Drums Pads"), 0, typed, 0) == 0 && std::string(typed) == "4", "Pads goes down to 4");
    check(look("Look Open") == 0 && look("Look Perc 1") == 2 && look("Look Perc 4") == 2, "with 4 pads the four percussion cells are greyed");
    press("Drums Pads -");
    check(look("Look Open") == 0, "and - stops at 4");
    e->setParameter(e, ix.at("Drums Pads"), 0.5f); run(100);
    check(look("Look Perc 2") == 0 && look("Look Perc 3") == 2, "with 6 pads only Perc 3 and 4 are greyed");
    press("Cell Perc 4");
    check(look("Look Perc 4") == 3 && look("Look Snare") == 0, "a greyed cell can still be selected");
    e->setParameter(e, ix.at("Drums Pads"), 1.0f); run(100);
    check(look("Look Perc 3") == 0 && look("Look Perc 4") == 1, "with 8 pads none is greyed");

    // ---- Key in ----
    const auto play = [](int channel, int n)
    {
        VstMidiEvent m = {}; m.type = kVstMidiType; m.byteSize = sizeof(m); m.midiData[0] = (char)(0x90 | (channel - 1)); m.midiData[1] = (char)n; m.midiData[2] = 100;
        VstEvents ev = {}; ev.numEvents = 1; ev.events[0] = (VstEvent*)&m;
        e->dispatcher(e, effProcessEvents, 0, 0, &ev, 0);
        run(100);
    };
    const auto key = [] { return (int)std::lround(norm("Key") * 11.0f); };
    e->setParameter(e, ix.at("Key"), 0.0f); run(50);
    play(1, 62);
    check(key() == 0 && norm("Key In Lamp") < 0.25f, "with Key in off a played note changes nothing");
    e->setParameter(e, ix.at("Key In"), 1.0f); run(100);
    check(std::lround(norm("Key In Lamp") * 2.0f) == 1, "the lens shows Key in is on");
    e->setParameter(e, ix.at("Cell Kick"), norm("Cell Kick") > 0.5f ? 0.0f : 1.0f); run(60);   // plays the Kick's note on the Drums channel
    play(2, note("Kit Kick"));
    check(key() == 0, "our own note coming straight back is not taken for a key");
    run(600);
    play(9, 64);
    check(key() == 4, "any channel is listened to");
    e->setParameter(e, ix.at("Key"), 0.0f); run(50);
    play(1, 62);
    check(key() == 2 && std::lround(norm("Key In Lamp") * 2.0f) == 2, "a D on channel 1 sets Key to D and flashes the lens");
    run(400);
    check(std::lround(norm("Key In Lamp") * 2.0f) == 1, "the flash ends");
    play(1, 93);
    check(key() == 9, "the octave does not matter: a high A sets Key to A");
    e->setParameter(e, ix.at("Key In"), 0.0f); run(100);

    // ---- On bar ----
    double ppq = 1.0;                                                  // a real start is on a 1/16 line
    const auto playBlocks = [&ppq](int blocks)
    {
        ti.flags = kVstTempoValid | kVstPpqPosValid | kVstTransportPlaying;
        for (int i = 0; i < blocks; ++i) { ti.ppqPos = ppq; e->processReplacing(e, nullptr, outs, 128); ppq += 128 * 120.0 / (60.0 * 44100.0); }
        usleep(120000);                                                // let the worker show it
    };
    check(norm("On Bar") > 0.5f, "On bar is lit by default");
    playBlocks(20);
    e->setParameter(e, ix.at("Bass Density"), 0.11f);
    playBlocks(20);
    check(norm("Bass Wait") > 0.5f && norm("Drums Wait") < 0.5f, "playing with On bar: a turned knob waits, and only its track");
    playBlocks(520);                                                   // past the next bar line
    check(norm("Bass Wait") < 0.5f, "it lands on the bar line");
    check(std::lround(norm("Bass Strip") * 48.0f) >= 1 && std::lround(norm("Bass Strip") * 48.0f) <= 16, "playing, a track's strip shows the step");
    for (int i = 0; i < 700; ++i) { ti.ppqPos = ppq; e->processReplacing(e, nullptr, outs, 128); ppq += 128 * 120.0 / (60.0 * 44100.0); }   // a bar
    e->setParameter(e, ix.at("On Bar"), 0.0f);
    e->setParameter(e, ix.at("Bass Density"), 0.77f);
    playBlocks(5);
    check(norm("Bass Wait") < 0.5f, "with On bar out a turned knob acts at once");
    e->setParameter(e, ix.at("On Bar"), 1.0f);
    e->setParameter(e, ix.at("Key"), 0.5f);
    playBlocks(20);
    check(norm("Bass Wait") > 0.5f && norm("Melody Wait") > 0.5f && norm("Drums Wait") < 0.5f, "a new Key waits on the pitched tracks");
    ti.flags = kVstTempoValid | kVstPpqPosValid; run(100);
    check(norm("Bass Wait") < 0.5f, "stopped, everything lands at once");

    // ---- not 4/4 ----
    ti.flags = kVstTempoValid | kVstPpqPosValid | kVstTimeSigValid; ti.timeSigNumerator = 3; ti.timeSigDenominator = 4; run(150);
    check(text("Song Pos") == "3/4 !", ("in 3/4 the position display warns: " + text("Song Pos")).c_str());
    ti.timeSigNumerator = 4; run(150);
    check(text("Song Pos").find(':') != std::string::npos, ("back in 4/4 it shows the position again: " + text("Song Pos")).c_str());
    ti.flags = kVstTempoValid | kVstPpqPosValid;

    // ---- MIDI Send ----
    check(std::lround(norm("MIDI Out") * 2.0f) == 1, "the lens shows sending");
    e->setParameter(e, ix.at("MIDI Send"), 0.0f);
    playBlocks(40); run(20);
    check(std::lround(norm("MIDI Out") * 2.0f) == 2, "MIDI Send off: the lens goes grey");
    check(text("Song Pos") == "OFF", ("and the position display reads OFF: " + text("Song Pos")).c_str());
    playBlocks(40);
    check(norm("Clock") == 0.0f && norm("Drums Strip") == 0.0f, "and the bar clock and the step strips stay dark while playing");
    e->setParameter(e, ix.at("MIDI Send"), 1.0f);
    playBlocks(40);
    check(std::lround(norm("MIDI Out") * 2.0f) == 1 && norm("Clock") > 0.0f, "MIDI Send on again: the lens and the clock are back");
    check(text("Song Pos").find(':') != std::string::npos, ("and the position: " + text("Song Pos")).c_str());
    ti.flags = kVstTempoValid | kVstPpqPosValid; run(50);

    press("Kit GM");
    // Play two bars and see which notes the Drums track (channel 2) sends: build with KWATUOR_TRACE and grep "ch2 ".
    ti.flags = kVstTempoValid | kVstPpqPosValid | kVstTransportPlaying;
    for (int i = 0; i < 1400; ++i) { ti.ppqPos = i * 128 * 120.0 / (60.0 * 44100.0); e->processReplacing(e, nullptr, outs, 128); }
    ti.flags = kVstTempoValid | kVstPpqPosValid; run(50);

    // ---- damaged projects ----
    // A project file is outside input: whatever is in it, loading it and recalling from it must not crash or leave
    // a parameter that is not a number. 400 damaged copies of a real state: random bytes, NaNs, cut short.
    {
        void* good = nullptr;
        const VstIntPtr goodSize = e->dispatcher(e, effGetChunk, 0, 0, &good, 0);
        const std::vector<unsigned char> base((unsigned char*)good, (unsigned char*)good + goodSize);
        uint32_t r = 12345;
        const auto rnd = [&r] { r ^= r << 13; r ^= r >> 17; r ^= r << 5; return r; };
        bool finite = true;
        for (int i = 0; i < 400; ++i)
        {
            std::vector<unsigned char> bad = base;
            for (int k = 0, n = 1 + (int)(rnd() % 24); k < n; ++k)
            {
                const size_t at = rnd() % bad.size();
                if (rnd() % 3 == 0 && at + 4 <= bad.size()) { bad[at] = 0; bad[at + 1] = 0; bad[at + 2] = 0xC0; bad[at + 3] = 0x7F; }   // a NaN
                else bad[at] = (unsigned char)rnd();
            }
            if (i % 5 == 0) bad.resize(1 + rnd() % bad.size());
            e->dispatcher(e, effSetChunk, 0, (VstIntPtr)bad.size(), bad.data(), 0);
            for (int b = 0; b < 4; ++b) e->processReplacing(e, nullptr, outs, 128);
            if (i % 20 == 0) { e->setParameter(e, ix.at(i % 40 ? "F1 Recall" : "F10 Recall"), 1.0f); run(120); }
            for (int q = 0; q < e->numParams; ++q) finite = finite && std::isfinite(e->getParameter(e, q));
        }
        check(finite, "400 damaged projects load and recall without a crash or a parameter that is not a number");
        e->dispatcher(e, effSetChunk, 0, (VstIntPtr)base.size(), (void*)base.data(), 0);
        run(200);
    }

    // A project as it was saved when a pattern had eight bars at most: every idea's step map is 128 steps, not 256.
    // The ideas are the current one, then each Fav's and each filled slot's (16 bytes of name, see saveExtraState).
    const auto eightBarMaps = [](const std::string& now, size_t mark)
    {
        std::string out = now.substr(0, mark + 4);
        size_t p = mark + 4;
        const auto copy = [&](size_t n) { out.append(now, p, n); p += n; };
        const auto idea = [&]() { copy(4); for (int t = 0; t < 4; ++t) { copy(36); copy(128); p += 128; copy(1); } };
        idea();
        const int values = (unsigned char)now[p], favs = (unsigned char)now[p + 1];
        copy(2);
        for (int i = 0; i < favs; ++i) { idea(); copy(4 * (size_t)values + 16); }
        if (p + 3 <= now.size() && now[p] == 'S')
        {
            const int filled = (unsigned char)now[p + 2];
            copy(3);
            for (int n = 0; n < 8; ++n) if (filled >> n & 1) { idea(); copy(4 * (size_t)values + 16); }
        }
        const uint32_t size = (uint32_t)(out.size() - mark);
        for (int i = 0; i < 4; ++i) out[mark - 4 + (size_t)i] = (char)(size >> (8 * i));
        return out;
    };
    // A project of that time loads whole: saved again, it is the project it was, with the step maps repeated.
    {
        void* chunk = nullptr;
        VstIntPtr size = e->dispatcher(e, effGetChunk, 0, 0, &chunk, 0);
        const std::string now((const char*)chunk, (size_t)size);
        const size_t mark = now.find("TSR8");
        check(mark != std::string::npos && now.size() - mark > 4000, "the project holds its ideas under the new mark");
        if (mark != std::string::npos)
        {
            std::string old = eightBarMaps(now, mark);
            old[mark + 3] = '7';
            e->dispatcher(e, effSetChunk, 0, (VstIntPtr)old.size(), (void*)old.data(), 0);
            run(300);
            size = e->dispatcher(e, effGetChunk, 0, 0, &chunk, 0);
            const std::string back((const char*)chunk, (size_t)size);
            const size_t mark2 = back.find("TSR8");
            std::string again = mark2 == std::string::npos ? std::string() : eightBarMaps(back, mark2);
            if (!again.empty()) again[mark2 + 3] = '7';
            check(mark2 == mark && again.substr(mark) == old.substr(mark), "a project with eight-bar step maps loads with its idea, Favs and slots");
            e->dispatcher(e, effSetChunk, 0, (VstIntPtr)now.size(), (void*)now.data(), 0);
            run(200);
        }
    }

    // A project saved when Length was 1, 2, 4 or 8 bars keeps its length.
    {
        void* chunk = nullptr;
        VstIntPtr size = e->dispatcher(e, effGetChunk, 0, 0, &chunk, 0);
        const std::string before((const char*)chunk, (size_t)size);
        const char* want[2] = {"4 bars", "8 bars"};
        for (int k = 0; k < 2; ++k)
        {
            setp("Length Old", k ? 1.0f : 2.0f / 3.0f); setp("Length", 0.0f);
            size = e->dispatcher(e, effGetChunk, 0, 0, &chunk, 0);
            std::string old((const char*)chunk, (size_t)size);
            const size_t mark = old.find("TSR8"), id = old.find(std::string("\x04") + "bars");
            check(mark != std::string::npos && id != std::string::npos, "the project holds the new mark and the new Length");
            if (mark == std::string::npos || id == std::string::npos) break;
            old = eightBarMaps(old, mark);
            old[mark + 3] = '6'; old[id + 1] = 'x';                    // as it was saved then: the old mark, no new Length
            e->dispatcher(e, effSetChunk, 0, (VstIntPtr)old.size(), (void*)old.data(), 0);
            run(300);
            check(text("Length") == want[k], k ? "an older project with 8 bars loads with 8 bars" : "an older project with 4 bars loads with 4 bars");
        }
        e->dispatcher(e, effSetChunk, 0, (VstIntPtr)before.size(), (void*)before.data(), 0);
        run(200);
    }

    // A style chosen by hand brings its Gate and Long Notes; a recall or an Undo brings back its own.
    {
        const auto pct = [&text](const char* n) { return std::atoi(text(n).c_str()); };
        const float dens = norm("Bass Density"), drumGateFree = norm("Drums Density");
        setp("Fav Edit", 1.0f); press("F1 Remove"); setp("Fav Edit", 0.0f);   // room for one more Fav
        setp("Style", 0.0f);
        setp("Style", 1.0f / 14.0f);   // House
        check(pct("Bass Gate") == 60 && pct("Chords Gate") == 100 && pct("Melody Long Notes") == 25, "House brings its Gate and Long Notes");
        setp("Bass Gate", 0.5f);
        press("Fav Add");
        const float kept = norm("Bass Gate");
        setp("Style", 0.0f);          // Techno
        check(pct("Bass Gate") == 35 && pct("Chords Gate") == 30 && pct("Chords Long Notes") == 0 && pct("Melody Long Notes") == 5, "Techno brings its Gate and Long Notes");
        check(norm("Bass Density") == dens && norm("Drums Density") == drumGateFree, "a style change leaves Density alone");
        setp("Style", 6.0f / 14.0f);   // Reggae/Dub
        check(pct("Bass Gate") == 85 && pct("Chords Gate") == 25, "and so does the next style");
        press("F1 Recall"); run(400);
        check(std::fabs(norm("Style") - 1.0f / 14.0f) < 0.01f && norm("Bass Gate") == kept, "a recalled Fav keeps its own Gate");
        press("Undo"); run(400);
        check(pct("Bass Gate") == 85 && pct("Chords Gate") == 25, "Undo of the recall brings back the knobs as they were");
    }

    // ---- Sections and the chord strip ----
    {
        const auto stop = [] { ti.flags = kVstTempoValid | kVstPpqPosValid; run(250); };
        const auto blank = [&text](const char* n) { const std::string t = text(n); return t.empty() || t == " "; };
        stop();
        check(shows("Section", 5) == 1 && shows("Look Verse", 2) == 1 && shows("Look Chorus", 2) == 0, "Verse is the section by default, and its key is lit");
        setp("Section", 0.6f); run(250);
        check(shows("Look Break", 2) == 1 && shows("Look Verse", 2) == 0, "stopped, a chosen section is taken at once");
        setp("Section", 0.2f); run(250);
        setp("On Bar", 1.0f);
        ppq = std::ceil(ppq / 4.0) * 4.0 + 0.25;                       // just past a bar line
        playBlocks(20);
        e->setParameter(e, ix.at("Section"), 0.4f);
        playBlocks(20);
        {
            bool lit = false, dark = false, stays = true;
            for (int i = 0; i < 30; ++i) { const int look = shows("Look Chorus", 2); lit = lit || look == 2; dark = dark || look == 0; stays = stays && look != 1 && shows("Look Verse", 2) == 1; usleep(40000); }
            check(lit && dark && stays, "playing with On bar, the chosen section blinks and the one that plays stays lit");
        }
        playBlocks(700);                                               // a bar and a little
        check(shows("Look Chorus", 2) == 1 && shows("Look Verse", 2) == 0, "it is taken on the bar line");
        stop();
        setp("Length", 0.4f); setp("Harmony", 0.35f); run(250);
        check(!blank("Chord 1") && !blank("Chord 2") && !blank("Chord 3") && !blank("Chord 4"), "four bars show four chords");
        check(shows("Chord Look", 37) == 5, "stopped, no cell of the chord strip is lit");
        setp("Harmony", 0.0f); run(250);
        check(text("Chord 1") == text("Chord 2") && text("Chord 1") == text("Chord 4") && text("Chord 1").find(' ') == std::string::npos, "with Harmony at 0 every bar shows the same single chord");
        setp("Length", 0.0f); run(250);
        check(!blank("Chord 1") && blank("Chord 2") && blank("Chord 4") && shows("Chord Look", 37) == 0, "one bar shows one chord");
        setp("Length", 0.8f); setp("Harmony", 0.6f);
        ppq = 16.25; playBlocks(30);                                   // bar 5 of 8
        const std::string fifth = text("Chord 1");
        check(shows("Chord Look", 37) == 11, "with eight bars the strip shows the half that plays, and the bar that plays is lit");
        ppq = 0.25; playBlocks(30);
        check(shows("Chord Look", 37) == 6, "and the first half again from the top");
        (void)fifth;
        // A sequence of six bars that loops: Length 8 gives six.
        ti.cycleStartPos = 0.0; ti.cycleEndPos = 24.0;
        ppq = 16.25;
        for (int i = 0; i < 700; ++i)                                  // into bar 6: the new length is taken on the bar line
        {
            ti.flags = kVstTempoValid | kVstPpqPosValid | kVstTransportPlaying | kVstTransportCycleActive | kVstCyclePosValid;
            ti.ppqPos = ppq; e->processReplacing(e, nullptr, outs, 128); ppq += 128 * 120.0 / (60.0 * 44100.0);
        }
        usleep(120000);
        check(text("Bar Now") == "6/6", "a six-bar loop holds Length 8 to six bars");
        check(shows("Chord Look", 37) == 23 && !blank("Chord 2") && blank("Chord 3"), "and the strip shows bars 5 and 6 only, the sixth lit");
        check(text("Length") == "6 bars", "and Length steps back to six, the longest that goes into the loop");
        // Only lengths that go into the loop a whole number of times: the others are stepped over, the way Length was moved.
        const auto loopOf = [&ppq](int loopBars)
        {
            ti.cycleEndPos = 4.0 * loopBars; ppq = 0.25;
            for (int i = 0; i < 40; ++i)
            {
                ti.flags = kVstTempoValid | kVstPpqPosValid | kVstTransportPlaying | kVstTransportCycleActive | kVstCyclePosValid;
                ti.ppqPos = ppq; e->processReplacing(e, nullptr, outs, 128); ppq += 128 * 120.0 / (60.0 * 44100.0);
            }
            usleep(120000);
        };
        setp("Length", 0.4f); usleep(120000);
        check(text("Length") == "2 bars", "in a six-bar loop, down from 6 steps over 4 to 2");
        setp("Length", 0.4f); usleep(120000);
        check(text("Length") == "6 bars", "and up from 2 steps over 4 to 6");
        loopOf(12);
        setp("Length", 0.8f); usleep(120000);
        check(text("Length") == "6 bars", "in a twelve-bar loop 8 does not go: Length comes back to 6");
        setp("Length", 0.4f); usleep(120000);
        check(text("Length") == "4 bars", "and 4 does");
        loopOf(16);
        setp("Length", 0.6f); usleep(120000);
        check(text("Length") == "8 bars", "in a sixteen-bar loop, up from 4 steps over 6 to 8");
        // The loop's length dialled from 4 to 8 passes 5, 6 and 7: Length comes back to where it was put.
        setp("Length", 0.4f); usleep(120000);
        loopOf(4);
        check(text("Length") == "4 bars", "four bars in a four-bar loop");
        loopOf(5);
        check(text("Length") == "1 bar", "a five-bar loop only takes one bar");
        loopOf(6);
        check(text("Length") == "2 bars", "a six-bar loop takes two of the four");
        loopOf(7);
        check(text("Length") == "1 bar", "seven bars, one again");
        loopOf(8);
        check(text("Length") == "4 bars", "and at eight Length is back on the four it was put on");
        // A loop the host reports a hair short of its bars (a tempo whose beats are not whole samples) counts as those bars.
        loopOf(4); ti.cycleEndPos = 15.9993;
        for (int i = 0; i < 40; ++i)
        {
            ti.flags = kVstTempoValid | kVstPpqPosValid | kVstTransportPlaying | kVstTransportCycleActive | kVstCyclePosValid;
            ti.ppqPos = ppq; e->processReplacing(e, nullptr, outs, 128); ppq += 128 * 120.0 / (60.0 * 44100.0);
        }
        usleep(120000);
        check(text("Length") == "4 bars", "a four-bar loop reported a hair short still takes four bars");
        loopOf(6);
        setp("Length", 0.6f); usleep(120000);
        check(text("Length") == "6 bars", "back in a six-bar loop, 6 can be chosen");
        ti.cycleEndPos = 0.0; playBlocks(700);
        check(text("Length") == "6 bars" && text("Bar Now").find("/6") != std::string::npos, "without a loop Length stays where it was put");
        setp("Length", 0.8f); playBlocks(700);
        check(text("Bar Now").find("/8") != std::string::npos, "and eight bars can be chosen again");
        // Sixteen bars: the strip shows four bars at a time, and a loop of eight bars does not take them.
        setp("Length", 1.0f); playBlocks(700);
        check(text("Length") == "16 bars" && text("Bar Now").find("/16") != std::string::npos, "sixteen bars can be chosen");
        ppq = 36.25; playBlocks(30);                                   // bar 10 of 16
        check(text("Bar Now") == "10/16" && shows("Chord Look", 37) == 30 && !blank("Chord 4"), "in bar 10 the strip shows bars 9 to 12, the second lit");
        ppq = 60.25; playBlocks(30);                                   // bar 16
        check(text("Bar Now") == "16/16" && shows("Chord Look", 37) == 37, "in bar 16 it shows bars 13 to 16, the last lit");
        loopOf(8);
        check(text("Length") == "8 bars", "a loop of eight bars holds Length 16 to eight");
        loopOf(32);
        check(text("Length") == "16 bars", "and a loop of thirty-two takes it again");
        ti.cycleEndPos = 0.0; playBlocks(700);
        setp("Length", 0.8f); playBlocks(700);
        stop();
        setp("Length", 0.4f); setp("Harmony", 0.35f);
        setp("Section", 0.6f); run(250);
        press("F1 Recall"); run(400);
        check(shows("Section", 5) == 3, "a recalled Fav leaves the section where it is");
        setp("Section", 0.2f);
    }

    // ---- The wait key and the note displays ----
    {
        const auto stop = [] { ti.flags = kVstTempoValid | kVstPpqPosValid; run(250); };
        const auto grid = [&shows](const char* track) { int lit = 0; for (int col = 1; col <= 16; ++col) for (char nib = 'a'; nib <= 'd'; ++nib) { const std::string n = std::string(track) + " Grid " + std::to_string(col) + nib; if (ix.count(n)) lit += shows(n.c_str(), 15) != 0; } return lit; };
        stop();
        setp("On Bar", 1.0f); setp("On Phrase", 0.0f); run(200);
        check(shows("Wait Look", 2) == 1, "On bar is the wait mode by default");
        press("Wait Key"); run(200);
        check(shows("Wait Look", 2) == 2 && norm("On Bar") > 0.5f && norm("On Phrase") > 0.5f, "the wait key goes to On phrase");
        press("Wait Key"); run(200);
        check(shows("Wait Look", 2) == 0 && norm("On Bar") < 0.5f && norm("On Phrase") < 0.5f, "then to Now");
        press("Wait Key"); run(200);
        check(shows("Wait Look", 2) == 1 && norm("On Bar") > 0.5f && norm("On Phrase") < 0.5f, "then back to On bar");
        // On phrase: four bars, a section chosen in bar 1 is still waiting in bar 2 and has landed in bar 5.
        setp("Length", 0.4f); setp("Section", 0.2f); run(250);
        press("Wait Key"); run(200);
        ppq = 16.25; playBlocks(20);
        e->setParameter(e, ix.at("Section"), 0.4f);
        playBlocks(700);                                               // into bar 2
        check(shows("Look Chorus", 2) != 1 && shows("Look Verse", 2) == 1, "with On phrase a section does not land on the next bar line");
        playBlocks(2200);                                              // past bar 4
        check(shows("Look Chorus", 2) == 1, "it lands at the start of the pattern");
        check(text("Bar Now").find("/4") != std::string::npos, "the bar readout counts the pattern's four bars");
        stop();
        press("Wait Key"); press("Wait Key"); run(200);                // back to On bar
        check(shows("Wait Look", 2) == 1, "the wait key is back on On bar");
        // A track's On switch is taken at once when stopped or with Now, with On bar on the bar line, with On phrase
        // every four bars (two in a two-bar pattern),
        // and its key blinks until then. On Look: +1 the key is lit, +2 the track plays.
        check(shows("Bass On Look", 3) == 3, "a track that is on shows a lit key");
        setp("Bass On", 0.0f); run(200);
        check(shows("Bass On Look", 3) == 0, "stopped, a track is switched off at once");
        setp("Bass On", 1.0f); run(200);
        check(shows("Bass On Look", 3) == 3, "and on again at once");
        ppq = 16.25; playBlocks(20);
        e->setParameter(e, ix.at("Bass On"), 0.0f);
        playBlocks(300);                                               // still in the bar
        {
            bool lit = false, dark = false, plays = true;
            for (int i = 0; i < 30; ++i) { const int look = shows("Bass On Look", 3); lit = lit || look == 3; dark = dark || look == 2; plays = plays && look >= 2; usleep(40000); }
            check(plays, "playing with On bar, a track switched off goes on playing to the bar line");
            check(lit && dark, "and its key blinks meanwhile");
        }
        playBlocks(700);                                               // past the bar line
        check(shows("Bass On Look", 3) == 0, "it is off from the bar line on");
        press("Wait Key"); run(200);                                   // On phrase: four bars
        ppq = 16.25; playBlocks(20);
        e->setParameter(e, ix.at("Bass On"), 1.0f);
        playBlocks(300);
        check(shows("Bass On Look", 3) < 2, "with On phrase a track switched on waits too");
        playBlocks(700);                                               // into bar 2
        check(shows("Bass On Look", 3) < 2, "and not for the next bar line");
        playBlocks(2200);                                              // past bar 4
        check(shows("Bass On Look", 3) == 3, "it comes in after four bars");
        e->setParameter(e, ix.at("Bass On"), 0.0f);
        playBlocks(800);
        check(shows("Bass On Look", 3) >= 2, "switched off, it plays on past the bar line");
        playBlocks(1800);                                              // past bar 8
        check(shows("Bass On Look", 3) == 0, "and stops after four bars");
        stop();
        setp("Length", 0.2f); run(250);                               // two bars
        ppq = 16.25; playBlocks(20);
        e->setParameter(e, ix.at("Bass On"), 1.0f);
        playBlocks(700);                                               // into bar 2
        check(shows("Bass On Look", 3) < 2, "with On phrase and two bars a track waits past the bar line");
        playBlocks(700);                                               // into bar 3
        check(shows("Bass On Look", 3) == 3, "and comes in after two bars");
        stop();
        setp("Length", 0.4f); run(250);
        ppq = 16.25; playBlocks(20);
        press("Wait Key"); run(200);                                   // Now
        e->setParameter(e, ix.at("Bass On"), 0.0f);
        playBlocks(5);
        check(shows("Bass On Look", 3) == 0, "with Now a track goes off at once while playing");
        e->setParameter(e, ix.at("Bass On"), 1.0f);
        playBlocks(5);
        check(shows("Bass On Look", 3) == 3, "with Now a track comes on at once while playing");
        stop();
        press("Wait Key"); run(200);                                   // back to On bar
        check(shows("Wait Look", 2) == 1, "and the wait key is on On bar again");
        // ---- The tempo window: the host tempo, and whether it suits the style (BPM Look: style * 3 + 0 fits, 1 slow, 2 fast) ----
        {
            const float styleWas = norm("Style");
            setp("Style", 2.0f / 14.0f); ti.tempo = 90; run(250);         // Hip-hop, 80 to 100
            check(shows("BPM Look", 44) == 6 && text("BPM Fits") == "90" && text("BPM Off") == " ", "a tempo inside the style's range reads as fitting");
            ti.tempo = 110; run(250);
            check(shows("BPM Look", 44) == 8 && text("BPM Off") == "110" && text("BPM Fits") == " ", "above the range it reads as too fast");
            ti.tempo = 72; run(250);
            check(shows("BPM Look", 44) == 7 && text("BPM Off") == "72", "below the range it reads as too slow");
            setp("Style", 3.0f / 14.0f); ti.tempo = 87; run(250);         // Drum+Bass, 165 to 178
            check(shows("BPM Look", 44) == 9 && text("BPM Fits") == "87", "half time counts as fitting");
            setp("Style", 6.0f / 14.0f); ti.tempo = 150; run(250);        // Reggae/Dub, 65 to 90
            check(shows("BPM Look", 44) == 18 && text("BPM Fits") == "150", "and so does double time");
            ti.tempo = 120; setp("Style", styleWas); run(250);
        }
        // ---- The slots A to F: Store then a slot keeps the state there, a slot alone brings its state back ----
        {
            const auto looks = [&shows] { std::string l; for (char c = 'A'; c <= 'C'; ++c) l += (char)('0' + shows((std::string("Slot Look ") + c).c_str(), 3)); return l; };
            check(looks() == "222", "the three slots start empty");
            const auto s1 = state();
            press("Slot C"); run(200);
            check(state() == s1 && looks() == "222", "an empty slot recalls nothing");
            press("Slot Store");
            {
                bool lit = false, dark = false;
                for (int i = 0; i < 30; ++i) { const int look = shows("Slot Store Look", 1); lit = lit || look == 1; dark = dark || look == 0; usleep(40000); }
                check(lit && dark && norm("Slot Store") < 0.5f, "Store blinks while it waits for a slot");
            }
            press("Slot B"); run(200);
            check(looks() == "212" && shows("Slot Store Look", 1) == 0, "the slot pressed after Store takes the state, and is the one that plays");
            press("Generate"); run(200);
            const auto s2 = state();
            check(s2 != s1 && looks() == "202", "after a re-roll the slot still holds its state but no longer plays");
            press("Slot Store"); press("Slot A"); run(200);
            check(looks() == "102", "a second state goes into another slot");
            press("Slot B"); run(300);
            check(state() == s1 && looks() == "012", "a slot pressed alone brings its state back");
            press("Undo"); run(300);
            check(state() == s2, "Undo goes back to what played before the slot");
            press("Slot Store"); press("Slot Store"); press("Slot C"); run(200);
            check(looks()[2] == '2', "Store pressed twice lets go: the next slot key stores nothing");
            press("Slot Store"); press("Slot B"); run(200);       // over what B held
            press("Slot A"); run(300);
            press("Generate"); run(200);
            press("Slot B"); run(300);
            check(state() == s2 && looks() == "012", "Store over a filled slot replaces what it held");
            // Saved with the project.
            void* chunk = nullptr;
            const VstIntPtr size = e->dispatcher(e, effGetChunk, 0, 0, &chunk, 0);
            const std::vector<char> saved((const char*)chunk, (const char*)chunk + size);
            press("Slot Store"); press("Slot C"); run(200);
            check(looks()[2] != '2', "a slot filled after the save");
            e->dispatcher(e, effSetChunk, 0, (VstIntPtr)saved.size(), (void*)saved.data(), 0); run(400);
            check(looks() == "002", "the slots come back with the project, none of them playing");
            press("Generate"); run(200);
            press("Slot B"); run(300);
            check(state() == s2, "and a loaded slot still recalls its state");
            // Playing with On bar: a slot waits for the bar line and blinks until then.
            ppq = 16.25; playBlocks(20);
            e->setParameter(e, ix.at("Slot A"), 1.0f);
            usleep(80000);                                             // the worker sees the key
            playBlocks(300);
            {
                bool lit = false, dark = false;
                for (int i = 0; i < 30; ++i) { const int look = shows("Slot Look A", 3); lit = lit || look == 3; dark = dark || look == 0; usleep(40000); }
                check(lit && dark && looks()[1] == '1', "playing with On bar, a slot waits and blinks, and the one that plays stays lit");
            }
            playBlocks(700);
            check(looks() == "102", "it is taken on the bar line");
            stop();
        }
        setp("Section", 0.4f); run(300);
        check(grid("Drums") > 0 && grid("Bass") > 0 && grid("Chords") > 0 && grid("Melody") > 0, "the note displays show notes on all four tracks");
        setp("Section", 0.6f); run(300);                               // Break: no bass, no kick
        check(grid("Bass") == 0 && grid("Chords") > 0, "in a Break the Bass display is empty");
        setp("Section", 1.0f); run(300);                               // Drop: no tune
        check(shows("Section", 5) == 5 && shows("Look Drop", 2) == 1 && shows("Look Break", 2) == 0, "Drop is the last section, and its key is lit");
        check(grid("Melody") == 0 && grid("Drums") > 0 && grid("Bass") > 0 && grid("Chords") > 0, "in a Drop the Melody display is empty and the others are not");
        setp("Section", 0.8f); run(300);                               // Build
        check(shows("Look Build", 2) == 1 && shows("Look Drop", 2) == 0, "Build lights its own key");
        check(grid("Drums") > 0 && grid("Bass") > 0 && grid("Chords") > 0 && grid("Melody") > 0, "in a Build all four tracks play");
        setp("Section", 0.2f); run(300);
        // ---- The counter-melody: a second voice of Melody, shown in its display while it is on ----
        {
            const auto under = [&] { int n = 0; for (int col = 1; col <= 16; ++col) for (char nib = 'a'; nib <= 'd'; ++nib) { char name[32]; std::snprintf(name, sizeof name, "Counter Grid %d%c", col, nib); n += shows(name, 15); } return n; };
            const auto bits = [&](const char* what, int col, char nib) { char name[32]; std::snprintf(name, sizeof name, "%s Grid %d%c", what, col, nib); return shows(name, 15); };
            check(norm("Counter On") < 0.5f && under() == 0, "the counter-melody starts off, and the Melody display shows none");
            check(text("Counter Channel") == "8", "it is sent on channel 8 unless told otherwise");
            setp("Counter On", 1.0f); run(300);
            check(under() > 0, "switched on, its notes show in the Melody display");
            bool clash = false;
            for (int col = 1; col <= 16; ++col) for (char nib = 'a'; nib <= 'd'; ++nib) clash = clash || (bits("Melody", col, nib) & bits("Counter", col, nib));
            check(!clash && grid("Melody") > 0, "never on a dot the Melody lights");
            press("Counter Channel +");
            check(text("Counter Channel") == "9" && norm("Counter Channel +") < 0.5f, "its + key moves the channel and goes out again");
            press("Counter Channel -");
            check(text("Counter Channel") == "8", "and its - key moves it back");
            check(text("Counter Density") == "60", "its Density starts at 60");
            // Its notes over the whole pattern: each bar is played for a moment and the display read, and a note is a
            // dot with none before it on its row. One bar alone can show as many at 0 as at 100, where the tune leaves
            // a single 1/8 free.
            const auto notes = [&] {
                const auto flags = ti.flags;
                const double pos = ti.ppqPos;
                int n = 0, total = 1;
                ti.flags = kVstTempoValid | kVstPpqPosValid | kVstTransportPlaying;
                for (int bar = 0; bar < total && bar < 16; ++bar)
                {
                    for (int i = 0; i < 40; ++i) { ti.ppqPos = bar * 4.0 + 0.5 + i * 128 * 120.0 / (60.0 * 44100.0); e->processReplacing(e, nullptr, outs, 128); }
                    usleep(150000);                                    // let the worker show it
                    const std::string now = text("Bar Now");
                    total = std::atoi(now.substr(now.find('/') + 1).c_str());
                    for (int col = 1; col <= 16; ++col)
                        for (char nib = 'a'; nib <= 'd'; ++nib)
                            for (int v = bits("Counter", col, nib) & ~(col > 1 ? bits("Counter", col - 1, nib) : 0); v; v &= v - 1) ++n;
                }
                ti.flags = flags; ti.ppqPos = pos;
                run(300);
                return n;
            };
            const int tune = grid("Melody");
            setp("Counter Density", 0.0f); run(600);
            const int few = notes();
            setp("Counter Density", 1.0f); run(600);
            const int many = notes();
            check(many > few && few > 0, ("its Density sets how many notes it plays: " + std::to_string(few) + ", then " + std::to_string(many)).c_str());
            run(600);
            check(grid("Melody") == tune, "and leaves the Melody as it is");
            setp("Counter Density", 0.6f); run(600);
            setp("Section", 0.0f); run(300);                           // Intro: no tune
            check(grid("Melody") == 0 && under() == 0, "where the Melody is silent, so is its counter-melody");
            setp("Section", 0.2f); run(300);
            setp("Counter On", 0.0f); run(300);
            check(under() == 0 && grid("Melody") > 0, "switched off, they go and the Melody stays");
            // There is no Mode any more: a track saved as Drone plays as a loop.
            const auto all = [&] { std::string v; for (int col = 1; col <= 16; ++col) for (char nib = 'a'; nib <= 'd'; ++nib) v += (char)('a' + bits("Melody", col, nib)); return v; };
            const std::string loop = all();
            setp("Melody Mode", 1.0f); run(300);
            check(all() == loop, "Mode set to Drone changes nothing on Melody");
            setp("Melody Mode", 0.0f); run(300);
            const auto chordDots = [&] { std::string v; for (int col = 1; col <= 16; ++col) for (char nib = 'a'; nib <= 'd'; ++nib) v += (char)('a' + bits("Chords", col, nib)); return v; };
            const std::string chordLoop = chordDots();
            setp("Chords Mode", 1.0f); run(300);
            check(chordDots() == chordLoop, "nor on Chords");
            setp("Chords Mode", 0.0f); run(300);
            const std::string bassLoop = [&] { std::string v; for (int col = 1; col <= 16; ++col) for (char nib = 'a'; nib <= 'd'; ++nib) v += (char)('a' + bits("Bass", col, nib)); return v; }();
            setp("Bass Mode", 1.0f); run(300);
            const std::string bassDrone = [&] { std::string v; for (int col = 1; col <= 16; ++col) for (char nib = 'a'; nib <= 'd'; ++nib) v += (char)('a' + bits("Bass", col, nib)); return v; }();
            check(bassDrone == bassLoop, "nor on Bass");
            setp("Bass Mode", 0.0f); run(300);
        }
        // ---- The sub: a second voice of Bass, on a channel of its own ----
        {
            check(norm("Sub On") < 0.5f && text("Sub Channel") == "6" && text("Sub Follow") == "50", "the sub starts off, on channel 6, Follow at 50");
            const auto bits = [&](const char* what, int col, char nib) { char name[32]; std::snprintf(name, sizeof name, "%s Grid %d%c", what, col, nib); return shows(name, 15); };
            const auto under = [&] { int n = 0; for (int col = 1; col <= 16; ++col) for (char nib = 'a'; nib <= 'd'; ++nib) n += bits("Sub", col, nib) != 0; return n; };
            const int before = grid("Bass");
            check(under() == 0, "and the Bass display shows none of it");
            setp("Sub On", 1.0f); run(300);
            check(under() > 0 && grid("Bass") > 0, "switched on, its notes show in the Bass display");
            bool clash = false;
            for (int col = 1; col <= 16; ++col) for (char nib = 'a'; nib <= 'd'; ++nib) clash = clash || (bits("Bass", col, nib) & bits("Sub", col, nib));
            check(!clash, "never on a dot the Bass lights");
            setp("Sub Follow", 0.0f); run(600);
            const int held = under();
            setp("Sub Follow", 1.0f); run(600);
            check(text("Sub Follow") == "100" && held > 0 && under() > 0, "Follow moved, the sub still shows at both ends");
            setp("Sub Follow", 0.5f); run(600);
            press("Sub Channel +");
            check(text("Sub Channel") == "7" && norm("Sub Channel +") < 0.5f, "its + key moves the channel and goes out again");
            press("Sub Channel -");
            check(text("Sub Channel") == "6", "and its - key moves it back");
            setp("Sub On", 0.0f); run(300);
            check(under() == 0 && grid("Bass") == before, "switched off, the Bass display is as it was");
        }
        // ---- The strum: a second voice of Chords, on a channel of its own ----
        {
            check(norm("Strum On") < 0.5f && text("Strum Channel") == "7", "the strum starts off, on channel 7");
            const auto tick = [&](int col) { return shows(("Strum Tick " + std::to_string(col)).c_str(), 2); };
            const auto ticks = [&] { int n = 0; for (int col = 1; col <= 16; ++col) n += tick(col) != 0; return n; };
            const auto foot = [&] { int n = 0; for (int col = 1; col <= 16; ++col) n += shows(("Chords Grid " + std::to_string(col) + "a").c_str(), 15) & 1; return n; };
            const int before = grid("Chords");
            check(ticks() == 0, "and the Chords display shows no stroke");
            setp("Strum On", 1.0f); run(300);
            const int strokes = ticks();
            check(strokes > 0 && grid("Chords") > 0, "switched on, its strokes show along the foot of the Chords display");
            check(foot() == 0, "and the chords leave that row to them");
            press("Strum Channel +");
            check(text("Strum Channel") == "8" && norm("Strum Channel +") < 0.5f, "its + key moves the channel and goes out again");
            press("Strum Channel -");
            check(text("Strum Channel") == "7", "and its - key moves it back");
            check(text("Strum Spread") == "12", "its Spread starts at 12 ms");
            setp("Strum Spread", 1.0f); run(300);
            check(text("Strum Spread") == "60" && ticks() == strokes, "and goes up to 60, with the strokes shown as they were");
            setp("Strum Spread", 0.2f); run(300);
            setp("Strum On", 0.0f); run(300);
            check(ticks() == 0 && grid("Chords") == before, "switched off, the Chords display is as it was");
        }
    }

    e->dispatcher(e, effMainsChanged, 0, 0, nullptr, 0);
    e->dispatcher(e, effClose, 0, 0, nullptr, 0);
    std::printf("%d failures\n", failures);
    return failures ? 1 : 0;
}
