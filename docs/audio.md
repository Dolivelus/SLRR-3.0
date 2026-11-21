# Audio

The host had no sound: `SfxRef.nplay` handed back ids, `Sound` kept numbers, `SfxTable` stored rows. This is the first stage of a real one — a mixer, a device, the script-triggered effects and the driven car's engine.

## What the scripts ask for

| Call | Meaning |
|---|---|
| `SfxRef.nplay(pos, f0, f1, f2, flags, i)` → id | Play the reference's sound. `play()` is `nplay(null, 0, 1, 1, SFX_NONE, 0)`. Read as (position or null, range, volume, pitch, flags, ?); `SFX_LOOP` = 1. Only un-placed calls have been seen so far, so range/volume/pitch order is inferred from the defaults. |
| `SfxRef.stop(id)` | Stop that voice. |
| `Sound.setVolume(ch, v)` / `getVolume` | Channels: 0 effects, 1 music, 2 engine. |
| `Sound.changeMusicSet(n)` | 0 garage, 1 driving, 2 race, 3 menu, -1 none. Called at every section change. |
| `Chassis.getSfxTable(n).addItem(sfx, pitch, pmin, pmax, vmin, vmax)` | Looped samples for the car. Table 0 is the engine (`engine_IDL` folders), table 2 the exhaust (`exhaust_WOT`); table 1 is asked for and left empty. `pitch` is the rpm the sample was recorded at, `pmin..pmax` the rpm range it is heard in, `vmin..vmax` its volume across that range. |
| `Chassis.setSfxExhaustMinVol(f)` | How much exhaust is left off the throttle. |

A sound reference is an rpk entry whose record is `sourcefile <path>.wav` and `flags 1.000`.

The Duhen's 1.8, as its parts fill the tables:

| Table | Sample | pitch | pmin–pmax | vmin–vmax |
|---|---|---|---|---|
| engine | 2000RPM.wav | 1500 | 500–6500 | 0.42–0.52 |
| engine | 5500RPM.wav | 5000 | 3000–18000 | 0.62–1.00 |
| exhaust | 1500RPM.wav | 900 | 500–1350 | 1–1 |
| exhaust | 2800RPM.WAV | 1500 | 1000–4500 | 1–1 |
| exhaust | 5000RPM.wav | 5500 | 3000–18000 | 1–1 |

## The data

165 `.wav` files, all PCM: 16-bit (and a few 8-bit), mono or stereo, 11025 to 44100 Hz. `frontend/sounds` (15) is the UI, `sound/wav/{misc,ambient,collision,surface,engine,damage}` the world, `parts/engines/*/sounds/{engine_IDL,exhaust_WOT,Fx}` the engines, `cars/traffic/sounds` the traffic.

**There is no music in this install** — no `.mp3`, `.ogg` or `.wma` anywhere under the game folder — so `changeMusicSet` has nothing to play.

## The host (`audio.h`, `audio.cpp`)

- A 44.1 kHz stereo mixer, up to 64 voices. Clips keep their own rate and are resampled linearly as they play, which is also how an engine sample follows the revs. Gains are ramped across each block; the sum goes through a soft knee above 0.8.
- **Device:** Windows `waveOut`, four 1024-frame buffers fed from a worker thread (about 90 ms). Linux and Android have no device yet.
- **`audio FILE.wav`** (in `--game`) records the mix, advanced 1/60 s per frame, so a headless run can be checked: one-shots land where the clicks are and the engine section has its strongest partial at the firing frequency (110 Hz at 3300 rpm for a four).
- `nplay`/`stop` play the entry's `.wav` on the effects channel; a placed sound is attenuated beyond its range and panned by the listener's right vector (no listener is set yet, so placed sounds play centred).
- **The engine** (`audioEngineStart/Update/Stop`): every row of tables 0 and 2 is a looped voice at pitch `rpm / pitch`. Volume is `vmin..vmax` across the row's range, faded across the overlap with its neighbours, then weighted by load: exhaust `exhaustMin + (1 - exhaustMin) * throttle`, engine `1 - 0.55 * throttle`. Started when the career enters the city, fed from the play loop's `pose` (which now carries the throttle).

## Around the car (`audioWorld*`)

Nothing in the scripts asks for these; the engine made them itself, so the host does too, from the play loop:

- **Rolling noise:** `surface/Roadnois.wav`, looped, louder and higher with speed.
- **A slide:** `surface/Slip.wav`, looped, by the largest tyre slip angle past 0.10 rad, once the car is moving.
- **The gearbox:** `engine/gear_up.WAV` / `gear_dn.WAV` on each change; **the starter**, `engine/ignition.wav`, when the car is put in the city.
- **Hits:** car, traffic and wall impulses as a change of velocity: a plastic knock from 0.8 m/s, `Collision.wav` from 2.5, the metal hits from 5, louder with the speed.
- **The rival's engine**, placed where it is (70 m range): one exhaust sample from the middle of its table, pitched by its revs.
- **The listener** is the camera, so placed sounds pan as the view turns.

The quick race's and the demo's cars are assembled without running their engine parts' scripts, so their sound tables stay empty; those cars, and any other car without tables, take their samples straight from the engine folder (`parts/engines/<engine>/sounds`, chosen by the car's name; each file is named for the rpm it was recorded at).

## Not done

Surface types (grass, gravel: `Fld.wav`, `Kavics.wav`), horn and nitro (`setHornSFX`, `setNitroSFX`), traffic engines, ambient loops, music (needs files, and an mp3/ogg decoder), an Android and a Linux device, and the sound sliders being restored at start (the options file read so far has no volumes in it).
