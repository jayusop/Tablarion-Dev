// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 the Tablarion contributors. See LICENSE.
// AU host test: loads the installed Tablarion AU (aumu/Tbln/Tblr) with no score, plays a Standard MIDI File
// into it offline and reports the level of the whole mix and of every channel on its own.
//
//   clang -O2 -o AUMidiTest Tools/AUMidiTest.c -framework AudioToolbox -framework CoreFoundation
//   ./AUMidiTest song.mid [out.raw]        (exit code 0 = every channel that has notes is audible)
#include <AudioToolbox/AudioToolbox.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define SR 48000.0
#define BLOCK 512

typedef struct { double sec; UInt8 status, d1, d2; int sysexLen; UInt8 sysex[64]; } Ev;

static Ev* events; static int numEvents, capEvents;

static void addEvent (Ev e)
{
    if (numEvents == capEvents) { capEvents = capEvents ? capEvents * 2 : 1024; events = realloc (events, sizeof (Ev) * (size_t) capEvents); }
    events[numEvents++] = e;
}

static int cmpEv (const void* a, const void* b)
{
    const double d = ((const Ev*) a)->sec - ((const Ev*) b)->sec;
    return d < 0 ? -1 : d > 0 ? 1 : 0;
}

static int loadMidi (const char* path, double* endSec)
{
    MusicSequence seq; NewMusicSequence (&seq);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation (NULL, (const UInt8*) path, (CFIndex) strlen (path), false);
    OSStatus st = MusicSequenceFileLoad (seq, url, kMusicSequenceFile_MIDIType, 0);
    CFRelease (url);
    if (st != noErr) { fprintf (stderr, "cannot load %s (%d)\n", path, (int) st); return 0; }
    UInt32 nt = 0; MusicSequenceGetTrackCount (seq, &nt);
    *endSec = 0;
    for (UInt32 t = 0; t < nt; ++t)
    {
        MusicTrack track; MusicSequenceGetIndTrack (seq, t, &track);
        MusicEventIterator it; NewMusicEventIterator (track, &it);
        Boolean has = false; MusicEventIteratorHasCurrentEvent (it, &has);
        while (has)
        {
            MusicTimeStamp beat; MusicEventType type; const void* data; UInt32 size;
            MusicEventIteratorGetEventInfo (it, &beat, &type, &data, &size);
            Float64 sec = 0; MusicSequenceGetSecondsForBeats (seq, beat, &sec);
            Ev e = { .sec = sec };
            if (type == kMusicEventType_MIDINoteMessage)
            {
                const MIDINoteMessage* n = data;
                Float64 offSec = 0; MusicSequenceGetSecondsForBeats (seq, beat + n->duration, &offSec);
                e.status = 0x90 | n->channel; e.d1 = n->note; e.d2 = n->velocity; addEvent (e);
                Ev off = { .sec = offSec, .status = 0x80 | n->channel, .d1 = n->note, .d2 = 0 }; addEvent (off);
                if (offSec > *endSec) *endSec = offSec;
            }
            else if (type == kMusicEventType_MIDIChannelMessage)
            {
                const MIDIChannelMessage* m = data;
                e.status = m->status; e.d1 = m->data1; e.d2 = m->data2; addEvent (e);
            }
            else if (type == kMusicEventType_MIDIRawData)
            {
                const MIDIRawData* r = data;
                // the stored bytes may or may not start with F0: send a complete F0 ... F7 message
                const int lead = r->length > 0 && r->data[0] == 0xF0 ? 0 : 1;
                if (r->length + 2 <= sizeof (e.sysex))
                {
                    e.status = 0xF0; e.sysex[0] = 0xF0;
                    memcpy (e.sysex + lead, r->data, r->length);
                    e.sysexLen = (int) r->length + lead;
                    if (e.sysex[e.sysexLen - 1] != 0xF7) e.sysex[e.sysexLen++] = 0xF7;
                    addEvent (e);
                }
            }
            MusicEventIteratorNextEvent (it);
            MusicEventIteratorHasCurrentEvent (it, &has);
        }
        DisposeMusicEventIterator (it);
    }
    DisposeMusicSequence (seq);
    qsort (events, (size_t) numEvents, sizeof (Ev), cmpEv);
    return 1;
}

/** Renders the file into the AU. onlyChannel >= 0 drops the notes of every other channel (controllers stay). */
static double render (AudioComponent comp, double seconds, int onlyChannel, FILE* raw, double* peakOut)
{
    AudioUnit au; OSStatus st = AudioComponentInstanceNew (comp, &au);
    if (st != noErr) { fprintf (stderr, "instantiate failed %d\n", (int) st); exit (2); }
    AudioStreamBasicDescription f = { .mSampleRate = SR, .mFormatID = kAudioFormatLinearPCM,
        .mFormatFlags = kAudioFormatFlagsNativeFloatPacked | kAudioFormatFlagIsNonInterleaved,
        .mBytesPerPacket = 4, .mFramesPerPacket = 1, .mBytesPerFrame = 4, .mChannelsPerFrame = 2, .mBitsPerChannel = 32 };
    AudioUnitSetProperty (au, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &f, sizeof (f));
    UInt32 maxFrames = BLOCK;
    AudioUnitSetProperty (au, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &maxFrames, sizeof (maxFrames));
    if ((st = AudioUnitInitialize (au)) != noErr) { fprintf (stderr, "initialize failed %d\n", (int) st); exit (2); }

    float L[BLOCK], R[BLOCK];
    struct { AudioBufferList l; AudioBuffer extra; } abl;
    const long total = (long) (seconds * SR);
    double sum = 0, peak = 0; int next = 0;
    AudioTimeStamp ts = { .mFlags = kAudioTimeStampSampleTimeValid };
    for (long pos = 0; pos < total; pos += BLOCK)
    {
        while (next < numEvents && (long) (events[next].sec * SR) < pos + BLOCK)
        {
            const Ev* e = &events[next++];
            const UInt32 off = (UInt32) fmax (0.0, (double) ((long) (e->sec * SR) - pos));
            if (e->status == 0xF0) { MusicDeviceSysEx (au, e->sysex, (UInt32) e->sysexLen); continue; }
            const int type = e->status & 0xF0, ch = e->status & 0x0F;
            if ((type == 0x90 || type == 0x80) && onlyChannel >= 0 && ch != onlyChannel) continue;
            MusicDeviceMIDIEvent (au, e->status, e->d1, e->d2, off);
        }
        abl.l.mNumberBuffers = 2;
        abl.l.mBuffers[0] = (AudioBuffer) { 1, BLOCK * 4, L };
        abl.l.mBuffers[1] = (AudioBuffer) { 1, BLOCK * 4, R };
        AudioUnitRenderActionFlags flags = 0;
        ts.mSampleTime = (Float64) pos;
        if ((st = AudioUnitRender (au, &flags, &ts, 0, BLOCK, &abl.l)) != noErr) { fprintf (stderr, "render failed %d\n", (int) st); exit (2); }
        for (int i = 0; i < BLOCK; ++i)
        {
            sum += 0.5 * ((double) L[i] * L[i] + (double) R[i] * R[i]);
            peak = fmax (peak, fmax (fabs (L[i]), fabs (R[i])));
            if (raw) { fwrite (&L[i], 4, 1, raw); fwrite (&R[i], 4, 1, raw); }
        }
    }
    AudioUnitUninitialize (au);
    AudioComponentInstanceDispose (au);
    *peakOut = peak;
    return sqrt (sum / (double) total);
}

static double dB (double x) { return 20.0 * log10 (x + 1e-12); }

int main (int argc, char** argv)
{
    if (argc < 2) { fprintf (stderr, "usage: %s song.mid [out.raw]\n", argv[0]); return 1; }
    double end = 0;
    if (! loadMidi (argv[1], &end)) return 1;
    const double seconds = end + 2.0;

    AudioComponentDescription d = { kAudioUnitType_MusicDevice, 'Tbln', 'Tblr', 0, 0 };
    AudioComponent comp = AudioComponentFindNext (NULL, &d);
    if (! comp) { fprintf (stderr, "Tablarion AU (aumu/Tbln/Tblr) not found\n"); return 2; }
    CFStringRef name = NULL; AudioComponentCopyName (comp, &name);
    char buf[256] = "?"; if (name) { CFStringGetCString (name, buf, sizeof buf, kCFStringEncodingUTF8); CFRelease (name); }
    UInt32 ver = 0; AudioComponentGetVersion (comp, &ver);
    printf ("AU: %s (version 0x%x), %d MIDI events, %.1f s\n", buf, (unsigned) ver, numEvents, seconds);

    int notes[16] = { 0 };
    for (int i = 0; i < numEvents; ++i) if ((events[i].status & 0xF0) == 0x90) notes[events[i].status & 0x0F]++;

    FILE* raw = argc > 2 ? fopen (argv[2], "wb") : NULL;
    double peak; const double all = render (comp, seconds, -1, raw, &peak);
    if (raw) fclose (raw);
    printf ("all channels: rms %.1f dB, peak %.1f dB\n", dB (all), dB (peak));

    int failures = all < 0.003 ? 1 : 0;
    for (int ch = 0; ch < 16; ++ch)
    {
        if (! notes[ch]) continue;
        const double lvl = render (comp, seconds, ch, NULL, &peak);
        const int ok = lvl > 0.001;
        failures += ! ok;
        printf ("  ch %2d (%3d notes%s): rms %6.1f dB peak %6.1f dB  %s\n", ch + 1, notes[ch], ch == 9 ? ", drums" : "", dB (lvl), dB (peak), ok ? "ok" : "SILENT");
    }
    printf (failures ? "%d FAILED\n" : "ALL CHANNELS AUDIBLE\n", failures);
    return failures ? 1 : 0;
}
