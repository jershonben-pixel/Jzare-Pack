// Jzare Drums - synthesized drum kit instrument (Jzare Pack).
// Original Jzare identity and line artwork only; all sounds are synthesized,
// no samples are used.

#include "Common.h"

#include <algorithm>
#include <atomic>

namespace
{

constexpr int numDrums = 9;
constexpr int maxVoices = 96;
constexpr int maxFadeVoices = 16;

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
    // Octave numbering with middle C = C3, as in a typical piano roll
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


// Gentle saturation curve (fast tanh approximation), used per voice and
// on the 2x-oversampled master bus.
inline float softClip(float x)
{
    x = juce::jlimit(-4.0f, 4.0f, x);
    const float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

inline float flushTiny(float x)
{
    return std::abs(x) < 1.0e-15f ? 0.0f : x;
}

// RBJ band-pass (constant 0 dB peak gain); Common.h has no band-pass type.
inline jzare::BiquadCoeffs bandpassCoeffs(double freq, double q, double sr)
{
    freq = juce::jlimit(20.0, sr * 0.45, freq);
    q = juce::jlimit(0.2, 12.0, q);
    const double w = juce::MathConstants<double>::twoPi * freq / sr;
    const double alpha = std::sin(w) / (2.0 * q);
    const double a0 = 1.0 + alpha;
    return { alpha / a0, 0.0, -alpha / a0,
             -2.0 * std::cos(w) / a0, (1.0 - alpha) / a0 };
}

// ---- Cuarto / Sala (room) types -------------------------------------------
// Each type changes the room engine itself: delay-line lengths (size),
// RT60, pre-delay, early-reflection level, damping frequency, diffusion
// and wet high-pass. The Size / Acustica / Tapete / Decay / Reflexiones
// controls then reshape the selected room further.
struct RoomPreset
{
    const char* name;
    const char* hint;
    float sizeScale;   // delay lengths / room dimensions
    float rt60;        // seconds
    float predelayMs;
    float early;       // early-reflection level
    float wet;         // overall wet level (0 = dry)
    float dampFreq;    // feedback damping low-pass, Hz
    float diffusion;   // allpass diffusion amount 0..1
    float hpFreq;      // wet high-pass, Hz (keeps the low end clean)
};

constexpr int numRoomTypes = 8;
constexpr std::array<RoomPreset, numRoomTypes> roomPresets {{
    // name                hint                                                  size  rt60  pre   early wet   damp   diff  hp
    { "Seco",              "Sin cuarto: sonido seco\ny directo, sin reflexiones.", 0.70f, 0.25f,  0.0f, 0.00f, 0.00f, 8000.0f, 0.30f, 150.0f },
    { "Cuarto peque\xc3\xb1o", "Reflexiones cercanas y\nr\xc3\xa1pidas, cuarto \xc3\xadntimo.", 0.55f, 0.55f,  6.0f, 0.90f, 0.75f, 6500.0f, 0.45f, 180.0f },
    { "Estudio",           "Sala controlada: cola corta\ny reflexiones suaves.",  0.85f, 0.80f, 10.0f, 0.65f, 0.70f, 7500.0f, 0.60f, 140.0f },
    { "Sala grande",       "Espacio amplio, cola larga\ny reflexiones abiertas.", 1.35f, 1.90f, 22.0f, 0.80f, 1.00f, 9000.0f, 0.70f, 100.0f },
    { "Bodega/Garage",     "Concreto duro: reflexiones\nfuertes y cola oscura.",   1.15f, 1.60f, 16.0f, 1.05f, 0.95f, 5200.0f, 0.50f,  90.0f },
    { "Iglesia/Catedral",  "Cola muy larga y difusa,\npre-delay amplio.",          2.00f, 4.20f, 38.0f, 0.55f, 1.15f, 7000.0f, 0.85f,  80.0f },
    { "Ba\xc3\xb1o",       "Azulejo brillante: eco corto,\nduro y muy presente.",  0.38f, 0.95f,  4.0f, 1.25f, 0.90f, 11000.0f, 0.35f, 220.0f },
    { "Exterior",          "Aire libre: casi sin cola,\nsolo ecos lejanos.",       0.90f, 0.30f, 26.0f, 0.45f, 0.28f, 10000.0f, 0.25f, 200.0f }
}};

juce::String roomTypeName(int type)
{
    return juce::String::fromUTF8(
        roomPresets[(size_t) juce::jlimit(0, numRoomTypes - 1, type)].name);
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
    double getTailLengthSeconds() const override { return 6.0; }

    juce::AudioProcessorEditor* createEditor() override;

    void prepare(double sampleRate, int samplesPerBlock) override
    {
        for (auto& voice : voices)
            voice.active = false;
        for (auto& voice : fadeVoices)
            voice.active = false;
        powerFadeState = 1.0f;
        freeStepPhase = 0.0;
        lastHostStep = -1;
        wasSequencerPlaying = false;
        sequencerStep.store(-1);

        // Preallocate every buffer the audio thread needs; processBlock
        // itself never allocates.
        const double sr = juce::jmax(8000.0, sampleRate);
        sendBuffer.setSize(2, juce::jmax(16384, samplesPerBlock));
        sendBuffer.clear();

        auto pow2AtLeast = [](double samples)
        {
            int size = 1024;
            while (size < samples)
                size *= 2;
            return size;
        };
        // Pre-delay + early-reflection taps (up to ~0.45 s).
        const int earlySize = pow2AtLeast(sr * 0.45);
        earlyL.assign((size_t) earlySize, 0.0f);
        earlyR.assign((size_t) earlySize, 0.0f);
        earlyPos = 0;
        // Feedback delay network lines (longest: cathedral size).
        const int fdnSize = pow2AtLeast(sr * 0.30);
        for (auto& line : fdnLines)
            line.assign((size_t) fdnSize, 0.0f);
        fdnPos = 0;
        fdnLpState.fill(0.0);
        fdnDcState.fill(0.0);
        fdnDcPrev.fill(0.0);
        // Input diffusion allpasses.
        const int apSize = pow2AtLeast(sr * 0.02);
        for (auto& ap : diffusers)
        {
            ap.buffer.assign((size_t) apSize, 0.0f);
            ap.pos = 0;
        }
        wetLpStateL = wetLpStateR = 0.0;
        wetHpL.reset();
        wetHpR.reset();
        lastWetHpFreq = -1.0;
        for (auto& ch : busChannels)
            ch.reset();

        // Smoothed parameters start at their current values (no ramp-up
        // from zero on the first block).
        smoothCoeff = 1.0f - std::exp(-1.0f / static_cast<float>(sr * 0.02));
        masterState = paramValue("master") / 100.0f;
        glueState = paramValue("glue") / 100.0f;
        wetGainState = 0.0f;
        smoothedSize = paramValue("roomSize") / 100.0f;
        smoothedAcoustic = paramValue("roomAcoustic") / 100.0f;
        smoothedRug = paramValue("roomRug") / 100.0f;
        smoothedDecay = paramValue("roomDecay") / 100.0f;
        smoothedEarly = paramValue("roomEarly") / 100.0f;
        smoothedTone = paramValue("tone") / 50.0f;
        const auto& preset = roomPresets[(size_t) currentRoomType()];
        smoothRt60 = preset.rt60;
        smoothSizeScale = preset.sizeScale;
        smoothPredelayMs = preset.predelayMs;
        smoothEarlyLevel = preset.early;
        smoothWetLevel = preset.wet;
        smoothDampFreq = preset.dampFreq;
        smoothDiffusion = preset.diffusion;
        smoothHpFreq = preset.hpFreq;
        lastToneForCoeffs = 999.0f;
        wasPowered = true;
    }

    int currentRoomType() const
    {
        return juce::jlimit(0, numRoomTypes - 1,
                            static_cast<int>(paramValue("roomType")));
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

        // Power off fades out over ~12 ms (voices + room tail) instead
        // of cutting the audio abruptly; then silence.
        const bool powered = isPowered();
        const bool fadingOut = !powered && powerFadeState > 0.0f;
        if (!powered && !fadingOut)
        {
            pendingDrum.store(-1);
            if (wasPowered)
            {
                wasPowered = false;
                for (auto& voice : voices)
                    voice.active = false;
                resetRoomAndBus();
            }
            return;
        }
        if (powered)
        {
            wasPowered = true;
            powerFadeState = 1.0f;
        }

        const int numSamples = buffer.getNumSamples();
        const int numChannels = buffer.getNumChannels();
        if (numSamples <= 0 || numChannels <= 0)
            return;

        // Per-drum room sends accumulate here during the segments.
        sendBuffer.clear(0, juce::jmin(numSamples, sendBuffer.getNumSamples()));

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

        // Pad / studio click queued from the UI (not while fading out).
        const int pending = pendingDrum.exchange(-1);
        if (pending >= 0 && !fadingOut)
            addTrigger(0, pending, pendingVelocity.load());

        // MIDI notes. The channel selector chooses which MIDI channel the
        // kit listens to: 0 = Todos (all channels), 1-16 = that channel.
        const int midiChannel = juce::jlimit(0, 16,
                                             static_cast<int>(paramValue("midiChannel")));
        for (const auto metadata : midiMessages)
        {
            if (fadingOut)
                break;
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
        if (!fadingOut)
            collectSequencerTriggers(numSamples, addTrigger);
        else
            sequencerStep.store(-1);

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
                const float rate = static_cast<float>(
                    1.0 / (0.010 * juce::jmax(8000.0, currentSampleRate)));
                for (auto& voice : voices)
                    if (voice.active && voice.fadeRate <= 0.0f)
                        voice.fadeRate = rate;
                for (auto& voice : fadeVoices)
                    if (voice.active)
                        voice.fadeRate = rate;
            }
            else if (trigger.drum >= 0)
            {
                startVoice(trigger.drum, trigger.velocity);
            }
            // allNotesOff keeps the room tail ringing naturally.
        }

        if (renderedUpTo < numSamples)
            renderSegment(buffer, renderedUpTo, numSamples);

        // Cuarto / Sala room, tone shelves, 2x-oversampled glue
        // saturation and smoothed master volume.
        processBus(buffer, numSamples, numChannels);

        if (fadingOut)
        {
            const float rate = 1.0f / static_cast<float>(
                juce::jmax(8000.0, currentSampleRate) * 0.012);
            for (int i = 0; i < numSamples; ++i)
            {
                powerFadeState = juce::jmax(0.0f, powerFadeState - rate);
                for (int ch = 0; ch < numChannels; ++ch)
                    buffer.getWritePointer(ch)[i] *= powerFadeState;
            }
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

        // Cuarto / Sala: room type plus amount, size, acoustic treatment,
        // rug (tapete), decay/damping and early reflections. All saved
        // with the project and applied on top of every kit.
        juce::StringArray roomNames;
        for (int t = 0; t < numRoomTypes; ++t)
            roomNames.add(roomTypeName(t));
        layout.add(jzare::choiceParameter("roomType", "Cuarto / Sala",
                                          roomNames, 2));
        layout.add(jzare::floatParameter("room", "Room Amount",
                                         0.0f, 100.0f, 35.0f));
        layout.add(jzare::floatParameter("roomSize", "Room Size",
                                         0.0f, 100.0f, 50.0f));
        layout.add(jzare::floatParameter(
            "roomAcoustic",
            juce::String::fromUTF8("Ac\xc3\xbastica").toRawUTF8(),
            0.0f, 100.0f, 35.0f));
        layout.add(jzare::floatParameter("roomRug", "Tapete",
                                         0.0f, 100.0f, 25.0f));
        layout.add(jzare::floatParameter("roomDecay", "Room Decay",
                                         0.0f, 100.0f, 50.0f));
        layout.add(jzare::floatParameter("roomEarly", "Reflexiones",
                                         0.0f, 100.0f, 60.0f));

        // Master bus glue saturation and tone (low/high shelf tilt).
        layout.add(jzare::floatParameter("glue", "Glue",
                                         0.0f, 100.0f, 35.0f));
        layout.add(jzare::floatParameter("tone", "Tone",
                                         -50.0f, 50.0f, 0.0f));

        layout.add(jzare::beginnerModeParameter());
        layout.add(jzare::accentParameter());
        layout.add(jzare::powerParameter());
        return layout;
    }

    // Multi-layer synthesized voice: body (sine + harmonics with pitch
    // envelope), transient click, filtered noise and metallic partials,
    // each with its own incremental envelope (no exp() per sample).
    struct Voice
    {
        bool active = false;
        int type = 0;
        double time = 0.0;
        double duration = 0.5;
        double phase = 0.0, phase2 = 0.0, phase3 = 0.0;
        std::array<double, 8> partialPhases {};
        std::array<double, 8> partialFreqs {};
        std::array<double, 8> partialLevels {};
        std::array<double, 8> partialEnvs {};
        std::array<double, 8> partialCoeffs {};
        float gain = 0.0f;
        float velocity = 0.0f;
        float bright = 1.0f;        // velocity + kit brightness
        float tuneFactor = 1.0f;
        float panLeft = 0.7071f;
        float panRight = 0.7071f;
        float sendLevel = 0.5f;     // per-drum room send
        float kitNoise = 1.0f;
        float kitClick = 1.0f;
        float kitDrive = 0.0f;
        float fadeGain = 1.0f;      // closed hat choking an open hat
        float fadeRate = 0.0f;
        juce::uint32 noiseState = 22222u;
        juce::uint32 noiseState2 = 987654321u;
        jzare::Biquad filterA, filterB, filterC, filterD;
        // Incremental envelopes: env *= coeff each sample.
        double envBody = 1.0, envBodyCoeff = 1.0;
        double envNoise = 1.0, envNoiseCoeff = 1.0;
        double envClick = 1.0, envClickCoeff = 1.0;
        double envShell = 1.0, envShellCoeff = 1.0;
        double pitchEnv = 1.0, pitchCoeff = 1.0;
        double bodyFreq = 100.0, pitchDrop = 0.0;
        double attackGain = 0.0, attackInc = 1.0;
        double clickAttackGain = 0.0, clickAttackInc = 1.0;

        float nextNoise()
        {
            noiseState = noiseState * 1664525u + 1013904223u;
            const auto v = static_cast<juce::int32>(noiseState >> 9) & 0x7fffff;
            return static_cast<float>(v) / 4194304.0f - 1.0f;
        }
        float nextNoise2()
        {
            noiseState2 = noiseState2 * 1664525u + 1013904223u;
            const auto v = static_cast<juce::int32>(noiseState2 >> 9) & 0x7fffff;
            return static_cast<float>(v) / 4194304.0f - 1.0f;
        }
    };

    static double durationFor(int type)
    {
        switch (type)
        {
            case 0: return 0.55;   // kick
            case 1: return 0.35;   // snare
            case 2: return 0.10;   // closed hat
            case 3: return 0.65;   // open hat
            case 4: case 5: case 6: return 0.75; // toms
            case 7: return 1.90;   // crash
            case 8: return 1.25;   // ride
            default: return 0.5;
        }
    }

    // Room send per drum: snare/toms/cymbals feed the room, kick stays
    // mostly dry so the low end remains tight in every room type.
    static float roomSendFor(int type)
    {
        switch (type)
        {
            case 0: return 0.12f;  // kick
            case 1: return 0.90f;  // snare
            case 2: return 0.35f;  // closed hat
            case 3: return 0.70f;  // open hat
            case 4: case 5: case 6: return 0.65f; // toms
            case 7: return 0.85f;  // crash
            case 8: return 0.70f;  // ride
            default: return 0.5f;
        }
    }

    void startVoice(int index, float velocity)
    {
        const double sr = juce::jmax(8000.0, currentSampleRate);
        const float vel = juce::jlimit(0.0f, 1.0f, velocity);

        // Only choke group: closed hat smoothly fades open hats (25 ms).
        // Every other drum, including retriggering the same drum, simply
        // overlaps with a fresh voice.
        if (index == 2)
            for (auto& voice : voices)
                if (voice.active && voice.type == 3 && voice.fadeRate <= 0.0f)
                    voice.fadeRate = static_cast<float>(1.0 / (0.025 * sr));

        Voice* chosen = nullptr;
        for (auto& voice : voices)
            if (!voice.active)
            {
                chosen = &voice;
                break;
            }
        if (chosen == nullptr)
        {
            // All 96 voices busy: steal the quietest one (estimated from
            // its envelopes), but copy it to the fade-out pool first so it
            // rings out with an 8 ms fade instead of cutting off.
            double quietest = 1.0e9;
            for (auto& voice : voices)
            {
                const double env = juce::jmax(voice.envBody, voice.envShell,
                                              voice.envNoise);
                const double level = static_cast<double>(voice.gain)
                                     * voice.fadeGain * env
                                     / (1.0 + voice.time * 2.0);
                if (level < quietest)
                {
                    quietest = level;
                    chosen = &voice;
                }
            }
            Voice* fadeSlot = nullptr;
            double oldestFade = -1.0;
            for (auto& voice : fadeVoices)
            {
                if (!voice.active)
                {
                    fadeSlot = &voice;
                    break;
                }
                if (voice.time > oldestFade)
                {
                    oldestFade = voice.time;
                    fadeSlot = &voice;
                }
            }
            if (fadeSlot != nullptr && chosen != nullptr)
            {
                *fadeSlot = *chosen;
                fadeSlot->fadeRate = static_cast<float>(1.0 / (0.008 * sr));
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

        // Deterministic per-hit variation (round-robin feel): tiny pitch,
        // decay, click and pan differences plus a fresh noise seed, so
        // repeated hits never sound like a machine-gun sample.
        auto nextRandom = [this]
        {
            rngState ^= rngState << 13;
            rngState ^= rngState >> 17;
            rngState ^= rngState << 5;
            return static_cast<float>(rngState >> 8) / 16777216.0f;
        };
        const float pitchVar = 1.0f + (nextRandom() - 0.5f)
                                      * (index >= 2 && index != 4 && index != 5
                                                 && index != 6 ? 0.02f : 0.007f);
        const float decayVar = 0.94f + nextRandom() * 0.12f;
        const float clickVar = 0.90f + nextRandom() * 0.20f;
        const float panVar = (nextRandom() - 0.5f) * 0.04f;

        auto& v = *chosen;
        v = Voice {};
        v.active = true;
        v.type = index;
        v.velocity = vel;
        // Harder hit = brighter and longer, on top of the kit character.
        v.bright = kit.brightness * (0.55f + 0.85f * vel);
        const double decayVel = (0.72 + 0.55 * static_cast<double>(vel))
                                * static_cast<double>(decayVar);
        const double decay = static_cast<double>(kit.decay) * decayVel;
        v.tuneFactor = std::pow(2.0f, tuneSemitones / 12.0f) * kit.pitch * pitchVar;
        const double tune = static_cast<double>(v.tuneFactor);
        const double bright = static_cast<double>(v.bright);
        v.kitNoise = kit.noise;
        v.kitClick = kit.click * clickVar;
        v.kitDrive = kit.drive;
        v.gain = volume * std::pow(vel, kit.velocityCurve);
        v.sendLevel = juce::jmin(1.15f, roomSendFor(index)
                                            * (0.65f + kit.tail * 1.6f));
        const float angle = (juce::jlimit(-1.0f, 1.0f, pan + panVar) + 1.0f)
                            * juce::MathConstants<float>::pi * 0.25f;
        v.panLeft = std::cos(angle);
        v.panRight = std::sin(angle);
        v.noiseState = 22222u + static_cast<juce::uint32>(++triggerCounter * 7919)
                       + (rngState & 0xffffu);
        v.noiseState2 = 987654321u - static_cast<juce::uint32>(triggerCounter * 104729)
                        - (rngState & 0xffffu);

        auto setEnv = [sr](double& env, double& coeff, double tau)
        {
            env = 1.0;
            coeff = std::exp(-1.0 / (sr * juce::jmax(0.0002, tau)));
        };
        auto setPartials = [&v, sr](const std::array<double, 8>& freqs,
                                    const std::array<double, 8>& levels,
                                    double tauBase, double tauStep)
        {
            for (size_t i = 0; i < 8; ++i)
            {
                v.partialFreqs[i] = freqs[i];
                v.partialLevels[i] = levels[i];
                v.partialEnvs[i] = 1.0;
                const double tau = juce::jmax(0.004,
                                              tauBase - tauStep * static_cast<double>(i));
                v.partialCoeffs[i] = std::exp(-1.0 / (sr * tau));
            }
        };

        double longestTau = 0.1;
        v.attackInc = 1.0 / (sr * 0.0008);
        v.clickAttackInc = 1.0 / (sr * 0.0004);

        switch (index)
        {
            case 0: // Kick: deep body, fast pitch drop, beater click, shell noise.
            {
                v.bodyFreq = 47.0 * tune;
                v.pitchDrop = 2.4 + 1.3 * static_cast<double>(vel);
                setEnv(v.pitchEnv, v.pitchCoeff, 0.010 + 0.007 * vel);
                const double bodyTau = 0.105 * static_cast<double>(kit.decay)
                                       * (0.85 + 0.30 * vel) * decayVar;
                setEnv(v.envBody, v.envBodyCoeff, bodyTau);
                setEnv(v.envNoise, v.envNoiseCoeff, 0.020 * decay);
                setEnv(v.envClick, v.envClickCoeff, 0.0016);
                setEnv(v.envShell, v.envShellCoeff, 0.060 * decay);
                v.filterA.c = bandpassCoeffs(3200.0 * bright, 0.8, sr);       // click
                v.filterB.c = jzare::makeBiquad(4, 850.0 * bright, 0.0, 0.707, sr); // shell
                longestTau = bodyTau;
                break;
            }
            case 1: // Snare: two body modes, resonant noise, snap, wire tail.
            {
                v.bodyFreq = 186.0 * tune;
                v.pitchDrop = 0.35;
                setEnv(v.pitchEnv, v.pitchCoeff, 0.010);
                setEnv(v.envBody, v.envBodyCoeff, 0.045 * decay);
                setEnv(v.envNoise, v.envNoiseCoeff, 0.058 * decay);
                setEnv(v.envClick, v.envClickCoeff, 0.0030);
                setEnv(v.envShell, v.envShellCoeff, 0.115 * decay);
                v.filterA.c = bandpassCoeffs(1700.0 * (0.75 + 0.45 * vel)
                                                 * static_cast<double>(kit.brightness),
                                             0.7, sr);
                v.filterB.c = jzare::makeBiquad(3, 5200.0 * bright, 0.0, 0.707, sr);
                v.filterC.c = jzare::makeBiquad(4, 9800.0 * bright, 0.0, 0.707, sr);
                v.filterD.c = bandpassCoeffs(3400.0 * bright, 0.9, sr);       // wires
                longestTau = 0.115 * decay;
                break;
            }
            case 2: case 3: // Hats: inharmonic metallic partials + noise.
            {
                const bool open = (index == 3);
                const double base = 2100.0 * tune;
                setPartials({ base, base * 1.34, base * 1.67, base * 2.00,
                              base * 2.67, base * 3.36, base * 4.16, base * 5.43 },
                            { 0.20, 0.18, 0.16, 0.14, 0.11, 0.09, 0.07, 0.05 },
                            (open ? 0.150 : 0.024) * decay,
                            (open ? 0.014 : 0.0022) * decay);
                setEnv(v.envNoise, v.envNoiseCoeff, (open ? 0.155 : 0.020) * decay);
                setEnv(v.envClick, v.envClickCoeff, 0.0012);
                setEnv(v.envShell, v.envShellCoeff, (open ? 0.30 : 0.035) * decay);
                v.filterA.c = jzare::makeBiquad(3, 7200.0 * bright, 0.0, 1.1, sr);
                v.filterB.c = bandpassCoeffs(10200.0 * bright, 0.6, sr);
                v.filterD.c = jzare::makeBiquad(3, 9000.0 * bright, 0.0, 0.707, sr);
                v.attackInc = 1.0 / (sr * 0.0012);
                longestTau = (open ? 0.30 : 0.035) * decay;
                break;
            }
            case 4: case 5: case 6: // Toms: pitch drop, shell modes, stick.
            {
                const double base = (index == 4 ? 108.0 : index == 5 ? 138.0 : 176.0);
                v.bodyFreq = base * tune;
                v.pitchDrop = 0.75;
                setEnv(v.pitchEnv, v.pitchCoeff, 0.026);
                setEnv(v.envBody, v.envBodyCoeff, 0.175 * decay);
                setEnv(v.envNoise, v.envNoiseCoeff, 0.030 * decay);
                setEnv(v.envClick, v.envClickCoeff, 0.0025);
                setEnv(v.envShell, v.envShellCoeff, 0.090 * decay);
                v.filterA.c = bandpassCoeffs(2400.0 * bright, 0.8, sr);
                v.filterB.c = jzare::makeBiquad(4, 1250.0 * bright, 0.0, 0.707, sr);
                longestTau = 0.175 * decay;
                break;
            }
            case 7: // Crash: metallic wash, band noise, long shimmer.
            {
                const double base = 850.0 * tune;
                setPartials({ base, base * 1.48, base * 2.09, base * 2.94,
                              base * 4.20, base * 5.90, base * 8.10, base * 10.50 },
                            { 0.16, 0.15, 0.13, 0.11, 0.09, 0.07, 0.05, 0.04 },
                            0.55 * decay, 0.055 * decay);
                setEnv(v.envNoise, v.envNoiseCoeff, 0.42 * decay);
                setEnv(v.envClick, v.envClickCoeff, 0.004);
                setEnv(v.envShell, v.envShellCoeff, 0.85 * decay);
                v.filterA.c = jzare::makeBiquad(3, 4200.0 * bright, 0.0, 0.9, sr);
                v.filterB.c = bandpassCoeffs(8200.0 * bright, 0.5, sr);
                v.filterD.c = jzare::makeBiquad(3, 9200.0 * bright, 0.0, 0.707, sr);
                v.attackInc = 1.0 / (sr * 0.0035); // crash swell
                longestTau = 0.85 * decay;
                break;
            }
            case 8: // Ride: bell ping partials, stick click, wash.
            {
                setPartials({ 612.0 * tune, 845.0 * tune, 1238.0 * tune,
                              1875.0 * tune, 2640.0 * tune, 3540.0 * tune,
                              4920.0 * tune, 6580.0 * tune },
                            { 0.30, 0.24, 0.20, 0.14, 0.10, 0.06, 0.04, 0.03 },
                            0.34 * decay, 0.036 * decay);
                setEnv(v.envNoise, v.envNoiseCoeff, 0.070 * decay);
                setEnv(v.envClick, v.envClickCoeff, 0.0020);
                setEnv(v.envShell, v.envShellCoeff, 0.28 * decay);
                v.filterA.c = jzare::makeBiquad(2, 6000.0, 2.0 * vel, 0.707, sr);
                v.filterB.c = jzare::makeBiquad(3, 6400.0 * bright, 0.0, 0.9, sr);
                v.filterC.c = bandpassCoeffs(4200.0 * bright, 0.9, sr);
                v.filterD.c = jzare::makeBiquad(3, 9000.0 * bright, 0.0, 0.707, sr);
                longestTau = 0.34 * decay;
                break;
            }
            default:
                break;
        }

        // Cymbals have no body layer; mirror the shell envelope so the
        // inaudibility check below can free the voice at the right time.
        if (index == 2 || index == 3 || index == 7 || index == 8)
        {
            v.envBody = v.envShell;
            v.envBodyCoeff = v.envShellCoeff;
        }
        // Long decays (808/trap kick, cymbals) ring out fully: up to 6 s,
        // freed earlier only once truly inaudible.
        v.duration = juce::jlimit(0.05, 6.0,
                                  juce::jmax(durationFor(index) * decay,
                                             longestTau * 7.0));
    }

    // Renders one voice sample; dry is the drum, send feeds the room.
    void renderVoiceSample(Voice& v, double sr, float& dry, float& send)
    {
        const double twoPi = juce::MathConstants<double>::twoPi;
        const double vel = static_cast<double>(v.velocity);
        const double noiseAmt = static_cast<double>(v.kitNoise);
        const double clickAmt = static_cast<double>(v.kitClick)
                                * (0.35 + 0.65 * vel);
        double sample = 0.0;

        auto bodyOsc = [&v, sr, twoPi]
        {
            const double freq = v.bodyFreq * (1.0 + v.pitchDrop * v.pitchEnv);
            v.phase += twoPi * freq / sr;
            if (v.phase > twoPi)
                v.phase -= twoPi;
            return std::sin(v.phase);
        };
        auto metalOsc = [&v, sr, twoPi]
        {
            double tone = 0.0;
            for (size_t i = 0; i < 8; ++i)
            {
                v.partialPhases[i] += twoPi * v.partialFreqs[i] / sr;
                if (v.partialPhases[i] > twoPi)
                    v.partialPhases[i] -= twoPi;
                tone += std::sin(v.partialPhases[i]) * v.partialLevels[i]
                        * v.partialEnvs[i];
                v.partialEnvs[i] *= v.partialCoeffs[i];
            }
            return tone;
        };

        switch (v.type)
        {
            case 0: // Kick
            {
                const double osc = bodyOsc();
                const double body = (osc + 0.22 * std::sin(2.0 * v.phase) * v.envNoise
                                     + 0.07 * std::sin(3.0 * v.phase) * v.envClick)
                                    * v.envBody * v.attackGain;
                const double click = v.filterA.process(v.nextNoise())
                                     * v.envClick * v.clickAttackGain * 0.55 * clickAmt;
                const double shell = v.filterB.process(v.nextNoise2())
                                     * v.envShell * 0.16 * noiseAmt;
                sample = body * 0.98 + click + shell;
                break;
            }
            case 1: // Snare
            {
                const double osc = bodyOsc();
                v.phase2 += twoPi * v.bodyFreq * 1.78
                            * (1.0 + v.pitchDrop * v.pitchEnv) / sr;
                if (v.phase2 > twoPi)
                    v.phase2 -= twoPi;
                const double body = (osc + 0.45 * std::sin(v.phase2))
                                    * v.envBody * v.attackGain * 0.42;
                const double noise = v.filterC.process(
                                         v.filterA.process(v.nextNoise()))
                                     * v.envNoise * 0.90 * noiseAmt;
                const double snap = v.filterB.process(v.nextNoise2())
                                    * v.envClick * v.clickAttackGain * 0.45 * clickAmt;
                const double wires = v.filterD.process(v.nextNoise2())
                                     * v.envShell * 0.26 * noiseAmt;
                sample = body + noise + snap + wires;
                break;
            }
            case 2: case 3: // Hats
            {
                const double metal = v.filterA.process(metalOsc())
                                     * v.attackGain * 1.15;
                const double noise = v.filterB.process(v.nextNoise())
                                     * v.envNoise * 0.38 * noiseAmt;
                const double shimmer = v.filterD.process(v.nextNoise2())
                                       * v.envShell * 0.14 * noiseAmt;
                sample = metal + metal * v.envClick * 0.7 * clickAmt
                         + noise + shimmer;
                break;
            }
            case 4: case 5: case 6: // Toms
            {
                const double osc = bodyOsc();
                v.phase2 += twoPi * v.bodyFreq * 1.50
                            * (1.0 + v.pitchDrop * 0.6 * v.pitchEnv) / sr;
                if (v.phase2 > twoPi)
                    v.phase2 -= twoPi;
                v.phase3 += twoPi * v.bodyFreq * 2.14 / sr;
                if (v.phase3 > twoPi)
                    v.phase3 -= twoPi;
                const double body = (osc + 0.30 * std::sin(v.phase2) * v.envShell
                                     + 0.14 * std::sin(v.phase3) * v.envNoise)
                                    * v.envBody * v.attackGain * 0.92;
                const double stick = v.filterA.process(v.nextNoise())
                                     * v.envClick * v.clickAttackGain * 0.30 * clickAmt;
                const double shell = v.filterB.process(v.nextNoise2())
                                     * v.envNoise * 0.14 * noiseAmt;
                sample = body + stick + shell;
                break;
            }
            case 7: // Crash
            {
                const double metal = v.filterA.process(metalOsc())
                                     * v.attackGain * 1.05;
                const double noise = v.filterB.process(v.nextNoise())
                                     * v.envNoise * v.attackGain * 0.75 * noiseAmt;
                const double shimmer = v.filterD.process(v.nextNoise2())
                                       * v.envShell * v.attackGain * 0.30 * noiseAmt;
                sample = metal + noise + shimmer
                         + metal * v.envClick * 0.4 * clickAmt;
                break;
            }
            case 8: // Ride
            {
                const double ping = v.filterA.process(metalOsc())
                                    * v.attackGain * 1.05;
                const double stick = v.filterC.process(v.nextNoise())
                                     * v.envClick * v.clickAttackGain * 0.35 * clickAmt;
                const double wash = v.filterB.process(v.nextNoise2())
                                    * v.envNoise * 0.22 * noiseAmt;
                const double shimmer = v.filterD.process(v.nextNoise2())
                                       * v.envShell * 0.10 * noiseAmt;
                sample = ping + stick + wash + shimmer;
                break;
            }
            default:
                break;
        }

        // Gentle per-voice saturation (kit drive + velocity).
        const float driveMix = juce::jlimit(0.0f, 0.85f,
                                            v.kitDrive * 0.9f + v.velocity * 0.12f);
        if (driveMix > 0.001f)
        {
            const float drive = 1.0f + v.kitDrive * 2.2f + v.velocity * 0.35f;
            const float saturated = softClip(static_cast<float>(sample) * drive)
                                    / (0.72f + 0.28f * drive);
            sample = sample * (1.0 - driveMix) + saturated * driveMix;
        }

        // Advance envelopes.
        v.envBody *= v.envBodyCoeff;
        v.envNoise *= v.envNoiseCoeff;
        v.envClick *= v.envClickCoeff;
        v.envShell *= v.envShellCoeff;
        v.pitchEnv *= v.pitchCoeff;
        v.attackGain = juce::jmin(1.0, v.attackGain + v.attackInc);
        v.clickAttackGain = juce::jmin(1.0,
                                       v.clickAttackGain + v.clickAttackInc);
        v.time += 1.0 / sr;
        if (v.fadeRate > 0.0f)
        {
            v.fadeGain = juce::jmax(0.0f, v.fadeGain - v.fadeRate);
            if (v.fadeGain <= 0.0f)
                v.active = false;
        }
        if (v.time >= v.duration)
            v.active = false;
        // Free the voice only once every layer is inaudible (-56 dB),
        // which keeps fast patterns continuous and CPU reasonable.
        if (v.time > 0.05
            && juce::jmax(v.envBody, v.envShell, v.envNoise) < 0.0015)
            v.active = false;

        // Smoothstep end fade so long tails never cut audibly.
        const float endT = static_cast<float>(
            juce::jlimit(0.0, 1.0, (v.duration - v.time) / 0.05));
        const float endFade = endT * endT * (3.0f - 2.0f * endT);
        dry = flushTiny(static_cast<float>(sample) * v.gain
                        * v.fadeGain * endFade);
        send = dry * v.sendLevel;
    }

    void renderSegment(juce::AudioBuffer<float>& buffer, int start, int end)
    {
        const double sr = juce::jmax(8000.0, currentSampleRate);
        const int numChannels = buffer.getNumChannels();
        auto* left = buffer.getWritePointer(0);
        auto* right = numChannels > 1 ? buffer.getWritePointer(1) : nullptr;
        const int sendCapacity = sendBuffer.getNumSamples();
        auto* sendLeft = sendBuffer.getNumChannels() > 0
                             ? sendBuffer.getWritePointer(0) : nullptr;
        auto* sendRight = sendBuffer.getNumChannels() > 1
                              ? sendBuffer.getWritePointer(1) : nullptr;

        for (int i = start; i < end; ++i)
        {
            float l = 0.0f, r = 0.0f, sl = 0.0f, srSend = 0.0f;
            auto renderPool = [this, sr, &l, &r, &sl, &srSend](auto& pool)
            {
                for (auto& voice : pool)
                {
                    if (!voice.active)
                        continue;
                    float dry = 0.0f, send = 0.0f;
                    renderVoiceSample(voice, sr, dry, send);
                    l += dry * voice.panLeft;
                    r += dry * voice.panRight;
                    sl += send * voice.panLeft;
                    srSend += send * voice.panRight;
                }
            };
            renderPool(voices);
            renderPool(fadeVoices); // stolen voices ringing out smoothly
            left[i] += l;
            if (right != nullptr)
                right[i] += r;
            if (i < sendCapacity && sendLeft != nullptr)
            {
                sendLeft[i] += sl;
                if (sendRight != nullptr)
                    sendRight[i] += srSend;
            }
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

    //======================================================================
    // Cuarto / Sala room engine + master bus.
    //
    // Signal: per-drum sends -> pre-delay / early-reflection taps ->
    // allpass diffusion -> 8-line feedback delay network (Householder
    // matrix, per-line damping low-pass + DC blocker, RT60-derived gains)
    // -> rug/acoustic high-frequency absorption + wet high-pass -> mix.
    // Room type, Size, Acustica, Tapete, Decay and Reflexiones all reshape
    // delay lengths, RT60, pre-delay, damping and levels, smoothed so
    // changes never click. Everything is preallocated in prepare().
    struct Allpass
    {
        std::vector<float> buffer;
        int pos = 0;
        float process(float x, int delay, float coeff)
        {
            if (buffer.empty())
                return x;
            const int size = static_cast<int>(buffer.size());
            delay = juce::jlimit(1, size - 1, delay);
            const int read = (pos - delay + size) & (size - 1);
            const float delayed = buffer[(size_t) read];
            const float y = -coeff * x + delayed;
            buffer[(size_t) pos] = flushTiny(x + coeff * y);
            pos = (pos + 1) & (size - 1);
            return y;
        }
    };

    struct BusChannel
    {
        jzare::Biquad lowShelf, highShelf;
        std::array<float, 4> history {};  // x[n-3] .. x[n]
        float prevMidSaturated = 0.0f;
        void reset()
        {
            lowShelf.reset();
            highShelf.reset();
            history.fill(0.0f);
            prevMidSaturated = 0.0f;
        }
        // Tone shelves, then glue saturation at 2x: Catmull-Rom midpoint
        // interpolation up, soft-clip both phases, FIR decimation down.
        // Two samples of latency, identical on both channels.
        float process(float x, float drive, float glueMix)
        {
            x = static_cast<float>(highShelf.process(lowShelf.process(x)));
            history[0] = history[1];
            history[1] = history[2];
            history[2] = history[3];
            history[3] = x;
            const float delayed = history[1]; // x[n-2]
            const float midNext = -0.0625f * history[0] + 0.5625f * history[1]
                                  + 0.5625f * history[2] - 0.0625f * history[3];
            const float midSat = softClip(midNext * drive);
            const float intSat = softClip(delayed * drive);
            const float saturated = (0.25f * prevMidSaturated + 0.5f * intSat
                                     + 0.25f * midSat)
                                    / (0.70f + 0.30f * drive);
            prevMidSaturated = midSat;
            return delayed * (1.0f - glueMix) + saturated * glueMix;
        }
    };

    void resetRoomAndBus()
    {
        std::fill(earlyL.begin(), earlyL.end(), 0.0f);
        std::fill(earlyR.begin(), earlyR.end(), 0.0f);
        for (auto& line : fdnLines)
            std::fill(line.begin(), line.end(), 0.0f);
        for (auto& ap : diffusers)
            std::fill(ap.buffer.begin(), ap.buffer.end(), 0.0f);
        fdnLpState.fill(0.0);
        fdnDcState.fill(0.0);
        fdnDcPrev.fill(0.0);
        wetLpStateL = wetLpStateR = 0.0;
        wetHpL.reset();
        wetHpR.reset();
        for (auto& ch : busChannels)
            ch.reset();
        wetGainState = 0.0f;
        for (auto& voice : fadeVoices)
            voice.active = false;
    }

    static float readCircular(const std::vector<float>& buffer, int writePos,
                              float delaySamples)
    {
        const int size = static_cast<int>(buffer.size());
        if (size == 0)
            return 0.0f;
        delaySamples = juce::jlimit(0.0f, static_cast<float>(size - 2),
                                    delaySamples);
        const int delayInt = static_cast<int>(delaySamples);
        const float frac = delaySamples - static_cast<float>(delayInt);
        const int i0 = (writePos - delayInt + size) & (size - 1);
        const int i1 = (i0 - 1 + size) & (size - 1);
        return buffer[(size_t) i0] * (1.0f - frac)
               + buffer[(size_t) i1] * frac;
    }

    // Per-block room coefficients from type + controls, all smoothed.
    void updateRoomCoefficients(int numSamples, double sr)
    {
        const float alpha = 1.0f - std::exp(-static_cast<float>(numSamples)
                                             / static_cast<float>(sr * 0.06));
        auto smooth = [alpha](float& state, float target)
        {
            state += alpha * (target - state);
        };
        const auto& preset = roomPresets[(size_t) currentRoomType()];
        smooth(smoothRt60, preset.rt60);
        smooth(smoothSizeScale, preset.sizeScale);
        smooth(smoothPredelayMs, preset.predelayMs);
        smooth(smoothEarlyLevel, preset.early);
        smooth(smoothWetLevel, preset.wet);
        smooth(smoothDampFreq, preset.dampFreq);
        smooth(smoothDiffusion, preset.diffusion);
        smooth(smoothHpFreq, preset.hpFreq);
        smooth(smoothedSize, paramValue("roomSize") / 100.0f);
        smooth(smoothedAcoustic, paramValue("roomAcoustic") / 100.0f);
        smooth(smoothedRug, paramValue("roomRug") / 100.0f);
        smooth(smoothedDecay, paramValue("roomDecay") / 100.0f);
        smooth(smoothedEarly, paramValue("roomEarly") / 100.0f);
        smooth(smoothedTone, paramValue("tone") / 50.0f);

        const float acoustic = smoothedAcoustic;
        const float rug = smoothedRug;
        // Size stretches every delay (early taps, diffusion, FDN lines).
        roomDelayScale = smoothSizeScale * (0.55f + 0.90f * smoothedSize);
        roomPredelaySamples = smoothPredelayMs * 0.001f
                              * static_cast<float>(sr)
                              * (0.6f + 0.8f * smoothedSize);
        // Acustica: more treatment = shorter, quieter, darker room.
        // Tapete: absorbs highs, slightly shortens the tail, warms it.
        const float rt60 = juce::jlimit(
            0.12f, 7.0f,
            smoothRt60 * std::exp(-1.05f + 2.10f * smoothedDecay)
                * (1.30f - 0.90f * acoustic) * (1.0f - 0.25f * rug));
        static constexpr std::array<float, 8> baseDelays {
            0.0297f, 0.0371f, 0.0411f, 0.0437f,
            0.0530f, 0.0590f, 0.0670f, 0.0730f
        };
        for (size_t i = 0; i < 8; ++i)
        {
            const float delaySec = baseDelays[i] * roomDelayScale;
            fdnDelaySamples[i] = delaySec * static_cast<float>(sr);
            fdnGain[i] = juce::jmin(0.93f,
                                    std::exp(-6.9078f * delaySec / rt60));
        }
        const float dampFreq = juce::jlimit(
            900.0f, 16000.0f,
            smoothDampFreq * (1.25f - 0.75f * rug)
                * (1.15f - 0.55f * acoustic));
        roomDampAlpha = 1.0 - std::exp(-juce::MathConstants<double>::twoPi
                                       * dampFreq / sr);
        // Wet brightness: rug sweeps the absorption low-pass from open
        // (15 kHz) to fully carpeted/dull (1.6 kHz).
        const float wetLpFreq = std::exp(std::log(15000.0f)
                                         + rug * (std::log(1600.0f)
                                                  - std::log(15000.0f)))
                                * (1.0f - 0.35f * acoustic);
        roomWetLpAlpha = 1.0 - std::exp(-juce::MathConstants<double>::twoPi
                                        * wetLpFreq / sr);
        roomEarlyGain = smoothEarlyLevel * (0.35f + 0.85f * smoothedEarly)
                        * (1.20f - 0.75f * acoustic) * (1.0f - 0.35f * rug);
        roomDiffusionCoeff = juce::jlimit(0.05f, 0.75f,
                                          smoothDiffusion
                                              * (1.0f - 0.30f * acoustic));
        roomInputGain = 0.50f * (1.0f - 0.30f * acoustic);
        const float amount = paramValue("room") / 100.0f;
        wetGainTarget = std::pow(amount, 1.4f) * smoothWetLevel
                        * (1.05f - 0.45f * acoustic) * (1.0f - 0.15f * rug)
                        * 0.85f;
        if (std::abs(smoothHpFreq - lastWetHpFreq) > 1.0f)
        {
            lastWetHpFreq = smoothHpFreq;
            const auto coeffs = jzare::makeBiquad(3, smoothHpFreq, 0.0,
                                                  0.707, sr);
            wetHpL.c = coeffs;
            wetHpR.c = coeffs;
        }
        // Tone shelves: tilt, positive = brighter (less low, more high).
        if (std::abs(smoothedTone - lastToneForCoeffs) > 0.002f)
        {
            lastToneForCoeffs = smoothedTone;
            const auto low = jzare::makeBiquad(1, 110.0,
                                               -smoothedTone * 4.0, 0.707, sr);
            const auto high = jzare::makeBiquad(2, 6500.0,
                                                smoothedTone * 5.0, 0.707, sr);
            for (auto& ch : busChannels)
            {
                ch.lowShelf.c = low;
                ch.highShelf.c = high;
            }
        }
    }

    void processRoomSample(float sendL, float sendR,
                           float& wetL, float& wetR, double sr)
    {
        wetL = 0.0f;
        wetR = 0.0f;
        if (earlyL.empty() || fdnLines[0].empty())
            return;

        earlyL[(size_t) earlyPos] = flushTiny(sendL);
        earlyR[(size_t) earlyPos] = flushTiny(sendR);

        // Early reflections: 12 stereo taps, times scaled by room size,
        // gains decaying, alternating sides. Dense and bright in a
        // bathroom, sparse and distant outdoors (via the preset).
        static constexpr std::array<float, 12> tapTimes {
            0.007f, 0.013f, 0.019f, 0.027f, 0.036f, 0.047f,
            0.059f, 0.073f, 0.089f, 0.107f, 0.127f, 0.149f
        };
        float earlyOutL = 0.0f, earlyOutR = 0.0f;
        for (size_t tap = 0; tap < tapTimes.size(); ++tap)
        {
            const float delay = roomPredelaySamples
                                + tapTimes[tap] * roomDelayScale
                                      * static_cast<float>(sr);
            const float gain = 0.55f * std::exp(-0.32f * static_cast<float>(tap));
            const float panL = (tap % 2 == 0) ? 0.9f : 0.45f;
            const float panR = (tap % 2 == 0) ? 0.45f : 0.9f;
            earlyOutL += readCircular(earlyL, earlyPos, delay) * gain * panL;
            earlyOutR += readCircular(earlyR, earlyPos, delay) * gain * panR;
        }

        // Pre-delayed signal into diffusion, then the FDN.
        float inL = readCircular(earlyL, earlyPos, roomPredelaySamples);
        float inR = readCircular(earlyR, earlyPos, roomPredelaySamples);
        earlyPos = (earlyPos + 1) & (static_cast<int>(earlyL.size()) - 1);

        const int apDelay1 = static_cast<int>(0.0047f * roomDelayScale
                                              * static_cast<float>(sr));
        const int apDelay2 = static_cast<int>(0.0017f * roomDelayScale
                                              * static_cast<float>(sr));
        inL = diffusers[0].process(inL, apDelay1, roomDiffusionCoeff);
        inL = diffusers[1].process(inL, apDelay2, roomDiffusionCoeff * 0.7f);
        inR = diffusers[2].process(inR, apDelay1, roomDiffusionCoeff);
        inR = diffusers[3].process(inR, apDelay2, roomDiffusionCoeff * 0.7f);

        std::array<double, 8> damped {};
        double sum = 0.0;
        for (size_t i = 0; i < 8; ++i)
        {
            const float delayed = readCircular(fdnLines[i], fdnPos,
                                               fdnDelaySamples[i]);
            fdnLpState[i] += roomDampAlpha
                             * (static_cast<double>(delayed) - fdnLpState[i]);
            // DC blocker keeps long cathedral tails stable and clean.
            const double dc = fdnLpState[i] - fdnDcPrev[i]
                              + 0.995 * fdnDcState[i];
            fdnDcPrev[i] = fdnLpState[i];
            fdnDcState[i] = dc;
            damped[i] = dc;
            sum += dc;
        }
        float fdnL = 0.0f, fdnR = 0.0f;
        for (size_t i = 0; i < 8; ++i)
        {
            // Householder feedback matrix: each line receives its own
            // signal minus a quarter of the total (energy preserving).
            const double feedback = fdnGain[i] * (damped[i] - 0.25 * sum);
            const float input = (i % 2 == 0 ? inL : inR) * roomInputGain
                                * (i % 4 < 2 ? 1.0f : -1.0f);
            auto& line = fdnLines[i];
            line[(size_t) fdnPos] = flushTiny(
                static_cast<float>(feedback) + input);
            if (i % 2 == 0)
                fdnL += static_cast<float>(damped[i]);
            else
                fdnR += static_cast<float>(damped[i]);
        }
        fdnPos = (fdnPos + 1) & (static_cast<int>(fdnLines[0].size()) - 1);

        // Combine, then rug/acoustic absorption + wet high-pass.
        const float rawL = earlyOutL * roomEarlyGain + (fdnL + 0.3f * fdnR) * 0.42f;
        const float rawR = earlyOutR * roomEarlyGain + (fdnR + 0.3f * fdnL) * 0.42f;
        wetLpStateL += roomWetLpAlpha * (rawL - wetLpStateL);
        wetLpStateR += roomWetLpAlpha * (rawR - wetLpStateR);
        wetL = flushTiny(static_cast<float>(wetHpL.process(wetLpStateL)));
        wetR = flushTiny(static_cast<float>(wetHpR.process(wetLpStateR)));
    }

    void processBus(juce::AudioBuffer<float>& buffer,
                    int numSamples, int numChannels)
    {
        const double sr = juce::jmax(8000.0, currentSampleRate);
        updateRoomCoefficients(numSamples, sr);
        const float masterTarget = paramValue("master") / 100.0f;
        const float glueTarget = paramValue("glue") / 100.0f;
        const int sendCapacity = sendBuffer.getNumSamples();
        const float* sendL = sendBuffer.getNumChannels() > 0
                                 ? sendBuffer.getReadPointer(0) : nullptr;
        const float* sendR = sendBuffer.getNumChannels() > 1
                                 ? sendBuffer.getReadPointer(1) : nullptr;
        auto* left = buffer.getWritePointer(0);
        auto* right = numChannels > 1 ? buffer.getWritePointer(1) : nullptr;

        for (int i = 0; i < numSamples; ++i)
        {
            // Smoothed master / glue / room amount (per sample).
            masterState += smoothCoeff * (masterTarget - masterState);
            glueState += smoothCoeff * (glueTarget - glueState);
            wetGainState += smoothCoeff * (wetGainTarget - wetGainState);

            float wetL = 0.0f, wetR = 0.0f;
            processRoomSample(i < sendCapacity && sendL != nullptr ? sendL[i] : 0.0f,
                              i < sendCapacity && sendR != nullptr ? sendR[i] : 0.0f,
                              wetL, wetR, sr);

            const float drive = 1.0f + glueState * 2.2f;
            const float glueMix = 0.25f + 0.75f * glueState;
            const float dryL = left[i] + wetL * wetGainState;
            left[i] = flushTiny(softClip(
                                    busChannels[0].process(dryL, drive, glueMix)
                                    * masterState * 1.05f)
                                * 0.98f);
            if (right != nullptr)
            {
                const float dryR = right[i] + wetR * wetGainState;
                right[i] = flushTiny(softClip(
                                         busChannels[1].process(dryR, drive, glueMix)
                                         * masterState * 1.05f)
                                     * 0.98f);
            }
        }
    }

    std::array<std::atomic<juce::uint16>, numPatterns * numDrums> patternMasks {};
    // Room / bus state (all preallocated in prepare()).
    juce::AudioBuffer<float> sendBuffer;
    std::vector<float> earlyL, earlyR;
    int earlyPos = 0;
    std::array<std::vector<float>, 8> fdnLines;
    int fdnPos = 0;
    std::array<double, 8> fdnLpState {};
    std::array<double, 8> fdnDcState {};
    std::array<double, 8> fdnDcPrev {};
    std::array<float, 8> fdnDelaySamples {};
    std::array<float, 8> fdnGain {};
    std::array<Allpass, 4> diffusers;
    jzare::Biquad wetHpL, wetHpR;
    double wetLpStateL = 0.0, wetLpStateR = 0.0;
    double lastWetHpFreq = -1.0;
    std::array<BusChannel, 2> busChannels;
    float smoothCoeff = 0.001f;
    float masterState = 0.8f, glueState = 0.35f;
    float wetGainState = 0.0f, wetGainTarget = 0.0f;
    float smoothedSize = 0.5f, smoothedAcoustic = 0.35f, smoothedRug = 0.25f;
    float smoothedDecay = 0.5f, smoothedEarly = 0.6f, smoothedTone = 0.0f;
    float smoothRt60 = 0.8f, smoothSizeScale = 0.85f, smoothPredelayMs = 10.0f;
    float smoothEarlyLevel = 0.65f, smoothWetLevel = 0.7f;
    float smoothDampFreq = 7500.0f, smoothDiffusion = 0.6f, smoothHpFreq = 140.0f;
    float roomDelayScale = 0.85f, roomPredelaySamples = 0.0f;
    double roomDampAlpha = 0.5, roomWetLpAlpha = 0.5;
    float roomEarlyGain = 0.5f, roomDiffusionCoeff = 0.5f, roomInputGain = 0.5f;
    float lastToneForCoeffs = 999.0f;
    bool wasPowered = true;
    juce::uint32 rngState = 2463534242u;


    double freeStepPhase = 0.0;
    juce::int64 lastHostStep = -1;
    bool wasSequencerPlaying = false;

    std::array<Voice, maxVoices> voices;
    std::array<Voice, maxFadeVoices> fadeVoices;
    float powerFadeState = 1.0f;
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
                            "Synthesized drum kit  |  Jzare Pack 1.4.0"),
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
        jzare::styleSectionLabel(roomLabel, "CUARTO / SALA");
        addAndMakeVisible(roomLabel);
        roomHintLabel.setFont(juce::Font(12.5f));
        roomHintLabel.setColour(juce::Label::textColourId,
                                juce::Colour(0xff888888));
        roomHintLabel.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(roomHintLabel);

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
        glueKnob.init(*this, drums.parameters, "glue", "Glue", 0);
        toneKnob.init(*this, drums.parameters, "tone", "Tone", 0);

        // Cuarto / Sala: room type + amount, size, acoustic treatment,
        // rug (tapete), decay and early reflections.
        juce::StringArray roomNames;
        for (int t = 0; t < numRoomTypes; ++t)
            roomNames.add(roomTypeName(t));
        roomCombo.init(*this, drums.parameters, "roomType",
                       "Tipo de cuarto", roomNames);
        roomKnob.init(*this, drums.parameters, "room", "Room", 0);
        sizeKnob.init(*this, drums.parameters, "roomSize", "Size", 0);
        acousticKnob.init(*this, drums.parameters, "roomAcoustic",
                          juce::String::fromUTF8("Ac\xc3\xbastica"), 0);
        rugKnob.init(*this, drums.parameters, "roomRug", "Tapete", 0);
        decayKnob.init(*this, drums.parameters, "roomDecay", "Decay", 0);
        earlyKnob.init(*this, drums.parameters, "roomEarly",
                       "Reflexiones", 0);

        // ---- Modo Principiante: big simple controls + one-click beats.
        // Everything maps to the real parameters, so switching modes
        // never loses settings.
        beginnerPanel.setTitle(
            juce::String::fromUTF8("Bater\xc3\xad" "a f\xc3\xa1" "cil"));
        addAndMakeVisible(beginnerPanel);
        beginnerPanel.setVisible(false);

        beginnerVolumeKnob.init(beginnerPanel, drums.parameters,
                                "master", "Volumen", 0);
        beginnerForceKnob.init(beginnerPanel, drums.parameters,
                               "glue", "Fuerza", 0);
        beginnerSpaceKnob.init(beginnerPanel, drums.parameters,
                               "room", "Espacio", 0);
        beginnerBrightKnob.init(beginnerPanel, drums.parameters,
                                "tone", "Brillo", 0);

        const char* presetNames[6] = {
            "Ac\xc3\xbastica", "Rock", "Trap",
            "808", "Jazz", "Electr\xc3\xb3nica"
        };
        for (int i = 0; i < 6; ++i)
        {
            auto& button = beginnerPresetButtons[(size_t) i];
            button.setButtonText(juce::String::fromUTF8(presetNames[i]));
            button.onClick = [this, i] { applyBeginnerPreset(i); };
            beginnerPanel.addAndMakeVisible(button);
        }
        beginnerPlayButton.setButtonText("Play");
        beginnerPlayButton.onClick = [this]
        {
            if (auto* param = drums.parameters.getParameter("seqPlaying"))
                param->setValueNotifyingHost(
                    drums.paramValue("seqPlaying") > 0.5f ? 0.0f : 1.0f);
        };
        beginnerPanel.addAndMakeVisible(beginnerPlayButton);

        selectDrum(0);
        setView(0);
        initSize(1280, 800);
        applyUiMode();
    }

    void paint(juce::Graphics& g) override
    {
        jzare::EditorBase::paint(g);
        drawPanel(g, mainPanel);
        drawPanel(g, roomPanel);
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

    void onUiModeChanged(bool beginner) override
    {
        beginnerPanel.setVisible(beginner);
        if (beginner)
            beginnerPanel.toFront(false);
        repaint();
    }

    void resized() override
    {
        jzare::EditorBase::resized();

        // Beginner panel covers the whole content area; its controls are
        // laid out relative to the panel, big and simple.
        beginnerPanel.setBounds(16, 86, getWidth() - 32,
                                getHeight() - 86 - 52);
        {
            const int panelW = beginnerPanel.getWidth();
            const int knobW = 240, knobH = 230, knobGap = 24;
            int x = (panelW - (knobW * 4 + knobGap * 3)) / 2;
            const int knobY = 84;
            beginnerVolumeKnob.setBounds({ x, knobY, knobW, knobH });
            x += knobW + knobGap;
            beginnerForceKnob.setBounds({ x, knobY, knobW, knobH });
            x += knobW + knobGap;
            beginnerSpaceKnob.setBounds({ x, knobY, knobW, knobH });
            x += knobW + knobGap;
            beginnerBrightKnob.setBounds({ x, knobY, knobW, knobH });

            const int buttonW = 300, buttonH = 64, buttonGap = 12;
            const int gridW = buttonW * 3 + buttonGap * 2 + 24 + 240;
            const int gridX = (panelW - gridW) / 2;
            const int gridY = knobY + knobH + 36;
            for (int i = 0; i < 6; ++i)
            {
                const int col = i % 3, row = i / 3;
                beginnerPresetButtons[(size_t) i].setBounds(
                    gridX + col * (buttonW + buttonGap),
                    gridY + row * (buttonH + buttonGap),
                    buttonW, buttonH);
            }
            beginnerPlayButton.setBounds(gridX + buttonW * 3 + buttonGap * 2 + 24,
                                         gridY, 240, buttonH * 2 + buttonGap);
        }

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

        controlsPanel = content.removeFromRight(300);
        content.removeFromRight(12);
        roomPanel = content.removeFromRight(264);
        content.removeFromRight(12);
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
                patternButtons[(size_t) i].setBounds(controlsRow.removeFromLeft(34));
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
        const int knobH = 108;
        auto knobRow = [&controls, knobGap, knobW, knobH]
                       (jzare::Knob& leftKnob, jzare::Knob& rightKnob)
        {
            auto row = controls.removeFromTop(knobH);
            leftKnob.setBounds(row.removeFromLeft(knobW));
            row.removeFromLeft(knobGap);
            rightKnob.setBounds(row);
            controls.removeFromTop(8);
        };
        knobRow(volumeKnob, tuneKnob);
        knobRow(panKnob, masterKnob);
        knobRow(glueKnob, toneKnob);

        auto row3 = controls.removeFromTop(knobH);
        swingKnob.setBounds(row3.removeFromLeft(knobW));
        row3.removeFromLeft(knobGap);
        bpmLabel.setBounds(row3);

        controls.removeFromTop(10);
        hintLabel.setBounds(controls.removeFromTop(54));

        // Cuarto / Sala panel.
        auto room = roomPanel.reduced(16);
        roomLabel.setBounds(room.removeFromTop(22));
        roomCombo.setBounds(room.removeFromTop(46));
        room.removeFromTop(6);
        const int roomKnobW = (room.getWidth() - knobGap) / 2;
        auto roomRow = [&room, knobGap, roomKnobW]
                       (jzare::Knob& leftKnob, jzare::Knob& rightKnob)
        {
            auto row = room.removeFromTop(124);
            leftKnob.setBounds(row.removeFromLeft(roomKnobW));
            row.removeFromLeft(knobGap);
            rightKnob.setBounds(row);
            room.removeFromTop(8);
        };
        roomRow(roomKnob, sizeKnob);
        roomRow(acousticKnob, rugKnob);
        roomRow(decayKnob, earlyKnob);
        room.removeFromTop(6);
        roomHintLabel.setBounds(room.removeFromTop(64));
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

        if (beginnerPanel.accent != accent())
        {
            beginnerPanel.accent = accent();
            beginnerPanel.repaint();
        }

        const int roomType = drums.currentRoomType();
        if (roomType != lastRoomTypeSeen)
        {
            lastRoomTypeSeen = roomType;
            roomHintLabel.setText(
                juce::String::fromUTF8(roomPresets[(size_t) roomType].hint),
                juce::dontSendNotification);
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
        if (beginnerPlayButton.getButtonText() != playText)
            beginnerPlayButton.setButtonText(playText);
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
                        "Put Jzare Drums on a MIDI track in your DAW."
            : view == 1 ? "Click cells to make your pattern.\n"
                          "Patterns A-D come ready; E-H are yours.\n"
                          "Tempo follows your DAW."
                        : "Click a drum to play it.\n"
                          "It lights up with MIDI and the sequencer.",
            juce::dontSendNotification);
        repaint();
    }

    // One-click beginner beats: kit + room + pattern + feel, and the
    // sequencer starts playing so the result is heard immediately.
    void applyBeginnerPreset(int preset)
    {
        switch (preset)
        {
            case 0: // Acustica: natural kit, studio room, basic beat
                jzare::applyParameterValues(drums.parameters, {
                    { "kit", 0.0f }, { "roomType", 2.0f }, { "room", 30.0f },
                    { "glue", 25.0f }, { "tone", 0.0f },
                    { "seqPattern", 0.0f }, { "seqEnabled", 1.0f },
                    { "seqPlaying", 1.0f } });
                break;
            case 1: // Rock: big kit, large hall, rock pattern
                jzare::applyParameterValues(drums.parameters, {
                    { "kit", 1.0f }, { "roomType", 3.0f }, { "room", 40.0f },
                    { "glue", 45.0f }, { "tone", 5.0f },
                    { "seqPattern", 2.0f }, { "seqEnabled", 1.0f },
                    { "seqPlaying", 1.0f } });
                break;
            case 2: // Trap: dry hit, small room, fast hats
                jzare::applyParameterValues(drums.parameters, {
                    { "kit", 5.0f }, { "roomType", 1.0f }, { "room", 22.0f },
                    { "glue", 50.0f }, { "tone", 10.0f },
                    { "seqPattern", 1.0f }, { "seqEnabled", 1.0f },
                    { "seqPlaying", 1.0f } });
                break;
            case 3: // 808: deep sub, almost dry
                jzare::applyParameterValues(drums.parameters, {
                    { "kit", 4.0f }, { "roomType", 0.0f }, { "room", 15.0f },
                    { "glue", 40.0f }, { "tone", -5.0f },
                    { "seqPattern", 1.0f }, { "seqEnabled", 1.0f },
                    { "seqPlaying", 1.0f } });
                break;
            case 4: // Jazz: soft kit, large hall, funk pattern
                jzare::applyParameterValues(drums.parameters, {
                    { "kit", 2.0f }, { "roomType", 3.0f }, { "room", 45.0f },
                    { "glue", 15.0f }, { "tone", -8.0f },
                    { "seqPattern", 3.0f }, { "seqEnabled", 1.0f },
                    { "seqPlaying", 1.0f } });
                break;
            default: // Electronica: punchy kit, warehouse room
                jzare::applyParameterValues(drums.parameters, {
                    { "kit", 6.0f }, { "roomType", 4.0f }, { "room", 35.0f },
                    { "glue", 55.0f }, { "tone", 12.0f },
                    { "seqPattern", 0.0f }, { "seqEnabled", 1.0f },
                    { "seqPlaying", 1.0f } });
                break;
        }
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
    jzare::Knob glueKnob, toneKnob;
    jzare::Combo roomCombo;
    jzare::Knob roomKnob, sizeKnob, acousticKnob, rugKnob, decayKnob,
        earlyKnob;
    juce::Label padsLabel, controlsLabel, selectedLabel, hintLabel, bpmLabel;
    juce::Label roomLabel, roomHintLabel;
    int lastRoomTypeSeen = -1;
    jzare::BeginnerPanel beginnerPanel;
    jzare::Knob beginnerVolumeKnob, beginnerForceKnob, beginnerSpaceKnob,
        beginnerBrightKnob;
    std::array<juce::TextButton, 6> beginnerPresetButtons;
    juce::TextButton beginnerPlayButton;
    juce::Rectangle<int> mainPanel, controlsPanel, roomPanel;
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
