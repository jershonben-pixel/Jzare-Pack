#include "Common.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <utility>
#include <vector>

// Jzare Harmony: 4-voice harmonizer. Each voice is a dual-read-head
// delay-line pitch shifter (Hann-crossfaded grains, cubic interpolation)
// reading from one shared stereo circular buffer, so the stereo image of
// the input is preserved and voices are then panned into the output.
// In a scale mode a lightweight autocorrelation pitch tracker follows the
// (monophonic) input and each voice's interval is interpreted as a
// scale-degree shift, giving true diatonic harmony in the chosen key.
// Original Jzare identity, white minimalist UI with one accent colour
// used for thin lines and outlines.

namespace
{
constexpr int numVoices = 4;
constexpr int numIntervals = 10;

// Interval choices, low to high. degreeShift is the same interval counted
// in scale degrees (a third = 2 degrees, a fifth = 4, an octave = 7);
// in chromatic mode the semitone value is used directly, in a scale mode
// the degree shift is applied to the detected note inside the scale, so
// e.g. a "third" becomes major or minor as the scale requires.
constexpr int intervalSemitones[numIntervals] =
    { -12, -7, -5, -4, -3, 3, 4, 5, 7, 12 };
constexpr int intervalDegrees[numIntervals] =
    { -7, -4, -3, -2, -2, 2, 2, 3, 4, 7 };

juce::StringArray intervalNames()
{
    return { "Octave Down", "Fifth Down", "Fourth Down",
             "Minor Third Down", "Major Third Down",
             "Minor Third", "Major Third", "Fourth", "Fifth",
             "Octave Up" };
}

juce::StringArray keyNames()
{
    return { "C", "C#", "D", "D#", "E", "F",
             "F#", "G", "G#", "A", "A#", "B" };
}

juce::StringArray scaleNames()
{
    return { "Chromatic", "Major", "Minor", "Major Pentatonic",
             "Minor Pentatonic", "Dorian" };
}

// Pitch classes of each scale relative to the key (index 0 = chromatic,
// unused). Natural minor for "Minor".
struct ScaleDef
{
    const int* pitchClasses;
    int size;
};

constexpr int majorPcs[]        = { 0, 2, 4, 5, 7, 9, 11 };
constexpr int minorPcs[]        = { 0, 2, 3, 5, 7, 8, 10 };
constexpr int majorPentPcs[]    = { 0, 2, 4, 7, 9 };
constexpr int minorPentPcs[]    = { 0, 3, 5, 7, 10 };
constexpr int dorianPcs[]       = { 0, 2, 3, 5, 7, 9, 10 };

constexpr ScaleDef scaleDefs[] = {
    { majorPcs, 0 },     // chromatic: no quantization
    { majorPcs, 7 },
    { minorPcs, 7 },
    { majorPentPcs, 5 },
    { minorPentPcs, 5 },
    { dorianPcs, 7 }
};

const char* const voiceOnIds[numVoices]       = { "v1on", "v2on", "v3on", "v4on" };
const char* const voiceIntervalIds[numVoices] =
    { "v1interval", "v2interval", "v3interval", "v4interval" };
const char* const voiceLevelIds[numVoices]    =
    { "v1level", "v2level", "v3level", "v4level" };
const char* const voicePanIds[numVoices]      =
    { "v1pan", "v2pan", "v3pan", "v4pan" };

int floorDiv(int a, int b)
{
    const int q = a / b;
    return (a % b != 0 && (a < 0) != (b < 0)) ? q - 1 : q;
}

// Nearest note (MIDI number) belonging to the scale in the given key.
int quantizeToScale(float midiNote, int key, const ScaleDef& scale)
{
    int best = static_cast<int>(std::round(midiNote));
    float bestDistance = 1.0e9f;
    const int centre = static_cast<int>(std::round(midiNote));
    for (int note = centre - 12; note <= centre + 12; ++note)
    {
        const int pc = ((note - key) % 12 + 12) % 12;
        bool inScale = false;
        for (int i = 0; i < scale.size; ++i)
            inScale = inScale || (scale.pitchClasses[i] == pc);
        if (!inScale)
            continue;
        const float distance = std::abs(static_cast<float>(note) - midiNote);
        if (distance < bestDistance)
        {
            bestDistance = distance;
            best = note;
        }
    }
    return best;
}

// Move a scale note by a number of scale degrees (may cross octaves).
int shiftByDegrees(int note, int key, const ScaleDef& scale, int degreeShift)
{
    const int relative = note - key;
    const int octave = floorDiv(relative, 12);
    const int pc = relative - octave * 12;
    int index = 0;
    for (int i = 0; i < scale.size; ++i)
        if (scale.pitchClasses[i] == pc)
            index = i;
    const int degree = octave * scale.size + index + degreeShift;
    const int newOctave = floorDiv(degree, scale.size);
    const int newIndex = degree - newOctave * scale.size;
    return key + newOctave * 12 + scale.pitchClasses[newIndex];
}

//==============================================================================
// Monophonic pitch tracker: normalised autocorrelation (McLeod-style peak
// picking) on a decimated, low-passed mono sum. Runs at most once per
// block when a hop of new audio has arrived; all buffers are preallocated
// in prepare(), so analyse() never allocates.
struct PitchDetector
{
    static constexpr int ringSize = 2048;
    static constexpr int windowSize = 1024;

    void prepare(double sampleRate)
    {
        decimation = juce::jmax(1, static_cast<int>(std::round(sampleRate / 12000.0)));
        decimatedRate = sampleRate / static_cast<double>(decimation);
        hopSamples = juce::jmax(128, static_cast<int>(sampleRate * 0.0107));
        // One-pole low-pass before decimation keeps harmonics from
        // aliasing into the analysis band.
        lowPassCoeff = static_cast<float>(
            1.0 - std::exp(-juce::MathConstants<double>::twoPi * 1600.0 / sampleRate));
        ring.assign(ringSize, 0.0f);
        window.assign(windowSize, 0.0f);
        prefix.assign(windowSize + 1, 0.0);
        correlation.assign(windowSize, 0.0);
        reset();
    }

    void reset()
    {
        std::fill(ring.begin(), ring.end(), 0.0f);
        ringPos = 0;
        ringFilled = 0;
        lowPassState = 0.0f;
        decimationSum = 0.0f;
        decimationCount = 0;
        samplesSinceAnalysis = 0;
        samplesSinceValid = 1 << 30;
        detectedMidi = -1.0f;
        valid = false;
        recentCount = 0;
        recentPos = 0;
    }

    void pushSample(float mono)
    {
        lowPassState += lowPassCoeff * (mono - lowPassState);
        decimationSum += lowPassState;
        if (++decimationCount >= decimation)
        {
            ring[static_cast<size_t>(ringPos)] =
                decimationSum / static_cast<float>(decimation);
            ringPos = (ringPos + 1) & (ringSize - 1);
            ringFilled = juce::jmin(ringSize, ringFilled + 1);
            decimationSum = 0.0f;
            decimationCount = 0;
        }
    }

    void addBlockSamples(int numSamples)
    {
        samplesSinceAnalysis += numSamples;
        samplesSinceValid += numSamples;
    }

    bool analysisDue() const
    {
        return samplesSinceAnalysis >= hopSamples && ringFilled >= windowSize;
    }

    void analyse()
    {
        samplesSinceAnalysis = 0;

        // Copy the newest window, remove DC, check level.
        const int start = (ringPos - windowSize) & (ringSize - 1);
        double mean = 0.0;
        for (int i = 0; i < windowSize; ++i)
        {
            window[static_cast<size_t>(i)] =
                ring[static_cast<size_t>((start + i) & (ringSize - 1))];
            mean += window[static_cast<size_t>(i)];
        }
        mean /= windowSize;

        double energy = 0.0;
        for (int i = 0; i < windowSize; ++i)
        {
            auto& sample = window[static_cast<size_t>(i)];
            sample = static_cast<float>(sample - mean);
            energy += static_cast<double>(sample) * sample;
        }
        const double rms = std::sqrt(energy / windowSize);
        if (rms < 0.0035) // about -49 dBFS: treat as unvoiced
            return;

        prefix[0] = 0.0;
        for (int i = 0; i < windowSize; ++i)
        {
            const double s = window[static_cast<size_t>(i)];
            prefix[static_cast<size_t>(i + 1)] = prefix[static_cast<size_t>(i)] + s * s;
        }

        const int minLag = juce::jmax(8, static_cast<int>(decimatedRate / 1200.0));
        const int maxLag = juce::jmin(windowSize - 64,
                                      static_cast<int>(decimatedRate / 55.0));
        double bestCorrelation = 0.0;
        int bestLag = minLag;
        for (int lag = minLag; lag <= maxLag; ++lag)
        {
            const int overlap = windowSize - lag;
            double numerator = 0.0;
            for (int i = 0; i < overlap; ++i)
                numerator += static_cast<double>(window[static_cast<size_t>(i)])
                           * window[static_cast<size_t>(i + lag)];
            const double headEnergy = prefix[static_cast<size_t>(overlap)];
            const double tailEnergy = prefix[static_cast<size_t>(windowSize)]
                                    - prefix[static_cast<size_t>(lag)];
            const double denominator = std::sqrt(headEnergy * tailEnergy);
            const double value = denominator > 1.0e-12 ? numerator / denominator : 0.0;
            correlation[static_cast<size_t>(lag)] = value;
            if (value > bestCorrelation)
            {
                bestCorrelation = value;
                bestLag = lag;
            }
        }
        if (bestCorrelation < 0.82)
            return; // not periodic enough to trust

        // First strong local peak rather than the global maximum, which
        // avoids locking onto twice the true period (octave-down errors).
        int chosenLag = bestLag;
        const double threshold = 0.9 * bestCorrelation;
        for (int lag = minLag + 1; lag < maxLag; ++lag)
        {
            const double value = correlation[static_cast<size_t>(lag)];
            if (value >= threshold
                && value >= correlation[static_cast<size_t>(lag - 1)]
                && value >= correlation[static_cast<size_t>(lag + 1)])
            {
                chosenLag = lag;
                break;
            }
        }

        // Parabolic interpolation for a fractional period.
        double fractionalLag = chosenLag;
        if (chosenLag > minLag && chosenLag < maxLag)
        {
            const double a = correlation[static_cast<size_t>(chosenLag - 1)];
            const double b = correlation[static_cast<size_t>(chosenLag)];
            const double c = correlation[static_cast<size_t>(chosenLag + 1)];
            const double denom = a - 2.0 * b + c;
            if (std::abs(denom) > 1.0e-12)
                fractionalLag += juce::jlimit(-1.0, 1.0, 0.5 * (a - c) / denom);
        }

        const double frequency = decimatedRate / fractionalLag;
        if (frequency < 55.0 || frequency > 1250.0)
            return;
        const float midi = static_cast<float>(
            69.0 + 12.0 * std::log2(frequency / 440.0));

        // Median of the last three confident estimates rejects blips.
        recent[static_cast<size_t>(recentPos)] = midi;
        recentPos = (recentPos + 1) % 3;
        recentCount = juce::jmin(3, recentCount + 1);
        if (recentCount == 3)
        {
            float sorted[3] = { recent[0], recent[1], recent[2] };
            std::sort(sorted, sorted + 3);
            detectedMidi = sorted[1];
        }
        else
        {
            detectedMidi = midi;
        }
        valid = true;
        samplesSinceValid = 0;
    }

    // Expire a held pitch shortly after the input stops being voiced, so
    // the voices glide back to their nominal intervals.
    void expireIfStale(double sampleRate)
    {
        if (valid && samplesSinceValid > static_cast<int>(sampleRate * 0.4))
        {
            valid = false;
            detectedMidi = -1.0f;
            recentCount = 0;
        }
    }

    int decimation = 4;
    double decimatedRate = 12000.0;
    int hopSamples = 512;
    float lowPassCoeff = 0.2f;
    float lowPassState = 0.0f;
    float decimationSum = 0.0f;
    int decimationCount = 0;
    std::vector<float> ring, window;
    std::vector<double> prefix, correlation;
    int ringPos = 0;
    int ringFilled = 0;
    int samplesSinceAnalysis = 0;
    int samplesSinceValid = 1 << 30;
    float detectedMidi = -1.0f;
    bool valid = false;
    float recent[3] = { 0.0f, 0.0f, 0.0f };
    int recentCount = 0;
    int recentPos = 0;
};

struct VoiceState
{
    double phase = 0.0;          // grain position, 0..1 of the window
    double ratio = 1.0;          // current (smoothed) pitch ratio
    double targetRatio = 1.0;
    double window = 2048.0;      // current (smoothed) grain size, samples
    double targetWindow = 2048.0;
    float effectiveSemitones = 0.0f;
    bool active = false;
    juce::SmoothedValue<float> level; // linear gain, includes on/off fade
    juce::SmoothedValue<float> pan;   // -1..1
    // Formant approximation per channel: two shifted resonant peaks plus
    // low/high shelves for spectral tilt.
    std::array<std::array<jzare::Biquad, 4>, 2> formant;
};
} // namespace

class HarmonyEditor;

class HarmonyProcessor : public jzare::ProcessorBase
{
public:
    HarmonyProcessor() : jzare::ProcessorBase(makeLayout())
    {
        keyParam = parameters.getRawParameterValue("key");
        scaleParam = parameters.getRawParameterValue("scale");
        formantParam = parameters.getRawParameterValue("formant");
        mixParam = parameters.getRawParameterValue("mix");
        masterParam = parameters.getRawParameterValue("master");
        for (int v = 0; v < numVoices; ++v)
        {
            voiceOnParam[static_cast<size_t>(v)] =
                parameters.getRawParameterValue(voiceOnIds[v]);
            voiceIntervalParam[static_cast<size_t>(v)] =
                parameters.getRawParameterValue(voiceIntervalIds[v]);
            voiceLevelParam[static_cast<size_t>(v)] =
                parameters.getRawParameterValue(voiceLevelIds[v]);
            voicePanParam[static_cast<size_t>(v)] =
                parameters.getRawParameterValue(voicePanIds[v]);
            displayShift[static_cast<size_t>(v)].store(0.0f);
        }
        displayMidi.store(-1.0f);
    }

    const juce::String getName() const override { return "Jzare Harmony"; }
    juce::AudioProcessorEditor* createEditor() override;

    bool isBusesLayoutSupported(const BusesLayout& layouts) const override
    {
        const auto input = layouts.getMainInputChannelSet();
        const auto output = layouts.getMainOutputChannelSet();
        const bool inputOk = input == juce::AudioChannelSet::mono()
                          || input == juce::AudioChannelSet::stereo();
        const bool outputOk = output == juce::AudioChannelSet::mono()
                           || output == juce::AudioChannelSet::stereo();
        return inputOk && outputOk;
    }

    void prepare(double sampleRate, int) override
    {
        const double sr = sampleRate > 0.0 ? sampleRate : 44100.0;
        // 60 ms base grain; per-voice adaptation stays within about
        // 47..81 ms (see computeTargets).
        baseWindow = sr * 0.060;
        int bufferSize = 4096;
        while (bufferSize < static_cast<int>(baseWindow * 1.35) + 128)
            bufferSize *= 2;
        bufferMask = bufferSize - 1;
        for (auto& channel : delayBuffer)
            channel.assign(static_cast<size_t>(bufferSize), 0.0f);
        writePos = 0;

        // The dry path is delayed by half a grain so it lines up with
        // the average delay of the pitch-shifted voices; report that
        // fixed latency for host delay compensation.
        setLatencySamples(static_cast<int>(baseWindow * 0.5));

        detector.prepare(sr);
        mixSmoothed.reset(sr, 0.03);
        masterSmoothed.reset(sr, 0.03);
        ratioCoeff = 1.0 - std::exp(-1.0 / (0.035 * sr));
        windowCoeff = 1.0 - std::exp(-1.0 / (0.15 * sr));

        computeTargets();
        formantCurrent = formantTarget;
        snapAllToTargets();
        for (int v = 0; v < numVoices; ++v)
        {
            auto& voice = voices[static_cast<size_t>(v)];
            voice.level.reset(sr, 0.03);
            voice.pan.reset(sr, 0.03);
            voice.phase = 0.13 * v; // stagger grains between voices
            voice.active = false;
            resetFormant(voice);
        }
        computeTargets();
        snapAllToTargets();
        wasPowered = isPowered();
    }

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;

        const int numSamples = buffer.getNumSamples();
        const int numIn = getTotalNumInputChannels();
        const int numOut = getTotalNumOutputChannels();
        if (numSamples <= 0 || numOut <= 0 || delayBuffer[0].empty())
            return;

        const double sr = currentSampleRate > 0.0 ? currentSampleRate : 44100.0;
        computeTargets();
        const bool powered = isPowered();

        const float* inData[2] = { nullptr, nullptr };
        float* outData[2] = { nullptr, nullptr };
        for (int ch = 0; ch < juce::jmin(2, buffer.getNumChannels()); ++ch)
        {
            if (ch < numIn)
                inData[ch] = buffer.getReadPointer(ch);
            if (ch < numOut)
                outData[ch] = buffer.getWritePointer(ch);
        }
        for (int ch = 2; ch < numOut && ch < buffer.getNumChannels(); ++ch)
            buffer.clear(ch, 0, numSamples);

        if (!powered)
        {
            // Bypass: dry passes undelayed, but the delay line and pitch
            // tracker keep following the input so re-enabling is clean.
            snapAllToTargets(false);
            formantCurrent = formantTarget;
            for (int i = 0; i < numSamples; ++i)
            {
                const float inL = inData[0] != nullptr ? inData[0][i] : 0.0f;
                const float inR = inData[1] != nullptr ? inData[1][i] : inL;
                writeToBuffer(inL, inR);
                detector.pushSample(0.5f * (inL + inR));
                if (outData[0] != nullptr)
                    outData[0][i] = numOut == 1 && numIn > 1
                        ? 0.5f * (inL + inR) : inL;
                if (outData[1] != nullptr)
                    outData[1][i] = inR;
                writePos = (writePos + 1) & bufferMask;
            }
            wasPowered = false;
            finishBlock(numSamples, sr);
            return;
        }

        if (!wasPowered)
        {
            // Fade the voices back in over the level ramp instead of
            // popping in mid-waveform.
            for (int v = 0; v < numVoices; ++v)
            {
                auto& voice = voices[static_cast<size_t>(v)];
                resetFormant(voice);
                voice.level.setCurrentAndTargetValue(0.0f);
                voice.level.setTargetValue(
                    voiceLevelTarget[static_cast<size_t>(v)]);
            }
            wasPowered = true;
        }

        // Smooth the formant control per block and refresh its filters.
        const double formantCoeff =
            1.0 - std::exp(-static_cast<double>(numSamples) / (0.05 * sr));
        formantCurrent += static_cast<float>(
            (formantTarget - formantCurrent) * formantCoeff);
        updateFormantCoefficients(sr);

        // Decide which voices need DSP this block (on, or still fading).
        std::array<bool, numVoices> voiceActive {};
        for (int v = 0; v < numVoices; ++v)
        {
            auto& voice = voices[static_cast<size_t>(v)];
            const bool on = voiceOnParam[static_cast<size_t>(v)]->load() > 0.5f;
            voiceActive[static_cast<size_t>(v)] =
                on || voice.level.getCurrentValue() > 0.0005f
                || voice.level.isSmoothing();
            if (voiceActive[static_cast<size_t>(v)] && !voice.active)
                resetFormant(voice);
            if (!voiceActive[static_cast<size_t>(v)])
            {
                // Park inactive voices on their targets so switching one
                // on starts at the right pitch instead of gliding to it.
                voice.ratio = voice.targetRatio;
                voice.window = voice.targetWindow;
            }
            voice.active = voiceActive[static_cast<size_t>(v)];
        }

        const double dryDelay = baseWindow * 0.5;

        for (int i = 0; i < numSamples; ++i)
        {
            const float inL = inData[0] != nullptr ? inData[0][i] : 0.0f;
            const float inR = inData[1] != nullptr ? inData[1][i] : inL;
            writeToBuffer(inL, inR);
            detector.pushSample(0.5f * (inL + inR));

            const float mix = mixSmoothed.getNextValue();
            const float master = masterSmoothed.getNextValue();
            const float dryGain = std::cos(mix * juce::MathConstants<float>::halfPi);
            const float wetGain = std::sin(mix * juce::MathConstants<float>::halfPi)
                                * master;

            float wetL = 0.0f;
            float wetR = 0.0f;

            for (int v = 0; v < numVoices; ++v)
            {
                auto& voice = voices[static_cast<size_t>(v)];
                const float level = voice.level.getNextValue();
                const float pan = voice.pan.getNextValue();
                if (!voiceActive[static_cast<size_t>(v)])
                    continue;

                voice.ratio += (voice.targetRatio - voice.ratio) * ratioCoeff;
                voice.window += (voice.targetWindow - voice.window) * windowCoeff;

                // Dual read heads half a grain apart. The delay of a
                // head is phase*window; advancing phase by
                // (1-ratio)/window per sample makes the read speed
                // exactly `ratio`. Hann weights sin^2(pi*phase) sum to
                // 1 across the two heads and reach zero where a head
                // wraps, hiding the discontinuity.
                voice.phase += (1.0 - voice.ratio) / voice.window;
                voice.phase -= std::floor(voice.phase);
                const double phase2 = voice.phase < 0.5
                    ? voice.phase + 0.5 : voice.phase - 0.5;
                const double weight1 = hannWeight(voice.phase);
                const double weight2 = hannWeight(phase2);
                const double delay1 = voice.phase * voice.window;
                const double delay2 = phase2 * voice.window;

                double shiftedL = weight1 * readInterpolated(0, delay1)
                                + weight2 * readInterpolated(0, delay2);
                double shiftedR = weight1 * readInterpolated(1, delay1)
                                + weight2 * readInterpolated(1, delay2);

                for (auto& filter : voice.formant[0])
                    shiftedL = filter.process(shiftedL);
                for (auto& filter : voice.formant[1])
                    shiftedR = filter.process(shiftedR);

                const float panAngle =
                    (pan + 1.0f) * juce::MathConstants<float>::pi * 0.25f;
                wetL += static_cast<float>(shiftedL) * level * std::cos(panAngle);
                wetR += static_cast<float>(shiftedR) * level * std::sin(panAngle);
            }

            const float dryL = static_cast<float>(readInterpolated(0, dryDelay));
            const float dryR = static_cast<float>(readInterpolated(1, dryDelay));

            if (numOut == 1)
            {
                if (outData[0] != nullptr)
                    outData[0][i] = 0.5f * (dryL + dryR) * dryGain
                                  + 0.5f * (wetL + wetR) * wetGain;
            }
            else
            {
                if (outData[0] != nullptr)
                    outData[0][i] = dryL * dryGain + wetL * wetGain;
                if (outData[1] != nullptr)
                    outData[1][i] = dryR * dryGain + wetR * wetGain;
            }

            writePos = (writePos + 1) & bufferMask;
        }

        finishBlock(numSamples, sr);
    }

    // For the editor readouts.
    float displayShiftSemitones(int voice) const
    {
        return displayShift[static_cast<size_t>(
            juce::jlimit(0, numVoices - 1, voice))].load();
    }
    float displayDetectedMidi() const { return displayMidi.load(); }

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout makeLayout()
    {
        // Instant harmony by default: major third and fifth on, octaves
        // ready on voices 3 and 4.
        static constexpr int defaultInterval[numVoices] = { 6, 8, 9, 0 };
        static constexpr bool defaultOn[numVoices] = { true, true, false, false };
        static constexpr float defaultLevel[numVoices] =
            { -7.0f, -9.0f, -12.0f, -12.0f };
        static constexpr float defaultPan[numVoices] =
            { -25.0f, 25.0f, 0.0f, 0.0f };

        juce::AudioProcessorValueTreeState::ParameterLayout layout;
        for (int v = 0; v < numVoices; ++v)
        {
            const auto prefix = "Voice " + juce::String(v + 1) + " ";
            layout.add(jzare::boolParameter(
                voiceOnIds[v], (prefix + "On").toStdString().c_str(),
                defaultOn[v]));
            layout.add(jzare::choiceParameter(
                voiceIntervalIds[v], (prefix + "Interval").toStdString().c_str(),
                intervalNames(), defaultInterval[v]));
            layout.add(jzare::floatParameter(
                voiceLevelIds[v], (prefix + "Level").toStdString().c_str(),
                -30.0f, 6.0f, defaultLevel[v]));
            layout.add(jzare::floatParameter(
                voicePanIds[v], (prefix + "Pan").toStdString().c_str(),
                -100.0f, 100.0f, defaultPan[v]));
        }
        layout.add(jzare::choiceParameter("key", "Key", keyNames(), 0));
        layout.add(jzare::choiceParameter("scale", "Scale", scaleNames(), 0));
        layout.add(jzare::floatParameter("formant", "Formant",
                                         -100.0f, 100.0f, 0.0f));
        layout.add(jzare::floatParameter("mix", "Mix", 0.0f, 100.0f, 35.0f));
        layout.add(jzare::floatParameter("master", "Harmony Level",
                                         -24.0f, 12.0f, 0.0f));
        layout.add(jzare::accentParameter());
        layout.add(jzare::powerParameter());
        layout.add(jzare::beginnerModeParameter());
        layout.add(jzare::uiStyleParameter());
        return layout;
    }

    // Read parameters and refresh every target (ratios, grain sizes,
    // smoothed gains). Called once per block; allocation-free.
    void computeTargets()
    {
        const int key = juce::jlimit(0, 11,
            static_cast<int>(keyParam->load()));
        const int scaleIndex = juce::jlimit(0, 5,
            static_cast<int>(scaleParam->load()));
        const auto& scale = scaleDefs[scaleIndex];
        const bool diatonic = scale.size > 0 && detector.valid;

        int quantizedNote = 0;
        if (diatonic)
            quantizedNote = quantizeToScale(detector.detectedMidi, key, scale);

        formantTarget = juce::jlimit(-100.0f, 100.0f, formantParam->load())
                      / 100.0f;
        mixSmoothed.setTargetValue(
            juce::jlimit(0.0f, 100.0f, mixParam->load()) / 100.0f);
        masterSmoothed.setTargetValue(
            juce::Decibels::decibelsToGain(masterParam->load()));

        for (int v = 0; v < numVoices; ++v)
        {
            auto& voice = voices[static_cast<size_t>(v)];
            const int interval = juce::jlimit(0, numIntervals - 1,
                static_cast<int>(
                    voiceIntervalParam[static_cast<size_t>(v)]->load()));

            float semitones = static_cast<float>(intervalSemitones[interval]);
            if (diatonic)
            {
                // The singer's cents offset from the quantized note is
                // carried over, so the harmony tracks their tuning.
                const int targetNote = shiftByDegrees(
                    quantizedNote, key, scale, intervalDegrees[interval]);
                semitones = static_cast<float>(targetNote - quantizedNote);
            }
            semitones = juce::jlimit(-24.0f, 24.0f, semitones);
            voice.effectiveSemitones = semitones;
            voice.targetRatio = std::pow(2.0, semitones / 12.0);
            // Longer grains for downward shifts (low notes need the
            // window), shorter for upward shifts (less smearing).
            voice.targetWindow = baseWindow * juce::jlimit(
                0.75, 1.35, std::pow(voice.targetRatio, -0.35));

            const bool on = voiceOnParam[static_cast<size_t>(v)]->load() > 0.5f;
            voiceLevelTarget[static_cast<size_t>(v)] = on
                ? juce::Decibels::decibelsToGain(
                      voiceLevelParam[static_cast<size_t>(v)]->load())
                : 0.0f;
            voice.level.setTargetValue(voiceLevelTarget[static_cast<size_t>(v)]);
            voice.pan.setTargetValue(juce::jlimit(-100.0f, 100.0f,
                voicePanParam[static_cast<size_t>(v)]->load()) / 100.0f);

            displayShift[static_cast<size_t>(v)].store(semitones);
        }
        displayMidi.store(detector.valid ? detector.detectedMidi : -1.0f);
    }

    void snapAllToTargets(bool includeLevels = true)
    {
        mixSmoothed.setCurrentAndTargetValue(mixSmoothed.getTargetValue());
        masterSmoothed.setCurrentAndTargetValue(masterSmoothed.getTargetValue());
        for (auto& voice : voices)
        {
            if (includeLevels)
                voice.level.setCurrentAndTargetValue(voice.level.getTargetValue());
            voice.pan.setCurrentAndTargetValue(voice.pan.getTargetValue());
            voice.ratio = voice.targetRatio;
            voice.window = voice.targetWindow;
        }
    }

    void finishBlock(int numSamples, double sampleRate)
    {
        detector.addBlockSamples(numSamples);
        if (detector.analysisDue())
            detector.analyse();
        detector.expireIfStale(sampleRate);
        displayMidi.store(detector.valid ? detector.detectedMidi : -1.0f);
    }

    void writeToBuffer(float left, float right)
    {
        delayBuffer[0][static_cast<size_t>(writePos)] = left;
        delayBuffer[1][static_cast<size_t>(writePos)] = right;
    }

    static double hannWeight(double phase)
    {
        const double s = std::sin(juce::MathConstants<double>::pi * phase);
        return s * s;
    }

    // Catmull-Rom cubic interpolation at a fractional delay.
    double readInterpolated(int channel, double delaySamples) const
    {
        const auto& bufferData = delayBuffer[static_cast<size_t>(channel)];
        const double position = static_cast<double>(writePos) - delaySamples;
        const int index = static_cast<int>(std::floor(position));
        const double t = position - static_cast<double>(index);
        const double p0 = bufferData[static_cast<size_t>((index - 1) & bufferMask)];
        const double p1 = bufferData[static_cast<size_t>(index & bufferMask)];
        const double p2 = bufferData[static_cast<size_t>((index + 1) & bufferMask)];
        const double p3 = bufferData[static_cast<size_t>((index + 2) & bufferMask)];
        const double t2 = t * t;
        const double t3 = t2 * t;
        return 0.5 * ((2.0 * p1)
                    + (-p0 + p2) * t
                    + (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * t2
                    + (-p0 + 3.0 * p1 - 3.0 * p2 + p3) * t3);
    }

    static void resetFormant(VoiceState& voice)
    {
        for (auto& channel : voice.formant)
            for (auto& filter : channel)
                filter.reset();
    }

    // Formant approximation: two resonant peaks that slide up/down with
    // the control (gain grows with |formant|, so 0 is flat) plus a
    // spectral tilt from low/high shelves. Positive = brighter/smaller
    // voice character, negative = darker/larger.
    void updateFormantCoefficients(double sampleRate)
    {
        const double f = formantCurrent;
        const double shift = std::pow(2.0, 0.65 * f);
        const double peakGain = 3.2 * std::abs(f);
        const std::array<jzare::BiquadCoeffs, 4> coeffs {
            jzare::makeBiquad(0, 480.0 * shift, peakGain, 1.1, sampleRate),
            jzare::makeBiquad(0, 1450.0 * shift, peakGain * 0.75, 1.3, sampleRate),
            jzare::makeBiquad(1, 320.0, -2.2 * f, 0.7, sampleRate),
            jzare::makeBiquad(2, 3200.0, 3.5 * f, 0.7, sampleRate)
        };
        for (auto& voice : voices)
            for (auto& channel : voice.formant)
                for (int i = 0; i < 4; ++i)
                    channel[static_cast<size_t>(i)].c = coeffs[static_cast<size_t>(i)];
    }

    std::array<std::vector<float>, 2> delayBuffer;
    int bufferMask = 0;
    int writePos = 0;
    double baseWindow = 2880.0;
    double ratioCoeff = 0.001;
    double windowCoeff = 0.0001;
    float formantCurrent = 0.0f;
    float formantTarget = 0.0f;
    bool wasPowered = true;

    std::array<VoiceState, numVoices> voices;
    std::array<float, numVoices> voiceLevelTarget {};
    PitchDetector detector;
    juce::SmoothedValue<float> mixSmoothed;
    juce::SmoothedValue<float> masterSmoothed;

    std::atomic<float>* keyParam = nullptr;
    std::atomic<float>* scaleParam = nullptr;
    std::atomic<float>* formantParam = nullptr;
    std::atomic<float>* mixParam = nullptr;
    std::atomic<float>* masterParam = nullptr;
    std::array<std::atomic<float>*, numVoices> voiceOnParam {};
    std::array<std::atomic<float>*, numVoices> voiceIntervalParam {};
    std::array<std::atomic<float>*, numVoices> voiceLevelParam {};
    std::array<std::atomic<float>*, numVoices> voicePanParam {};

    std::array<std::atomic<float>, numVoices> displayShift {};
    std::atomic<float> displayMidi { -1.0f };
};

//==============================================================================
class HarmonyEditor : public jzare::EditorBase
{
public:
    explicit HarmonyEditor(HarmonyProcessor& processor)
        : jzare::EditorBase(processor, "JZARE HARMONY",
                            "Harmonizer  |  Jzare Pack 1.5.0"),
          harmonyProc(processor)
    {
        auto& apvts = harmonyProc.parameters;

        jzare::styleSectionLabel(topTitle, "KEY & SCALE");
        addAndMakeVisible(topTitle);

        hintLabel.setText("Pick a key and scale and the voices follow your "
                          "pitch in key. Chromatic keeps fixed intervals.",
                          juce::dontSendNotification);
        hintLabel.setFont(juce::Font(12.5f));
        hintLabel.setColour(juce::Label::textColourId, juce::Colour(0xff888888));
        addAndMakeVisible(hintLabel);

        detectedLabel.setFont(juce::Font(13.0f, juce::Font::bold));
        detectedLabel.setColour(juce::Label::textColourId, juce::Colour(0xff2b2b2b));
        detectedLabel.setJustificationType(juce::Justification::centredRight);
        addAndMakeVisible(detectedLabel);

        keyCombo.init(*this, apvts, "key", "Key", keyNames());
        scaleCombo.init(*this, apvts, "scale", "Scale", scaleNames());
        formantKnob.init(*this, apvts, "formant", "Formant", 0);
        mixKnob.init(*this, apvts, "mix", "Mix", 0);
        mixKnob.slider.setTextValueSuffix(" %");
        masterKnob.init(*this, apvts, "master", "Harmony", 1);
        masterKnob.slider.setTextValueSuffix(" dB");

        for (int v = 0; v < numVoices; ++v)
        {
            const auto index = static_cast<size_t>(v);
            jzare::styleSectionLabel(voiceTitles[index],
                                     "VOICE " + juce::String(v + 1));
            addAndMakeVisible(voiceTitles[index]);

            shiftLabels[index].setFont(juce::Font(12.5f));
            shiftLabels[index].setColour(juce::Label::textColourId,
                                         juce::Colour(0xff888888));
            shiftLabels[index].setJustificationType(
                juce::Justification::centredRight);
            addAndMakeVisible(shiftLabels[index]);

            voiceToggles[index].init(*this, apvts, voiceOnIds[v], "On");
            intervalCombos[index].init(*this, apvts, voiceIntervalIds[v],
                                       "Interval", intervalNames());
            levelKnobs[index].init(*this, apvts, voiceLevelIds[v], "Level", 1);
            levelKnobs[index].slider.setTextValueSuffix(" dB");
            panKnobs[index].init(*this, apvts, voicePanIds[v], "Pan", 0);
        }

        // Beginner panel: a few big plain-Spanish controls mapped to the
        // same real parameters, plus one-click harmony styles. It covers
        // the content area and is shown only in Principiante mode; the
        // full interface underneath is unchanged.
        beginnerPanel.accent = accent();
        beginnerPanel.setTitle(juce::String::fromUTF8("Armon" "\xc3\xad" "a f" "\xc3\xa1" "cil"));
        beginnerPanel.setOpaque(true);
        beginnerPanel.setInterceptsMouseClicks(true, true);
        addAndMakeVisible(beginnerPanel);

        beginnerHintLabel.setText(
            juce::String::fromUTF8("Elige un estilo con un toque. "
                                   "Despu" "\xc3\xa9" "s ajusta la cantidad a tu gusto."),
            juce::dontSendNotification);
        beginnerHintLabel.setFont(juce::Font(13.5f));
        beginnerHintLabel.setColour(juce::Label::textColourId,
                                    juce::Colour(0xff777777));
        beginnerPanel.addAndMakeVisible(beginnerHintLabel);

        jzare::styleSectionLabel(
            beginnerPresetTitle,
            juce::String::fromUTF8("Estilos r" "\xc3\xa1" "pidos"));
        beginnerPresetTitle.setFont(juce::Font(15.0f, juce::Font::bold));
        beginnerPanel.addAndMakeVisible(beginnerPresetTitle);

        static const char* const presetNames[5] = {
            "D" "\xc3\xba" "o suave", "Coro", "Octava", "Quinta", "Armon" "\xc3\xad" "a completa"
        };
        for (int i = 0; i < 5; ++i)
        {
            const auto index = static_cast<size_t>(i);
            beginnerPresetButtons[index].setButtonText(
                juce::String::fromUTF8(presetNames[i]));
            beginnerPresetButtons[index].onClick = [this, i]
            {
                applyBeginnerPreset(i);
            };
            beginnerPanel.addAndMakeVisible(beginnerPresetButtons[index]);
        }

        beginnerKeyCombo.init(
            beginnerPanel, apvts, "key", "Tonalidad",
            { "Do (C)", "Do# (C#)", "Re (D)", "Re# (D#)", "Mi (E)",
              "Fa (F)", "Fa# (F#)", "Sol (G)", "Sol# (G#)", "La (A)",
              "La# (A#)", "Si (B)" });
        juce::StringArray beginnerScaleNames;
        beginnerScaleNames.add(juce::String::fromUTF8("Crom" "\xc3\xa1" "tica"));
        beginnerScaleNames.add("Mayor");
        beginnerScaleNames.add("Menor");
        beginnerScaleNames.add(juce::String::fromUTF8("Pentat" "\xc3\xb3" "nica mayor"));
        beginnerScaleNames.add(juce::String::fromUTF8("Pentat" "\xc3\xb3" "nica menor"));
        beginnerScaleNames.add(juce::String::fromUTF8("D" "\xc3\xb3" "rico"));
        beginnerScaleCombo.init(beginnerPanel, apvts, "scale", "Escala",
                                beginnerScaleNames);
        beginnerMixKnob.init(beginnerPanel, apvts, "mix",
                             juce::String::fromUTF8("Cantidad de armon" "\xc3\xad" "a"),
                             0);
        beginnerMixKnob.slider.setTextValueSuffix(" %");
        beginnerMasterKnob.init(
            beginnerPanel, apvts, "master",
            juce::String::fromUTF8("Volumen armon" "\xc3\xad" "as"), 1);
        beginnerMasterKnob.slider.setTextValueSuffix(" dB");

        for (auto* label : { &beginnerKeyCombo.label,
                             &beginnerScaleCombo.label,
                             &beginnerMixKnob.label,
                             &beginnerMasterKnob.label })
        {
            label->setFont(juce::Font(15.0f, juce::Font::bold));
            label->setColour(juce::Label::textColourId,
                             juce::Colour(0xff2b2b2b));
        }
        beginnerKeyCombo.label.setJustificationType(
            juce::Justification::centredLeft);
        beginnerScaleCombo.label.setJustificationType(
            juce::Justification::centredLeft);

        initSize(1100, 580);
        applyUiMode();
        applyUiStyle();
    }

    void onUiModeChanged(bool beginner) override
    {
        beginnerPanel.accent = accent();
        beginnerPanel.setVisible(beginner);
        if (beginner)
            beginnerPanel.toFront(false);
        repaint();
    }

    void onUiStyleChanged(bool) override
    {
        // Knobs, combos and panels take the realistic look from the
        // shared LookAndFeel / drawPanel; just repaint in the new style.
        repaint();
    }

    void paintContent(juce::Graphics& g) override
    {
        drawPanel(g, topPanel);
        for (const auto& panel : voicePanels)
            drawPanel(g, panel);
        if (isRealisticStyle())
        {
            // Subtle hardware frame: bevelled edge plus corner screws.
            const auto frame = [&g](juce::Rectangle<int> rect)
            {
                const auto b = rect.toFloat();
                g.setColour(juce::Colour(0xffaeb6ba));
                g.drawRoundedRectangle(b.reduced(0.7f), 16.0f, 1.4f);
                g.setColour(juce::Colours::white.withAlpha(0.85f));
                g.drawRoundedRectangle(b.reduced(2.3f), 14.0f, 1.0f);
                g.setColour(juce::Colour(0xff8b959a));
                for (const auto corner : { b.getTopLeft(), b.getTopRight(),
                                           b.getBottomLeft(), b.getBottomRight() })
                {
                    const float cx = corner.x + (corner.x < b.getCentreX() ? 11.0f : -11.0f);
                    const float cy = corner.y + (corner.y < b.getCentreY() ? 11.0f : -11.0f);
                    g.fillEllipse(cx - 3.0f, cy - 3.0f, 6.0f, 6.0f);
                    g.setColour(juce::Colour(0xff5f686d));
                    g.drawLine(cx - 2.0f, cy, cx + 2.0f, cy, 1.0f);
                    g.setColour(juce::Colour(0xff8b959a));
                }
            };
            frame(topPanel);
            for (const auto& panel : voicePanels)
                frame(panel);
        }
    }

    void layoutContent(int width, int height) override
    {
        // Floor at the 1100 x 580 design size so the scrolling content
        // never shrinks the layout on a small laptop window.
        width = juce::jmax(width, 1100);
        height = juce::jmax(height, 580);

        auto area = juce::Rectangle<int>(0, 0, width, height).reduced(24, 0);
        area = area.withTop(90).withBottom(height - 56);

        topPanel = area.removeFromTop(160);
        area.removeFromTop(14);

        auto top = topPanel.reduced(20, 12);
        auto titleRow = top.removeFromTop(24);
        topTitle.setBounds(titleRow.removeFromLeft(240));
        detectedLabel.setBounds(titleRow.removeFromRight(260));
        hintLabel.setBounds(top.removeFromTop(20));
        top.removeFromTop(6);

        keyCombo.setBounds(top.removeFromLeft(170));
        top.removeFromLeft(18);
        scaleCombo.setBounds(top.removeFromLeft(230));
        top.removeFromLeft(28);
        formantKnob.setBounds(top.removeFromLeft(120));
        top.removeFromLeft(16);
        mixKnob.setBounds(top.removeFromLeft(120));
        top.removeFromLeft(16);
        masterKnob.setBounds(top.removeFromLeft(120));

        const int panelWidth = (area.getWidth() - 36) / numVoices;
        for (int v = 0; v < numVoices; ++v)
        {
            const auto index = static_cast<size_t>(v);
            voicePanels[index] = area.removeFromLeft(panelWidth);
            if (v < numVoices - 1)
                area.removeFromLeft(12);

            auto inner = voicePanels[index].reduced(16, 12);
            auto voiceTitleRow = inner.removeFromTop(24);
            voiceTitles[index].setBounds(voiceTitleRow.removeFromLeft(100));
            shiftLabels[index].setBounds(voiceTitleRow);
            voiceToggles[index].setBounds(inner.removeFromTop(30));
            inner.removeFromTop(4);
            intervalCombos[index].setBounds(inner.removeFromTop(52));
            inner.removeFromTop(8);

            const int knobWidth = inner.getWidth() / 2;
            levelKnobs[index].setBounds(inner.removeFromLeft(knobWidth));
            panKnobs[index].setBounds(inner);
        }

        // Beginner panel covers exactly the content area (below the
        // header, above the footer); its children use panel coordinates.
        auto content = juce::Rectangle<int>(0, 0, width, height).reduced(24, 0);
        content = content.withTop(90).withBottom(height - 56);
        beginnerPanel.setBounds(content);

        auto beginner = beginnerPanel.getLocalBounds().reduced(28, 0);
        beginner.removeFromTop(48); // panel title
        beginnerHintLabel.setBounds(beginner.removeFromTop(22));
        beginner.removeFromTop(10);
        beginnerPresetTitle.setBounds(beginner.removeFromTop(24));
        beginner.removeFromTop(6);

        auto presetRow = beginner.removeFromTop(56);
        const int presetWidth = (presetRow.getWidth() - 4 * 12) / 5;
        for (int i = 0; i < 5; ++i)
        {
            beginnerPresetButtons[static_cast<size_t>(i)].setBounds(
                presetRow.removeFromLeft(presetWidth));
            if (i < 4)
                presetRow.removeFromLeft(12);
        }
        beginner.removeFromTop(22);

        auto keyArea = beginner.removeFromLeft(220);
        beginnerKeyCombo.label.setBounds(keyArea.removeFromTop(26));
        beginnerKeyCombo.box.setBounds(keyArea.removeFromTop(44));
        beginner.removeFromLeft(24);

        auto scaleArea = beginner.removeFromLeft(260);
        beginnerScaleCombo.label.setBounds(scaleArea.removeFromTop(26));
        beginnerScaleCombo.box.setBounds(scaleArea.removeFromTop(44));
        beginner.removeFromLeft(36);

        auto mixArea = beginner.removeFromLeft(200);
        beginnerMixKnob.label.setBounds(mixArea.removeFromTop(26));
        beginnerMixKnob.slider.setBounds(mixArea);
        beginner.removeFromLeft(28);

        auto masterArea = beginner.removeFromLeft(200);
        beginnerMasterKnob.label.setBounds(masterArea.removeFromTop(26));
        beginnerMasterKnob.slider.setBounds(masterArea);
    }

    void onTimerTick() override
    {
        if (beginnerPanel.accent != accent())
        {
            beginnerPanel.accent = accent();
            beginnerPanel.repaint();
        }

        // Detected pitch readout.
        const float midi = harmonyProc.displayDetectedMidi();
        juce::String detectedText;
        if (midi < 0.0f)
        {
            detectedText = "Detected: "
                + juce::String::fromUTF8("\xe2\x80\x94");
        }
        else
        {
            static const char* const noteNames[12] = {
                "C", "C#", "D", "D#", "E", "F",
                "F#", "G", "G#", "A", "A#", "B"
            };
            const int note = static_cast<int>(std::round(midi));
            const int cents = static_cast<int>(
                std::round((midi - static_cast<float>(note)) * 100.0f));
            detectedText = "Detected: "
                + juce::String(noteNames[((note % 12) + 12) % 12])
                + juce::String(note / 12 - 1)
                + (cents >= 0 ? " +" : " ") + juce::String(cents) + " cents";
        }
        if (detectedText != lastDetectedText)
        {
            lastDetectedText = detectedText;
            detectedLabel.setText(detectedText, juce::dontSendNotification);
        }

        for (int v = 0; v < numVoices; ++v)
        {
            const auto index = static_cast<size_t>(v);

            const int semitones = static_cast<int>(
                std::round(harmonyProc.displayShiftSemitones(v)));
            const auto shiftText = "Shift "
                + juce::String(semitones >= 0 ? "+" : "")
                + juce::String(semitones) + " st";
            if (shiftText != lastShiftText[index])
            {
                lastShiftText[index] = shiftText;
                shiftLabels[index].setText(shiftText,
                                           juce::dontSendNotification);
            }

            // Dim the controls of voices that are switched off.
            const bool on = harmonyProc.paramValue(voiceOnIds[v]) > 0.5f;
            if (on != lastVoiceOn[index])
            {
                lastVoiceOn[index] = on;
                const float alpha = on ? 1.0f : 0.4f;
                intervalCombos[index].box.setAlpha(alpha);
                intervalCombos[index].label.setAlpha(alpha);
                levelKnobs[index].slider.setAlpha(alpha);
                levelKnobs[index].label.setAlpha(alpha);
                panKnobs[index].slider.setAlpha(alpha);
                panKnobs[index].label.setAlpha(alpha);
            }
        }
    }

private:
    // One-click beginner styles. Interval indices follow intervalNames():
    // 0 octave down, 1 fifth down, 3 third down, 6 major third,
    // 8 fifth, 9 octave up. Every preset sets all four voices
    // (on/interval/level/pan) plus mix through the real parameters, so
    // Advanced mode shows exactly what was chosen. Key, scale, formant
    // and master are left as the user set them.
    void applyBeginnerPreset(int presetIndex)
    {
        struct VoicePreset
        {
            bool on;
            int interval;
            float level;
            float pan;
        };
        struct Preset
        {
            float mix;
            VoicePreset voices[numVoices];
        };
        static constexpr Preset presets[5] = {
            // Duo suave: one soft third beside the voice.
            { 25.0f, { { true,  6,  -10.0f,   0.0f },
                        { false, 8,  -12.0f,  25.0f },
                        { false, 9,  -12.0f,   0.0f },
                        { false, 0,  -12.0f,   0.0f } } },
            // Coro: four gentle voices spread wide.
            { 40.0f, { { true,  6,  -11.0f, -35.0f },
                        { true,  8,  -12.0f,  35.0f },
                        { true,  9,  -16.0f, -15.0f },
                        { true,  3,  -16.0f,  15.0f } } },
            // Octava: octave above plus a quieter octave below.
            { 35.0f, { { true,  9,   -8.0f,   0.0f },
                        { true,  0,  -14.0f,   0.0f },
                        { false, 6,  -12.0f, -25.0f },
                        { false, 8,  -12.0f,  25.0f } } },
            // Quinta: fifth above plus a quieter fifth below.
            { 30.0f, { { true,  8,   -9.0f, -10.0f },
                        { true,  1,  -15.0f,  10.0f },
                        { false, 6,  -12.0f, -25.0f },
                        { false, 9,  -12.0f,   0.0f } } },
            // Armonia completa: third, fifth, octave and third below,
            // stronger and closer than Coro.
            { 45.0f, { { true,  6,   -8.0f, -35.0f },
                        { true,  8,   -9.0f,  35.0f },
                        { true,  9,  -14.0f,  15.0f },
                        { true,  3,  -14.0f, -15.0f } } }
        };
        if (presetIndex < 0 || presetIndex >= 5)
            return;

        const auto& preset = presets[presetIndex];
        auto& apvts = harmonyProc.parameters;
        for (int v = 0; v < numVoices; ++v)
        {
            const auto& voice = preset.voices[v];
            jzare::applyParameterValues(apvts, {
                { voiceOnIds[v],       voice.on ? 1.0f : 0.0f },
                { voiceIntervalIds[v], static_cast<float>(voice.interval) },
                { voiceLevelIds[v],    voice.level },
                { voicePanIds[v],      voice.pan }
            });
        }
        jzare::applyParameterValues(apvts, { { "mix", preset.mix } });
    }

    HarmonyProcessor& harmonyProc;
    juce::Label topTitle, hintLabel, detectedLabel;
    jzare::Combo keyCombo, scaleCombo;
    jzare::Knob formantKnob, mixKnob, masterKnob;
    // Beginner panel declared before its child controls so it is
    // destroyed after them.
    jzare::BeginnerPanel beginnerPanel;
    juce::Label beginnerHintLabel, beginnerPresetTitle;
    std::array<juce::TextButton, 5> beginnerPresetButtons;
    jzare::Combo beginnerKeyCombo, beginnerScaleCombo;
    jzare::Knob beginnerMixKnob, beginnerMasterKnob;
    std::array<juce::Label, numVoices> voiceTitles;
    std::array<juce::Label, numVoices> shiftLabels;
    std::array<jzare::Toggle, numVoices> voiceToggles;
    std::array<jzare::Combo, numVoices> intervalCombos;
    std::array<jzare::Knob, numVoices> levelKnobs;
    std::array<jzare::Knob, numVoices> panKnobs;
    juce::Rectangle<int> topPanel;
    std::array<juce::Rectangle<int>, numVoices> voicePanels;
    juce::String lastDetectedText;
    std::array<juce::String, numVoices> lastShiftText;
    std::array<bool, numVoices> lastVoiceOn { true, true, true, true };
};

juce::AudioProcessorEditor* HarmonyProcessor::createEditor()
{
    return new HarmonyEditor(*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new HarmonyProcessor();
}
