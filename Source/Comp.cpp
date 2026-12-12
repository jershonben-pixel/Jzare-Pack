// Jzare Comp - optical-style compressor (Jzare Pack).
// Stereo-linked detector, program-dependent two-stage release, soft-knee
// compression / limiting, makeup gain and a gain-reduction meter.

#include "Common.h"

#include <algorithm>
#include <atomic>
#include <cmath>

class CompEditor;

//==============================================================================
class CompProcessor : public jzare::ProcessorBase
{
public:
    CompProcessor()
        : jzare::ProcessorBase(createParameterLayout())
    {
    }

    const juce::String getName() const override { return "Jzare Comp"; }

    juce::AudioProcessorEditor* createEditor() override;

    void prepare(double sampleRate, int /*samplesPerBlock*/) override
    {
        const double sr = juce::jmax(1000.0, sampleRate);

        attackCoeff       = coeffForTime(0.010, sr);   // ~10 ms detector attack
        fastReleaseCoeff  = coeffForTime(0.060, sr);   // ~60 ms first release stage
        slowReleaseCoeff  = coeffForTime(0.600, sr);   // ~600 ms second release stage
        memoryBuildCoeff  = coeffForTime(0.250, sr);   // how fast sustained level
                                                        // pushes release to slow stage
        memoryDecayCoeff  = coeffForTime(1.500, sr);   // how slowly that memory fades
        grAttackCoeff     = coeffForTime(0.003, sr);   // extra GR smoothing (fast,
        grReleaseCoeff    = coeffForTime(0.010, sr);   // envelope dominates release)
        makeupCoeff       = coeffForTime(0.020, sr);

        envelopeLinear = 0.0f;
        releaseMemory = 0.0f;
        smoothedGainReductionDb = 0.0f;
        smoothedMakeupDb = paramValue("gain");
        gainReductionDb.store(0.0f);
        inputLevelDb.store(-60.0f);
    }

    void processBlock(juce::AudioBuffer<float>& buffer,
                      juce::MidiBuffer& /*midiMessages*/) override
    {
        juce::ScopedNoDenormals noDenormals;

        if (!isPowered())
        {
            gainReductionDb.store(0.0f);
            return; // bypassed: dry signal passes through
        }

        const int numChannels = buffer.getNumChannels();
        const int numSamples = buffer.getNumSamples();

        if (numChannels <= 0 || numSamples <= 0)
            return;

        // Clear any output channels that have no matching input.
        for (int ch = getTotalNumInputChannels(); ch < numChannels; ++ch)
            buffer.clear(ch, 0, numSamples);

        const float makeupTargetDb = juce::jlimit(0.0f, 40.0f, paramValue("gain"));
        const float peakReduction = juce::jlimit(0.0f, 100.0f, paramValue("peak"));
        const bool limitMode = static_cast<int>(std::round(paramValue("mode"))) >= 1;

        // Peak Reduction maps linearly onto threshold:
        // 0 -> +10 dB (effectively no compression), 100 -> -30 dB.
        const float thresholdDb = 10.0f - 0.4f * peakReduction;
        const float ratio = limitMode ? 20.0f : 3.0f;
        const float kneeDb = limitMode ? 4.0f : 12.0f;
        const float slope = 1.0f - 1.0f / ratio;

        float* left = buffer.getWritePointer(0);
        float* right = numChannels > 1 ? buffer.getWritePointer(1) : nullptr;

        float blockPeakLinear = 0.0f;
        float blockMinGainReductionDb = 0.0f;

        for (int i = 0; i < numSamples; ++i)
        {
            const float inL = left[i];
            const float inR = right != nullptr ? right[i] : inL;

            // Stereo-linked detector: one envelope drives both channels,
            // so the stereo image never shifts.
            const float detector = juce::jmax(std::abs(inL), std::abs(inR));
            blockPeakLinear = juce::jmax(blockPeakLinear, detector);

            const float detectorDb = linearToDb(detector);

            // Program-dependent memory: the longer the signal stays above
            // threshold, the more the release leans on the slow stage.
            // Brief peaks keep the fast release; sustained loud passages
            // release slowly, giving the classic optical character.
            if (detectorDb > thresholdDb)
                releaseMemory = memoryBuildCoeff * releaseMemory
                              + (1.0f - memoryBuildCoeff) * 1.0f;
            else
                releaseMemory = memoryDecayCoeff * releaseMemory;

            const float releaseCoeff = fastReleaseCoeff
                + releaseMemory * (slowReleaseCoeff - fastReleaseCoeff);

            const float envCoeff = detector > envelopeLinear ? attackCoeff
                                                              : releaseCoeff;
            envelopeLinear = envCoeff * envelopeLinear
                           + (1.0f - envCoeff) * detector;

            // Static curve with soft knee, in the dB domain.
            const float envelopeDb = linearToDb(envelopeLinear);
            const float overDb = envelopeDb - thresholdDb;
            float targetGainReductionDb = 0.0f;

            if (2.0f * overDb > kneeDb)
            {
                targetGainReductionDb = -slope * overDb;
            }
            else if (2.0f * std::abs(overDb) <= kneeDb)
            {
                const float kneeTerm = overDb + 0.5f * kneeDb;
                targetGainReductionDb = -slope * kneeTerm * kneeTerm
                                      / (2.0f * kneeDb);
            }

            // Smooth the gain reduction so gain changes never click.
            const float grCoeff = targetGainReductionDb < smoothedGainReductionDb
                                      ? grAttackCoeff
                                      : grReleaseCoeff;
            smoothedGainReductionDb = grCoeff * smoothedGainReductionDb
                                    + (1.0f - grCoeff) * targetGainReductionDb;

            smoothedMakeupDb = makeupCoeff * smoothedMakeupDb
                             + (1.0f - makeupCoeff) * makeupTargetDb;

            const float gainLinear = dbToLinear(smoothedGainReductionDb
                                                + smoothedMakeupDb);

            left[i] = inL * gainLinear;
            if (right != nullptr)
                right[i] = inR * gainLinear;

            blockMinGainReductionDb = juce::jmin(blockMinGainReductionDb,
                                                 smoothedGainReductionDb);
        }

        gainReductionDb.store(blockMinGainReductionDb);
        inputLevelDb.store(juce::jmax(-60.0f, linearToDb(blockPeakLinear)));
    }

    // Read by the editor meter (negative or zero).
    std::atomic<float> gainReductionDb { 0.0f };
    std::atomic<float> inputLevelDb { -60.0f };

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout()
    {
        juce::AudioProcessorValueTreeState::ParameterLayout layout;
        layout.add(jzare::floatParameter("gain", "Gain", 0.0f, 40.0f, 0.0f));
        layout.add(jzare::floatParameter("peak", "Peak Reduction",
                                         0.0f, 100.0f, 30.0f));
        layout.add(jzare::choiceParameter("mode", "Mode",
                                          { "Compress", "Limit" }, 0));
        layout.add(jzare::powerParameter());
        layout.add(jzare::accentParameter());
        return layout;
    }

    static float coeffForTime(double seconds, double sampleRate)
    {
        return static_cast<float>(
            std::exp(-1.0 / juce::jmax(1.0, seconds * sampleRate)));
    }

    static float linearToDb(float linear)
    {
        return 20.0f * std::log10(juce::jmax(1.0e-9f, linear));
    }

    static float dbToLinear(float db)
    {
        return std::pow(10.0f, db / 20.0f);
    }

    float attackCoeff = 0.0f;
    float fastReleaseCoeff = 0.0f;
    float slowReleaseCoeff = 0.0f;
    float memoryBuildCoeff = 0.0f;
    float memoryDecayCoeff = 0.0f;
    float grAttackCoeff = 0.0f;
    float grReleaseCoeff = 0.0f;
    float makeupCoeff = 0.0f;

    float envelopeLinear = 0.0f;
    float releaseMemory = 0.0f;
    float smoothedGainReductionDb = 0.0f;
    float smoothedMakeupDb = 0.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(CompProcessor)
};

//==============================================================================
// Horizontal gain-reduction meter: 0 dB at the left, -20 dB at the right.
// White panel, thin accent outline, low-alpha accent fill with an accent
// leading edge.
class GainReductionMeter : public juce::Component
{
public:
    GainReductionMeter() = default;
    void setState(float gainReductionDbValue, juce::Colour accentColour)
    {
        currentGainReductionDb = juce::jlimit(-20.0f, 0.0f,
                                              gainReductionDbValue);
        accent = accentColour;
        repaint();
    }

    void paint(juce::Graphics& g) override
    {
        const auto bounds = getLocalBounds().toFloat();

        g.setColour(juce::Colours::white);
        g.fillRoundedRectangle(bounds, 12.0f);
        g.setColour(accent);
        g.drawRoundedRectangle(bounds.reduced(0.6f), 12.0f, 1.2f);

        auto inner = getLocalBounds().reduced(18, 12);

        // Header row: title left, numeric readout right.
        auto header = inner.removeFromTop(20);
        g.setColour(juce::Colour(0xff2b2b2b));
        g.setFont(juce::Font(13.0f, juce::Font::bold));
        g.drawText("GAIN REDUCTION", header, juce::Justification::centredLeft);

        g.setColour(accent);
        g.setFont(juce::Font(14.0f, juce::Font::bold));
        g.drawText(juce::String(currentGainReductionDb, 1) + " dB",
                   header, juce::Justification::centredRight);

        inner.removeFromTop(8);

        // Tick labels along the bottom.
        auto tickArea = inner.removeFromBottom(18);
        auto barArea = inner.toFloat();

        g.setColour(juce::Colours::white);
        g.fillRoundedRectangle(barArea, 6.0f);
        g.setColour(juce::Colour(0xffd8d8d8));
        g.drawRoundedRectangle(barArea.reduced(0.6f), 6.0f, 1.0f);

        const auto xForDb = [&barArea](float db)
        {
            const float proportion = juce::jlimit(0.0f, 1.0f, -db / 20.0f);
            return barArea.getX() + proportion * barArea.getWidth();
        };

        // Fill grows rightwards from 0 dB as reduction increases.
        const float fillRight = xForDb(currentGainReductionDb);
        if (fillRight > barArea.getX() + 1.0f)
        {
            auto fill = barArea.withRight(fillRight);
            g.setColour(accent.withAlpha(0.16f));
            g.fillRoundedRectangle(fill, 6.0f);
            g.setColour(accent);
            g.drawLine(fillRight, barArea.getY() + 3.0f,
                       fillRight, barArea.getBottom() - 3.0f, 2.0f);
        }

        // Ticks and labels: 0, -3, -6, -10, -20.
        const float tickValues[] = { 0.0f, -3.0f, -6.0f, -10.0f, -20.0f };
        g.setFont(juce::Font(11.5f));

        for (float tickDb : tickValues)
        {
            const float x = xForDb(tickDb);

            g.setColour(accent.withAlpha(0.55f));
            g.drawLine(x, barArea.getBottom() - 7.0f,
                       x, barArea.getBottom() - 1.0f, 1.0f);

            const int labelWidth = 36;
            const int labelX = juce::jlimit(tickArea.getX(),
                                            tickArea.getRight() - labelWidth,
                                            static_cast<int>(x) - labelWidth / 2);
            g.setColour(juce::Colour(0xff777777));
            g.drawText(juce::String(static_cast<int>(tickDb)),
                       juce::Rectangle<int>(labelX, tickArea.getY(),
                                            labelWidth, tickArea.getHeight()),
                       juce::Justification::centred);
        }
    }

private:
    float currentGainReductionDb = 0.0f;
    juce::Colour accent { 0xff00a8b8 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(GainReductionMeter)
};

//==============================================================================
class CompEditor : public jzare::EditorBase
{
public:
    explicit CompEditor(CompProcessor& processor)
        : jzare::EditorBase(processor, "JZARE COMP",
                            "Optical compressor  |  Jzare Pack 1.2.0"),
          comp(processor)
    {
        addAndMakeVisible(meter);

        gainKnob.init(*this, comp.parameters, "gain", "Gain", 1);
        peakKnob.init(*this, comp.parameters, "peak", "Peak Reduction", 0);
        modeCombo.init(*this, comp.parameters, "mode", "Mode",
                       { "Compress", "Limit" });

        jzare::styleSectionLabel(modeTitle, "MODE");
        addAndMakeVisible(modeTitle);

        modeDescription.setText("Compress: gentle 3:1\n\nLimit: firm 20:1",
                                juce::dontSendNotification);
        modeDescription.setFont(juce::Font(12.5f));
        modeDescription.setColour(juce::Label::textColourId,
                                  juce::Colour(0xff777777));
        modeDescription.setJustificationType(juce::Justification::centredTop);
        addAndMakeVisible(modeDescription);

        meter.setState(comp.gainReductionDb.load(), accent());

        initSize(760, 560);
    }

    void paint(juce::Graphics& g) override
    {
        jzare::EditorBase::paint(g);

        drawPanel(g, meterPanel);
        drawPanel(g, controlsPanel);
        drawPanel(g, modePanel);
    }

    void resized() override
    {
        jzare::EditorBase::resized();

        // Content area: y = 86 .. height - 52.
        meterPanel = { 24, 98, getWidth() - 48, 118 };
        meter.setBounds(meterPanel.reduced(14));

        controlsPanel = { 24, 232, getWidth() - 48, 260 };

        gainKnob.setBounds({ 56, 258, 210, 210 });
        peakKnob.setBounds({ 286, 258, 210, 210 });

        modePanel = { 524, 258, 188, 210 };
        modeTitle.setBounds(544, 276, 148, 20);
        modeCombo.setBounds({ 544, 308, 148, 52 });
        modeDescription.setBounds(544, 380, 148, 64);
    }

    void onTimerTick() override
    {
        const float target = comp.gainReductionDb.load();

        // Fast needle attack, gentle fall-back so the meter stays readable.
        const float blend = target < displayedGainReductionDb ? 0.55f : 0.12f;
        displayedGainReductionDb += (target - displayedGainReductionDb) * blend;

        meter.setState(displayedGainReductionDb, accent());
    }

private:
    CompProcessor& comp;

    GainReductionMeter meter;
    jzare::Knob gainKnob;
    jzare::Knob peakKnob;
    jzare::Combo modeCombo;
    juce::Label modeTitle;
    juce::Label modeDescription;

    juce::Rectangle<int> meterPanel;
    juce::Rectangle<int> controlsPanel;
    juce::Rectangle<int> modePanel;

    float displayedGainReductionDb = 0.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(CompEditor)
};

juce::AudioProcessorEditor* CompProcessor::createEditor()
{
    return new CompEditor(*this);
}

//==============================================================================
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new CompProcessor();
}
