# Jzare Pack

A pack of seven Windows VST3 plug-ins for Ableton Live and other VST3 hosts,
with the Jzare identity: white, minimalist, elegant interfaces with one
accent colour used only in thin lines. The accent colour can be changed in
every plug-in (Colour section at the bottom) and the lines, arcs, outlines
and logo adapt to the chosen colour. Each plug-in shows the Jzare logo on
load and a small Track pill with the name of the track it is on. Every
plug-in also has a round Power button in its header: turn one off (for
example the compressor) while the others keep working. Inside Jzare FX each
effect has its own on/off toggle, and inside Jzare EQ each band can be
enabled or disabled. Power states are saved with the plug-in state and can
be automated. Every plug-in also has a **Modo: Principiante / Avanzado**
button in its header: Principiante shows a few big plain-language
controls plus one-click presets, Avanzado shows the full interface.
Switching modes never loses your settings, and the mode is saved with
the project. Every plug-in also has an **Interfaz: Minimalista /
Realista** button to switch between the white minimalist interface and a
photorealistic real-hardware look, resizable windows with a scroll bar
whenever the content does not fit, and the small footer credit
*usado para "principito" album de Jzare and Hennesey*.

## The plug-ins

### Jzare EQ
Parametric equalizer with 8 bands. Each band has frequency, gain, Q, filter
type (Bell, Low Shelf, High Shelf, Low Cut, High Cut, Notch) and an on/off
switch. The frequency-response curve is drawn with thin accent lines on
white, with draggable band points. Output gain included.

### Jzare Comp
Compressor with two engines: the classic optical mode (Gain, Peak
Reduction, Compress/Limit) and a modern mode with Threshold, Ratio,
Attack, Release, Knee, Makeup, parallel Mix, sidechain high-pass,
stereo Link, Lookahead and Auto Makeup. Realistic white/turquoise
hardware front panel with a big VU gain-reduction meter and input/output
meters. See 1.4 below.

### Jzare FX
Ready-made effects presets organized in sections with their own tab each:
**Drums, Bajos (Bass), Guitarras (Guitars), MIDI and General** (35 presets
in total), plus a manual section where each effect can be enabled and
adjusted individually: Gate, Tone, Mid, Compression, Drive, Chorus,
Delay, Reverb and Width, each with its own amount control. See 1.4 below.

### Jzare Drums
Synthesized drum kit instrument (MIDI in, audio out): Kick, Snare, Closed
Hat, Open Hat, Low/Mid/High Toms, Crash and Ride, on the standard MIDI
notes (36, 38, 42, 46, 45, 47, 50, 49, 51, also one octave up/down) and on
clickable pads. Per-drum volume, tune and pan, master volume, velocity
sensitive. Eight kit types (see 1.2 below), a 16-step sequencer with
patterns A-H, and Pads / Secuenciador / Studio views. Multi-layer
high-quality voices, a modifiable room (Cuarto/Sala) and 96-voice
polyphony with smooth voice stealing. See 1.4 below.

### Jzare Spectrum
Spectrogram and audio analyzer that passes audio through unchanged:
scrolling spectrogram, spectrum curve with peak hold, waveform and stereo
goniometer views, peak/RMS meters, LUFS-style loudness and correlation.
See 1.3 below.

### Jzare Dimension
Stereo imager: Width (mono to extra-wide mid/side), Depth (early
reflections for space and distance), Bass Mono crossover to keep the low
end centred, Balance, Mono check, correlation/width meters and a
goniometer. See 1.4 below.

### Jzare Harmony
Harmonizer with four harmony voices (interval, level, pan, on/off each),
key/scale mode that keeps harmonies in tune with your song, formant
control and a high-quality granular pitch shifter. See 1.4 below.

## New in Jzare Pack 1.5

- **Real-time waveform in Jzare Comp, in both modes.** A scrolling
  waveform view visible in **Principiante** and **Avanzado** alike shows
  what the compressor is doing live: the input waveform in light grey,
  the compressed output overlaid in your accent colour, the threshold
  line, and the gain-reduction area shaded between them, with a dB scale.
- **Scroll bar and resizable windows in every plug-in.** Every editor can
  now be resized, and whenever the content is taller (or wider) than the
  window — for example on a laptop screen — a styled scroll bar appears
  and the mouse wheel scrolls, so no option is ever cut off. The header,
  colour selector and footer stay fixed and visible.
- **Minimalista / Realista interface switch in every plug-in.** A clearly
  visible **Interfaz** button in the header of all seven plug-ins
  switches between the white minimalist interface and a photorealistic
  real-hardware look: realistic panel with screws and texture, chunky
  knobs with shadows and highlights, physical toggle switches and
  VU/LED-style meters, in white and turquoise following your chosen
  accent colour. The choice is saved with the project per plug-in and
  switching never loses your settings.
- **Jzare Drums room, realistic.** In the **Realista** interface the room
  view is drawn realistically. Only the **Estudio** room looks like a
  home studio room — desk by a window with curtains, laptop, headphones
  and a MIDI keyboard with coloured pads in warm daylight — while Seco,
  Cuarto pequeño, Sala grande, Bodega/Garage, Iglesia/Catedral, Baño and
  Exterior each have their own realistic style. You can now select the
  **rug** (material, thickness/grosor and length/largo, drawn on the
  floor) and the **acoustic panels** (foam wedges, fabric panels,
  wooden diffusers, wood slats, corner bass traps, mixed) with their
  amount, and each choice simulates real life in the room engine:
  thicker, larger rugs absorb more high frequencies for a warmer sound;
  foam and fabric absorb mids/highs; diffusers scatter early reflections
  without killing the decay; wood slats reflect and diffuse the highs;
  bass traps absorb low frequencies and tighten the kick and toms.
  Everything is saved with the project and works with all 8 kits, MIDI,
  pads, Studio and the sequencer. In **Minimalista** the clean line-art
  room controls remain.

## New in Jzare Pack 1.4

Best possible audio quality throughout: smoothed parameters (no zipper
noise), antialiased/oversampled saturation, no allocations in the audio
thread and denormal protection.

- **Principiante / Avanzado in every plug-in.** A clearly visible
  **Modo** button in the header of all seven plug-ins. Principiante shows
  a few big plain-language controls (Brillo, Fuerza, Espacio, Volumen…)
  mapped to the real parameters, plus one-click predefined presets.
  Avanzado shows the full interface. Switching never loses settings; the
  mode is saved with the project.
- **Jzare Drums sounds better and never cuts out.** Multi-layer voices
  (body with pitch envelope + transient click + resonant filtered noise +
  metallic partials), velocity-sensitive brightness/decay, slight
  variation per hit, gentle saturation and a master glue bus with 2x
  oversampled soft clipping. Polyphony raised to 96 voices with smooth
  fade-out voice stealing: retriggering a drum overlaps naturally, only
  the closed/open hat choke fades, and long 808/cymbal/room tails are
  never truncated.
- **Cuarto / Sala in Jzare Drums.** A modifiable room with its own
  section: room type (Seco, Cuarto pequeño, Estudio, Sala grande,
  Bodega/Garage, Iglesia/Catedral, Baño, Exterior), amount, size,
  acoustic treatment amount (cantidad de acústica, from very live to
  fully treated), rug amount (tapete: absorbs high frequencies for a
  warmer, duller sound), decay/damping and early reflections. A quality
  early-reflections + feedback-delay-network reverb whose size, decay,
  damping, pre-delay and high-frequency absorption follow the room type,
  treatment and rug. Works with all 8 kits, MIDI, pads, Studio and the
  sequencer.
- **Jzare FX sections.** Presets are now organized in their own sections:
  **Drums** (Punch, Room, 808 Glue, Lo-Fi Kit, Crisp Hats…), **Bajos**
  (Deep, Growl, Round, Sub, Funk…), **Guitarras** (Clean, Crunch, Lead,
  Ambient Guitar, Acoustic Shine…), **MIDI** (Synth Pad, Pluck, Keys,
  Arp Glow, Wide Lead…) and **General** (the previous Vocals, Piano,
  Lo-Fi, Ambient, Rock, Pop, Jazz, Hip-Hop, Ballad and Live presets are
  all kept). The manual chain grew: Gate, Tone, Mid, Compression with
  attack character, antialiased Drive, Chorus, Delay with time/feedback,
  Reverb with size, and stereo Width — each with on/off and amount.
- **Jzare Comp expanded, realistic panel.** New Threshold, Ratio, Attack,
  Release, Knee, Makeup Gain, parallel Mix, sidechain high-pass, stereo
  Link, Lookahead and Auto Makeup, with the classic optical
  Gain/Peak Reduction/Compress-Limit kept as the Óptico engine. The
  interface now looks like a real hardware compressor front panel —
  screws, big VU meter with needle, chunky knobs with tick marks, toggle
  switches, input/output meters — in white and turquoise, following your
  chosen accent colour.
- **Jzare Dimension (new).** Stereo imager for width and depth: Width
  0-200% mid/side, Depth early-reflections ambience, Bass Mono crossover
  (20-400 Hz) keeping lows centred, Balance, Mono check, phase invert,
  correlation and width meters and a goniometer.
- **Jzare Harmony (new).** Harmonizer with four voices, each with musical
  interval, level, pan and on/off; key/scale mode (with pitch detection)
  that quantizes harmonies to your key and scale; formant control;
  high-quality crossfaded granular pitch shifting with cubic
  interpolation; dry/wet mix and harmony master level.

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
2. Copy all seven `.vst3` folders (`Jzare EQ.vst3`, `Jzare Comp.vst3`,
   `Jzare FX.vst3`, `Jzare Drums.vst3`, `Jzare Spectrum.vst3`,
   `Jzare Dimension.vst3`, `Jzare Harmony.vst3`) to
   `C:\Program Files\Common Files\VST3\` — without the `(x86)`.
3. In Ableton Live, go to Preferences > Plug-ins and click Rescan.
4. Search for **Jzare** in the browser and drag a plug-in onto a track
   (Jzare Drums goes on a MIDI track).

## Build

JUCE 8 / CMake. GitHub Actions builds all seven plug-ins on Windows and
uploads one `Jzare-Pack-Windows-VST3` artifact; the Publish Release workflow
zips it as `Jzare-Pack-Windows-VST3.zip` and attaches it to a release.

## License

MIT — see LICENSE.
