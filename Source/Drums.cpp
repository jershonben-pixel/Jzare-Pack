// Jzare Drums - synthesized drum kit instrument (Jzare Pack).
// Original Jzare identity and line artwork only; all sounds are synthesized,
// no samples are used.

#include "Common.h"

#include <algorithm>
#include <atomic>

namespace
{

constexpr int numDrums = 9;
constexpr int maxVoices = 32;

struct DrumInfo
{
    const char* name;
    int midiNote;
    bool isCymbal;
};

// Standard drum mapping.
constexpr std::array<DrumInfo, numDrums> drumInfos {{
    { "Kick",       36, false },
    { "Snare",      38, false },
    { "Closed Hat", 42, true  },
    { "Open Hat",   46, true  },
    { "Low Tom",    45, false },
    { "Mid Tom",    47, false },
    { "High Tom",   50, false },
    { "Crash",      49, true  },
    { "Ride",       51, true  }
}};

int drumIndexForNote(int note)
{
    // Standard mapping, plus the same kit one octave up and one octave
    // down so it is easy to find from any piano-roll / keyboard range.
    for (int i = 0; i < numDrums; ++i)
        if (drumInfos[(size_t) i].midiNote == note
            || drumInfos[(size_t) i].midiNote + 12 == note
            || drumInfos[(size_t) i].midiNote - 12 == note)
            return i;
    return -1;
}

// Drum kit types: real/physical kits and digital kits, each with its own
// synthesis character and visual style. The multipliers are applied to
// every synthesized voice, so changing kit audibly changes the whole kit.
struct KitStyle
{
    const char* name;       // shown in the kit selector
    const char* tagline;    // short description shown in the editor
    float pitch;            // pitch multiplier for tonal parts
    float decay;            // decay / duration multiplier
    float noise;            // noise amount multiplier
    float brightness;       // filter frequency multiplier
    float click;            // transient click multiplier
    float drive;            // saturation amount 0..1
    float tail;             // room / reverb-ish tail amount 0..1
    float velocityCurve;    // velocity response exponent
    int visual;             // visual style id used by pads and Studio view
};

constexpr int numKits = 8;
constexpr std::array<KitStyle, numKits> kitStyles {{
    // name          tagline                                  pitch decay noise bright click drive tail  vel   visual
    { "Acustica",    "Kit fisico natural y balanceado",        1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 0.05f, 0.08f, 0.70f, 0 },
    { "Rock",        "Kit fisico grande y potente",            0.94f, 1.35f, 1.15f, 1.10f, 1.35f, 0.25f, 0.18f, 0.60f, 1 },
    { "Jazz",        "Suave, con escobillas y ride calido",    1.03f, 0.90f, 1.45f, 0.82f, 0.45f, 0.02f, 0.22f, 0.95f, 2 },
    { "Estudio",     "Kit fisico seco y controlado",           1.00f, 0.72f, 0.85f, 1.05f, 1.10f, 0.08f, 0.02f, 0.75f, 3 },
    { "808",         "Digital: sub profundo y hats nitidos",   0.72f, 2.60f, 0.75f, 1.25f, 1.20f, 0.18f, 0.05f, 0.55f, 4 },
    { "Trap",        "Digital: golpe seco y hats rapidos",     0.80f, 2.00f, 1.10f, 1.40f, 1.60f, 0.30f, 0.10f, 0.50f, 5 },
    { "Electronica", "Digital sintetico, corto y punchy",      1.08f, 0.62f, 0.90f, 1.35f, 1.50f, 0.45f, 0.04f, 0.45f, 6 },
    { "Lo-Fi",       "Polvoriento, oscuro y saturado suave",   0.90f, 0.85f, 0.65f, 0.45f, 0.35f, 0.55f, 0.12f, 0.85f, 7 }
}};

juce::String kitDisplayName(int kit)
{
    // Proper Spanish spelling for the UI (source stays ASCII-safe).
    switch (kit)
    {
        case 0: return juce::String::fromUTF8("Ac\xc3\xbastica");
        case 6: return juce::String::fromUTF8("Electr\xc3\xb3nica");
        default: return kitStyles[(size_t) juce::jlimit(0, numKits - 1, kit)].name;
    }
}

juce::String midiNoteName(int note)
{
    // Octave numbering with middle C = C3, as in Ableton's piano roll
    // (so Kick 36 shows as C1).
    return juce::MidiMessage::getMidiNoteName(note, true, true, 3);
}

constexpr int numPatterns = 8;
constexpr int numSteps = 16;

// Factory starter patterns, one 16-step string per drum in drumInfos order
// (Kick, Snare, Closed Hat, Open Hat, Low/Mid/High Tom, Crash, Ride).
// Patterns E-H start empty for the user's own ideas.
constexpr std::array<std::array<const char*, numDrums>, 4> factoryPatterns {{
    {{ // A - basic beat
        "x.......x.......",
        "....x.......x...",
        "x.x.x.x.x.x.x.x.",
        "..............x.",
        "................",
        "................",
        "................",
        "x...............",
        "................" }},
    {{ // B - trap style
        "x......x..x.....",
        "........x.......",
        "xxxxxxxxxxxxxxxx",
        "...............x",
        "................",
        "................",
        "................",
        "x...............",
        "................" }},
    {{ // C - rock
        "x.......x.x.....",
        "....x.......x...",
        "................",
        "..............x.",
        "................",
        "..............x.",
        "............x...",
        "x...............",
        "x.x.x.x.x.x.x.x." }},
    {{ // D - funk
        "x..x..x...x.....",
        "....x.......x..x",
        "x.x.x.x.x.x.x.x.",
        ".......x......x.",
        "................",
        "..........x.....",
        ".....x..........",
        "x...............",
        "................" }}
}};

std::string drumParamId(int index, const char* suffix)
{
    return "drum" + std::to_string(index) + suffix;
}

} // namespace

class DrumsEditor;

//==============================================================================
class DrumsProcessor : public jzare::ProcessorBase
{
public:
    DrumsProcessor()
        : jzare::ProcessorBase(createLayout(),
                               juce::AudioProcessor::BusesProperties()
                                   .withOutput("Output", juce::AudioChannelSet::stereo(), true))
    {
        loadFactoryPatterns();
        for (auto& counter : hitCounters)
            counter.store(0);
    }

    // ---- Step sequencer patterns (shared with the editor) ----------------
    // One 16-bit mask per pattern/drum; bit s = step s is on.
    bool getPatternStep(int pattern, int drum, int step) const
    {
        if (pattern < 0 || pattern >= numPatterns || drum < 0 || drum >= numDrums
            || step < 0 || step >= numSteps)
            return false;
        return (patternMasks[(size_t) (pattern * numDrums + drum)].load()
                & static_cast<juce::uint16>(1u << step)) != 0;
    }

    void togglePatternStep(int pattern, int drum, int step)
    {
        if (pattern < 0 || pattern >= numPatterns || drum < 0 || drum >= numDrums
            || step < 0 || step >= numSteps)
            return;
        auto& mask = patternMasks[(size_t) (pattern * numDrums + drum)];
        mask.store(static_cast<juce::uint16>(
            mask.load() ^ static_cast<juce::uint16>(1u << step)));
    }

    void clearPattern(int pattern)
    {
        if (pattern < 0 || pattern >= numPatterns)
            return;
        for (int drum = 0; drum < numDrums; ++drum)
            patternMasks[(size_t) (pattern * numDrums + drum)].store(0);
    }

    int currentPattern() const
    {
        return juce::jlimit(0, numPatterns - 1,
                            static_cast<int>(paramValue("seqPattern")));
    }

    // ---- Drum kit type ----------------------------------------------------
    int currentKit() const
    {
        return juce::jlimit(0, numKits - 1,
                            static_cast<int>(paramValue("kit")));
    }

    // ---- Live feedback for the editor ------------------------------------
    std::atomic<int> midiActivityCounter { 0 };   // ++ on every MIDI note-on
    std::atomic<int> sequencerStep { -1 };        // 0-15 while playing
    std::atomic<float> displayBpm { 120.0f };
    std::array<std::atomic<juce::uint32>, numDrums> hitCounters {};

    // Patterns are saved with the project, alongside the parameters.
    void getStateInformation(juce::MemoryBlock& dest) override
    {
        auto state = parameters.copyState();
        juce::ValueTree seq("SEQUENCER");
        for (int p = 0; p < numPatterns; ++p)
            for (int d = 0; d < numDrums; ++d)
                seq.setProperty("p" + juce::String(p) + "d" + juce::String(d),
                                static_cast<int>(
                                    patternMasks[(size_t) (p * numDrums + d)].load()),
                                nullptr);
        state.addChild(seq, -1, nullptr);
        if (auto xml = state.createXml())
            copyXmlToBinary(*xml, dest);
    }

    void setStateInformation(const void* data, int size) override
    {
        if (auto xml = getXmlFromBinary(data, size))
        {
            auto state = juce::ValueTree::fromXml(*xml);
            if (auto seq = state.getChildWithName("SEQUENCER"); seq.isValid())
            {
                for (int p = 0; p < numPatterns; ++p)
                    for (int d = 0; d < numDrums; ++d)
                        patternMasks[(size_t) (p * numDrums + d)].store(
                            static_cast<juce::uint16>(static_cast<int>(
                                seq.getProperty("p" + juce::String(p)
                                                + "d" + juce::String(d), 0))));
                state.removeChild(seq, nullptr);
            }
            parameters.replaceState(state);
        }
    }

    const juce::String getName() const override { return "Jzare Drums"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 2.0; }

    juce::AudioProcessorEditor* createEditor() override;

    void prepare(double, int) override
    {
        for (auto& voice : voices)
            voice.active = false;
        freeStepPhase = 0.0;
        lastHostStep = -1;
        wasSequencerPlaying = false;
        sequencerStep.store(-1);
    }

    // Called from the editor (message thread) when a pad is clicked.
    // The actual voice is started at the start of the next audio block.
    void triggerDrum(int index, float velocity)
    {
        if (index < 0 || index >= numDrums)
            return;
        pendingVelocity.store(juce::jlimit(0.0f, 1.0f, velocity));
        pendingDrum.store(index);
    }

    void processBlock(juce::AudioBuffer<float>& buffer,
                      juce::MidiBuffer& midiMessages) override
    {
        juce::ScopedNoDenormals noDenormals;
        buffer.clear();

        if (!isPowered())
        {
            // Silence when off; drop any queued pad trigger too.
            pendingDrum.store(-1);
            for (auto& voice : voices)
                voice.active = false;
            return;
        }

        const int numSamples = buffer.getNumSamples();
        const int numChannels = buffer.getNumChannels();
        if (numSamples <= 0 || numChannels <= 0)
            return;

        // Collect every trigger for this block (pad click, MIDI notes and
        // sequencer steps), then render in segments between them so hits
        // land sample-accurately.
        struct Trigger { int samplePos; int drum; float velocity; bool allNotesOff; };
        std::array<Trigger, 256> triggers {};
        int numTriggers = 0;
        auto addTrigger = [&triggers, &numTriggers, numSamples]
                          (int samplePos, int drum, float velocity,
                           bool allNotesOff = false)
        {
            if (numTriggers < static_cast<int>(triggers.size()))
                triggers[(size_t) numTriggers++] =
                    { juce::jlimit(0, numSamples, samplePos), drum, velocity,
                      allNotesOff };
        };

        // Pad / studio click queued from the UI.
        const int pending = pendingDrum.exchange(-1);
        if (pending >= 0)
            addTrigger(0, pending, pendingVelocity.load());

        // MIDI notes. The channel selector chooses which MIDI channel the
        // kit listens to: 0 = Todos (all channels), 1-16 = that channel.
        const int midiChannel = juce::jlimit(0, 16,
                                             static_cast<int>(paramValue("midiChannel")));
        for (const auto metadata : midiMessages)
        {
            const auto message = metadata.getMessage();
            if (message.isNoteOn())
            {
                midiActivityCounter.fetch_add(1);
                if (midiChannel != 0 && message.getChannel() != midiChannel)
                    continue;
                const int index = drumIndexForNote(message.getNoteNumber());
                if (index >= 0)
                    addTrigger(metadata.samplePosition, index,
                               message.getFloatVelocity());
            }
            else if (message.isController()
                     && (message.getControllerNumber() == 120
                         || message.getControllerNumber() == 123))
            {
                addTrigger(metadata.samplePosition, -1, 0.0f, true);
            }
        }

        // Step sequencer steps for this block.
        collectSequencerTriggers(numSamples, addTrigger);

        std::sort(triggers.begin(), triggers.begin() + numTriggers,
                  [] (const Trigger& a, const Trigger& b)
                  { return a.samplePos < b.samplePos; });

        int renderedUpTo = 0;
        for (int i = 0; i < numTriggers; ++i)
        {
            const auto& trigger = triggers[(size_t) i];
            if (trigger.samplePos > renderedUpTo)
            {
                renderSegment(buffer, renderedUpTo, trigger.samplePos);
                renderedUpTo = trigger.samplePos;
            }
            if (trigger.allNotesOff)
            {
                for (auto& voice : voices)
                    voice.active = false;
            }
            else if (trigger.drum >= 0)
            {
                startVoice(trigger.drum, trigger.velocity);
            }
        }

        if (renderedUpTo < numSamples)
            renderSegment(buffer, renderedUpTo, numSamples);

        // Master volume + soft-clip safety.
        const float master = paramValue("master") / 100.0f;
        for (int ch = 0; ch < numChannels; ++ch)
        {
            auto* data = buffer.getWritePointer(ch);
            for (int i = 0; i < numSamples; ++i)
                data[i] = std::tanh(data[i] * master);
        }
    }

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout()
    {
        juce::AudioProcessorValueTreeState::ParameterLayout layout;

        for (int i = 0; i < numDrums; ++i)
        {
            const juce::String name(drumInfos[(size_t) i].name);
            layout.add(jzare::floatParameter(drumParamId(i, "vol").c_str(),
                                             (name + " Volume").toRawUTF8(),
                                             0.0f, 100.0f, 80.0f));
            layout.add(jzare::floatParameter(drumParamId(i, "tune").c_str(),
                                             (name + " Tune").toRawUTF8(),
                                             -12.0f, 12.0f, 0.0f));
            layout.add(jzare::floatParameter(drumParamId(i, "pan").c_str(),
                                             (name + " Pan").toRawUTF8(),
                                             -50.0f, 50.0f, 0.0f));
        }

        layout.add(jzare::floatParameter("master", "Master Volume",
                                         0.0f, 100.0f, 80.0f));

        // Drum kit type: physical and digital kits, each with its own
        // synthesis character and visual style. Saved with the project and
        // applied immediately to MIDI, pads, Studio and the sequencer.
        juce::StringArray kitNames;
        for (int k = 0; k < numKits; ++k)
            kitNames.add(kitDisplayName(k));
        layout.add(jzare::choiceParameter("kit", "Drum Kit", kitNames, 0));

        // Which MIDI channel the kit listens to: Todos (all) or 1-16.
        juce::StringArray channelNames { "Todos" };
        for (int ch = 1; ch <= 16; ++ch)
            channelNames.add("Canal " + juce::String(ch));
        layout.add(jzare::choiceParameter("midiChannel", "MIDI Channel",
                                          channelNames, 0));

        // Step sequencer.
        layout.add(jzare::boolParameter("seqEnabled", "Sequencer On", true));
        layout.add(jzare::boolParameter("seqPlaying", "Sequencer Play", false));
        layout.add(jzare::choiceParameter("seqPattern", "Pattern",
                                          { "A", "B", "C", "D",
                                            "E", "F", "G", "H" }, 0));
        layout.add(jzare::floatParameter("seqSwing", "Swing",
                                         0.0f, 50.0f, 0.0f));
        layout.add(jzare::accentParameter());
        layout.add(jzare::powerParameter());
        return layout;
    }

    struct Voice
    {
        bool active = false;
        int type = 0;
        double time = 0.0;          // seconds since trigger
        double duration = 0.5;      // seconds until the voice is freed
        double phase = 0.0;
        std::array<double, 6> partialPhases {};
        float gain = 0.0f;
        float tuneFactor = 1.0f;
        float panLeft = 0.7071f;
        float panRight = 0.7071f;
        // Kit character snapshot taken at trigger time.
        float kitDecay = 1.0f;
        float kitNoise = 1.0f;
        float kitClick = 1.0f;
        float kitDrive = 0.0f;
        float kitTail = 0.0f;
        float fadeGain = 1.0f;      // used when a closed hat chokes an open hat
        float fadeRate = 0.0f;      // per sample
        juce::uint32 noiseState = 22222u;
        // One-pole filter states / coefficients.
        double hpPrevIn = 0.0, hpPrevOut = 0.0, hpAlpha = 0.0;
        double lpState = 0.0, lpCoeff = 1.0;

        float nextNoise()
        {
            noiseState = noiseState * 1664525u + 1013904223u;
            const auto v = static_cast<juce::int32>(noiseState >> 9) & 0x7fffff;
            return static_cast<float>(v) / 4194304.0f - 1.0f;
        }

        double highpass(double x)
        {
            const double y = hpAlpha * (hpPrevOut + x - hpPrevIn);
            hpPrevIn = x;
            hpPrevOut = y;
            return y;
        }

        double lowpass(double x)
        {
            lpState += lpCoeff * (x - lpState);
            return lpState;
        }
    };

    static double durationFor(int type)
    {
        switch (type)
        {
            case 0: return 0.50;   // kick
            case 1: return 0.30;   // snare
            case 2: return 0.09;   // closed hat
            case 3: return 0.55;   // open hat
            case 4: case 5: case 6: return 0.65; // toms
            case 7: return 1.60;   // crash
            case 8: return 1.00;   // ride
            default: return 0.5;
        }
    }

    static double highpassFreqFor(int type, float tuneFactor)
    {
        double freq = 1000.0;
        switch (type)
        {
            case 0: freq = 1200.0; break;  // kick click
            case 1: freq = 1600.0; break;  // snare noise
            case 2: case 3: freq = 7500.0; break; // hats
            case 7: freq = 4800.0; break;  // crash
            case 8: freq = 6500.0; break;  // ride wash
            default: break;
        }
        return freq * static_cast<double>(tuneFactor);
    }

    void startVoice(int index, float velocity)
    {
        const double sr = juce::jmax(8000.0, currentSampleRate);

        // A closed hat chokes any ringing open hat.
        if (index == 2)
            for (auto& voice : voices)
                if (voice.active && voice.type == 3 && voice.fadeRate <= 0.0f)
                    voice.fadeRate = static_cast<float>(1.0 / (0.02 * sr));

        // Find a free voice, otherwise steal the oldest one.
        Voice* chosen = nullptr;
        double oldestRatio = -1.0;
        for (auto& voice : voices)
        {
            if (!voice.active)
            {
                chosen = &voice;
                break;
            }
            const double ratio = voice.time / juce::jmax(0.001, voice.duration);
            if (ratio > oldestRatio)
            {
                oldestRatio = ratio;
                chosen = &voice;
            }
        }
        if (chosen == nullptr)
            return;

        hitCounters[(size_t) index].fetch_add(1);

        const float volume = paramValue(drumParamId(index, "vol").c_str()) / 100.0f;
        const float tuneSemitones = paramValue(drumParamId(index, "tune").c_str());
        const float pan = juce::jlimit(-1.0f, 1.0f,
                                       paramValue(drumParamId(index, "pan").c_str()) / 50.0f);

        const auto& kit = kitStyles[(size_t) currentKit()];

        auto& v = *chosen;
        v = Voice {};
        v.active = true;
        v.type = index;
        v.duration = durationFor(index) * static_cast<double>(kit.decay);
        v.tuneFactor = std::pow(2.0f, tuneSemitones / 12.0f) * kit.pitch;
        v.kitDecay = kit.decay;
        v.kitNoise = kit.noise;
        v.kitClick = kit.click;
        v.kitDrive = kit.drive;
        v.kitTail = kit.tail;
        // Velocity sensitive; each kit has its own response curve (jazz
        // stays soft and dynamic, digital kits hit hard and even).
        v.gain = volume * std::pow(juce::jlimit(0.0f, 1.0f, velocity),
                                   kit.velocityCurve);
        // Constant-power pan law.
        const float angle = (pan + 1.0f) * juce::MathConstants<float>::pi * 0.25f;
        v.panLeft = std::cos(angle);
        v.panRight = std::sin(angle);
        v.noiseState = 22222u + static_cast<juce::uint32>(++triggerCounter * 7919);

        const double hpFreq = juce::jlimit(20.0, sr * 0.45,
                                           highpassFreqFor(index, v.tuneFactor)
                                               * static_cast<double>(kit.brightness));
        v.hpAlpha = std::exp(-juce::MathConstants<double>::twoPi * hpFreq / sr);
        const double lpFreq = juce::jlimit(100.0, sr * 0.45,
                                           (index == 1 ? 8500.0 : 12000.0)
                                               * static_cast<double>(v.tuneFactor)
                                               * static_cast<double>(kit.brightness));
        v.lpCoeff = 1.0 - std::exp(-juce::MathConstants<double>::twoPi * lpFreq / sr);
    }

    float renderVoiceSample(Voice& v, double sr)
    {
        const double t = v.time;
        const double tune = static_cast<double>(v.tuneFactor);
        const double decay = static_cast<double>(v.kitDecay);
        const double noiseAmt = static_cast<double>(v.kitNoise);
        const double clickAmt = static_cast<double>(v.kitClick);
        const double twoPi = juce::MathConstants<double>::twoPi;
        double sample = 0.0;

        auto sineAt = [&v, sr, twoPi](double freq)
        {
            v.phase += twoPi * freq / sr;
            if (v.phase > twoPi)
                v.phase -= twoPi;
            return std::sin(v.phase);
        };

        switch (v.type)
        {
            case 0: // Kick: sine pitch envelope ~150 -> 45 Hz, ~0.35 s decay.
            {
                const double freq = (45.0 + 105.0 * std::exp(-t * 32.0)) * tune;
                sample = sineAt(freq) * std::exp(-t / (0.115 * decay)) * 0.95;
                sample += v.highpass(v.nextNoise()) * std::exp(-t * 220.0) * 0.25 * clickAmt;
                break;
            }
            case 1: // Snare: noise burst + ~190 Hz body tone.
            {
                const double noise = v.lowpass(v.highpass(v.nextNoise()));
                sample = noise * std::exp(-t / (0.055 * decay)) * 0.75 * noiseAmt;
                const double freq = (172.0 + 28.0 * std::exp(-t * 60.0)) * tune;
                sample += sineAt(freq) * std::exp(-t / (0.038 * decay)) * 0.55;
                break;
            }
            case 2: // Closed hat: short highpassed noise, ~0.05 s.
            {
                sample = v.highpass(v.nextNoise()) * std::exp(-t / (0.016 * decay)) * 0.55 * noiseAmt;
                break;
            }
            case 3: // Open hat: same family, ~0.4 s ring.
            {
                sample = v.highpass(v.nextNoise()) * std::exp(-t / (0.115 * decay)) * 0.50 * noiseAmt;
                break;
            }
            case 4: case 5: case 6: // Toms: sine pitch drop.
            {
                const double base = (v.type == 4 ? 110.0 : v.type == 5 ? 140.0 : 180.0);
                const double freq = base * (1.0 + 0.55 * std::exp(-t * 26.0)) * tune;
                sample = sineAt(freq) * std::exp(-t / (0.19 * decay)) * 0.85;
                sample += v.highpass(v.nextNoise()) * std::exp(-t * 180.0) * 0.10 * clickAmt;
                break;
            }
            case 7: // Crash: bright highpassed noise, ~1.2 s wash.
            {
                const double noise = v.lowpass(v.highpass(v.nextNoise()));
                const double attack = juce::jmin(1.0, t / 0.003);
                sample = noise * attack * std::exp(-t / (0.36 * decay)) * 0.70 * noiseAmt;
                break;
            }
            case 8: // Ride: metallic partials (the ping) + a little wash.
            {
                static constexpr std::array<double, 6> partials {
                    612.0, 845.0, 1238.0, 1875.0, 2640.0, 3540.0
                };
                static constexpr std::array<double, 6> levels {
                    0.30, 0.24, 0.20, 0.14, 0.10, 0.06
                };
                double tone = 0.0;
                for (size_t i = 0; i < partials.size(); ++i)
                {
                    v.partialPhases[i] += twoPi * partials[i] * tune / sr;
                    if (v.partialPhases[i] > twoPi)
                        v.partialPhases[i] -= twoPi;
                    const double partialDecay = std::exp(-t / ((0.30 - 0.035 * static_cast<double>(i)) * decay));
                    tone += std::sin(v.partialPhases[i]) * levels[i] * partialDecay;
                }
                sample = tone;
                sample += v.highpass(v.nextNoise()) * std::exp(-t / (0.09 * decay)) * 0.16 * noiseAmt;
                break;
            }
            default:
                break;
        }

        // Room / reverb-ish tail and kit saturation.
        if (v.kitTail > 0.001f && v.type != 0 && v.type != 2)
            sample += v.lowpass(v.nextNoise())
                      * std::exp(-t / (0.28 * decay))
                      * static_cast<double>(v.kitTail) * 0.35;
        if (v.kitDrive > 0.001f)
        {
            const double driveAmt = 1.0 + static_cast<double>(v.kitDrive) * 2.5;
            sample = std::tanh(sample * driveAmt) / std::tanh(driveAmt * 0.7);
        }

        v.time += 1.0 / sr;
        if (v.fadeRate > 0.0f)
        {
            v.fadeGain = juce::jmax(0.0f, v.fadeGain - v.fadeRate);
            if (v.fadeGain <= 0.0f)
                v.active = false;
        }
        if (v.time >= v.duration)
            v.active = false;

        return static_cast<float>(sample) * v.gain * v.fadeGain;
    }

    void renderSegment(juce::AudioBuffer<float>& buffer, int start, int end)
    {
        const double sr = juce::jmax(8000.0, currentSampleRate);
        const int numChannels = buffer.getNumChannels();
        auto* left = buffer.getWritePointer(0);
        auto* right = numChannels > 1 ? buffer.getWritePointer(1) : nullptr;

        for (int i = start; i < end; ++i)
        {
            float l = 0.0f, r = 0.0f;
            for (auto& voice : voices)
            {
                if (!voice.active)
                    continue;
                const float s = renderVoiceSample(voice, sr);
                l += s * voice.panLeft;
                r += s * voice.panRight;
            }
            left[i] += l;
            if (right != nullptr)
                right[i] += r;
        }
    }

    void loadFactoryPatterns()
    {
        for (auto& mask : patternMasks)
            mask.store(0);
        for (int p = 0; p < static_cast<int>(factoryPatterns.size()); ++p)
            for (int d = 0; d < numDrums; ++d)
            {
                juce::uint16 mask = 0;
                const char* row = factoryPatterns[(size_t) p][(size_t) d];
                for (int step = 0; step < numSteps; ++step)
                    if (row[step] == 'x')
                        mask = static_cast<juce::uint16>(
                            mask | static_cast<juce::uint16>(1u << step));
                patternMasks[(size_t) (p * numDrums + d)].store(mask);
            }
    }

    // Adds this block's sequencer step triggers via addTrigger. Tempo comes
    // from the host when available (fallback 120 BPM). When the host
    // transport is playing, steps lock to the host position (ppq); when it
    // is stopped, Play free-runs at the host tempo.
    template <typename AddTrigger>
    void collectSequencerTriggers(int numSamples, AddTrigger&& addTrigger)
    {
        const bool enabled = paramValue("seqEnabled") > 0.5f;
        const bool playing = paramValue("seqPlaying") > 0.5f;

        double bpm = 120.0;
        bool hostPlaying = false;
        double hostPpq = 0.0;
        bool hasHostPpq = false;
        if (auto* playHead = getPlayHead())
        {
            if (auto position = playHead->getPosition())
            {
                if (auto hostBpm = position->getBpm())
                    bpm = juce::jlimit(30.0, 300.0, *hostBpm);
                hostPlaying = position->getIsPlaying();
                if (auto ppq = position->getPpqPosition())
                {
                    hostPpq = *ppq;
                    hasHostPpq = true;
                }
            }
        }
        displayBpm.store(static_cast<float>(bpm));

        if (!enabled || !playing)
        {
            wasSequencerPlaying = false;
            sequencerStep.store(-1);
            return;
        }

        const double sr = juce::jmax(8000.0, currentSampleRate);
        const double samplesPerStep = sr * 60.0 / bpm / 4.0; // 16th notes
        const double swing = juce::jlimit(0.0, 0.5,
                                          paramValue("seqSwing") / 100.0);
        const int pattern = currentPattern();

        const bool hostSync = hostPlaying && hasHostPpq;
        double startPhase; // in steps
        if (hostSync)
        {
            startPhase = hostPpq * 4.0;
            if (!wasSequencerPlaying)
                lastHostStep = -1;
        }
        else
        {
            if (!wasSequencerPlaying)
                freeStepPhase = 0.0;
            startPhase = freeStepPhase;
        }
        wasSequencerPlaying = true;
        const double endPhase = startPhase + numSamples / samplesPerStep;

        const auto firstStep = static_cast<juce::int64>(std::floor(startPhase));
        const auto lastStep = static_cast<juce::int64>(std::floor(endPhase));
        for (juce::int64 step = firstStep; step <= lastStep; ++step)
        {
            const int stepInBar = static_cast<int>(((step % numSteps) + numSteps)
                                                   % numSteps);
            const double triggerPhase = static_cast<double>(step)
                + (stepInBar % 2 == 1 ? swing : 0.0);
            if (triggerPhase < startPhase || triggerPhase >= endPhase)
                continue;
            if (hostSync)
            {
                // Transport looped or jumped back: allow steps again.
                if (step < lastHostStep - numSteps)
                    lastHostStep = -1;
                if (step <= lastHostStep)
                    continue;
                lastHostStep = step;
            }
            const int samplePos = static_cast<int>(
                std::round((triggerPhase - startPhase) * samplesPerStep));
            for (int drum = 0; drum < numDrums; ++drum)
                if (getPatternStep(pattern, drum, stepInBar))
                    addTrigger(samplePos, drum,
                               stepInBar % 4 == 0 ? 0.95f : 0.80f);
        }

        if (!hostSync)
            freeStepPhase = endPhase;

        const auto current = static_cast<juce::int64>(std::floor(endPhase));
        sequencerStep.store(static_cast<int>(
            ((current % numSteps) + numSteps) % numSteps));
    }

    std::array<std::atomic<juce::uint16>, numPatterns * numDrums> patternMasks {};
    double freeStepPhase = 0.0;
    juce::int64 lastHostStep = -1;
    bool wasSequencerPlaying = false;

    std::array<Voice, maxVoices> voices;
    std::atomic<int> pendingDrum { -1 };
    std::atomic<float> pendingVelocity { 0.9f };
    int triggerCounter = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DrumsProcessor)
};

//==============================================================================
class DrumPad : public juce::Component
{
public:
    DrumPad() { setMouseCursor(juce::MouseCursor::PointingHandCursor); }

    int index = 0;
    int kitVisual = 0;   // visual style of the selected drum kit
    bool selected = false;
    std::function<juce::Colour()> accentProvider;
    std::function<void(int)> onClicked;

    void flash()
    {
        flashAmount = 1.0f;
        repaint();
    }

    bool tickFlash()
    {
        if (flashAmount <= 0.0f)
            return false;
        flashAmount = juce::jmax(0.0f, flashAmount - 0.06f);
        repaint();
        return flashAmount > 0.0f;
    }

    void paint(juce::Graphics& g) override
    {
        const auto& info = drumInfos[(size_t) index];
        const juce::Colour accent = accentProvider ? accentProvider()
                                                   : juce::Colour(0xff00a8b8);
        auto bounds = getLocalBounds().toFloat().reduced(1.5f);
        // Each kit has its own pad shape: digital kits are squarer machine
        // pads, lo-fi is extra rounded, physical kits keep the soft radius.
        const float corner = kitVisual == 7 ? 26.0f
                           : (kitVisual >= 4 && kitVisual <= 6) ? 6.0f : 14.0f;

        g.setColour(juce::Colours::white);
        g.fillRoundedRectangle(bounds, corner);
        if (selected)
        {
            g.setColour(accent.withAlpha(0.10f));
            g.fillRoundedRectangle(bounds, corner);
        }
        if (flashAmount > 0.0f)
        {
            g.setColour(accent.withAlpha(0.28f * flashAmount));
            g.fillRoundedRectangle(bounds, corner);
        }
        g.setColour(selected ? accent : accent.withAlpha(0.45f));
        g.drawRoundedRectangle(bounds, corner,
                               selected ? 2.4f : (kitVisual == 1 ? 1.8f : 1.1f));
        if (kitVisual == 3) // Estudio: double outline, tight and controlled
        {
            g.setColour(accent.withAlpha(0.35f));
            g.drawRoundedRectangle(bounds.reduced(4.0f), corner - 3.0f, 1.0f);
        }

        // Original thin-line artwork: concentric circles evoking a drum head
        // (two rings + centre dot) or a cymbal (three rings + bell).
        const float cx = bounds.getCentreX();
        const float cy = bounds.getY() + bounds.getHeight() * 0.38f;
        const float maxRadius = juce::jmin(bounds.getWidth(), bounds.getHeight()) * 0.28f
                                * (1.0f + 0.06f * flashAmount);
        int rings = info.isCymbal ? 3 : 2;
        if (kitVisual == 4) rings += 1;        // 808: deep sub rings
        if (kitVisual == 7) rings += 1;        // Lo-Fi: soft extra ring
        g.setColour(accent.withAlpha(selected ? 0.95f : 0.65f));
        for (int i = 0; i < rings; ++i)
        {
            const float radius = maxRadius * (1.0f - 0.24f * static_cast<float>(i));
            const float lineW = kitVisual == 1 ? 2.0f   // Rock: bolder lines
                              : kitVisual == 7 ? 1.8f   // Lo-Fi: soft thick lines
                              : i == 0 ? 1.6f : 1.1f;
            if (kitVisual >= 4 && kitVisual <= 6)
                g.drawRoundedRectangle(cx - radius, cy - radius,
                                       radius * 2.0f, radius * 2.0f, 4.0f, lineW);
            else
                g.drawEllipse(cx - radius, cy - radius, radius * 2.0f, radius * 2.0f,
                              lineW);
        }
        g.fillEllipse(cx - 2.5f, cy - 2.5f, 5.0f, 5.0f);

        // Per-kit details, still thin accent lines on white.
        g.setColour(accent.withAlpha(0.55f));
        if (kitVisual == 2 && index == 1) // Jazz: brush strokes on the snare
        {
            for (int i = -2; i <= 2; ++i)
                g.drawLine(cx - maxRadius * 0.7f, cy + i * 5.0f,
                           cx + maxRadius * 0.7f, cy + i * 5.0f - 8.0f, 1.0f);
        }
        else if (kitVisual == 5) // Trap: diagonal slash
        {
            g.drawLine(bounds.getX() + 8.0f, bounds.getBottom() - 30.0f,
                       bounds.getRight() - 8.0f, bounds.getY() + 8.0f, 1.0f);
        }
        else if (kitVisual == 6) // Electronica: circuit dots and traces
        {
            for (int i = 0; i < 4; ++i)
            {
                const float dx = bounds.getX() + 12.0f + i * 14.0f;
                g.fillEllipse(dx, bounds.getY() + 9.0f, 4.0f, 4.0f);
                g.drawLine(dx + 2.0f, bounds.getY() + 11.0f,
                           cx, cy - maxRadius, 0.8f);
            }
        }

        g.setColour(juce::Colour(0xff2b2b2b));
        g.setFont(juce::Font(15.0f, juce::Font::bold));
        g.drawText(info.name,
                   bounds.withTrimmedTop(bounds.getHeight() * 0.68f)
                         .removeFromTop(20.0f),
                   juce::Justification::centred);
        g.setColour(juce::Colour(0xff999999));
        g.setFont(juce::Font(11.0f));
        g.drawText(midiNoteName(info.midiNote) + "  -  MIDI "
                       + juce::String(info.midiNote),
                   bounds.removeFromBottom(18.0f),
                   juce::Justification::centred);
    }

    void mouseDown(const juce::MouseEvent&) override
    {
        if (onClicked)
            onClicked(index);
    }

private:
    float flashAmount = 0.0f;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DrumPad)
};

//==============================================================================
// 16-step sequencer grid: one row per drum, click a cell to toggle a hit.
class SequencerGrid : public juce::Component
{
public:
    SequencerGrid() { setMouseCursor(juce::MouseCursor::PointingHandCursor); }

    DrumsProcessor* drums = nullptr;
    std::function<juce::Colour()> accentProvider;
    std::function<void(int)> onDrumSelected;

    // Rows top-to-bottom, cymbals first, kick last.
    static constexpr std::array<int, numDrums> rowOrder {
        7, 8, 3, 2, 6, 5, 4, 1, 0
    };

    void paint(juce::Graphics& g) override
    {
        if (drums == nullptr)
            return;
        const juce::Colour accent = accentProvider ? accentProvider()
                                                   : juce::Colour(0xff00a8b8);
        const auto area = getLocalBounds().toFloat();
        const float labelW = 118.0f;
        const float headerH = 18.0f;
        const float cellW = (area.getWidth() - labelW) / numSteps;
        const float cellH = (area.getHeight() - headerH) / numDrums;
        const int pattern = drums->currentPattern();
        const int playhead = drums->sequencerStep.load();

        // Step numbers.
        g.setFont(juce::Font(10.5f));
        for (int step = 0; step < numSteps; ++step)
        {
            g.setColour(step % 4 == 0 ? juce::Colour(0xff2b2b2b)
                                      : juce::Colour(0xffbbbbbb));
            g.drawText(juce::String(step + 1),
                       juce::Rectangle<float>(labelW + step * cellW, 0.0f,
                                              cellW, headerH),
                       juce::Justification::centred);
        }

        for (int row = 0; row < numDrums; ++row)
        {
            const int drum = rowOrder[(size_t) row];
            const auto& info = drumInfos[(size_t) drum];
            const float y = headerH + row * cellH;

            g.setColour(juce::Colour(0xff2b2b2b));
            g.setFont(juce::Font(12.5f, juce::Font::bold));
            g.drawText(info.name,
                       juce::Rectangle<float>(0.0f, y, labelW - 34.0f, cellH),
                       juce::Justification::centredRight);
            g.setColour(juce::Colour(0xff999999));
            g.setFont(juce::Font(10.5f));
            g.drawText(midiNoteName(info.midiNote),
                       juce::Rectangle<float>(labelW - 30.0f, y, 26.0f, cellH),
                       juce::Justification::centredLeft);

            for (int step = 0; step < numSteps; ++step)
            {
                auto cell = juce::Rectangle<float>(labelW + step * cellW, y,
                                                   cellW, cellH)
                                .reduced(2.5f);
                const bool on = drums->getPatternStep(pattern, drum, step);
                const bool isPlayhead = (step == playhead);

                g.setColour(juce::Colours::white);
                g.fillRoundedRectangle(cell, 7.0f);
                if (step % 4 == 0)
                {
                    g.setColour(juce::Colour(0xff000000).withAlpha(0.035f));
                    g.fillRoundedRectangle(cell, 7.0f);
                }
                if (isPlayhead)
                {
                    g.setColour(accent.withAlpha(0.13f));
                    g.fillRoundedRectangle(cell, 7.0f);
                }
                g.setColour(isPlayhead ? accent : accent.withAlpha(0.35f));
                g.drawRoundedRectangle(cell, 7.0f, isPlayhead ? 1.6f : 1.0f);

                if (on)
                {
                    const float r = juce::jmin(cell.getWidth(), cell.getHeight())
                                    * (isPlayhead ? 0.34f : 0.28f);
                    g.setColour(accent);
                    g.fillEllipse(cell.getCentreX() - r, cell.getCentreY() - r,
                                  r * 2.0f, r * 2.0f);
                }
            }
        }
    }

    void mouseDown(const juce::MouseEvent& event) override
    {
        if (drums == nullptr)
            return;
        const auto area = getLocalBounds().toFloat();
        const float labelW = 118.0f;
        const float headerH = 18.0f;
        const float cellW = (area.getWidth() - labelW) / numSteps;
        const float cellH = (area.getHeight() - headerH) / numDrums;
        const int step = static_cast<int>((event.position.x - labelW) / cellW);
        const int row = static_cast<int>((event.position.y - headerH) / cellH);
        if (step < 0 || step >= numSteps || row < 0 || row >= numDrums)
            return;
        const int drum = rowOrder[(size_t) row];
        drums->togglePatternStep(drums->currentPattern(), drum, step);
        if (onDrumSelected)
            onDrumSelected(drum);
        repaint();
    }

private:
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SequencerGrid)
};

//==============================================================================
// Studio view: original minimalist line-art drum kit on white. Click a drum
// to play it; drums flash when triggered by MIDI or the sequencer.
class StudioKit : public juce::Component
{
public:
    StudioKit() { setMouseCursor(juce::MouseCursor::PointingHandCursor); }

    int kitVisual = 0;   // visual style of the selected drum kit
    juce::String kitName;
    std::function<juce::Colour()> accentProvider;
    std::function<void(int)> onDrumClicked;

    void flash(int drum)
    {
        if (drum >= 0 && drum < numDrums)
        {
            flashAmounts[(size_t) drum] = 1.0f;
            repaint();
        }
    }

    void tickFlash()
    {
        bool any = false;
        for (auto& amount : flashAmounts)
            if (amount > 0.0f)
            {
                amount = juce::jmax(0.0f, amount - 0.05f);
                any = true;
            }
        if (any)
            repaint();
    }

    void paint(juce::Graphics& g) override
    {
        const juce::Colour accent = accentProvider ? accentProvider()
                                                   : juce::Colour(0xff00a8b8);
        const auto area = getLocalBounds().toFloat();
        const bool digital = (kitVisual >= 4 && kitVisual <= 6);

        // Kit name, clear in the Studio view.
        g.setColour(juce::Colour(0xff2b2b2b));
        g.setFont(juce::Font(16.0f, juce::Font::bold));
        g.drawText("Kit: " + kitName,
                   juce::Rectangle<float>(area.getX() + 18.0f, area.getY() + 4.0f,
                                          320.0f, 22.0f),
                   juce::Justification::centredLeft);

        if (digital)
        {
            // Digital kits: a clean pad-machine panel instead of stands.
            auto panel = area.reduced(10.0f, 34.0f).withTrimmedTop(6.0f);
            g.setColour(juce::Colours::white);
            g.fillRoundedRectangle(panel, 10.0f);
            g.setColour(accent.withAlpha(0.6f));
            g.drawRoundedRectangle(panel, 10.0f, 1.3f);
            // Circuit traces connecting the pads.
            g.setColour(accent.withAlpha(0.30f));
            for (int drum = 0; drum < numDrums; ++drum)
            {
                const auto b = drumBounds(drum);
                g.drawLine(panel.getCentreX(), panel.getBottom() - 14.0f,
                           b.getCentreX(), b.getBottom(), 0.9f);
                g.fillEllipse(b.getCentreX() - 2.0f, panel.getBottom() - 16.0f,
                              4.0f, 4.0f);
            }
            for (int drum = 0; drum < numDrums; ++drum)
                drawDrum(g, drum, accent);
            return;
        }

        // Studio floor line (lo-fi gets a soft wavy floor).
        const float floorY = area.getY() + area.getHeight() * 0.90f;
        g.setColour(accent.withAlpha(0.45f));
        g.drawLine(area.getX() + 18.0f, floorY, area.getRight() - 18.0f, floorY, 1.2f);
        g.setColour(accent.withAlpha(0.18f));
        if (kitVisual == 7)
        {
            juce::Path wave;
            wave.startNewSubPath(area.getX() + 48.0f, floorY + 9.0f);
            for (float x = area.getX() + 48.0f; x < area.getRight() - 48.0f; x += 24.0f)
                wave.quadraticTo(x + 12.0f, floorY + 3.0f, x + 24.0f, floorY + 9.0f);
            g.strokePath(wave, juce::PathStrokeType(1.4f));
        }
        else
        {
            g.drawLine(area.getX() + 48.0f, floorY + 9.0f,
                       area.getRight() - 48.0f, floorY + 9.0f, 1.0f);
        }
        if (kitVisual == 3) // Estudio: subtle studio panel outline
        {
            g.setColour(accent.withAlpha(0.35f));
            g.drawRoundedRectangle(area.reduced(8.0f, 30.0f).withTrimmedTop(4.0f),
                                   14.0f, 1.0f);
        }

        // Stands first, so the drums sit on top of them.
        g.setColour(accent.withAlpha(0.55f));
        for (int drum : { 7, 3, 2, 8 }) // crash, open hat, closed hat, ride
        {
            const auto b = drumBounds(drum);
            g.drawLine(b.getCentreX(), b.getCentreY(), b.getCentreX(), floorY, 1.2f);
            g.drawLine(b.getCentreX(), floorY, b.getCentreX() - 16.0f, floorY + 7.0f, 1.2f);
            g.drawLine(b.getCentreX(), floorY, b.getCentreX() + 16.0f, floorY + 7.0f, 1.2f);
        }
        // Snare stand.
        {
            const auto b = drumBounds(1);
            g.drawLine(b.getCentreX(), b.getBottom(), b.getCentreX(), floorY, 1.2f);
            g.drawLine(b.getCentreX(), floorY, b.getCentreX() - 15.0f, floorY + 7.0f, 1.2f);
            g.drawLine(b.getCentreX(), floorY, b.getCentreX() + 15.0f, floorY + 7.0f, 1.2f);
        }
        // Tom mount from the kick.
        {
            const auto kick = drumBounds(0);
            g.drawLine(kick.getCentreX(), kick.getY(),
                       drumBounds(6).getCentreX(), drumBounds(6).getBottom(), 1.2f);
            g.drawLine(kick.getCentreX(), kick.getY(),
                       drumBounds(5).getCentreX(), drumBounds(5).getBottom(), 1.2f);
        }

        for (int drum = 0; drum < numDrums; ++drum)
            drawDrum(g, drum, accent);
    }

    void mouseDown(const juce::MouseEvent& event) override
    {
        // Front drums first so overlaps favour kick/snare/toms.
        for (int drum : { 0, 1, 4, 5, 6, 2, 3, 8, 7 })
        {
            if (drumBounds(drum).contains(event.position))
            {
                flash(drum);
                if (onDrumClicked)
                    onDrumClicked(drum);
                return;
            }
        }
    }

private:
    // Kit layout as fractions of the component (x, y, w, h).
    juce::Rectangle<float> drumBounds(int drum) const
    {
        static constexpr std::array<std::array<float, 4>, numDrums> layout {{
            { 0.40f, 0.50f, 0.28f, 0.36f }, // Kick
            { 0.13f, 0.56f, 0.23f, 0.21f }, // Snare
            { 0.04f, 0.32f, 0.21f, 0.12f }, // Closed Hat
            { 0.38f, 0.06f, 0.23f, 0.13f }, // Open Hat
            { 0.75f, 0.36f, 0.20f, 0.23f }, // Low Tom
            { 0.54f, 0.27f, 0.18f, 0.18f }, // Mid Tom
            { 0.35f, 0.27f, 0.18f, 0.18f }, // High Tom
            { 0.05f, 0.07f, 0.24f, 0.14f }, // Crash
            { 0.70f, 0.07f, 0.26f, 0.15f }  // Ride
        }};
        const auto area = getLocalBounds().toFloat();
        const auto& f = layout[(size_t) drum];
        return { area.getX() + f[0] * area.getWidth(),
                 area.getY() + f[1] * area.getHeight(),
                 f[2] * area.getWidth(),
                 f[3] * area.getHeight() };
    }

    void drawDrum(juce::Graphics& g, int drum, juce::Colour accent)
    {
        const auto& info = drumInfos[(size_t) drum];
        const float flashAmount = flashAmounts[(size_t) drum];
        auto b = drumBounds(drum);
        if (flashAmount > 0.0f)
            b = b.expanded(3.0f * flashAmount);

        const bool digital = (kitVisual >= 4 && kitVisual <= 6);
        const float lineW = kitVisual == 1 ? 2.4f : kitVisual == 7 ? 2.0f : 1.6f;
        g.setColour(juce::Colours::white);
        if (digital) g.fillRoundedRectangle(b, 8.0f); else g.fillEllipse(b);
        if (flashAmount > 0.0f)
        {
            g.setColour(accent.withAlpha(0.25f * flashAmount));
            if (digital) g.fillRoundedRectangle(b, 8.0f); else g.fillEllipse(b);
        }
        g.setColour(accent);
        if (digital) g.drawRoundedRectangle(b, 8.0f, lineW);
        else         g.drawEllipse(b, lineW);
        if (kitVisual == 1 && drum == 7) // Rock: extra crash ring
        {
            g.setColour(accent.withAlpha(0.5f));
            g.drawEllipse(b.expanded(7.0f, 4.0f), 1.2f);
        }

        if (info.isCymbal)
        {
            // Concentric cymbal rings + bell (jazz ride gets extra rings).
            g.setColour(accent.withAlpha(0.6f));
            g.drawEllipse(b.reduced(b.getWidth() * 0.18f, b.getHeight() * 0.22f), 1.0f);
            g.drawEllipse(b.reduced(b.getWidth() * 0.34f, b.getHeight() * 0.38f), 1.0f);
            if (kitVisual == 2 && drum == 8)
                g.drawEllipse(b.reduced(b.getWidth() * 0.08f, b.getHeight() * 0.10f), 1.0f);
            g.setColour(accent);
            g.fillEllipse(b.getCentreX() - 3.0f, b.getCentreY() - 3.0f, 6.0f, 6.0f);
        }
        else
        {
            // Drum head ring + centre dot; kick gets a port hole.
            g.setColour(accent.withAlpha(0.6f));
            g.drawEllipse(b.reduced(b.getWidth() * 0.10f, b.getHeight() * 0.10f), 1.0f);
            if (drum == 0)
            {
                const float r = b.getWidth() * 0.09f;
                g.setColour(accent);
                g.drawEllipse(b.getRight() - b.getWidth() * 0.30f - r,
                              b.getBottom() - b.getHeight() * 0.30f - r,
                              r * 2.0f, r * 2.0f, 1.4f);
            }
            else
            {
                g.setColour(accent);
                g.fillEllipse(b.getCentreX() - 2.5f, b.getCentreY() - 2.5f, 5.0f, 5.0f);
                if (kitVisual == 2 && drum == 1) // Jazz brushes on the snare
                {
                    g.setColour(accent.withAlpha(0.55f));
                    for (int i = -2; i <= 2; ++i)
                        g.drawLine(b.getX() + b.getWidth() * 0.18f,
                                   b.getCentreY() + i * 6.0f,
                                   b.getRight() - b.getWidth() * 0.18f,
                                   b.getCentreY() + i * 6.0f - 10.0f, 1.0f);
                }
            }
        }

        g.setColour(juce::Colour(0xff2b2b2b));
        g.setFont(juce::Font(12.0f, juce::Font::bold));
        g.drawText(juce::String(info.name) + "  " + midiNoteName(info.midiNote),
                   juce::Rectangle<float>(b.getX() - 20.0f, b.getBottom() + 2.0f,
                                          b.getWidth() + 40.0f, 16.0f),
                   juce::Justification::centred);
    }

    std::array<float, numDrums> flashAmounts {};
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(StudioKit)
};

//==============================================================================
class DrumsEditor : public jzare::EditorBase
{
public:
    explicit DrumsEditor(DrumsProcessor& p)
        : jzare::EditorBase(p, "JZARE DRUMS",
                            "Synthesized drum kit  |  Jzare Pack 1.3.0"),
          drums(p)
    {
        // MIDI channel selector + activity light in the header.
        midiLabel.setText("MIDI:", juce::dontSendNotification);
        midiLabel.setFont(juce::Font(13.0f, juce::Font::bold));
        midiLabel.setColour(juce::Label::textColourId, juce::Colour(0xff2b2b2b));
        midiLabel.setJustificationType(juce::Justification::centredRight);
        addAndMakeVisible(midiLabel);

        midiCombo.addItem("Todos", 1);
        for (int ch = 1; ch <= 16; ++ch)
            midiCombo.addItem("Canal " + juce::String(ch), ch + 1);
        addAndMakeVisible(midiCombo);
        midiAttachment = std::make_unique<
            juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
                drums.parameters, "midiChannel", midiCombo);

        // Drum kit type selector: physical and digital kits, each with
        // its own sound and visual style. Applies immediately and is
        // saved with the project.
        kitLabel.setText("Kit:", juce::dontSendNotification);
        kitLabel.setFont(juce::Font(13.0f, juce::Font::bold));
        kitLabel.setColour(juce::Label::textColourId, juce::Colour(0xff2b2b2b));
        kitLabel.setJustificationType(juce::Justification::centredRight);
        addAndMakeVisible(kitLabel);
        for (int k = 0; k < numKits; ++k)
            kitCombo.addItem(kitDisplayName(k), k + 1);
        addAndMakeVisible(kitCombo);
        kitAttachment = std::make_unique<
            juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
                drums.parameters, "kit", kitCombo);
        kitTaglineLabel.setFont(juce::Font(12.5f));
        kitTaglineLabel.setColour(juce::Label::textColourId,
                                  juce::Colour(0xff888888));
        kitTaglineLabel.setJustificationType(juce::Justification::centredLeft);
        addAndMakeVisible(kitTaglineLabel);

        // View tabs.
        const char* tabNames[3] = { "Pads", "Secuenciador", "Studio" };
        for (int i = 0; i < 3; ++i)
        {
            auto& tab = tabButtons[(size_t) i];
            tab.setButtonText(tabNames[i]);
            tab.setClickingTogglesState(true);
            tab.setRadioGroupId(7101);
            tab.onClick = [this, i] { setView(i); };
            addAndMakeVisible(tab);
        }
        tabButtons[0].setToggleState(true, juce::dontSendNotification);

        jzare::styleSectionLabel(padsLabel, "KIT");
        addAndMakeVisible(padsLabel);
        jzare::styleSectionLabel(controlsLabel, "DRUM");
        addAndMakeVisible(controlsLabel);

        selectedLabel.setFont(juce::Font(17.0f, juce::Font::bold));
        selectedLabel.setColour(juce::Label::textColourId, juce::Colour(0xff2b2b2b));
        selectedLabel.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(selectedLabel);

        hintLabel.setFont(juce::Font(12.5f));
        hintLabel.setColour(juce::Label::textColourId, juce::Colour(0xff888888));
        hintLabel.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(hintLabel);

        for (int i = 0; i < numDrums; ++i)
        {
            auto& pad = pads[(size_t) i];
            pad.index = i;
            pad.accentProvider = [this] { return accent(); };
            pad.onClicked = [this](int padIndex)
            {
                selectDrum(padIndex);
                pads[(size_t) padIndex].flash();
                drums.triggerDrum(padIndex, 0.9f);
            };
            addAndMakeVisible(pad);
        }

        // Sequencer controls.
        playButton.setButtonText("Play");
        playButton.onClick = [this]
        {
            if (auto* param = drums.parameters.getParameter("seqPlaying"))
                param->setValueNotifyingHost(
                    drums.paramValue("seqPlaying") > 0.5f ? 0.0f : 1.0f);
        };
        addAndMakeVisible(playButton);

        seqToggle.init(*this, drums.parameters, "seqEnabled", "Secuenciador");

        for (int i = 0; i < numPatterns; ++i)
        {
            auto& button = patternButtons[(size_t) i];
            button.setButtonText(juce::String::charToString(
                static_cast<juce::juce_wchar>('A' + i)));
            button.setClickingTogglesState(true);
            button.setRadioGroupId(7102);
            button.onClick = [this, i]
            {
                if (auto* param = drums.parameters.getParameter("seqPattern"))
                    param->setValueNotifyingHost(static_cast<float>(i) / 7.0f);
                sequencerGrid.repaint();
            };
            addAndMakeVisible(button);
        }

        clearButton.setButtonText("Clear");
        clearButton.onClick = [this]
        {
            drums.clearPattern(drums.currentPattern());
            sequencerGrid.repaint();
        };
        addAndMakeVisible(clearButton);

        bpmLabel.setFont(juce::Font(13.0f, juce::Font::bold));
        bpmLabel.setColour(juce::Label::textColourId, juce::Colour(0xff2b2b2b));
        bpmLabel.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(bpmLabel);

        sequencerGrid.drums = &drums;
        sequencerGrid.accentProvider = [this] { return accent(); };
        sequencerGrid.onDrumSelected = [this](int drum) { selectDrum(drum); };
        addAndMakeVisible(sequencerGrid);

        studioKit.accentProvider = [this] { return accent(); };
        studioKit.onDrumClicked = [this](int drum)
        {
            selectDrum(drum);
            drums.triggerDrum(drum, 0.9f);
        };
        addAndMakeVisible(studioKit);

        volumeKnob.init(*this, drums.parameters, "drum0vol", "Volume", 0);
        tuneKnob.init(*this, drums.parameters, "drum0tune", "Tune (st)", 1);
        panKnob.init(*this, drums.parameters, "drum0pan", "Pan", 0);
        masterKnob.init(*this, drums.parameters, "master", "Master", 0);
        swingKnob.init(*this, drums.parameters, "seqSwing", "Swing %", 0);

        selectDrum(0);
        setView(0);
        initSize(1100, 760);
    }

    void paint(juce::Graphics& g) override
    {
        jzare::EditorBase::paint(g);
        drawPanel(g, mainPanel);
        drawPanel(g, controlsPanel);

        // MIDI activity light next to the channel selector.
        const auto dot = midiDotBounds.toFloat();
        g.setColour(juce::Colours::white);
        g.fillEllipse(dot);
        if (midiFlash > 0.0f)
        {
            g.setColour(accent().withAlpha(0.85f * midiFlash));
            g.fillEllipse(dot);
        }
        g.setColour(accent());
        g.drawEllipse(dot, 1.3f);
    }

    void resized() override
    {
        jzare::EditorBase::resized();

        midiLabel.setBounds(536, 22, 46, 24);
        midiCombo.setBounds(586, 20, 122, 28);
        midiDotBounds = juce::Rectangle<int>(716, 27, 14, 14);

        auto content = juce::Rectangle<int>(16, 86, getWidth() - 32,
                                            getHeight() - 86 - 52);
        auto tabBar = content.removeFromTop(40);
        for (int i = 0; i < 3; ++i)
        {
            tabButtons[(size_t) i].setBounds(tabBar.removeFromLeft(150));
            tabBar.removeFromLeft(10);
        }
        tabBar.removeFromLeft(14);
        kitLabel.setBounds(tabBar.removeFromLeft(36).withSizeKeepingCentre(36, 28));
        tabBar.removeFromLeft(6);
        kitCombo.setBounds(tabBar.removeFromLeft(176).withSizeKeepingCentre(176, 32));
        tabBar.removeFromLeft(10);
        kitTaglineLabel.setBounds(tabBar);
        content.removeFromTop(8);

        controlsPanel = content.removeFromRight(322);
        content.removeFromRight(14);
        mainPanel = content;

        auto mainArea = mainPanel.reduced(16);
        padsLabel.setBounds(mainArea.removeFromTop(22));
        mainArea.removeFromTop(6);

        // Pads view.
        {
            auto padsArea = mainArea;
            const int gap = 12;
            const int padW = (padsArea.getWidth() - gap * 2) / 3;
            const int padH = (padsArea.getHeight() - gap * 2) / 3;
            for (int i = 0; i < numDrums; ++i)
            {
                const int col = i % 3;
                const int row = i / 3;
                pads[(size_t) i].setBounds(padsArea.getX() + col * (padW + gap),
                                           padsArea.getY() + row * (padH + gap),
                                           padW, padH);
            }
        }

        // Sequencer view.
        {
            auto seqArea = mainArea;
            auto controlsRow = seqArea.removeFromTop(36);
            playButton.setBounds(controlsRow.removeFromLeft(84));
            controlsRow.removeFromLeft(10);
            seqToggle.setBounds(controlsRow.removeFromLeft(132));
            controlsRow.removeFromLeft(6);
            for (int i = 0; i < numPatterns; ++i)
            {
                patternButtons[(size_t) i].setBounds(controlsRow.removeFromLeft(36));
                controlsRow.removeFromLeft(5);
            }
            controlsRow.removeFromLeft(5);
            clearButton.setBounds(controlsRow.removeFromLeft(66));
            seqArea.removeFromTop(10);
            sequencerGrid.setBounds(seqArea);
        }

        // Studio view.
        studioKit.setBounds(mainArea);

        auto controls = controlsPanel.reduced(16);
        controlsLabel.setBounds(controls.removeFromTop(22));
        selectedLabel.setBounds(controls.removeFromTop(28));
        controls.removeFromTop(6);

        const int knobGap = 12;
        const int knobW = (controls.getWidth() - knobGap) / 2;
        const int knobH = 140;
        auto row1 = controls.removeFromTop(knobH);
        volumeKnob.setBounds(row1.removeFromLeft(knobW));
        row1.removeFromLeft(knobGap);
        tuneKnob.setBounds(row1);
        controls.removeFromTop(8);
        auto row2 = controls.removeFromTop(knobH);
        panKnob.setBounds(row2.removeFromLeft(knobW));
        row2.removeFromLeft(knobGap);
        masterKnob.setBounds(row2);

        controls.removeFromTop(8);
        auto row3 = controls.removeFromTop(knobH);
        swingKnob.setBounds(row3.removeFromLeft(knobW));
        row3.removeFromLeft(knobGap);
        bpmLabel.setBounds(row3);

        controls.removeFromTop(10);
        hintLabel.setBounds(controls.removeFromTop(64));
    }

    void onTimerTick() override
    {
        // Kit type: keep pads, Studio view and labels in sync (also when
        // the host automates or restores the kit parameter).
        const int kit = drums.currentKit();
        if (kit != lastKitSeen)
        {
            lastKitSeen = kit;
            const int visual = kitStyles[(size_t) kit].visual;
            for (auto& pad : pads)
            {
                pad.kitVisual = visual;
                pad.repaint();
            }
            studioKit.kitVisual = visual;
            studioKit.kitName = kitDisplayName(kit);
            studioKit.repaint();
            kitTaglineLabel.setText(
                juce::String::fromUTF8(kitStyles[(size_t) kit].tagline),
                juce::dontSendNotification);
            setView(view); // refresh section title with the kit name
        }

        for (auto& pad : pads)
            pad.tickFlash();
        studioKit.tickFlash();

        // Flash pads / studio drums when MIDI or the sequencer hits them.
        for (int i = 0; i < numDrums; ++i)
        {
            const auto count = drums.hitCounters[(size_t) i].load();
            if (count != lastHitSeen[(size_t) i])
            {
                lastHitSeen[(size_t) i] = count;
                pads[(size_t) i].flash();
                studioKit.flash(i);
            }
        }

        // MIDI activity light.
        const int midiCount = drums.midiActivityCounter.load();
        if (midiCount != lastMidiSeen)
        {
            lastMidiSeen = midiCount;
            midiFlash = 1.0f;
        }
        if (midiFlash > 0.0f)
        {
            midiFlash = juce::jmax(0.0f, midiFlash - 0.05f);
            repaint(0, 0, getWidth(), 86);
        }

        // Sequencer playhead, play button, pattern buttons, BPM.
        const int step = drums.sequencerStep.load();
        if (step != lastStepSeen)
        {
            lastStepSeen = step;
            if (view == 1)
                sequencerGrid.repaint();
        }
        const bool playing = drums.paramValue("seqPlaying") > 0.5f;
        const auto playText = playing ? juce::String("Stop") : juce::String("Play");
        if (playButton.getButtonText() != playText)
            playButton.setButtonText(playText);
        const int pattern = drums.currentPattern();
        for (int i = 0; i < numPatterns; ++i)
            if (patternButtons[(size_t) i].getToggleState() != (i == pattern))
                patternButtons[(size_t) i].setToggleState(i == pattern,
                                                          juce::dontSendNotification);
        const int bpm = static_cast<int>(std::round(drums.displayBpm.load()));
        const auto bpmText = "BPM " + juce::String(bpm);
        if (bpmLabel.getText() != bpmText)
            bpmLabel.setText(bpmText, juce::dontSendNotification);
    }

private:
    void setView(int newView)
    {
        view = juce::jlimit(0, 2, newView);
        for (int i = 0; i < 3; ++i)
            tabButtons[(size_t) i].setToggleState(i == view,
                                                  juce::dontSendNotification);
        for (auto& pad : pads)
            pad.setVisible(view == 0);
        const bool seq = (view == 1);
        playButton.setVisible(seq);
        seqToggle.button.setVisible(seq);
        for (auto& button : patternButtons)
            button.setVisible(seq);
        clearButton.setVisible(seq);
        sequencerGrid.setVisible(seq);
        swingKnob.slider.setVisible(seq);
        swingKnob.label.setVisible(seq);
        bpmLabel.setVisible(seq);
        studioKit.setVisible(view == 2);

        padsLabel.setText((view == 0 ? "KIT - "
                          : view == 1 ? "SECUENCIADOR - " : "STUDIO - ")
                              + kitDisplayName(drums.currentKit()).toUpperCase(),
                          juce::dontSendNotification);
        hintLabel.setText(
            view == 0 ? "Click a pad to hear it.\n"
                        "Play the kit from your MIDI keyboard or piano roll.\n"
                        "Put Jzare Drums on a MIDI track in Ableton."
            : view == 1 ? "Click cells to make your pattern.\n"
                          "Patterns A-D come ready; E-H are yours.\n"
                          "Tempo follows Ableton."
                        : "Click a drum to play it.\n"
                          "It lights up with MIDI and the sequencer.",
            juce::dontSendNotification);
        repaint();
    }

    void selectDrum(int index)
    {
        selected = juce::jlimit(0, numDrums - 1, index);
        for (int i = 0; i < numDrums; ++i)
            pads[(size_t) i].selected = (i == selected);

        volumeKnob.attach(drums.parameters, drumParamId(selected, "vol").c_str());
        tuneKnob.attach(drums.parameters, drumParamId(selected, "tune").c_str());
        panKnob.attach(drums.parameters, drumParamId(selected, "pan").c_str());

        const auto& info = drumInfos[(size_t) selected];
        selectedLabel.setText(juce::String(info.name) + "  -  "
                                  + midiNoteName(info.midiNote) + "  -  MIDI "
                                  + juce::String(info.midiNote),
                              juce::dontSendNotification);
        repaint();
    }

    DrumsProcessor& drums;
    std::array<DrumPad, numDrums> pads;
    SequencerGrid sequencerGrid;
    StudioKit studioKit;
    std::array<juce::TextButton, 3> tabButtons;
    std::array<juce::TextButton, numPatterns> patternButtons;
    juce::TextButton playButton, clearButton;
    jzare::Toggle seqToggle;
    juce::ComboBox midiCombo, kitCombo;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment>
        kitAttachment;
    juce::Label kitLabel, kitTaglineLabel;
    int lastKitSeen = -1;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment>
        midiAttachment;
    juce::Label midiLabel;
    juce::Rectangle<int> midiDotBounds;
    float midiFlash = 0.0f;
    int lastMidiSeen = 0;
    int lastStepSeen = -2;
    std::array<juce::uint32, numDrums> lastHitSeen {};
    jzare::Knob volumeKnob, tuneKnob, panKnob, masterKnob, swingKnob;
    juce::Label padsLabel, controlsLabel, selectedLabel, hintLabel, bpmLabel;
    juce::Rectangle<int> mainPanel, controlsPanel;
    int selected = 0;
    int view = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DrumsEditor)
};

juce::AudioProcessorEditor* DrumsProcessor::createEditor()
{
    return new DrumsEditor(*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new DrumsProcessor();
}
