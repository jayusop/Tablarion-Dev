// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 the Tablarion contributors. See LICENSE.
// Tests for the GM MIDI module (SongEngine with no score / MIDI module mode).
//
//   MidiModuleTest [sf2]                          run the checks (exit code 0 = all passed)
//   MidiModuleTest --score <file.gp5> [sf2]       also check that score playback and live-track MIDI still work
//   MidiModuleTest --render <in.mid> <out.wav> [sf2]   render a Standard MIDI File through the module
//   MidiModuleTest --write-gm <out.mid>           write a GM test song (GS reset, 15 instruments + drums on ch 10)
#include <juce_audio_formats/juce_audio_formats.h>
#include "../Source/IO/GPReader.h"
#include "../Source/Engine/SongEngine.h"
#include "../Source/Engine/MidiModule.h"
#include "../Source/Engine/SoundFont.h"

namespace
{
constexpr float kSr = 48000.0f;
constexpr int kBlock = 512;
int failures = 0;

void check (bool ok, const juce::String& what)
{
    printf ("  [%s] %s\n", ok ? "ok" : "FAIL", what.toRawUTF8());
    if (! ok) ++failures;
}

float dB (float x) { return 20.0f * std::log10 (x + 1.0e-9f); }

/** A SongEngine plus a timeline of MIDI messages, rendered block by block. */
struct Rig
{
    tc::EngineControls controls;
    std::unique_ptr<tc::SongEngine> engine;
    std::vector<std::pair<int, juce::MidiMessage>> pending; // sample position, message
    juce::AudioBuffer<float> out;
    int rendered = 0;

    Rig (std::shared_ptr<const tc::SoundFont> sf, std::shared_ptr<const tc::Score> score = {},
         std::shared_ptr<const tc::CompiledSong> song = {})
    {
        const auto mode = sf ? tc::SoundMode::Hybrid : tc::SoundMode::Modeled;
        engine = std::make_unique<tc::SongEngine> (score, song, sf, mode, controls, kSr, kBlock);
    }

    void at (double sec, const juce::MidiMessage& m) { pending.emplace_back ((int) (sec * kSr), m); }

    /** Renders until `sec`; returns the rendered audio of this call. */
    void renderTo (double sec)
    {
        const int total = (int) (sec * kSr);
        std::stable_sort (pending.begin(), pending.end(), [] (auto& a, auto& b) { return a.first < b.first; });
        out.setSize (2, total, true, true);
        while (rendered < total)
        {
            const int n = std::min (kBlock, total - rendered);
            juce::MidiBuffer mb;
            for (auto& [pos, m] : pending)
                if (pos >= rendered && pos < rendered + n) mb.addEvent (m, pos - rendered);
            engine->process (out.getWritePointer (0, rendered), out.getWritePointer (1, rendered), n, &mb, nullptr);
            rendered += n;
        }
    }

    float rms (double from, double to) const
    {
        const int a = (int) (from * kSr), b = std::min (out.getNumSamples(), (int) (to * kSr));
        if (b <= a) return 0.0f;
        return std::max (out.getRMSLevel (0, a, b - a), out.getRMSLevel (1, a, b - a));
    }
    float peak (double from, double to) const
    {
        const int a = (int) (from * kSr), b = std::min (out.getNumSamples(), (int) (to * kSr));
        return b > a ? out.getMagnitude (a, b - a) : 0.0f;
    }
    bool finite() const
    {
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < out.getNumSamples(); ++i)
                if (! std::isfinite (out.getSample (c, i))) return false;
        return true;
    }
};

juce::MidiMessage gsReset()
{
    const juce::uint8 d[] = { 0x41, 0x10, 0x42, 0x12, 0x40, 0x00, 0x7F, 0x00, 0x41 };
    return juce::MidiMessage::createSysExMessage (d, (int) sizeof (d));
}

juce::MidiMessage gmOn()
{
    const juce::uint8 d[] = { 0x7E, 0x7F, 0x09, 0x01 };
    return juce::MidiMessage::createSysExMessage (d, (int) sizeof (d));
}

// GM test program per MIDI channel (index 0 = channel 1). Channel 10 is the drum kit.
const int kPrograms[16] = { 0, 25, 33, 48, 56, 65, 73, 81, 30, -1, 4, 19, 11, 40, 89, 24 };
const char* kNames[16] = { "Acoustic Grand", "Steel Guitar", "Finger Bass", "String Ens.", "Trumpet", "Alto Sax",
                           "Flute", "Saw Lead", "Distortion Gtr", "Drums", "E.Piano", "Church Organ",
                           "Vibraphone", "Violin", "Warm Pad", "Nylon Guitar" };

/** Every channel plays in its own 0.5 s slot; checks each slot is audible and reports the instrument used. */
void testAllChannels (std::shared_ptr<const tc::SoundFont> sf)
{
    printf ("All 16 channels (%s):\n", sf ? "Hybrid, SoundFont" : "Modeled");
    Rig r (sf);
    r.at (0.0, gsReset());
    for (int ch = 1; ch <= 16; ++ch)
        if (kPrograms[ch - 1] >= 0) r.at (0.0, juce::MidiMessage::programChange (ch, kPrograms[ch - 1]));
    for (int ch = 1; ch <= 16; ++ch)
    {
        const double t0 = 0.1 + (ch - 1) * 0.6;
        if (ch == 10)
            for (auto [k, dt] : { std::pair { 36, 0.0 }, { 42, 0.125 }, { 38, 0.25 }, { 42, 0.375 } })
            {
                const double t = t0 + dt;
                r.at (t, juce::MidiMessage::noteOn (ch, k, (juce::uint8) 110));
                r.at (t + 0.1, juce::MidiMessage::noteOff (ch, k));
            }
        else
        {
            const int note = (ch == 3) ? 40 : (ch == 2 || ch == 9 || ch == 16) ? 52 : 60;
            r.at (t0, juce::MidiMessage::noteOn (ch, note, (juce::uint8) 100));
            r.at (t0, juce::MidiMessage::noteOn (ch, note + 7, (juce::uint8) 100));
            r.at (t0 + 0.4, juce::MidiMessage::noteOff (ch, note));
            r.at (t0 + 0.4, juce::MidiMessage::noteOff (ch, note + 7));
        }
    }
    r.renderTo (0.1 + 16 * 0.6 + 1.0);
    check (r.finite(), "output is finite");
    for (int ch = 1; ch <= 16; ++ch)
    {
        const double t0 = 0.1 + (ch - 1) * 0.6;
        const float lvl = r.rms (t0, t0 + 0.45);
        auto& mod = r.engine->midiModule();
        check (lvl > 0.003f, juce::String::formatted ("ch %2d %-15s prog %3d -> %-16s rms %6.1f dB", ch, kNames[ch - 1],
                                                       mod.program (ch - 1), mod.engineName (ch - 1).toRawUTF8(), dB (lvl)));
    }
}

void testControllers()
{
    printf ("Controllers and resets:\n");
    {   // CC7 = 0 silences a channel, GS reset brings it back
        Rig r (nullptr);
        r.at (0.0, juce::MidiMessage::programChange (1, 48));
        r.at (0.0, juce::MidiMessage::controllerEvent (1, 7, 0));
        r.at (0.1, juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100));
        r.at (0.6, juce::MidiMessage::noteOff (1, 60));
        r.at (1.5, gsReset());
        r.at (1.6, juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100));
        r.at (2.1, juce::MidiMessage::noteOff (1, 60));
        r.renderTo (2.5);
        check (r.peak (0.0, 1.4) < 1.0e-5f, juce::String::formatted ("CC7=0 silences the channel (peak %.1f dB)", dB (r.peak (0.0, 1.4))));
        check (r.rms (1.6, 2.1) > 0.003f, juce::String::formatted ("GS reset restores volume (rms %.1f dB)", dB (r.rms (1.6, 2.1))));
        check (r.engine->midiModule().program (0) == 0, "GS reset returns the channel to program 0");
    }
    {   // CC7 scales level, CC10 pans
        Rig r (nullptr);
        r.at (0.0, juce::MidiMessage::programChange (1, 81));
        r.at (0.0, juce::MidiMessage::controllerEvent (1, 10, 0));
        r.at (0.0, juce::MidiMessage::controllerEvent (1, 91, 0)); // no reverb send, so nothing reaches the right side
        r.at (0.1, juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100));
        r.at (0.7, juce::MidiMessage::controllerEvent (1, 7, 50));
        r.at (1.3, juce::MidiMessage::noteOff (1, 60));
        r.renderTo (1.5);
        const int a = (int) (0.2 * kSr), len = (int) (0.4 * kSr);
        const float left = r.out.getRMSLevel (0, a, len), right = r.out.getRMSLevel (1, a, len);
        check (left > 0.003f && right < left * 0.01f, juce::String::formatted ("CC10=0 pans hard left (L %.1f dB, R %.1f dB)", dB (left), dB (right)));
        const float loud = r.rms (0.2, 0.6), soft = r.rms (0.8, 1.2);
        // (50/100)^2 = -12 dB at the fader; the master glue compressor gives some of that back
        check (soft < loud * 0.5f && soft > 0.0f, juce::String::formatted ("CC7 100 -> 50 lowers the level (%.1f -> %.1f dB)", dB (loud), dB (soft)));
    }
    {   // sustain pedal holds released notes until the pedal goes up
        Rig r (nullptr);
        r.at (0.0, juce::MidiMessage::programChange (1, 48));
        r.at (0.05, juce::MidiMessage::controllerEvent (1, 64, 127));
        r.at (0.1, juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100));
        r.at (0.3, juce::MidiMessage::noteOff (1, 60));
        r.at (1.2, juce::MidiMessage::controllerEvent (1, 64, 0));
        r.renderTo (4.0);
        check (r.rms (0.9, 1.15) > 0.003f, juce::String::formatted ("CC64 holds the note after note-off (rms %.1f dB)", dB (r.rms (0.9, 1.15))));
        check (r.rms (3.5, 4.0) < r.rms (0.9, 1.15) * 0.05f, juce::String::formatted ("pedal up releases it (rms %.1f dB)", dB (r.rms (3.5, 4.0))));
    }
    {   // CC120 all sound off / CC123 all notes off
        Rig r (nullptr);
        r.at (0.0, juce::MidiMessage::programChange (1, 89));
        r.at (0.0, juce::MidiMessage::programChange (2, 48));
        r.at (0.1, juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100));
        r.at (0.1, juce::MidiMessage::noteOn (2, 64, (juce::uint8) 100));
        r.at (1.0, juce::MidiMessage::allSoundOff (1));
        r.at (1.0, juce::MidiMessage::allNotesOff (2));
        r.renderTo (5.0);
        check (r.rms (0.5, 0.9) > 0.003f, "notes sound before CC120/CC123");
        check (r.peak (4.0, 5.0) < 1.0e-3f, juce::String::formatted ("CC120 + CC123 silence both channels (peak %.1f dB)", dB (r.peak (4.0, 5.0))));
    }
    {   // pitch bend: +2 semitones raises the pitch
        auto zc = [] (const Rig& r, double from, double to) // autocorrelation pitch estimate, 150..400 Hz
        {
            const int a = (int) (from * kSr), len = (int) ((to - from) * kSr);
            const float* x = r.out.getReadPointer (0, a);
            int bestLag = 0; double best = -1.0;
            for (int lag = (int) (kSr / 400.0f); lag <= (int) (kSr / 150.0f); ++lag)
            {
                double c = 0.0, e = 1.0e-12;
                for (int i = 0; i + lag < len; ++i) { c += x[i] * x[i + lag]; e += x[i + lag] * x[i + lag]; }
                if (c / e > best) { best = c / e; bestLag = lag; }
            }
            return bestLag > 0 ? kSr / (float) bestLag : 0.0f;
        };
        Rig r (nullptr);
        r.at (0.0, juce::MidiMessage::programChange (1, 73)); // flute
        r.at (0.1, juce::MidiMessage::noteOn (1, 57, (juce::uint8) 100));
        r.at (0.8, juce::MidiMessage::pitchWheel (1, 16383));
        r.at (1.6, juce::MidiMessage::noteOff (1, 57));
        r.renderTo (1.8);
        const float f0 = zc (r, 0.3, 0.75), f1 = zc (r, 1.0, 1.5);
        const float ratio = f1 / std::max (1.0f, f0);
        check (ratio > 1.06f && ratio < 1.2f, juce::String::formatted ("pitch bend +2 st raises the pitch (%.0f -> %.0f Hz, ratio %.3f, want 1.122)", f0, f1, ratio));
    }
    {   // GM on SysEx also resets; program change persists until then
        Rig r (nullptr);
        r.at (0.0, juce::MidiMessage::programChange (3, 33));
        r.renderTo (0.1);
        check (r.engine->midiModule().program (2) == 33, "program change sets the channel program");
        r.at (0.2, gmOn());
        r.renderTo (0.3);
        check (r.engine->midiModule().program (2) == 0, "GM on SysEx resets the program");
    }
    {   // a program change mid-note: the old note still gets its note-off
        Rig r (nullptr);
        r.at (0.0, juce::MidiMessage::programChange (1, 48));
        r.at (0.1, juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100));
        r.at (0.3, juce::MidiMessage::programChange (1, 0));
        r.at (0.5, juce::MidiMessage::noteOff (1, 60));
        r.renderTo (4.0);
        check (r.peak (3.5, 4.0) < 1.0e-3f, juce::String::formatted ("note-off after a program change releases the old note (peak %.1f dB)", dB (r.peak (3.5, 4.0))));
    }
}

void testScore (const juce::File& file, std::shared_ptr<const tc::SoundFont> sf)
{
    printf ("Score: %s\n", file.getFileName().toRawUTF8());
    juce::String err;
    std::shared_ptr<const tc::Score> score (tc::loadGuitarPro (file, err));
    if (! score) { check (false, "load score: " + err); return; }
    tc::CompileOptions co;
    std::shared_ptr<const tc::CompiledSong> song (tc::compileScore (*score, co));

    {   // playback still works and the module stays silent without MIDI
        Rig r (sf, score, song);
        r.engine->play();
        r.renderTo (6.0);
        check (r.rms (0.0, 6.0) > 0.003f, juce::String::formatted ("score playback is audible (rms %.1f dB)", dB (r.rms (0.0, 6.0))));
        check (! r.engine->usesMidiModule(), "MIDI goes to the live track when a score is loaded");
    }
    {   // live MIDI plays the selected track, on any channel (as before)
        Rig r (sf, score, song);
        r.at (0.1, juce::MidiMessage::noteOn (5, 64, (juce::uint8) 100));
        r.at (0.6, juce::MidiMessage::noteOff (5, 64));
        r.renderTo (1.0);
        check (r.rms (0.1, 0.6) > 0.001f, juce::String::formatted ("live MIDI plays track 0 (rms %.1f dB)", dB (r.rms (0.1, 0.6))));
    }
    {   // MIDI module option on: channel 10 plays drums even with a score loaded
        Rig r (sf, score, song);
        r.controls.midiModule = true;
        r.at (0.1, juce::MidiMessage::noteOn (10, 38, (juce::uint8) 110));
        r.renderTo (0.6);
        check (r.engine->usesMidiModule(), "MIDI module option routes MIDI to the module");
        check (r.rms (0.1, 0.4) > 0.003f, juce::String::formatted ("module drums sound with a score loaded (rms %.1f dB)", dB (r.rms (0.1, 0.4))));
    }
}

int renderMidiFile (const juce::File& in, const juce::File& outFile, std::shared_ptr<const tc::SoundFont> sf)
{
    juce::FileInputStream fis (in);
    juce::MidiFile mf;
    if (! fis.openedOk() || ! mf.readFrom (fis)) { printf ("cannot read %s\n", in.getFullPathName().toRawUTF8()); return 1; }
    mf.convertTimestampTicksToSeconds();
    Rig r (sf);
    double end = 0.0;
    int perChannel[17] = {};
    for (int t = 0; t < mf.getNumTracks(); ++t)
        for (auto* ev : *mf.getTrack (t))
        {
            const auto& m = ev->message;
            if (m.isMetaEvent()) continue;
            r.at (m.getTimeStamp(), m);
            end = std::max (end, m.getTimeStamp());
            if (m.isNoteOn()) ++perChannel[m.getChannel()];
        }
    const auto t0 = juce::Time::getMillisecondCounterHiRes();
    r.renderTo (end + 2.0);
    const auto ms = juce::Time::getMillisecondCounterHiRes() - t0;
    printf ("rendered %.1f s in %.0f ms, peak %.1f dB, rms %.1f dB, finite %d\n", end + 2.0, ms,
            dB (r.peak (0, end + 2.0)), dB (r.rms (0, end + 2.0)), (int) r.finite());
    for (int ch = 1; ch <= 16; ++ch)
        if (perChannel[ch] > 0)
            printf ("  ch %2d: %4d notes, program %3d -> %s\n", ch, perChannel[ch], r.engine->midiModule().program (ch - 1),
                    r.engine->midiModule().engineName (ch - 1).toRawUTF8());
    outFile.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (new juce::FileOutputStream (outFile), kSr, 2, 24, {}, 0));
    if (w) w->writeFromAudioSampleBuffer (r.out, 0, r.out.getNumSamples());
    return r.finite() ? 0 : 1;
}

/** 8 bars at 120 bpm: C Am F G twice, every channel playing, drums on channel 10. */
int writeGmSong (const juce::File& outFile)
{
    constexpr int ppq = 480, bar = ppq * 4;
    juce::MidiFile mf;
    mf.setTicksPerQuarterNote (ppq);
    juce::MidiMessageSequence meta;
    meta.addEvent (juce::MidiMessage::tempoMetaEvent (500000), 0);
    mf.addTrack (meta);

    juce::MidiMessageSequence seq;
    auto add = [&] (const juce::MidiMessage& m, int tick) { seq.addEvent (m, tick); };
    auto note = [&] (int ch, int key, int vel, int tick, int len)
    {
        add (juce::MidiMessage::noteOn (ch, key, (juce::uint8) vel), tick);
        add (juce::MidiMessage::noteOff (ch, key), tick + len);
    };
    add (gsReset(), 0);
    for (int ch = 1; ch <= 16; ++ch)
    {
        if (kPrograms[ch - 1] >= 0) add (juce::MidiMessage::programChange (ch, kPrograms[ch - 1]), 10);
        add (juce::MidiMessage::controllerEvent (ch, 7, ch == 10 ? 110 : 85), 10);
        add (juce::MidiMessage::controllerEvent (ch, 10, 16 + (ch * 6) % 96), 10);
    }
    const int roots[4] = { 48, 45, 41, 43 };             // C Am F G
    const int thirds[4] = { 4, 3, 4, 4 };
    const int start = ppq; // one beat of silence after the setup messages
    for (int b = 0; b < 8; ++b)
    {
        const int t = start + b * bar, r = roots[b % 4], th = thirds[b % 4];
        for (int k : { 0, th, 7 }) note (1, r + 12 + k, 80, t, bar - 20);                    // piano chord
        for (int i = 0; i < 8; ++i) note (2, r + 12 + (int[]) { 0, 7, 12, 7 + th - 3, 12 + th, 7, 12, 7 }[i], 75, t + i * ppq / 2, ppq / 2); // steel arpeggio
        for (int i = 0; i < 4; ++i) note (3, r - 12 + (i == 2 ? 7 : 0), 100, t + i * ppq, ppq - 30);          // bass
        for (int k : { 0, th, 7 }) note (4, r + k, 60, t, bar);                              // strings
        note (5, r + 24, 90, t, ppq);                                                         // trumpet
        note (6, r + 19, 85, t + ppq, ppq);                                                   // sax
        note (7, r + 24 + th, 85, t + 2 * ppq, ppq);                                          // flute
        note (8, r + 31, 70, t + 3 * ppq, ppq);                                               // saw lead
        for (int i = 0; i < 4; ++i) for (int k : { 0, 7 }) note (9, r - 12 + 12 + k, 90, t + i * ppq, ppq / 2); // power chords
        for (int k : { th, 7, 12 }) note (11, r + 12 + k, 70, t + ppq * 2, ppq * 2);           // e.piano
        for (int k : { 0, 7, 12 }) note (12, r + k, 55, t, bar);                              // organ
        note (13, r + 36, 80, t + ppq / 2, ppq);                                              // vibes
        note (14, r + 31 + th, 75, t, bar);                                                   // violin
        for (int k : { 0, th, 7 }) note (15, r + 12 + k, 55, t, bar);                         // pad
        for (int i = 0; i < 4; ++i) note (16, r + 12 + (i % 2 ? th : 7), 70, t + i * ppq + ppq / 4, ppq / 2); // nylon
        for (int i = 0; i < 8; ++i) note (10, 42, 80, t + i * ppq / 2, 60);                  // hats
        for (int i : { 0, 2 }) note (10, 36, 115, t + i * ppq, 60);                            // kick
        for (int i : { 1, 3 }) note (10, 38, 105, t + i * ppq, 60);                            // snare
    }
    seq.updateMatchedPairs();
    mf.addTrack (seq);
    outFile.deleteFile();
    juce::FileOutputStream os (outFile);
    return os.openedOk() && mf.writeTo (os) ? 0 : 1;
}

std::shared_ptr<const tc::SoundFont> loadSf (const char* path)
{
    juce::String err;
    auto sf = tc::SoundFont::load (juce::File (juce::String::fromUTF8 (path)), err);
    if (! sf) printf ("sf2: %s\n", err.toRawUTF8());
    return sf;
}
} // namespace

int main (int argc, char** argv)
{
    juce::StringArray args;
    for (int i = 1; i < argc; ++i) args.add (juce::String::fromUTF8 (argv[i]));

    if (args.size() >= 2 && args[0] == "--write-gm")
        return writeGmSong (juce::File (args[1]));
    if (args.size() >= 3 && args[0] == "--render")
        return renderMidiFile (juce::File (args[1]), juce::File (args[2]), args.size() > 3 ? loadSf (argv[4]) : nullptr);

    juce::File scoreFile;
    if (args.size() >= 2 && args[0] == "--score") { scoreFile = juce::File (args[1]); args.removeRange (0, 2); }
    auto sf = args.size() > 0 ? loadSf (args[0].toRawUTF8()) : nullptr;

    testAllChannels (nullptr);
    if (sf) testAllChannels (sf);
    testControllers();
    if (scoreFile != juce::File()) testScore (scoreFile, sf);

    printf (failures == 0 ? "ALL PASSED\n" : "%d FAILED\n", failures);
    return failures == 0 ? 0 : 1;
}
