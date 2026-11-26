// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 the Tablarion contributors. See LICENSE.
// Tablarion — General MIDI style sound module: 16 MIDI channels, Program Change picks the instrument
#pragma once

#include <memory>
#include <vector>
#include <juce_audio_basics/juce_audio_basics.h>
#include "Instrument.h"
#include "TrackFX.h"

namespace tc
{
class SoundFont;
enum class SoundMode : int;

/** Plays incoming MIDI like a GM sound module, without a score.

    - 16 channels; channel 10 is the drum kit, the others start on GM program 0 (piano).
    - Program Change picks the instrument (guitars/basses use the modeled strings, keys the modeled pianos,
      everything else the synths, or the SoundFont where the sound mode asks for it).
    - Note on/off, pitch bend (with RPN 0 bend range), CC7 volume, CC10 pan, CC11 expression,
      CC64 sustain, CC91 reverb send, CC120/123 all sound/notes off, CC121 reset controllers,
      and GM / GM2 / GS / XG reset SysEx (resets every channel).

    The instruments for the default programs are built in the constructor. A program change to a program the
    channel has not used yet builds that instrument on the audio thread (once; it is cached per channel). */
class MidiModule
{
public:
    static constexpr int kChannels = 16;
    static constexpr int kDrumChannel = 9; // MIDI channel 10

    MidiModule (std::shared_ptr<const SoundFont> sf, SoundMode mode, float sampleRate, int maxBlock);
    ~MidiModule();

    void handleMidi (const juce::MidiMessage& m);

    /** Renders chunk samples of every channel's instruments at offset `pos` of the internal channel buffers. */
    void renderChunk (int pos, int chunk);

    /** Applies channel FX, volume and pan; adds the n rendered samples into L/R and the reverb send. */
    void mix (float* L, float* R, float* sendL, float* sendR, int n);

    /** Hard stop of every voice (transport reset, engine teardown). */
    void allNotesOff (bool immediate);

    /** Resets every channel to its power-on state (what a GM/GS reset does). */
    void reset();

    // Inspection (tests, UI)
    int  program (int ch) const { return chans[(size_t) ch].program; }
    float lastPeak (int ch) const { return chans[(size_t) ch].peak; }
    juce::String engineName (int ch) const;

private:
    struct Voice
    {
        int program = -1;
        std::unique_ptr<Instrument> inst;
        TrackFX fx;
        std::vector<float> L, R;
        int silentSamples = 1 << 30; // samples since the last non-silent output
    };

    struct Channel
    {
        std::vector<std::unique_ptr<Voice>> sounds; // cache, one per program used on this channel
        Voice* current = nullptr;
        int program = 0;
        float volume = 100.0f / 127.0f, expression = 1.0f, pan = 0.5f, reverb = 40.0f / 127.0f;
        float bendRange = 2.0f, bend = 0.0f; // semitones
        bool sustain = false;
        bool sustained[128] = {};
        int rpnMsb = 127, rpnLsb = 127;
        float peak = 0.0f;
    };

    std::shared_ptr<const SoundFont> soundFont;
    SoundMode mode;
    float sr;
    int maxBlock;
    Channel chans[kChannels];
    std::vector<float> chL, chR;

    Voice* soundFor (int ch, int program);
    std::unique_ptr<Voice> makeVoice (int ch, int program) const;
    void resetControllers (Channel& c);
    void setProgram (int ch, int program);
    void releaseSustained (Channel& c);
    bool isResetSysEx (const juce::MidiMessage& m) const;
};
} // namespace tc
