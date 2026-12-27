[![License: GPL v3](https://img.shields.io/badge/License-GPL%20v3-blue.svg)](https://www.gnu.org/licenses/gpl-3.0.en.html)

# PipeWire Audio Out

A VST3 effect for **MuseScore Studio 4** on Linux that sends the audio of a
mixer channel to PipeWire/JACK. Put it on every instrument you want to have
separately in a DAW, recorder or patchbay.

It is the counterpart of
[PipeWire Audio In](https://github.com/diedeno/jack-vst3-receiver) and reuses
the JACK code of
[MuseScoreJACKBridge](https://github.com/diedeno/MuseScoreJACKBridge).

## Use

**Set MuseScore's audio driver to PipeWire (Preferences > Audio & MIDI). With the ALSA driver, MuseScore may keep running in the background after you close it.**

1. Open the Mixer (F10) and choose **GraffesMusic > PipeWireAudioOut** in an **Audio FX**
   slot of an instrument, an aux channel or the master.
2. Give it a **port name**, for example `Violin I`. Without a name it becomes
   `Channel 1`, `Channel 2`, and so on. The name is saved with the score.
3. Connect the ports in a patchbay such as qpwgraph:

       MuseScore-Audio-Out:Violin I_L
       MuseScore-Audio-Out:Violin I_R

All instances share one JACK client, and all tracks stay sample-aligned with
each other. Ports and connections survive stop/play and renaming.

| Control | What it does |
| --- | --- |
| Port name | Name of the port pair. A duplicate gets ` (2)` added. |
| Send level | Level sent to JACK only, -60 to +12 dB. |
| Mute in MuseScore | MuseScore itself stays silent; JACK still gets the sound. |

### Starting the DAW together with MuseScore (JACK transport)

1. Tick **Control JACK transport** in one channel; it does not matter which.
   It works for all of MuseScore, and is off by default. The other channels
   show which one has it.
2. Set your DAW to follow JACK transport (in Ardour: choose JACK as the
   timecode/sync source).
3. Press play in MuseScore.

The sound is held back until the DAW is really rolling (one second at most),
so the audio lands on the same frame on the DAW's timeline as in the score.

- It works one way: MuseScore leads, the DAW follows.
- After a jump *during* playback (loop, clicking elsewhere) the DAW follows,
  but is late by the time it needs to locate. Stop and play again for exact
  alignment.
- Do not also tick it in
  [MuseScoreJACKBridge](https://github.com/diedeno/MuseScoreJACKBridge): only
  one plugin should control the transport.
- Switch it off before exporting audio, or the DAW may start briefly.

## Good to know

- **The mixer fader and pan do not affect the JACK output.** MuseScore runs
  effects before the fader. Use *Send level*, or mix in the DAW. The aux
  channels and the master receive the signal after the instrument faders.
- **Do not use MuseScore's own mute button** to silence a channel you are
  sending: it stops the sound before it reaches the effect. Use *Mute in
  MuseScore*, or pull the fader down.
- **Switch off *Mute in MuseScore* before exporting audio**, otherwise the
  exported file is silent on those channels. MuseScore does not tell effects
  that it is exporting. During a fast export nothing is sent to JACK, apart
  from a fraction of a second at the start.
- Set MuseScore's audio driver to **PipeWire** (Preferences > Audio & MIDI).
  With the ALSA driver, MuseScore may keep running in the background after you
  close it.  
- Place it last in the effect chain to include the other effects.
- There is a small delay, needed because MuseScore delivers
  audio in blocks. The window shows the current buffer. If
  JACK runs dry during playback, the buffer grows by itself and the dropout
  counter goes up.
- Different sample rates in MuseScore and JACK are converted. At equal rates
  the audio is passed on bit for bit, unless the two run on different sound
  cards; then a very small speed correction keeps them together.
- If the JACK server restarts, the plugin reconnects by itself. Patchbay
  connections are then lost; restore them with your patchbay tool.

## Requirements

- MuseScore Studio 4.6 or newer
- PipeWire with its JACK support, or a JACK server

## Build

Needs JUCE (tested with 9.0.6), CMake 3.22 or newer, a C++17 compiler, and:

```bash
sudo apt install cmake pkg-config libjack-jackd2-dev libasound2-dev \
    libx11-dev libxext-dev libxrandr-dev libxinerama-dev libxcursor-dev \
    libfreetype-dev libfontconfig1-dev libgl1-mesa-dev libxi-dev
```

```bash
git clone --depth 1 --branch 9.0.6 https://github.com/juce-framework/JUCE.git
cmake -S . -B build -DJUCE_DIR="$PWD/JUCE" -DCMAKE_BUILD_TYPE=Release
cmake --build build --target PipeWireAudioOut_VST3 --parallel
mkdir -p ~/.vst3
cp -r build/PipeWireAudioOut_artefacts/Release/VST3/PipeWireAudioOut.vst3 ~/.vst3/
```

Only the JACK headers are needed; `libjack` is loaded at run time. PipeWire's
is tried first, then the system one. `MUSESCORE_JACK_LIB=/path/to/libjack.so.0`
forces a specific one.

## License

GPL-3.0. See `LICENSE`.
