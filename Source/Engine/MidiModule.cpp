// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 the Tablarion contributors. See LICENSE.
#include "MidiModule.h"
#include "SongEngine.h"
#include "SoundFont.h"

namespace tc
{
MidiModule::MidiModule (std::shared_ptr<const SoundFont> sf, SoundMode m, float sampleRate, int maxBlockSize)
    : soundFont (std::move (sf)), mode (m), sr (sampleRate), maxBlock (std::max (32, maxBlockSize))
{
    chL.assign ((size_t) maxBlock, 0.0f);
    chR.assign ((size_t) maxBlock, 0.0f);
    // build the power-on instruments here (message thread) so a reset never allocates on the audio thread
    for (int ch = 0; ch < kChannels; ++ch)
        chans[ch].sounds.reserve (8);
    reset();
}

MidiModule::~MidiModule() = default;

std::unique_ptr<MidiModule::Voice> MidiModule::makeVoice (int ch, int prog) const
{
    Track t;
    t.channel = ch;
    t.program = prog;
    t.percussion = ch == kDrumChannel;
    t.family = classifyTrack (t);
    if (t.family == Family::Drums) t.percussion = true;

    auto v = std::make_unique<Voice>();
    v->program = prog;
    bool wantSF = false;
    if (soundFont)
    {
        if (mode == SoundMode::SoundFont) wantSF = true;
        else if (mode == SoundMode::Hybrid) wantSF = ! (isGuitarFamily (t.family) || isBassFamily (t.family));
    }
    if (wantSF) v->inst = makeSoundFontInstrument (soundFont, t);
    if (! v->inst) v->inst = makeModeledInstrument (t);
    v->inst->prepare (sr);
    const bool sampled = juce::String (v->inst->engineName()) == "SoundFont";
    const bool keepChain = isGuitarFamily (t.family) || isBassFamily (t.family);
    v->fx.prepare (sr, maxBlock, sampled && ! keepChain ? Family::Other : t.family);
    v->L.assign ((size_t) maxBlock, 0.0f);
    v->R.assign ((size_t) maxBlock, 0.0f);
    return v;
}

MidiModule::Voice* MidiModule::soundFor (int ch, int prog)
{
    auto& c = chans[ch];
    const int key = ch == kDrumChannel ? 0 : prog; // channel 10 always plays the drum kit
    for (auto& s : c.sounds)
        if (s->program == key) return s.get();
    c.sounds.push_back (makeVoice (ch, key));
    return c.sounds.back().get();
}

void MidiModule::setProgram (int ch, int prog)
{
    auto& c = chans[ch];
    c.program = std::clamp (prog, 0, 127);
    c.current = soundFor (ch, c.program);
    c.current->inst->setPitchBend (c.bend);
}

juce::String MidiModule::engineName (int ch) const
{
    const auto* v = chans[(size_t) ch].current;
    return v ? juce::String (v->inst->engineName()) : juce::String();
}

void MidiModule::resetControllers (Channel& c)
{
    c.expression = 1.0f;
    c.bend = 0.0f;
    c.rpnMsb = c.rpnLsb = 127;
    for (auto& s : c.sounds) s->inst->setPitchBend (0.0f);
    if (c.sustain) { c.sustain = false; releaseSustained (c); }
}

void MidiModule::releaseSustained (Channel& c)
{
    for (int k = 0; k < 128; ++k)
        if (c.sustained[k])
        {
            c.sustained[k] = false;
            for (auto& s : c.sounds) s->inst->noteOff (k);
        }
}

void MidiModule::allNotesOff (bool immediate)
{
    for (auto& c : chans)
    {
        for (auto& s : c.sounds) s->inst->allNotesOff (immediate);
        std::fill (std::begin (c.sustained), std::end (c.sustained), false);
    }
}

void MidiModule::reset()
{
    allNotesOff (true);
    for (int ch = 0; ch < kChannels; ++ch)
    {
        auto& c = chans[ch];
        c.sustain = false;
        resetControllers (c);
        c.volume = 100.0f / 127.0f;
        c.pan = 0.5f;
        c.reverb = 40.0f / 127.0f;
        c.bendRange = 2.0f;
        setProgram (ch, 0);
    }
}

bool MidiModule::isResetSysEx (const juce::MidiMessage& m) const
{
    const auto* d = m.getSysExData();
    const int n = m.getSysExDataSize();
    if (d == nullptr) return false;
    // GM on / GM off / GM2 on: F0 7E <dev> 09 01|02|03 F7
    if (n >= 4 && d[0] == 0x7E && d[2] == 0x09 && d[3] >= 0x01 && d[3] <= 0x03) return true;
    // GS reset: F0 41 <dev> 42 12 40 00 7F 00 41 F7, GS system mode set: F0 41 <dev> 42 12 00 00 7F xx xx F7
    if (n >= 8 && d[0] == 0x41 && d[2] == 0x42 && d[3] == 0x12
        && ((d[4] == 0x40 && d[5] == 0x00 && d[6] == 0x7F) || (d[4] == 0x00 && d[5] == 0x00 && d[6] == 0x7F)))
        return true;
    // XG system on: F0 43 1n 4C 00 00 7E 00 F7
    if (n >= 7 && d[0] == 0x43 && (d[1] & 0xF0) == 0x10 && d[2] == 0x4C && d[3] == 0x00 && d[4] == 0x00 && d[5] == 0x7E)
        return true;
    return false;
}

void MidiModule::handleMidi (const juce::MidiMessage& m)
{
    if (m.isSysEx())
    {
        if (isResetSysEx (m)) reset();
        return;
    }
    const int ch = m.getChannel() - 1;
    if (ch < 0 || ch >= kChannels) return;
    auto& c = chans[ch];

    if (m.isNoteOn())
    {
        const int key = m.getNoteNumber();
        c.sustained[key] = false;
        NoteEvent e;
        e.track = ch;
        e.pitch = (float) key;
        e.velocity = m.getFloatVelocity();
        e.durTicks = PPQ * 1000;
        e.curveTicks = PPQ;
        e.flags = EvLive;
        e.string = -1;
        c.current->inst->noteOn (e, 60.0 / (120.0 * PPQ));
    }
    else if (m.isNoteOff())
    {
        const int key = m.getNoteNumber();
        if (c.sustain) c.sustained[key] = true;
        else for (auto& s : c.sounds) s->inst->noteOff (key); // also releases notes started before a program change
    }
    else if (m.isProgramChange())
    {
        if (ch != kDrumChannel) setProgram (ch, m.getProgramChangeNumber());
    }
    else if (m.isPitchWheel())
    {
        c.bend = (float) (m.getPitchWheelValue() - 8192) / 8192.0f * c.bendRange;
        for (auto& s : c.sounds) s->inst->setPitchBend (c.bend);
    }
    else if (m.isController())
    {
        const int cc = m.getControllerNumber(), v = m.getControllerValue();
        switch (cc)
        {
            case 7:  c.volume = (float) v / 127.0f; break;
            case 10: c.pan = v <= 64 ? (float) v / 128.0f : 0.5f + (float) (v - 64) / 126.0f; break;
            case 11: c.expression = (float) v / 127.0f; break;
            case 64:
            {
                const bool down = v >= 64;
                if (c.sustain && ! down) { c.sustain = false; releaseSustained (c); }
                c.sustain = down;
                break;
            }
            case 91: c.reverb = (float) v / 127.0f; break;
            case 101: c.rpnMsb = v; break;
            case 100: c.rpnLsb = v; break;
            case 6:
                if (c.rpnMsb == 0 && c.rpnLsb == 0) c.bendRange = (float) std::clamp (v, 0, 24);
                break;
            case 120: // all sound off
                for (auto& s : c.sounds) s->inst->allNotesOff (true);
                std::fill (std::begin (c.sustained), std::end (c.sustained), false);
                break;
            case 121: resetControllers (c); break;
            case 123: case 124: case 125: case 126: case 127: // all notes off (and the mode messages that imply it)
                for (auto& s : c.sounds) s->inst->allNotesOff (false);
                std::fill (std::begin (c.sustained), std::end (c.sustained), false);
                break;
            default: break;
        }
    }
}

void MidiModule::renderChunk (int pos, int chunk)
{
    for (auto& c : chans)
        for (auto& s : c.sounds)
        {
            std::fill (s->L.begin() + pos, s->L.begin() + pos + chunk, 0.0f);
            std::fill (s->R.begin() + pos, s->R.begin() + pos + chunk, 0.0f);
            s->inst->render (s->L.data() + pos, s->R.data() + pos, chunk);
        }
}

void MidiModule::mix (float* L, float* R, float* sendL, float* sendR, int n)
{
    const int tailSamples = (int) (sr * 6.0f); // keep running the FX this long after the instrument went quiet
    for (auto& c : chans)
    {
        std::fill (chL.begin(), chL.begin() + n, 0.0f);
        std::fill (chR.begin(), chR.begin() + n, 0.0f);
        float sendAmt = 0.0f;
        bool any = false;
        for (auto& s : c.sounds)
        {
            float raw = 0.0f;
            for (int i = 0; i < n; ++i) raw = std::max (raw, std::max (std::abs (s->L[(size_t) i]), std::abs (s->R[(size_t) i])));
            if (raw > 1.0e-7f) s->silentSamples = 0;
            else if (s->silentSamples < tailSamples) s->silentSamples += n;
            if (s->silentSamples >= tailSamples) continue;
            s->fx.process (s->L.data(), s->R.data(), n);
            for (int i = 0; i < n; ++i) { chL[(size_t) i] += s->L[(size_t) i]; chR[(size_t) i] += s->R[(size_t) i]; }
            sendAmt = std::max (sendAmt, s->fx.reverbSend());
            any = true;
        }
        if (! any) { c.peak *= 0.85f; continue; }

        const float vol = c.volume * c.expression;
        const float g = vol * vol * 1.6f; // same fader law as the score mixer
        const float gl = g * std::min (1.0f, 2.0f * (1.0f - c.pan));
        const float gr = g * std::min (1.0f, 2.0f * c.pan);
        const float send = sendAmt * std::clamp (c.reverb / (40.0f / 127.0f), 0.0f, 3.0f);
        float peak = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            const float l = chL[(size_t) i] * gl, r = chR[(size_t) i] * gr;
            L[i] += l; R[i] += r;
            sendL[i] += l * send; sendR[i] += r * send;
            peak = std::max (peak, std::max (std::abs (l), std::abs (r)));
        }
        c.peak = std::max (peak, c.peak * 0.85f);
    }
}
} // namespace tc
