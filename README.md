# Jzare Pack

A pack of four Windows VST3 plug-ins for Ableton Live and other VST3 hosts,
with the Jzare identity: white, minimalist, elegant interfaces with one
accent colour used only in thin lines. The accent colour can be changed in
every plug-in (Colour section at the bottom) and the lines, arcs, outlines
and logo adapt to the chosen colour. Each plug-in shows the Jzare logo on
load and a small Track pill with the name of the track it is on. Every
plug-in also has a round Power button in its header: turn one off (for
example the compressor) while the others keep working. Inside Jzare FX each
effect has its own on/off toggle, and inside Jzare EQ each band can be
enabled or disabled. Power states are saved with the plug-in state and can
be automated.

## The plug-ins

### Jzare EQ
Parametric equalizer with 8 bands. Each band has frequency, gain, Q, filter
type (Bell, Low Shelf, High Shelf, Low Cut, High Cut, Notch) and an on/off
switch. The frequency-response curve is drawn with thin accent lines on
white, with draggable band points. Output gain included.

### Jzare Comp
Optical-style compressor with Gain (makeup), Peak Reduction, a
Compress/Limit switch, a gain-reduction meter, and a slow,
program-dependent attack/release character.

### Jzare FX
Ready-made effects presets by instrument and style (Acoustic Guitar,
Electric Guitar, Vocals, Piano, Bass, Drums, Lo-Fi, Ambient, Rock, Pop,
Jazz, Hip-Hop, Ballad, Live), plus a manual section where each effect can be
enabled and adjusted individually: Tone, Compression, Drive, Chorus, Delay
and Reverb, each with its own amount control.

### Jzare Drums
Synthesized drum kit instrument (MIDI in, audio out): Kick, Snare, Closed
Hat, Open Hat, Low/Mid/High Toms, Crash and Ride, on the standard MIDI
notes (36, 38, 42, 46, 45, 47, 50, 49, 51) and on clickable pads. Per-drum
volume, tune and pan, master volume, velocity sensitive.

## Install (Windows)

1. Download and unzip `Jzare-Pack-Windows-VST3.zip`.
2. Copy all four `.vst3` folders (`Jzare EQ.vst3`, `Jzare Comp.vst3`,
   `Jzare FX.vst3`, `Jzare Drums.vst3`) to
   `C:\Program Files\Common Files\VST3\` — without the `(x86)`.
3. In Ableton Live, go to Preferences > Plug-ins and click Rescan.
4. Search for **Jzare** in the browser and drag a plug-in onto a track
   (Jzare Drums goes on a MIDI track).

## Build

JUCE 8 / CMake. GitHub Actions builds all four plug-ins on Windows and
uploads one `Jzare-Pack-Windows-VST3` artifact; the Publish Release workflow
zips it as `Jzare-Pack-Windows-VST3.zip` and attaches it to a release.

## License

MIT — see LICENSE.
