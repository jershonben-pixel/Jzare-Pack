#include "Common.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <limits>
#include <string>
#include <utility>

// Jzare EQ: 8-band parametric equalizer with a draggable frequency
// response display. Original Jzare identity, white minimalist UI with
// one accent colour used for thin lines and outlines.

namespace
{
constexpr int numBands = 8;

// Parameter IDs as string literals with static storage duration. Passing
// a dynamically built ID through a temporary std::string's c_str() would
// hand the helpers in Common.h (which take const char*) a pointer into a
// temporary, and would also allocate inside processBlock()/paint().
constexpr std::array<const char*, numBands> bandFreqIds {
    "band0freq", "band1freq", "band2freq", "band3freq",
    "band4freq", "band5freq", "band6freq", "band7freq"
};
constexpr std::array<const char*, numBands> bandGainIds {
    "band0gain", "band1gain", "band2gain", "band3gain",
    "band4gain", "band5gain", "band6gain", "band7gain"
};
constexpr std::array<const char*, numBands> bandQIds {
    "band0q", "band1q", "band2q", "band3q",
    "band4q", "band5q", "band6q", "band7q"
};
constexpr std::array<const char*, numBands> bandTypeIds {
    "band0type", "band1type", "band2type", "band3type",
    "band4type", "band5type", "band6type", "band7type"
};
constexpr std::array<const char*, numBands> bandOnIds {
    "band0on", "band1on", "band2on", "band3on",
    "band4on", "band5on", "band6on", "band7on"
};

juce::StringArray bandTypeNames()
{
    return { "Bell", "Low Shelf", "High Shelf", "Low Cut", "High Cut", "Notch" };
}
} // namespace

class EqEditor;

class EqProcessor : public jzare::ProcessorBase
{
public:
    EqProcessor() : jzare::ProcessorBase(makeLayout()) {}

    const juce::String getName() const override { return "Jzare EQ"; }
    juce::AudioProcessorEditor* createEditor() override;

    void prepare(double, int) override
    {
        for (auto& band : biquads)
            for (auto& channel : band)
                channel.reset();
    }

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        if (!isPowered())
            return;

        juce::ScopedNoDenormals noDenormals;

        for (int ch = getTotalNumInputChannels(); ch < getTotalNumOutputChannels(); ++ch)
            buffer.clear(ch, 0, buffer.getNumSamples());

        const double sr = currentSampleRate > 0.0 ? currentSampleRate : 44100.0;

        // Recompute coefficients once per block from the parameters.
        std::array<bool, numBands> enabled {};
        for (int band = 0; band < numBands; ++band)
        {
            enabled[(size_t) band] = paramValue(bandOnIds[(size_t) band]) > 0.5f;
            if (!enabled[(size_t) band])
                continue;

            const int type = juce::jlimit(0, 5, static_cast<int>(
                paramValue(bandTypeIds[(size_t) band])));
            const double freq = paramValue(bandFreqIds[(size_t) band]);
            const double gain = paramValue(bandGainIds[(size_t) band]);
            const double q = paramValue(bandQIds[(size_t) band]);
            const auto coeffs = jzare::makeBiquad(type, freq, gain, q, sr);
            for (auto& channel : biquads[(size_t) band])
                channel.c = coeffs;
        }

        const float outputGain = juce::Decibels::decibelsToGain(paramValue("output"));
        const int numChannels = buffer.getNumChannels();
        const int numSamples = buffer.getNumSamples();

        for (int ch = 0; ch < numChannels; ++ch)
        {
            const int stateChannel = juce::jmin(ch, 1);
            auto* data = buffer.getWritePointer(ch);
            for (int i = 0; i < numSamples; ++i)
            {
                double sample = data[i];
                for (int band = 0; band < numBands; ++band)
                    if (enabled[(size_t) band])
                        sample = biquads[(size_t) band][(size_t) stateChannel].process(sample);
                data[i] = static_cast<float>(sample) * outputGain;
            }
        }
    }

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout makeLayout()
    {
        static constexpr float defaultFreqs[numBands] =
            { 60.0f, 150.0f, 400.0f, 1000.0f, 2500.0f, 6000.0f, 10000.0f, 16000.0f };

        juce::AudioProcessorValueTreeState::ParameterLayout layout;
        for (int band = 0; band < numBands; ++band)
        {
            const auto prefix = "Band " + juce::String(band + 1) + " ";
            const int defaultType = band == 0 ? 1 : (band == numBands - 1 ? 2 : 0);
            // Named locals (not temporaries) so the const char* name
            // arguments stay valid for the whole call.
            const std::string freqName = (prefix + "Freq").toStdString();
            const std::string gainName = (prefix + "Gain").toStdString();
            const std::string qName = (prefix + "Q").toStdString();
            const std::string typeName = (prefix + "Type").toStdString();
            const std::string onName = (prefix + "On").toStdString();
            const auto bandIndex = static_cast<size_t>(band);
            layout.add(jzare::floatParameter(bandFreqIds[bandIndex],
                                             freqName.c_str(),
                                             20.0f, 20000.0f, defaultFreqs[band], 1000.0f));
            layout.add(jzare::floatParameter(bandGainIds[bandIndex],
                                             gainName.c_str(),
                                             -24.0f, 24.0f, 0.0f));
            layout.add(jzare::floatParameter(bandQIds[bandIndex],
                                             qName.c_str(),
                                             0.1f, 18.0f, 1.0f, 1.0f));
            layout.add(jzare::choiceParameter(bandTypeIds[bandIndex],
                                               typeName.c_str(),
                                               bandTypeNames(), defaultType));
            layout.add(jzare::boolParameter(bandOnIds[bandIndex],
                                            onName.c_str(), true));
        }
        layout.add(jzare::floatParameter("output", "Output", -24.0f, 24.0f, 0.0f));
        layout.add(jzare::accentParameter());
        layout.add(jzare::powerParameter());
        layout.add(jzare::beginnerModeParameter());
        layout.add(jzare::uiStyleParameter());
        return layout;
    }

    std::array<std::array<jzare::Biquad, 2>, numBands> biquads;
};

//==============================================================================
// Frequency response display: grid, total response curve and draggable
// band points.
class EqDisplay : public juce::Component
{
public:
    explicit EqDisplay(EqProcessor& processor) : proc(processor) {}

    std::function<void(int)> onBandSelected;
    int selectedBand = 0;

    // Realista style: inset hardware screen look; Minimalista stays flat.
    void setRealisticStyle(bool realistic)
    {
        if (realisticStyle != realistic)
        {
            realisticStyle = realistic;
            repaint();
        }
    }

    void paint(juce::Graphics& g) override
    {
        const auto bounds = getLocalBounds().toFloat();
        if (realisticStyle)
        {
            // Slightly recessed hardware screen: soft vertical gradient,
            // dark inset shadow at the top/left, light bevel at the
            // bottom/right. Grid, curve and points are drawn on top.
            juce::ColourGradient screen(juce::Colour(0xfff1f2f3),
                                        bounds.getTopLeft(),
                                        juce::Colours::white,
                                        bounds.getBottomLeft(), false);
            g.setGradientFill(screen);
            g.fillRoundedRectangle(bounds, 16.0f);
            g.setColour(juce::Colour(0xffc9ccd0));
            g.drawRoundedRectangle(bounds.reduced(0.6f), 16.0f, 1.2f);
            g.setColour(juce::Colours::black.withAlpha(0.14f));
            g.drawRoundedRectangle(bounds.reduced(3.0f), 13.0f, 1.6f);
            g.setColour(juce::Colours::white.withAlpha(0.85f));
            g.drawLine(bounds.getX() + 14.0f, bounds.getBottom() - 3.5f,
                       bounds.getRight() - 14.0f, bounds.getBottom() - 3.5f,
                       1.4f);
            g.drawLine(bounds.getRight() - 3.5f, bounds.getY() + 14.0f,
                       bounds.getRight() - 3.5f, bounds.getBottom() - 14.0f,
                       1.4f);
        }
        else
        {
            g.setColour(juce::Colours::white);
            g.fillRoundedRectangle(bounds, 16.0f);
            g.setColour(proc.accentColour());
            g.drawRoundedRectangle(bounds.reduced(0.6f), 16.0f, 1.2f);
        }

        const auto plot = plotBounds();
        const auto gridColour = juce::Colour(0xffe4e4e4);
        const auto labelColour = juce::Colour(0xff999999);
        g.setFont(juce::Font(10.5f));

        // Gain grid lines and labels.
        for (float db : { -18.0f, -12.0f, -6.0f, 0.0f, 6.0f, 12.0f, 18.0f })
        {
            const float y = gainToY(db);
            g.setColour(db == 0.0f ? juce::Colour(0xffcccccc) : gridColour);
            g.drawHorizontalLine(static_cast<int>(y), plot.getX(), plot.getRight());
            g.setColour(labelColour);
            g.drawText((db > 0.0f ? "+" : "") + juce::String(static_cast<int>(db)),
                       juce::Rectangle<float>(4.0f, y - 7.0f, plot.getX() - 8.0f, 14.0f),
                       juce::Justification::centredRight);
        }

        // Frequency grid lines and labels.
        const std::pair<float, const char*> freqLines[] = {
            { 50.0f, "50" }, { 100.0f, "100" }, { 200.0f, "200" }, { 500.0f, "500" },
            { 1000.0f, "1k" }, { 2000.0f, "2k" }, { 5000.0f, "5k" }, { 10000.0f, "10k" }
        };
        for (const auto& [freq, text] : freqLines)
        {
            const float x = freqToX(freq);
            g.setColour(gridColour);
            g.drawVerticalLine(static_cast<int>(x), plot.getY(), plot.getBottom());
            g.setColour(labelColour);
            g.drawText(text,
                       juce::Rectangle<float>(x - 20.0f, plot.getBottom() + 3.0f, 40.0f, 14.0f),
                       juce::Justification::centred);
        }

        // Total response curve: sum of the enabled bands' magnitudes.
        const double sr = proc.currentSampleRate > 0.0 ? proc.currentSampleRate : 44100.0;
        std::array<jzare::BiquadCoeffs, numBands> coeffs;
        std::array<bool, numBands> enabled {};
        for (int band = 0; band < numBands; ++band)
        {
            enabled[(size_t) band] = proc.paramValue(bandOnIds[(size_t) band]) > 0.5f;
            if (!enabled[(size_t) band])
                continue;
            const int type = juce::jlimit(0, 5, static_cast<int>(
                proc.paramValue(bandTypeIds[(size_t) band])));
            coeffs[(size_t) band] = jzare::makeBiquad(
                type,
                proc.paramValue(bandFreqIds[(size_t) band]),
                proc.paramValue(bandGainIds[(size_t) band]),
                proc.paramValue(bandQIds[(size_t) band]),
                sr);
        }

        constexpr int numPoints = 160;
        juce::Path curve;
        for (int i = 0; i < numPoints; ++i)
        {
            const double t = static_cast<double>(i) / (numPoints - 1);
            const double freq = 20.0 * std::pow(1000.0, t); // 20 Hz .. 20 kHz, log spaced
            double totalDb = 0.0;
            for (int band = 0; band < numBands; ++band)
                if (enabled[(size_t) band])
                    totalDb += jzare::biquadMagnitudeDb(coeffs[(size_t) band], freq, sr);

            const float x = freqToX(static_cast<float>(freq));
            const float y = gainToY(static_cast<float>(juce::jlimit(-24.0, 24.0, totalDb)));
            if (i == 0)
                curve.startNewSubPath(x, y);
            else
                curve.lineTo(x, y);
        }
        g.setColour(proc.accentColour());
        g.strokePath(curve, juce::PathStrokeType(1.8f, juce::PathStrokeType::curved,
                                                 juce::PathStrokeType::rounded));

        // Band points.
        g.setFont(juce::Font(11.0f, juce::Font::bold));
        for (int band = 0; band < numBands; ++band)
        {
            const auto centre = bandPoint(band);
            const auto circle = juce::Rectangle<float>(centre.x - 11.0f, centre.y - 11.0f,
                                                       22.0f, 22.0f);
            const bool isSelected = band == selectedBand;
            const bool isEnabled = enabled[(size_t) band];
            const auto accent = proc.accentColour();

            g.setColour(isSelected ? accent : juce::Colours::white);
            g.fillEllipse(circle);
            g.setColour(isEnabled ? accent : juce::Colour(0xffcccccc));
            g.drawEllipse(circle, isSelected ? 1.6f : 1.3f);
            g.setColour(isSelected ? juce::Colours::white
                                   : (isEnabled ? juce::Colour(0xff2b2b2b)
                                                : juce::Colour(0xffaaaaaa)));
            g.drawText(juce::String(band + 1), circle, juce::Justification::centred);
        }
    }

    void mouseDown(const juce::MouseEvent& event) override
    {
        int nearest = 0;
        float nearestDistance = std::numeric_limits<float>::max();
        int nearestByX = 0;
        float nearestXDistance = std::numeric_limits<float>::max();

        for (int band = 0; band < numBands; ++band)
        {
            const auto centre = bandPoint(band);
            const float distance = centre.getDistanceFrom(event.position);
            if (distance < nearestDistance)
            {
                nearestDistance = distance;
                nearest = band;
            }
            const float xDistance = std::abs(centre.x - event.position.x);
            if (xDistance < nearestXDistance)
            {
                nearestXDistance = xDistance;
                nearestByX = band;
            }
        }

        draggingBand = nearestDistance <= 24.0f ? nearest : nearestByX;
        if (onBandSelected)
            onBandSelected(draggingBand);

        beginGesture(draggingBand);
    }

    void mouseDrag(const juce::MouseEvent& event) override
    {
        if (draggingBand >= 0)
            applyDrag(event.position);
    }

    void mouseUp(const juce::MouseEvent&) override
    {
        if (draggingBand >= 0)
            endGesture(draggingBand);
        draggingBand = -1;
    }

private:
    juce::Rectangle<float> plotBounds() const
    {
        return getLocalBounds().toFloat().reduced(14.0f, 12.0f)
            .withTrimmedLeft(26.0f).withTrimmedBottom(18.0f);
    }

    float freqToX(float freq) const
    {
        const auto plot = plotBounds();
        const float t = std::log(freq / 20.0f) / std::log(1000.0f);
        return plot.getX() + juce::jlimit(0.0f, 1.0f, t) * plot.getWidth();
    }

    float xToFreq(float x) const
    {
        const auto plot = plotBounds();
        const float t = juce::jlimit(0.0f, 1.0f, (x - plot.getX()) / plot.getWidth());
        return 20.0f * std::pow(1000.0f, t);
    }

    float gainToY(float gainDb) const
    {
        const auto plot = plotBounds();
        const float t = (juce::jlimit(-24.0f, 24.0f, gainDb) + 24.0f) / 48.0f;
        return plot.getBottom() - t * plot.getHeight();
    }

    float yToGain(float y) const
    {
        const auto plot = plotBounds();
        const float t = juce::jlimit(0.0f, 1.0f, (plot.getBottom() - y) / plot.getHeight());
        return t * 48.0f - 24.0f;
    }

    juce::Point<float> bandPoint(int band) const
    {
        return { freqToX(proc.paramValue(bandFreqIds[(size_t) band])),
                 gainToY(proc.paramValue(bandGainIds[(size_t) band])) };
    }

    void setParameterValue(const juce::String& id, float value)
    {
        if (auto* param = proc.parameters.getParameter(id))
            param->setValueNotifyingHost(param->convertTo0to1(value));
    }

    void beginGesture(int band)
    {
        for (const char* id : { bandFreqIds[(size_t) band],
                                bandGainIds[(size_t) band] })
            if (auto* param = proc.parameters.getParameter(id))
                param->beginChangeGesture();
    }

    void endGesture(int band)
    {
        for (const char* id : { bandFreqIds[(size_t) band],
                                bandGainIds[(size_t) band] })
            if (auto* param = proc.parameters.getParameter(id))
                param->endChangeGesture();
    }

    void applyDrag(juce::Point<float> position)
    {
        setParameterValue(bandFreqIds[(size_t) draggingBand], xToFreq(position.x));
        setParameterValue(bandGainIds[(size_t) draggingBand], yToGain(position.y));
        repaint();
    }

    EqProcessor& proc;
    int draggingBand = -1;
    bool realisticStyle = false;
};

//==============================================================================
class EqEditor : public jzare::EditorBase
{
public:
    explicit EqEditor(EqProcessor& processor)
        : jzare::EditorBase(processor, "JZARE EQ",
                            "Parametric equalizer  |  Jzare Pack 1.5.0"),
          eqProc(processor),
          display(processor)
    {
        display.onBandSelected = [this](int band) { selectBand(band); };
        addAndMakeVisible(display);

        jzare::styleSectionLabel(bandLabel, "BAND");
        addAndMakeVisible(bandLabel);

        for (int band = 0; band < numBands; ++band)
        {
            auto& button = bandButtons[(size_t) band];
            button.setButtonText(juce::String(band + 1));
            button.setClickingTogglesState(true);
            button.setRadioGroupId(1001);
            button.onClick = [this, band] { selectBand(band); };
            addAndMakeVisible(button);
        }

        auto& apvts = eqProc.parameters;
        freqKnob.init(*this, apvts, bandFreqIds[0], "Freq", 0);
        gainKnob.init(*this, apvts, bandGainIds[0], "Gain", 1);
        qKnob.init(*this, apvts, bandQIds[0], "Q", 2);
        typeCombo.init(*this, apvts, bandTypeIds[0], "Type", bandTypeNames());
        bandOnToggle.init(*this, apvts, bandOnIds[0], "Band On");
        outputKnob.init(*this, apvts, "output", "Output", 1);

        // Beginner mode: a few big plain-Spanish controls mapped to real
        // parameters (Graves = low shelf band 1 gain, Medios = 1 kHz band
        // gain, Agudos = high shelf band 8 gain, Volumen = output), plus
        // one-click presets. Switching modes never touches the settings.
        beginnerPanel.accent = accent();
        beginnerPanel.setTitle(
            juce::String::fromUTF8("Principiante: ecualiza f\xc3\xa1" "cil"));
        addAndMakeVisible(beginnerPanel);

        beginnerHintLabel.setText(
            juce::String::fromUTF8(
                "Mueve estos controles grandes. Todo se guarda igual que en Avanzado."),
            juce::dontSendNotification);
        beginnerHintLabel.setFont(juce::Font(14.0f));
        beginnerHintLabel.setColour(juce::Label::textColourId,
                                    juce::Colour(0xff777777));
        beginnerPanel.addAndMakeVisible(beginnerHintLabel);

        beginnerGravesKnob.init(beginnerPanel, apvts, "band0gain", "Graves", 1);
        beginnerMediosKnob.init(beginnerPanel, apvts, "band3gain", "Medios", 1);
        beginnerAgudosKnob.init(beginnerPanel, apvts, "band7gain", "Agudos", 1);
        beginnerVolumenKnob.init(beginnerPanel, apvts, "output", "Volumen", 1);
        for (auto* knob : { &beginnerGravesKnob, &beginnerMediosKnob,
                            &beginnerAgudosKnob, &beginnerVolumenKnob })
        {
            knob->label.setFont(juce::Font(18.0f, juce::Font::bold));
            knob->label.setColour(juce::Label::textColourId,
                                  juce::Colour(0xff2b2b2b));
            knob->slider.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 90, 24);
        }

        const juce::String knobHints[4] = {
            "El peso del bombo y el bajo",
            "La voz y los instrumentos",
            "El brillo y el detalle",
            juce::String::fromUTF8("Qu\xc3\xa9 tan fuerte suena todo")
        };
        for (int i = 0; i < 4; ++i)
        {
            auto& hint = beginnerKnobHints[(size_t) i];
            hint.setText(knobHints[i], juce::dontSendNotification);
            hint.setFont(juce::Font(13.0f));
            hint.setColour(juce::Label::textColourId, juce::Colour(0xff888888));
            hint.setJustificationType(juce::Justification::centredTop);
            beginnerPanel.addAndMakeVisible(hint);
        }

        beginnerPresetLabel.setText("Sonidos listos con un toque:",
                                    juce::dontSendNotification);
        beginnerPresetLabel.setFont(juce::Font(15.0f, juce::Font::bold));
        beginnerPresetLabel.setColour(juce::Label::textColourId,
                                      juce::Colour(0xff2b2b2b));
        beginnerPanel.addAndMakeVisible(beginnerPresetLabel);

        const char* presetNames[5] = { "Plano", "Brillo", "Calidez",
                                       "Voz clara", "Graves fuertes" };
        for (int i = 0; i < 5; ++i)
        {
            beginnerPresetButtons[(size_t) i].setButtonText(presetNames[i]);
            beginnerPanel.addAndMakeVisible(beginnerPresetButtons[(size_t) i]);
        }
        beginnerPresetButtons[0].onClick = [this]
        {
            applyBeginnerPreset({ 0.0f, 0.0f, 0.0f, 0.0f,
                                  0.0f, 0.0f, 0.0f, 0.0f }, 0.0f);
        };
        beginnerPresetButtons[1].onClick = [this]
        {
            applyBeginnerPreset({ -1.0f, 0.0f, 0.0f, -1.0f,
                                  1.0f, 3.0f, 4.0f, 5.0f }, -1.0f);
        };
        beginnerPresetButtons[2].onClick = [this]
        {
            applyBeginnerPreset({ 4.0f, 3.0f, 2.0f, 0.0f,
                                  -1.0f, -2.0f, -2.0f, -3.0f }, 0.0f);
        };
        beginnerPresetButtons[3].onClick = [this]
        {
            applyBeginnerPreset({ -3.0f, -2.0f, -1.0f, 2.0f,
                                  4.0f, 3.0f, 1.0f, 0.0f }, 0.0f);
        };
        beginnerPresetButtons[4].onClick = [this]
        {
            applyBeginnerPreset({ 7.0f, 6.0f, 2.0f, 0.0f,
                                  0.0f, 0.0f, 1.0f, 1.0f }, -2.0f);
        };

        selectBand(0);
        initSize(980, 640);
        applyUiMode();
        applyUiStyle();
    }

    void onUiModeChanged(bool beginner) override
    {
        beginnerPanel.setVisible(beginner);
        setAdvancedVisible(!beginner);
        repaint();
    }

    void onUiStyleChanged(bool realistic) override
    {
        display.setRealisticStyle(realistic);
        beginnerPanel.repaint();
        repaint();
    }

    void paintContent(juce::Graphics& g) override
    {
        if (!isBeginnerMode())
        {
            drawPanel(g, controlsPanel);
            if (isRealisticStyle() && !display.getBounds().isEmpty())
            {
                // Bevel ring just outside the display screen; the display
                // itself paints the inset shadow inside its own bounds.
                const auto frame = display.getBounds().toFloat().expanded(3.0f);
                g.setColour(juce::Colours::black.withAlpha(0.10f));
                g.drawRoundedRectangle(frame, 18.0f, 1.6f);
                g.setColour(juce::Colours::white.withAlpha(0.9f));
                g.drawLine(frame.getX() + 16.0f, frame.getBottom() - 0.8f,
                           frame.getRight() - 16.0f, frame.getBottom() - 0.8f,
                           1.2f);
            }
        }
    }

    void layoutContent(int width, int height) override
    {
        auto area = juce::Rectangle<int>(0, 0, width, height).reduced(24, 0);
        area = area.withTop(90).withBottom(height - 56);

        display.setBounds(area.removeFromTop(298));
        area.removeFromTop(12);

        controlsPanel = area;
        auto controls = area.reduced(20, 12);

        // Band selector row.
        auto selectorRow = controls.removeFromTop(32);
        bandLabel.setBounds(selectorRow.removeFromLeft(56));
        for (int band = 0; band < numBands; ++band)
        {
            bandButtons[(size_t) band].setBounds(selectorRow.removeFromLeft(46));
            selectorRow.removeFromLeft(6);
        }

        controls.removeFromTop(10);

        // Knobs / type / on / output row.
        freqKnob.setBounds(controls.removeFromLeft(130));
        controls.removeFromLeft(16);
        gainKnob.setBounds(controls.removeFromLeft(130));
        controls.removeFromLeft(16);
        qKnob.setBounds(controls.removeFromLeft(130));
        controls.removeFromLeft(24);

        auto typeArea = controls.removeFromLeft(190);
        typeCombo.setBounds(typeArea.removeFromTop(56));
        bandOnToggle.setBounds(typeArea.removeFromTop(32));
        controls.removeFromLeft(24);

        outputKnob.setBounds(controls.removeFromLeft(130));

        // Beginner panel covers the whole content area.
        beginnerPanel.setBounds(24, 86, width - 48, height - 52 - 86);
        auto beginnerArea = beginnerPanel.getLocalBounds().reduced(28, 0);
        beginnerArea.removeFromTop(48); // panel title
        beginnerHintLabel.setBounds(beginnerArea.removeFromTop(28));
        beginnerArea.removeFromTop(16);

        auto knobsRow = beginnerArea.removeFromTop(252);
        jzare::Knob* beginnerKnobs[4] = { &beginnerGravesKnob, &beginnerMediosKnob,
                                          &beginnerAgudosKnob, &beginnerVolumenKnob };
        const int columnWidth = knobsRow.getWidth() / 4;
        for (int i = 0; i < 4; ++i)
        {
            auto column = knobsRow.removeFromLeft(columnWidth).reduced(10, 0);
            beginnerKnobs[i]->setBounds(column.removeFromTop(212));
            // Bigger label than the helper's default 16px row.
            auto& knobLabel = beginnerKnobs[i]->label;
            knobLabel.setBounds(knobLabel.getBounds().withHeight(24));
            auto& knobSlider = beginnerKnobs[i]->slider;
            knobSlider.setBounds(knobSlider.getBounds()
                                     .withTrimmedTop(8));
            column.removeFromTop(6);
            beginnerKnobHints[(size_t) i].setBounds(column.removeFromTop(34));
        }

        beginnerArea.removeFromTop(18);
        beginnerPresetLabel.setBounds(beginnerArea.removeFromTop(26));
        beginnerArea.removeFromTop(8);
        auto presetsRow = beginnerArea.removeFromTop(56);
        const int presetWidth = (presetsRow.getWidth() - 4 * 12) / 5;
        for (int i = 0; i < 5; ++i)
        {
            beginnerPresetButtons[(size_t) i].setBounds(
                presetsRow.removeFromLeft(presetWidth));
            presetsRow.removeFromLeft(12);
        }
    }

    void onTimerTick() override
    {
        if (beginnerPanel.accent != accent())
        {
            beginnerPanel.accent = accent();
            beginnerPanel.repaint();
        }
        if (display.isVisible())
            display.repaint();
    }

private:
    // One-click beginner preset: sets every band gain plus output, and
    // puts freq/Q/type/on back to the plain defaults so the preset sounds
    // as intended even after Advanced tweaks. Raw parameter values.
    void applyBeginnerPreset(std::array<float, numBands> gains, float outputGain)
    {
        jzare::applyParameterValues(eqProc.parameters, {
            { "band0freq", 60.0f },    { "band1freq", 150.0f },
            { "band2freq", 400.0f },   { "band3freq", 1000.0f },
            { "band4freq", 2500.0f },  { "band5freq", 6000.0f },
            { "band6freq", 10000.0f }, { "band7freq", 16000.0f },
            { "band0gain", gains[0] }, { "band1gain", gains[1] },
            { "band2gain", gains[2] }, { "band3gain", gains[3] },
            { "band4gain", gains[4] }, { "band5gain", gains[5] },
            { "band6gain", gains[6] }, { "band7gain", gains[7] },
            { "band0q", 0.7f }, { "band1q", 1.0f },
            { "band2q", 1.0f }, { "band3q", 1.0f },
            { "band4q", 1.0f }, { "band5q", 1.0f },
            { "band6q", 1.0f }, { "band7q", 0.7f },
            { "band0type", 1.0f }, { "band1type", 0.0f },
            { "band2type", 0.0f }, { "band3type", 0.0f },
            { "band4type", 0.0f }, { "band5type", 0.0f },
            { "band6type", 0.0f }, { "band7type", 2.0f },
            { "band0on", 1.0f }, { "band1on", 1.0f },
            { "band2on", 1.0f }, { "band3on", 1.0f },
            { "band4on", 1.0f }, { "band5on", 1.0f },
            { "band6on", 1.0f }, { "band7on", 1.0f },
            { "output", outputGain }
        });
    }

    void setAdvancedVisible(bool visible)
    {
        display.setVisible(visible);
        bandLabel.setVisible(visible);
        for (auto& button : bandButtons)
            button.setVisible(visible);
        for (auto* knob : { &freqKnob, &gainKnob, &qKnob, &outputKnob })
        {
            knob->label.setVisible(visible);
            knob->slider.setVisible(visible);
        }
        typeCombo.label.setVisible(visible);
        typeCombo.box.setVisible(visible);
        bandOnToggle.button.setVisible(visible);
    }

    void selectBand(int band)
    {
        selectedBand = juce::jlimit(0, numBands - 1, band);
        display.selectedBand = selectedBand;

        for (int i = 0; i < numBands; ++i)
            bandButtons[(size_t) i].setToggleState(i == selectedBand,
                                                   juce::dontSendNotification);

        auto& apvts = eqProc.parameters;
        freqKnob.attach(apvts, bandFreqIds[(size_t) selectedBand]);
        gainKnob.attach(apvts, bandGainIds[(size_t) selectedBand]);
        qKnob.attach(apvts, bandQIds[(size_t) selectedBand]);
        typeCombo.attach(apvts, bandTypeIds[(size_t) selectedBand]);
        bandOnToggle.attach(apvts, bandOnIds[(size_t) selectedBand]);

        display.repaint();
    }

    EqProcessor& eqProc;
    EqDisplay display;
    juce::Label bandLabel;
    std::array<juce::TextButton, numBands> bandButtons;
    jzare::Knob freqKnob, gainKnob, qKnob, outputKnob;
    jzare::Combo typeCombo;
    jzare::Toggle bandOnToggle;
    juce::Rectangle<int> controlsPanel;
    int selectedBand = 0;

    // Beginner mode controls (children of beginnerPanel).
    jzare::BeginnerPanel beginnerPanel;
    juce::Label beginnerHintLabel, beginnerPresetLabel;
    jzare::Knob beginnerGravesKnob, beginnerMediosKnob,
                beginnerAgudosKnob, beginnerVolumenKnob;
    std::array<juce::Label, 4> beginnerKnobHints;
    std::array<juce::TextButton, 5> beginnerPresetButtons;
};

juce::AudioProcessorEditor* EqProcessor::createEditor()
{
    return new EqEditor(*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new EqProcessor();
}
