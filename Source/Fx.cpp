// Jzare FX - preset library plus a manual effect chain (Jzare Pack).
// Chain: Tone -> Comp -> Drive -> Chorus -> Delay -> Reverb -> Output.
// Every stage has its own on/off toggle and amount; presets simply set the
// manual parameters, which stay fully editable afterwards.

#include "Common.h"

#include <array>
#include <cmath>
#include <vector>

class FxEditor;

namespace
{
//==============================================================================
// Small DSP helpers (circular-buffer based, no allocation while processing).

inline float readInterpolated(const std::vector<float>& buffer, int writePos,
                              float delaySamples)
{
    const int size = static_cast<int>(buffer.size());
    if (size <= 0)
        return 0.0f;

    float readPos = static_cast<float>(writePos) - delaySamples;
    while (readPos < 0.0f)
        readPos += static_cast<float>(size);

    const int index0 = static_cast<int>(readPos) % size;
    const int index1 = (index0 + 1) % size;
    const float fraction = readPos - std::floor(readPos);
    return buffer[static_cast<size_t>(index0)] * (1.0f - fraction)
         + buffer[static_cast<size_t>(index1)] * fraction;
}

// Damped feedback comb filter (one of the parallel reverb combs).
struct CombFilter
{
    std::vector<float> buffer;
    int index = 0;
    float filterStore = 0.0f;
    float feedback = 0.84f;
    float damp1 = 0.30f; // low-pass amount in the feedback path
    float damp2 = 0.70f;

    void prepare(int sizeSamples)
    {
        buffer.assign(static_cast<size_t>(juce::jmax(1, sizeSamples)), 0.0f);
        index = 0;
        filterStore = 0.0f;
    }

    float process(float input)
    {
        if (buffer.empty())
            return 0.0f;

        const float output = buffer[static_cast<size_t>(index)];
        filterStore = output * damp2 + filterStore * damp1;
        buffer[static_cast<size_t>(index)] = input + filterStore * feedback;
        if (++index >= static_cast<int>(buffer.size()))
            index = 0;
        return output;
    }
};

// Series allpass filter (reverb diffusion).
struct AllpassFilter
{
    std::vector<float> buffer;
    int index = 0;

    void prepare(int sizeSamples)
    {
        buffer.assign(static_cast<size_t>(juce::jmax(1, sizeSamples)), 0.0f);
        index = 0;
    }

    float process(float input)
    {
        if (buffer.empty())
            return input;

        const float buffered = buffer[static_cast<size_t>(index)];
        const float output = -input + buffered;
        buffer[static_cast<size_t>(index)] = input + buffered * 0.5f;
        if (++index >= static_cast<int>(buffer.size()))
            index = 0;
        return output;
    }
};
} // namespace

//==============================================================================
class FxProcessor : public jzare::ProcessorBase
{
public:
    FxProcessor()
        : jzare::ProcessorBase(createParameterLayout())
    {
    }

    const juce::String getName() const override { return "Jzare FX"; }

    juce::AudioProcessorEditor* createEditor() override;

    void prepare(double sampleRate, int /*samplesPerBlock*/) override
    {
        const double sr = juce::jmax(1000.0, sampleRate);

        for (auto& shelf : lowShelf)  shelf.reset();
        for (auto& shelf : highShelf) shelf.reset();

        compEnvelope = 0.0f;
        compGainDb = 0.0f;
        compAttackCoeff  = static_cast<float>(std::exp(-1.0 / (0.005 * sr)));
        compReleaseCoeff = static_cast<float>(std::exp(-1.0 / (0.120 * sr)));
        compSmoothCoeff  = static_cast<float>(std::exp(-1.0 / (0.005 * sr)));

        // Chorus delay lines: base 18 ms plus up to +/-7 ms of modulation.
        const int chorusSize = static_cast<int>(std::ceil(0.060 * sr)) + 4;
        for (auto& buffer : chorusBuffer)
            buffer.assign(static_cast<size_t>(chorusSize), 0.0f);
        chorusWritePos = 0;
        chorusPhase = 0.0;

        // Feedback delay lines (375 ms tap, buffer sized with headroom).
        const int delaySize = static_cast<int>(std::ceil(1.000 * sr)) + 4;
        for (auto& buffer : delayBuffer)
            buffer.assign(static_cast<size_t>(delaySize), 0.0f);
        delayWritePos = 0;
        delayDampState = { 0.0f, 0.0f };

        // Schroeder reverb: 8 parallel damped combs into 4 series allpasses
        // per channel, with a small stereo spread on the right channel.
        static constexpr std::array<int, 8> combLengths {
            1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617
        };
        static constexpr std::array<int, 4> allpassLengths { 556, 441, 341, 225 };
        const double scale = sr / 44100.0;

        for (int channel = 0; channel < 2; ++channel)
        {
            const int spread = (channel == 1) ? 23 : 0;
            for (size_t i = 0; i < combLengths.size(); ++i)
                combs[static_cast<size_t>(channel)][i].prepare(
                    static_cast<int>(combLengths[i] * scale) + spread);
            for (size_t i = 0; i < allpassLengths.size(); ++i)
                allpasses[static_cast<size_t>(channel)][i].prepare(
                    static_cast<int>(allpassLengths[i] * scale) + spread);
        }

        outputGain = juce::Decibels::decibelsToGain(paramValue("output"));
        outputSmoothCoeff = static_cast<float>(std::exp(-1.0 / (0.010 * sr)));
    }

    void processBlock(juce::AudioBuffer<float>& buffer,
                      juce::MidiBuffer& /*midiMessages*/) override
    {
        juce::ScopedNoDenormals noDenormals;

        if (!isPowered())
            return; // bypassed: dry signal passes through

        const int numChannels = juce::jmin(2, buffer.getNumChannels());
        const int numSamples = buffer.getNumSamples();
        if (numChannels <= 0 || numSamples <= 0)
            return;

        const double sr = juce::jmax(1000.0, currentSampleRate);

        const bool toneOn    = paramValue("toneOn")    > 0.5f;
        const bool compOn    = paramValue("compOn")    > 0.5f;
        const bool driveOn   = paramValue("driveOn")   > 0.5f;
        const bool chorusOn  = paramValue("chorusOn")  > 0.5f;
        const bool delayOn   = paramValue("delayOn")   > 0.5f;
        const bool reverbOn  = paramValue("reverbOn")  > 0.5f;

        // --- Tone: low shelf (200 Hz) + high shelf (6 kHz). Negative is
        // darker/warmer (more lows, fewer highs), positive is brighter.
        const float tone = juce::jlimit(-100.0f, 100.0f, paramValue("tone")) / 100.0f;
        const auto lowCoeffs  = jzare::makeBiquad(1, 200.0,  -tone * 5.0, 0.707, sr);
        const auto highCoeffs = jzare::makeBiquad(2, 6000.0,  tone * 7.0, 0.707, sr);
        for (int channel = 0; channel < 2; ++channel)
        {
            lowShelf[static_cast<size_t>(channel)].c  = lowCoeffs;
            highShelf[static_cast<size_t>(channel)].c = highCoeffs;
        }

        // --- Comp: amount drives threshold, ratio and makeup together.
        const float compAmount = juce::jlimit(0.0f, 100.0f, paramValue("compAmt")) / 100.0f;
        const float compThresholdDb = -6.0f - compAmount * 24.0f;
        const float compRatio = 1.0f + compAmount * 7.0f;
        const float compMakeupDb = compAmount * 6.0f;

        // --- Drive: tanh waveshaper, mix and compensation from amount.
        const float driveAmount = juce::jlimit(0.0f, 100.0f, paramValue("driveAmt")) / 100.0f;
        const float driveGain = 1.0f + driveAmount * driveAmount * 24.0f;
        const float driveCompensation = 1.0f / (1.0f + driveAmount * 2.0f);
        const float driveMix = driveAmount;

        // --- Chorus: 18 ms base, 0.6 Hz LFO, depth and mix from amount.
        const float chorusAmount = juce::jlimit(0.0f, 100.0f, paramValue("chorusAmt")) / 100.0f;
        const float chorusBaseSamples  = static_cast<float>(0.018 * sr);
        const float chorusDepthSamples = static_cast<float>(chorusAmount * 0.007 * sr);
        const float chorusMix = chorusAmount * 0.5f;
        const double chorusPhaseInc =
            juce::MathConstants<double>::twoPi * 0.6 / sr;

        // --- Delay: 375 ms stereo feedback delay, mix from amount.
        const float delayAmount = juce::jlimit(0.0f, 100.0f, paramValue("delayAmt")) / 100.0f;
        const int delaySamples = juce::jmax(1, static_cast<int>(0.375 * sr));
        const float delayFeedback = 0.35f;
        const float delayMix = delayAmount * 0.45f;

        // --- Reverb: mix from amount.
        const float reverbAmount = juce::jlimit(0.0f, 100.0f, paramValue("reverbAmt")) / 100.0f;
        const float reverbMix = reverbAmount * 0.7f;

        const float outputTargetGain =
            juce::Decibels::decibelsToGain(paramValue("output"));

        float* channelData[2] = { buffer.getWritePointer(0),
                                  numChannels > 1 ? buffer.getWritePointer(1) : nullptr };

        for (int sample = 0; sample < numSamples; ++sample)
        {
            float x[2] = { channelData[0][sample],
                           numChannels > 1 ? channelData[1][sample] : channelData[0][sample] };

            // Tone (filters always run so their state stays warm).
            for (int channel = 0; channel < numChannels; ++channel)
            {
                const auto ch = static_cast<size_t>(channel);
                double y = lowShelf[ch].process(x[channel]);
                y = highShelf[ch].process(y);
                if (toneOn)
                    x[channel] = static_cast<float>(y);
            }

            // Compressor (stereo-linked feedforward detector).
            {
                const float peak = juce::jmax(std::abs(x[0]),
                                              numChannels > 1 ? std::abs(x[1]) : 0.0f);
                const float coeff = (peak > compEnvelope) ? compAttackCoeff
                                                           : compReleaseCoeff;
                compEnvelope = coeff * compEnvelope + (1.0f - coeff) * peak;

                const float envelopeDb =
                    20.0f * std::log10(juce::jmax(1.0e-6f, compEnvelope));
                const float overDb = envelopeDb - compThresholdDb;
                const float targetGainDb = (overDb > 0.0f)
                    ? -overDb * (1.0f - 1.0f / compRatio)
                    : 0.0f;
                compGainDb = compSmoothCoeff * compGainDb
                           + (1.0f - compSmoothCoeff) * targetGainDb;

                if (compOn)
                {
                    const float gain = juce::Decibels::decibelsToGain(
                        compGainDb + compMakeupDb);
                    for (int channel = 0; channel < numChannels; ++channel)
                        x[channel] *= gain;
                }
            }

            // Drive.
            if (driveOn && driveAmount > 0.0f)
            {
                for (int channel = 0; channel < numChannels; ++channel)
                {
                    const float wet = std::tanh(x[channel] * driveGain)
                                    * driveCompensation;
                    x[channel] = x[channel] * (1.0f - driveMix) + wet * driveMix;
                }
            }

            // Chorus (delay lines always fed; mix applied only when on).
            for (int channel = 0; channel < numChannels; ++channel)
            {
                const auto ch = static_cast<size_t>(channel);
                auto& line = chorusBuffer[ch];
                if (!line.empty())
                {
                    line[static_cast<size_t>(chorusWritePos)] = x[channel];
                    const double phase = chorusPhase
                        + static_cast<double>(channel)
                              * juce::MathConstants<double>::halfPi;
                    const float tap = chorusBaseSamples
                        + chorusDepthSamples * static_cast<float>(std::sin(phase));
                    const float wet = readInterpolated(line, chorusWritePos, tap);
                    if (chorusOn)
                        x[channel] = x[channel] * (1.0f - chorusMix * 0.5f)
                                   + wet * chorusMix;
                }
            }
            chorusPhase += chorusPhaseInc;
            if (chorusPhase >= juce::MathConstants<double>::twoPi)
                chorusPhase -= juce::MathConstants<double>::twoPi;
            if (!chorusBuffer[0].empty()
                && ++chorusWritePos >= static_cast<int>(chorusBuffer[0].size()))
                chorusWritePos = 0;

            // Delay (feedback line always fed; mix applied only when on).
            for (int channel = 0; channel < numChannels; ++channel)
            {
                const auto ch = static_cast<size_t>(channel);
                auto& line = delayBuffer[ch];
                if (!line.empty())
                {
                    const int size = static_cast<int>(line.size());
                    int readPos = delayWritePos - delaySamples;
                    if (readPos < 0)
                        readPos += size;
                    const float delayed = line[static_cast<size_t>(readPos)];

                    // Gentle low-pass in the feedback path darkens repeats.
                    delayDampState[ch] += 0.45f * (delayed - delayDampState[ch]);
                    line[static_cast<size_t>(delayWritePos)] =
                        x[channel] + delayFeedback * delayDampState[ch];

                    if (delayOn)
                        x[channel] += delayMix * delayed;
                }
            }
            if (!delayBuffer[0].empty()
                && ++delayWritePos >= static_cast<int>(delayBuffer[0].size()))
                delayWritePos = 0;

            // Reverb (always fed; mix applied only when on).
            for (int channel = 0; channel < numChannels; ++channel)
            {
                const float wet = processReverb(channel, x[channel]);
                if (reverbOn)
                    x[channel] += reverbMix * wet;
            }

            // Output level (smoothed to avoid zipper noise).
            outputGain = outputSmoothCoeff * outputGain
                       + (1.0f - outputSmoothCoeff) * outputTargetGain;
            for (int channel = 0; channel < numChannels; ++channel)
                channelData[channel][sample] = x[channel] * outputGain;
        }
    }

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout()
    {
        juce::AudioProcessorValueTreeState::ParameterLayout layout;
        layout.add(jzare::powerParameter());
        layout.add(jzare::boolParameter("toneOn", "Tone On", true));
        layout.add(jzare::floatParameter("tone", "Tone", -100.0f, 100.0f, 0.0f));
        layout.add(jzare::boolParameter("compOn", "Comp On", true));
        layout.add(jzare::floatParameter("compAmt", "Comp Amount", 0.0f, 100.0f, 25.0f));
        layout.add(jzare::boolParameter("driveOn", "Drive On", true));
        layout.add(jzare::floatParameter("driveAmt", "Drive Amount", 0.0f, 100.0f, 0.0f));
        layout.add(jzare::boolParameter("chorusOn", "Chorus On", true));
        layout.add(jzare::floatParameter("chorusAmt", "Chorus Amount", 0.0f, 100.0f, 15.0f));
        layout.add(jzare::boolParameter("delayOn", "Delay On", true));
        layout.add(jzare::floatParameter("delayAmt", "Delay Amount", 0.0f, 100.0f, 15.0f));
        layout.add(jzare::boolParameter("reverbOn", "Reverb On", true));
        layout.add(jzare::floatParameter("reverbAmt", "Reverb Amount", 0.0f, 100.0f, 25.0f));
        layout.add(jzare::floatParameter("output", "Output", -24.0f, 24.0f, 0.0f));
        layout.add(jzare::accentParameter());
        return layout;
    }

    float processReverb(int channel, float input)
    {
        const auto ch = static_cast<size_t>(channel);
        float sum = 0.0f;
        for (auto& comb : combs[ch])
            sum += comb.process(input);
        float y = sum * 0.125f;
        for (auto& allpass : allpasses[ch])
            y = allpass.process(y);
        return y;
    }

    std::array<jzare::Biquad, 2> lowShelf;
    std::array<jzare::Biquad, 2> highShelf;

    float compEnvelope = 0.0f;
    float compGainDb = 0.0f;
    float compAttackCoeff = 0.0f;
    float compReleaseCoeff = 0.0f;
    float compSmoothCoeff = 0.0f;

    std::array<std::vector<float>, 2> chorusBuffer;
    int chorusWritePos = 0;
    double chorusPhase = 0.0;

    std::array<std::vector<float>, 2> delayBuffer;
    int delayWritePos = 0;
    std::array<float, 2> delayDampState { 0.0f, 0.0f };

    std::array<std::array<CombFilter, 8>, 2> combs;
    std::array<std::array<AllpassFilter, 4>, 2> allpasses;

    float outputGain = 1.0f;
    float outputSmoothCoeff = 0.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(FxProcessor)
};

//==============================================================================
namespace
{
struct FxPreset
{
    const char* name;
    bool toneOn;   float tone;
    bool compOn;   float compAmt;
    bool driveOn;  float driveAmt;
    bool chorusOn; float chorusAmt;
    bool delayOn;  float delayAmt;
    bool reverbOn; float reverbAmt;
    float output;
};

constexpr std::array<FxPreset, 14> fxPresets { {
    // name              toneOn tone  compOn comp driveOn drive chorusOn chorus delayOn delay reverbOn reverb output
    { "Acoustic Guitar", true,   15.0f, true, 35.0f, false,  0.0f, true,  10.0f, true,  10.0f, true, 30.0f,  0.0f },
    { "Electric Guitar", true,   10.0f, true, 30.0f, true,  35.0f, true,  20.0f, true,  25.0f, true, 20.0f, -2.0f },
    { "Vocals",          true,   20.0f, true, 45.0f, true,   8.0f, true,   8.0f, true,  20.0f, true, 35.0f,  0.0f },
    { "Piano",           true,   10.0f, true, 20.0f, false,  0.0f, true,   5.0f, true,  12.0f, true, 40.0f,  0.0f },
    { "Bass",            true,  -20.0f, true, 50.0f, true,  15.0f, false,  0.0f, false,  0.0f, true,  5.0f,  0.0f },
    { "Drums",           true,   15.0f, true, 55.0f, true,  20.0f, false,  0.0f, true,   5.0f, true, 15.0f, -2.0f },
    { "Lo-Fi",           true,  -55.0f, true, 30.0f, true,  30.0f, true,  35.0f, true,  15.0f, true, 20.0f, -3.0f },
    { "Ambient",         true,  -10.0f, true, 15.0f, false,  0.0f, true,  45.0f, true,  55.0f, true, 80.0f, -4.0f },
    { "Rock",            true,   20.0f, true, 40.0f, true,  65.0f, true,  10.0f, true,  20.0f, true, 15.0f, -4.0f },
    { "Pop",             true,   25.0f, true, 50.0f, true,  10.0f, true,  15.0f, true,  25.0f, true, 30.0f, -1.0f },
    { "Jazz",            true,  -15.0f, true, 25.0f, true,   8.0f, true,  10.0f, true,  10.0f, true, 35.0f,  0.0f },
    { "Hip-Hop",         true,  -25.0f, true, 60.0f, true,  25.0f, false,  0.0f, true,  20.0f, true, 20.0f, -2.0f },
    { "Ballad",          true,    5.0f, true, 35.0f, false,  0.0f, true,  25.0f, true,  35.0f, true, 55.0f, -2.0f },
    { "Live",            true,   10.0f, true, 30.0f, true,   5.0f, true,  12.0f, true,  30.0f, true, 45.0f, -1.0f },
} };
} // namespace

//==============================================================================
class FxEditor : public jzare::EditorBase
{
public:
    explicit FxEditor(FxProcessor& processor)
        : jzare::EditorBase(processor, "JZARE FX",
                            "Effects presets and manual chain  |  Jzare Pack 1.2.0")
    {
        jzare::styleSectionLabel(presetSectionLabel, "PRESET LIBRARY");
        addAndMakeVisible(presetSectionLabel);

        for (size_t i = 0; i < fxPresets.size(); ++i)
            presetCombo.addItem(fxPresets[i].name, static_cast<int>(i) + 1);
        presetCombo.setTextWhenNothingSelected("Choose a preset...");
        presetCombo.onChange = [this]
        {
            const int index = presetCombo.getSelectedItemIndex();
            if (index >= 0 && index < static_cast<int>(fxPresets.size()))
                applyPreset(fxPresets[static_cast<size_t>(index)]);
        };
        addAndMakeVisible(presetCombo);

        presetHintLabel.setText(
            "Pick a starting point, then fine-tune every effect in the "
            "manual chain below.",
            juce::dontSendNotification);
        presetHintLabel.setFont(juce::Font(13.0f));
        presetHintLabel.setColour(juce::Label::textColourId,
                                  juce::Colour(0xff777777));
        presetHintLabel.setJustificationType(
            juce::Justification::centredLeft);
        addAndMakeVisible(presetHintLabel);

        jzare::styleSectionLabel(manualSectionLabel, "MANUAL CHAIN");
        addAndMakeVisible(manualSectionLabel);

        static constexpr std::array<const char*, 6> toggleIds {
            "toneOn", "compOn", "driveOn", "chorusOn", "delayOn", "reverbOn"
        };
        static constexpr std::array<const char*, 6> amountIds {
            "tone", "compAmt", "driveAmt", "chorusAmt", "delayAmt", "reverbAmt"
        };
        static constexpr std::array<const char*, 6> effectNames {
            "Tone", "Comp", "Drive", "Chorus", "Delay", "Reverb"
        };
        static constexpr std::array<const char*, 7> captions {
            "Dark / Bright", "Glue", "Warmth", "Width", "Echo", "Space", "Level"
        };

        for (size_t i = 0; i < toggles.size(); ++i)
        {
            toggles[i].init(*this, proc.parameters, toggleIds[i], effectNames[i]);
            knobs[i].init(*this, proc.parameters, amountIds[i],
                          i == 0 ? "Tone" : "Amount", 0);
        }
        outputKnob.init(*this, proc.parameters, "output", "Output dB", 1);

        for (size_t i = 0; i < captionLabels.size(); ++i)
        {
            captionLabels[i].setText(captions[i], juce::dontSendNotification);
            captionLabels[i].setFont(juce::Font(12.0f));
            captionLabels[i].setColour(juce::Label::textColourId,
                                       juce::Colour(0xff999999));
            captionLabels[i].setJustificationType(juce::Justification::centred);
            addAndMakeVisible(captionLabels[i]);
        }

        flowLabel.setText(
            "Signal flow:  Tone  >  Comp  >  Drive  >  Chorus  >  Delay  >  "
            "Reverb  >  Output",
            juce::dontSendNotification);
        flowLabel.setFont(juce::Font(12.5f));
        flowLabel.setColour(juce::Label::textColourId, juce::Colour(0xff999999));
        flowLabel.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(flowLabel);

        initSize(980, 640);
    }

    void paint(juce::Graphics& g) override
    {
        jzare::EditorBase::paint(g);
        drawPanel(g, presetPanelBounds());
        drawPanel(g, manualPanelBounds());

        // Thin dividers between the effect columns (accent only).
        const auto manual = manualPanelBounds();
        const int columnWidth = (manual.getWidth() - 40) / 7;
        for (int i = 1; i < 7; ++i)
        {
            const float x = static_cast<float>(manual.getX() + 20 + i * columnWidth);
            g.setColour(accent().withAlpha(i == 6 ? 0.45f : 0.18f));
            g.drawLine(x, static_cast<float>(manual.getY() + 52),
                       x, static_cast<float>(manual.getBottom() - 48), 1.0f);
        }
    }

    void resized() override
    {
        jzare::EditorBase::resized();

        const auto preset = presetPanelBounds();
        presetSectionLabel.setBounds(preset.getX() + 20, preset.getY() + 14, 240, 20);
        presetCombo.setBounds(preset.getX() + 20, preset.getY() + 44, 380, 38);
        presetHintLabel.setBounds(preset.getX() + 424, preset.getY() + 44,
                                  preset.getWidth() - 444, 38);

        const auto manual = manualPanelBounds();
        manualSectionLabel.setBounds(manual.getX() + 20, manual.getY() + 14, 240, 20);

        const int columnWidth = (manual.getWidth() - 40) / 7;
        for (size_t i = 0; i < toggles.size(); ++i)
        {
            const int columnX = manual.getX() + 20 + static_cast<int>(i) * columnWidth;
            toggles[i].setBounds({ columnX + 10, manual.getY() + 52,
                                   columnWidth - 20, 28 });
            knobs[i].setBounds({ columnX + 10, manual.getY() + 92,
                                 columnWidth - 20, 196 });
            captionLabels[i].setBounds(columnX + 6, manual.getY() + 296,
                                       columnWidth - 12, 18);
        }

        const int outputX = manual.getX() + 20 + 6 * columnWidth;
        outputKnob.setBounds({ outputX + 10, manual.getY() + 92,
                               columnWidth - 20, 196 });
        captionLabels[6].setBounds(outputX + 6, manual.getY() + 296,
                                   columnWidth - 12, 18);

        flowLabel.setBounds(manual.getX() + 20, manual.getBottom() - 38,
                            manual.getWidth() - 40, 20);
    }

private:
    juce::Rectangle<int> presetPanelBounds() const
    {
        return { 24, 94, getWidth() - 48, 108 };
    }

    juce::Rectangle<int> manualPanelBounds() const
    {
        return { 24, 216, getWidth() - 48, 358 };
    }

    void setParameterValue(const char* id, float value)
    {
        if (auto* param = proc.parameters.getParameter(id))
            param->setValueNotifyingHost(param->convertTo0to1(value));
    }

    void applyPreset(const FxPreset& preset)
    {
        setParameterValue("toneOn",   preset.toneOn   ? 1.0f : 0.0f);
        setParameterValue("tone",     preset.tone);
        setParameterValue("compOn",   preset.compOn   ? 1.0f : 0.0f);
        setParameterValue("compAmt",  preset.compAmt);
        setParameterValue("driveOn",  preset.driveOn  ? 1.0f : 0.0f);
        setParameterValue("driveAmt", preset.driveAmt);
        setParameterValue("chorusOn", preset.chorusOn ? 1.0f : 0.0f);
        setParameterValue("chorusAmt", preset.chorusAmt);
        setParameterValue("delayOn",  preset.delayOn  ? 1.0f : 0.0f);
        setParameterValue("delayAmt", preset.delayAmt);
        setParameterValue("reverbOn", preset.reverbOn ? 1.0f : 0.0f);
        setParameterValue("reverbAmt", preset.reverbAmt);
        setParameterValue("output",   preset.output);

        presetHintLabel.setText(
            juce::String(preset.name)
                + " loaded - the manual chain below stays fully editable.",
            juce::dontSendNotification);
    }

    juce::Label presetSectionLabel, manualSectionLabel;
    juce::ComboBox presetCombo;
    juce::Label presetHintLabel;
    std::array<jzare::Toggle, 6> toggles;
    std::array<jzare::Knob, 6> knobs;
    jzare::Knob outputKnob;
    std::array<juce::Label, 7> captionLabels;
    juce::Label flowLabel;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(FxEditor)
};

juce::AudioProcessorEditor* FxProcessor::createEditor()
{
    return new FxEditor(*this);
}

//==============================================================================
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new FxProcessor();
}
