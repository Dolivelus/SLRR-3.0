// Sound: a small software mixer and the device it plays through.
//
// What the scripts ask of the engine (see docs/audio.md):
//
//   SfxRef.nplay(pos, range, volume, pitch, flags, ?)  -> voice id; stop(id)
//   Sound.setVolume(channel, v)      0 effects, 1 music, 2 engine
//   Sound.changeMusicSet(set)        0 garage, 1 driving, 2 race, 3 menu
//   Chassis.getSfxTable(n).addItem(sfx, pitch, pmin, pmax, vmin, vmax)
//                                    n = 0 engine, 2 exhaust: looped samples
//                                    recorded at `pitch` rpm, heard between
//                                    pmin and pmax rpm, at vmin..vmax
//
// The mixer is 44.1 kHz stereo; clips keep their own rate and are resampled
// as they play, which is also how an engine sample follows the revs.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace slrr {

enum AudioChannel { kAudioEffects = 0, kAudioMusic = 1, kAudioEngine = 2 };

// Open the output device (Windows: waveOut; Android and Linux: none yet).
// False with a reason when there is nothing to play through; the mixer
// still runs, which is what `audioDumpTo` records.
bool audioOpen(std::string* why);
void audioClose();
// Silence on the device while paused (the app in the background), the mixing state kept.
void audioSetPaused(bool paused);
bool audioActive();              // a device or a dump is consuming the mix

// Record the mix to a .wav instead of (or as well as) playing it: the
// caller advances it with audioAdvance, so a headless run produces exactly
// frames/60 seconds of sound.
bool audioDumpTo(const std::string& path);
void audioAdvance(float seconds);

// A voice. `file` is a path under the game folder as the rpk gives it
// (either separator). pos == nullptr: not positioned. Returns 0 on failure.
int  audioPlay(const std::string& file, float volume, float pitch, bool loop,
               int channel, const float* pos = nullptr, float range = 0.f);
void audioStop(int voice);
void audioStopAll();
void audioSetVoice(int voice, float volume, float pitch);
void audioSetVoicePos(int voice, const float pos[3]);
void audioSetChannelVolume(int channel, float v);
float audioChannelVolume(int channel);
void audioSetListener(const float pos[3], const float right[3]);
void audioSetRoot(const std::string& root);
// A second source mixed in after the voices, on the device thread: frames
// stereo frames at 44.1 kHz added into `out` (the translated engine's
// DirectSound buffers, x86dsound.cpp).
void audioSetExternalSource(void (*mix)(float* out, int frames));
size_t audioVoices();

// One row of an engine/exhaust table.
struct EngineSample {
    std::string file;
    float pitch = 1000.f, pmin = 0.f, pmax = 10000.f, vmin = 1.f, vmax = 1.f;
};
// The driven car's engine: looped samples that follow the revs. `idle` is
// the engine table (heard off the throttle), `load` the exhaust table
// (heard on it); exhaustMin is how much exhaust is left with the throttle
// shut. Call audioEngineUpdate every frame; audioEngineStop when done.
void audioEngineStart(const std::vector<EngineSample>& idle,
                      const std::vector<EngineSample>& load, float exhaustMin);
void audioEngineUpdate(float rpm, float throttle);
void audioEngineStop();

// What the engine itself made heard around the driven car - none of it is
// asked for by a script: tyres on the road, a slide, the gearbox, the
// starter, hits, and another car's engine going past. `audioWorld*` keeps
// those voices; call Update once a frame.
struct WorldCar {
    float pos[3] = {0, 0, 0};
    float speed = 0.f;      // m/s
    float slip = 0.f;       // largest tyre slip angle, radians
    float rpm = 900.f;
    int   gear = 1;
};
void audioWorldStart(bool ignition);
// `other` (may be null): a second car whose engine is heard placed in the
// world, from one looped sample recorded at `otherRef` rpm.
void audioWorldUpdate(const WorldCar& me, const WorldCar* other, float dt);
void audioWorldOtherEngine(const std::string& sample, float refRpm);
// A collision impulse as a change of velocity, m/s.
void audioWorldImpact(float dv, const float* pos = nullptr);
void audioWorldHorn(bool on);     // the driven car's horn, held
void audioWorldStop();

// Music: Sound.changeMusicSet picks Music\<Garage_Shop|Roam_Ride|Race_Chase|
// Main_Menu> (-1: none); its .ogg/.mp3/.wav files play in turn. Call
// audioMusicTick once a frame.
void audioMusicSet(int set);
void audioMusicNext();
void audioMusicPrev();
void audioMusicTick();

// A sound file the engine can read: OGG Vorbis, MP3 and every WAV (PCM 8/16/24/32-bit, float,
// WAVE_FORMAT_EXTENSIBLE, any channel count) decoded to 16-bit PCM WAV, mono or stereo, at its own
// rate, written to `out`. Returns false when `in` needs nothing (8- or 16-bit PCM, 1 or 2
// channels) or cannot be read; `what` says which it was.
bool audioToWav16(const std::string& in, const std::string& out, std::string* what);
// what a file's first bytes are: 0 none of these, 1 WAV, 2 OGG, 3 MP3
int audioKind(const uint8_t* head, size_t n);

} // namespace slrr
