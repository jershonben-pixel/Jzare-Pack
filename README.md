# Jzare Pack

A pack of five Windows VST3 plug-ins for Ableton Live and other VST3 hosts,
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
notes (36, 38, 42, 46, 45, 47, 50, 49, 51, also one octave up/down) and on
clickable pads. Per-drum volume, tune and pan, master volume, velocity
sensitive. Eight kit types (see 1.2 below), a 16-step sequencer with
patterns A-H, and Pads / Secuenciador / Studio views.

### Jzare Spectrum
Spectrogram and audio analyzer that passes audio through unchanged:
scrolling spectrogram, spectrum curve with peak hold, waveform and stereo
goniometer views, peak/RMS meters, LUFS-style loudness and correlation.
See 1.3 below.

## New in Jzare Pack 1.3

A fifth plug-in joins the pack: **Jzare Spectrum**, a complete
spectrogram/analyzer with the pack interface — white minimalist, thin
accent lines, logo, Power button, Track pill and colour selector. It
passes audio through unchanged (Power off bypasses the analysis) and
offers:

- **Espectrograma**: scrolling frequency-vs-time waterfall (log scale),
  with FFT size (512-8192), window (Hann/Hamming/Blackman), frequency
  range, floor/dynamic range, scroll speed, smoothing and Freeze.
- **Espectro**: real-time spectrum curve with peak-hold curve,
  smoothing/averaging, tilt (0, +3, +4.5 dB/oct) and frequency/dB grid.
- **Forma de onda**: scrolling waveform of the input (L/R).
- **Estereo**: goniometer/vectorscope, correlation meter (-1 to +1) and
  balance meter.
- Peak and RMS meters per channel with peak-hold values and a clip
  indicator, momentary/short-term/integrated LUFS-style loudness
  (K-weighting approximation), a true-peak-style readout, dominant
  frequency readout and a cursor frequency/dB readout. The Reset button
  clears loudness, peak holds and the clip indicator.

Also in 1.3, every plug-in in the pack (EQ, Comp, FX, Drums and
Spectrum) shows small footer text at the bottom, next to the Jzare name:
usado para "principito" album de Jzare and Hennesey

## New in Jzare Pack 1.2

Jzare Drums now has **different drum kit types**, real/physical and
digital, each with its own sound and visual style. Pick one in the **Kit**
selector above the views; it applies immediately to MIDI notes, pads,
Studio clicks and the step sequencer, and is saved with the project:

- **Acústica** — natural, balanced physical kit.
- **Rock** — big, punchy physical kit with longer cymbals.
- **Jazz** — soft, brush-like snare, warm toms, prominent ride.
- **Estudio** — tight, dry, controlled studio kit.
- **808** — digital: deep sub kick with long decay, crisp hats.
- **Trap** — digital: sharp snare, fast hats, deep kick.
- **Electrónica** — synthetic, punchy, short decays.
- **Lo-Fi** — dusty, dark, softly saturated.

Each kit changes the synthesis itself (pitch, decay, noise, brightness,
transient click, saturation, room tail and velocity response), not just
the name. Visually, physical kits keep the studio kit drawing (jazz adds
brush strokes, rock bolder lines, estudio a tight double outline), digital
kits switch the Studio view to a clean pad-machine panel with circuit
traces and squarer pads, and Lo-Fi gets softer, rounder lines — always
white and minimalist, with the accent colour only in thin lines. The kit
name is shown in the selector, the section title and the Studio view.

## New in Jzare Pack 1.1

Jzare Drums grew up:

- **MIDI connection with indicator and channel selector.** The header shows
  a MIDI light that flashes when a note arrives, next to a selector:
  **MIDI: Todos** (all channels, the default) or Canal 1-16 to listen to
  one channel only. Each pad shows its note name and number (for example
  C1 - MIDI 36 for the Kick). Put Jzare Drums on a **MIDI track** in
  Ableton and play it from the piano roll or a MIDI keyboard.
- **Step sequencer (Secuenciador tab).** A 16-step grid with one row per
  drum: click cells to make your pattern, with a moving playhead,
  Play/Stop, an on/off switch, swing, and tempo that follows the host BPM
  (it also free-runs at the host tempo when the transport is stopped).
  Eight pattern slots, **A-H**: A-D come with ready-made starter patterns
  (basic beat, trap style, rock, funk), E-H start empty for your own
  ideas. Patterns are saved with the project, and there is a Clear button.
  The sequencer can run alongside MIDI notes or on its own.
- **Studio tab.** The kit drawn as a minimalist studio drum kit in thin
  accent lines on white: click any drum to play it, and each drum lights
  up when it is triggered by MIDI or by the sequencer.
- Three views — **Pads**, **Secuenciador** and **Studio** — with the logo,
  Power button, Track pill and colour selector always visible.

## Install (Windows)

1. Download and unzip `Jzare-Pack-Windows-VST3.zip`.
2. Copy all five `.vst3` folders (`Jzare EQ.vst3`, `Jzare Comp.vst3`,
   `Jzare FX.vst3`, `Jzare Drums.vst3`, `Jzare Spectrum.vst3`) to
   `C:\Program Files\Common Files\VST3\` — without the `(x86)`.
3. In Ableton Live, go to Preferences > Plug-ins and click Rescan.
4. Search for **Jzare** in the browser and drag a plug-in onto a track
   (Jzare Drums goes on a MIDI track).

## Build

JUCE 8 / CMake. GitHub Actions builds all five plug-ins on Windows and
uploads one `Jzare-Pack-Windows-VST3` artifact; the Publish Release workflow
zips it as `Jzare-Pack-Windows-VST3.zip` and attaches it to a release.

## License

MIT — see LICENSE.
