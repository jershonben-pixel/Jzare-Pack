#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_dsp/juce_dsp.h>

#include "JzarePackBinaryData.h"

#include <array>
#include <cmath>
#include <functional>
#include <memory>
#include <vector>

// Shared Jzare Pack code: white minimalist UI, one accent colour used only
// for thin lines/arcs/outlines (user-changeable, logo adapts), track pill,
// logo splash, and small DSP helpers. Original Jzare identity only.

namespace jzare
{

inline const std::array<juce::Colour, 8>& accentColours()
{
    static const std::array<juce::Colour, 8> colours {
        juce::Colour(0xff00a8b8), // turquoise (default)
        juce::Colour(0xff1e7fe0), // blue
        juce::Colour(0xff7b4fd0), // purple
        juce::Colour(0xffe04f9a), // pink
        juce::Colour(0xffd93a2b), // red
        juce::Colour(0xffe07b1e), // orange
        juce::Colour(0xff2e9e5b), // green
        juce::Colour(0xff222222)  // black
    };
    return colours;
}

inline juce::StringArray accentNames()
{
    return { "Turquoise", "Blue", "Purple", "Pink", "Red", "Orange", "Green", "Black" };
}

inline std::unique_ptr<juce::AudioParameterChoice> accentParameter()
{
    return std::make_unique<juce::AudioParameterChoice>(
        juce::ParameterID("accent", 1), "Accent Colour", accentNames(), 0);
}

inline std::unique_ptr<juce::AudioParameterFloat> floatParameter(
    const char* id, const char* name, float min, float max, float def,
    float centre = 0.0f)
{
    juce::NormalisableRange<float> range(min, max, 0.001f);
    if (centre > min && centre < max)
        range.setSkewForCentre(centre);
    return std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID(id, 1), name, range, def);
}

inline std::unique_ptr<juce::AudioParameterChoice> choiceParameter(
    const char* id, const char* name, juce::StringArray choices, int def = 0)
{
    return std::make_unique<juce::AudioParameterChoice>(
        juce::ParameterID(id, 1), name, std::move(choices), def);
}

inline std::unique_ptr<juce::AudioParameterBool> boolParameter(
    const char* id, const char* name, bool def = true)
{
    return std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID(id, 1), name, def);
}

// Global power/bypass for each plug-in: off = dry signal passes through
// (for the drum instrument, silence). Saved in state, automatable.
inline std::unique_ptr<juce::AudioParameterBool> powerParameter()
{
    return boolParameter("power", "Power", true);
}

// Beginner / Advanced interface mode, shared by every pack plug-in.
// Principiante shows a few big plain-language controls plus one-click
// presets; Avanzado shows the full interface. Saved in state; switching
// never changes the sound settings. Default Avanzado so existing
// projects open with the full interface they were saved with.
inline std::unique_ptr<juce::AudioParameterChoice> beginnerModeParameter()
{
    return choiceParameter("uiMode", "Modo",
                           { "Principiante", "Avanzado" }, 1);
}

// Apply a beginner preset: sets real parameters (raw values) through the
// host so every knob/toggle in Advanced mode updates too.
inline void applyParameterValues(
    juce::AudioProcessorValueTreeState& apvts,
    std::initializer_list<std::pair<const char*, float>> values)
{
    for (auto& [id, raw] : values)
        if (auto* param = dynamic_cast<juce::RangedAudioParameter*>(
                apvts.getParameter(id)))
            param->setValueNotifyingHost(param->convertTo0to1(raw));
}

//==============================================================================
// Biquad helpers (RBJ cookbook). Types: 0 Bell, 1 Low Shelf, 2 High Shelf,
// 3 Low Cut (high-pass), 4 High Cut (low-pass), 5 Notch.
struct BiquadCoeffs { double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0; };

inline BiquadCoeffs makeBiquad(int type, double freq, double gainDb, double q, double sr)
{
    freq = juce::jlimit(10.0, sr * 0.49, freq);
    q = juce::jlimit(0.1, 18.0, q);
    const double A = std::pow(10.0, gainDb / 40.0);
    const double w = juce::MathConstants<double>::twoPi * freq / sr;
    const double cw = std::cos(w), sw = std::sin(w);
    const double alpha = sw / (2.0 * q);
    double b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0;

    switch (type)
    {
        case 1: // low shelf
        {
            const double s = 2.0 * std::sqrt(A) * alpha;
            b0 = A * ((A + 1) - (A - 1) * cw + s);
            b1 = 2 * A * ((A - 1) - (A + 1) * cw);
            b2 = A * ((A + 1) - (A - 1) * cw - s);
            a0 = (A + 1) + (A - 1) * cw + s;
            a1 = -2 * ((A - 1) + (A + 1) * cw);
            a2 = (A + 1) + (A - 1) * cw - s;
            break;
        }
        case 2: // high shelf
        {
            const double s = 2.0 * std::sqrt(A) * alpha;
            b0 = A * ((A + 1) + (A - 1) * cw + s);
            b1 = -2 * A * ((A - 1) + (A + 1) * cw);
            b2 = A * ((A + 1) + (A - 1) * cw - s);
            a0 = (A + 1) - (A - 1) * cw + s;
            a1 = 2 * ((A - 1) - (A + 1) * cw);
            a2 = (A + 1) - (A - 1) * cw - s;
            break;
        }
        case 3: // low cut
            b0 = (1 + cw) / 2; b1 = -(1 + cw); b2 = (1 + cw) / 2;
            a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha;
            break;
        case 4: // high cut
            b0 = (1 - cw) / 2; b1 = 1 - cw; b2 = (1 - cw) / 2;
            a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha;
            break;
        case 5: // notch
            b0 = 1; b1 = -2 * cw; b2 = 1;
            a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha;
            break;
        default: // bell
            b0 = 1 + alpha * A; b1 = -2 * cw; b2 = 1 - alpha * A;
            a0 = 1 + alpha / A; a1 = -2 * cw; a2 = 1 - alpha / A;
            break;
    }
    return { b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0 };
}

inline double biquadMagnitudeDb(const BiquadCoeffs& c, double freq, double sr)
{
    const double w = juce::MathConstants<double>::twoPi * freq / sr;
    const double cw = std::cos(w), c2w = std::cos(2 * w);
    const double sw = std::sin(w), s2w = std::sin(2 * w);
    const double nr = c.b0 + c.b1 * cw + c.b2 * c2w;
    const double ni = -(c.b1 * sw + c.b2 * s2w);
    const double dr = 1 + c.a1 * cw + c.a2 * c2w;
    const double di = -(c.a1 * sw + c.a2 * s2w);
    const double mag = std::sqrt((nr * nr + ni * ni) / juce::jmax(1.0e-12, dr * dr + di * di));
    return 20.0 * std::log10(juce::jmax(1.0e-6, mag));
}

struct Biquad
{
    BiquadCoeffs c;
    double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    void reset() { x1 = x2 = y1 = y2 = 0; }
    double process(double x)
    {
        const double y = c.b0 * x + c.b1 * x1 + c.b2 * x2 - c.a1 * y1 - c.a2 * y2;
        x2 = x1; x1 = x; y2 = y1; y1 = y;
        return y;
    }
};

//==============================================================================
class ProcessorBase : public juce::AudioProcessor
{
public:
    explicit ProcessorBase(juce::AudioProcessorValueTreeState::ParameterLayout layout,
                           BusesProperties buses = BusesProperties()
                               .withInput("Input", juce::AudioChannelSet::stereo(), true)
                               .withOutput("Output", juce::AudioChannelSet::stereo(), true))
        : juce::AudioProcessor(buses),
          parameters(*this, nullptr, "PARAMETERS", std::move(layout))
    {
    }

    void prepareToPlay(double sampleRate, int samplesPerBlock) override
    {
        currentSampleRate = sampleRate;
        prepare(sampleRate, samplesPerBlock);
    }
    virtual void prepare(double, int) {}
    void releaseResources() override {}
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    bool hasEditor() const override { return true; }

    void getStateInformation(juce::MemoryBlock& dest) override
    {
        if (auto xml = parameters.copyState().createXml())
            copyXmlToBinary(*xml, dest);
    }
    void setStateInformation(const void* data, int size) override
    {
        if (auto xml = getXmlFromBinary(data, size))
            parameters.replaceState(juce::ValueTree::fromXml(*xml));
    }

    void updateTrackProperties(const TrackProperties& properties) override
    {
        const juce::ScopedLock lock(trackLock);
        trackName = properties.name.value_or(juce::String());
    }
    juce::String getTrackName()
    {
        const juce::ScopedLock lock(trackLock);
        return trackName;
    }

    float paramValue(const char* id) const
    {
        if (auto* v = parameters.getRawParameterValue(id))
            return v->load();
        return 0.0f;
    }
    int accentIndex() const
    {
        return juce::jlimit(0, 7, static_cast<int>(paramValue("accent")));
    }
    juce::Colour accentColour() const { return accentColours()[(size_t) accentIndex()]; }
    bool isPowered() const
    {
        if (parameters.getParameter("power") == nullptr)
            return true;
        return paramValue("power") > 0.5f;
    }

    juce::AudioProcessorValueTreeState parameters;
    double currentSampleRate = 44100.0;

private:
    juce::CriticalSection trackLock;
    juce::String trackName;
};

//==============================================================================
inline juce::Image loadTintedLogo(juce::Colour accent)
{
    static juce::Image source;
    if (!source.isValid())
    {
        int size = 0;
        const void* data = JzarePackBinaryData::getNamedResource("jzare-logo-turquoise.png", size);
        if (data == nullptr || size <= 0)
            return {};
        juce::Image full = juce::ImageFileFormat::loadFrom(data, static_cast<size_t>(size));
        if (!full.isValid())
            return {};
        source = full.rescaled(512, 512, juce::Graphics::highResamplingQuality);
    }
    juce::Image out(juce::Image::ARGB, source.getWidth(), source.getHeight(), true);
    for (int y = 0; y < source.getHeight(); ++y)
        for (int x = 0; x < source.getWidth(); ++x)
        {
            const auto p = source.getPixelAt(x, y);
            const int minChannel = juce::jmin(p.getRed(), p.getGreen(), p.getBlue());
            const int alpha = juce::jlimit(0, 255, (235 - minChannel) * 255 / 180);
            out.setPixelAt(x, y, accent.withAlpha(static_cast<juce::uint8>(alpha)));
        }
    return out;
}

class LookAndFeel : public juce::LookAndFeel_V4
{
public:
    LookAndFeel()
    {
        setColour(juce::Label::textColourId, juce::Colour(0xff2b2b2b));
        setColour(juce::ComboBox::backgroundColourId, juce::Colours::white);
        setColour(juce::ComboBox::textColourId, juce::Colour(0xff2b2b2b));
        setColour(juce::ComboBox::outlineColourId, juce::Colour(0xffd8d8d8));
        setColour(juce::ComboBox::arrowColourId, accent);
        setColour(juce::PopupMenu::backgroundColourId, juce::Colours::white);
        setColour(juce::PopupMenu::textColourId, juce::Colour(0xff2b2b2b));
        setColour(juce::PopupMenu::highlightedBackgroundColourId, accent.withAlpha(0.12f));
        setColour(juce::PopupMenu::highlightedTextColourId, juce::Colour(0xff2b2b2b));
        setColour(juce::TextButton::buttonColourId, juce::Colours::white);
        setColour(juce::TextButton::buttonOnColourId, accent.withAlpha(0.12f));
        setColour(juce::TextButton::textColourOffId, juce::Colour(0xff2b2b2b));
        setColour(juce::TextButton::textColourOnId, juce::Colour(0xff2b2b2b));
        setColour(juce::ToggleButton::textColourId, juce::Colour(0xff2b2b2b));
        setColour(juce::ToggleButton::tickColourId, accent);
        setColour(juce::ToggleButton::tickDisabledColourId, juce::Colour(0xffcccccc));
        setColour(juce::Slider::textBoxTextColourId, juce::Colour(0xff2b2b2b));
        setColour(juce::Slider::textBoxBackgroundColourId, juce::Colours::white);
        setColour(juce::Slider::textBoxOutlineColourId, juce::Colour(0xffd8d8d8));
        setColour(juce::Slider::textBoxHighlightColourId, accent.withAlpha(0.25f));
    }

    void setAccent(juce::Colour c)
    {
        accent = c;
        setColour(juce::ComboBox::arrowColourId, accent);
        setColour(juce::PopupMenu::highlightedBackgroundColourId, accent.withAlpha(0.12f));
        setColour(juce::TextButton::buttonOnColourId, accent.withAlpha(0.12f));
        setColour(juce::ToggleButton::tickColourId, accent);
        setColour(juce::Slider::textBoxHighlightColourId, accent.withAlpha(0.25f));
    }

    void drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height,
                          float sliderPos, float rotaryStartAngle, float rotaryEndAngle,
                          juce::Slider&) override
    {
        const float radius = juce::jmin(width, height) * 0.5f - 4.0f;
        const auto centre = juce::Point<float>(x + width * 0.5f, y + height * 0.5f);
        const auto bounds = juce::Rectangle<float>(centre.x - radius, centre.y - radius,
                                                   radius * 2, radius * 2);
        g.setColour(juce::Colours::white);
        g.fillEllipse(bounds);
        g.setColour(juce::Colour(0xffd8d8d8));
        g.drawEllipse(bounds, 1.2f);

        const float angle = rotaryStartAngle + sliderPos * (rotaryEndAngle - rotaryStartAngle);
        juce::Path arc;
        arc.addCentredArc(centre.x, centre.y, radius, radius, 0.0f,
                          rotaryStartAngle, angle, true);
        g.setColour(accent);
        g.strokePath(arc, juce::PathStrokeType(2.2f, juce::PathStrokeType::curved,
                                               juce::PathStrokeType::rounded));
        const auto pointer = centre.getPointOnCircumference(radius - 6.0f, angle);
        g.drawLine(centre.x, centre.y, pointer.x, pointer.y, 1.6f);
        g.fillEllipse(centre.x - 2.0f, centre.y - 2.0f, 4.0f, 4.0f);
    }

    void drawComboBox(juce::Graphics& g, int width, int height, bool,
                      int, int, int, int, juce::ComboBox& box) override
    {
        auto bounds = juce::Rectangle<float>(0.5f, 0.5f, width - 1.0f, height - 1.0f);
        g.setColour(juce::Colours::white);
        g.fillRoundedRectangle(bounds, 8.0f);
        g.setColour(box.hasKeyboardFocus(true) ? accent : juce::Colour(0xffd8d8d8));
        g.drawRoundedRectangle(bounds, 8.0f, 1.2f);
        const float cx = width - 16.0f, cy = height * 0.5f;
        juce::Path chevron;
        chevron.startNewSubPath(cx - 5.0f, cy - 2.5f);
        chevron.lineTo(cx, cy + 2.5f);
        chevron.lineTo(cx + 5.0f, cy - 2.5f);
        g.setColour(accent);
        g.strokePath(chevron, juce::PathStrokeType(1.6f, juce::PathStrokeType::curved,
                                                   juce::PathStrokeType::rounded));
    }

    void drawToggleButton(juce::Graphics& g, juce::ToggleButton& button,
                          bool highlighted, bool) override
    {
        auto box = juce::Rectangle<float>(1.0f, button.getHeight() * 0.5f - 8.0f, 16.0f, 16.0f);
        g.setColour(juce::Colours::white);
        g.fillRoundedRectangle(box, 4.0f);
        g.setColour(button.getToggleState() || highlighted ? accent
                                                             : juce::Colour(0xffd8d8d8));
        g.drawRoundedRectangle(box, 4.0f, 1.2f);
        if (button.getToggleState())
        {
            juce::Path tick;
            tick.startNewSubPath(box.getX() + 3.5f, box.getCentreY());
            tick.lineTo(box.getX() + 6.5f, box.getBottom() - 4.0f);
            tick.lineTo(box.getRight() - 3.5f, box.getY() + 4.0f);
            g.setColour(accent);
            g.strokePath(tick, juce::PathStrokeType(1.8f, juce::PathStrokeType::curved,
                                                    juce::PathStrokeType::rounded));
        }
        g.setColour(juce::Colour(0xff2b2b2b));
        g.setFont(juce::Font(13.0f));
        g.drawText(button.getButtonText(),
                   button.getLocalBounds().withTrimmedLeft(24),
                   juce::Justification::centredLeft);
    }

    juce::Colour accent { 0xff00a8b8 };
};

//==============================================================================
class LogoSplash : public juce::Component
{
public:
    LogoSplash() = default;
    void setLogoImage(juce::Image image) { logoImage = image; }
    void setSplashAlpha(float alpha) { splashAlpha = alpha; repaint(); }
    void paint(juce::Graphics& g) override
    {
        g.fillAll(juce::Colours::white.withAlpha(splashAlpha));
        if (logoImage.isValid())
        {
            const float size = static_cast<float>(juce::jmin(getWidth(), getHeight())) * 0.52f;
            const float x = (static_cast<float>(getWidth()) - size) * 0.5f;
            const float y = (static_cast<float>(getHeight()) - size) * 0.5f;
            g.setOpacity(splashAlpha);
            g.drawImage(logoImage, juce::Rectangle<float>(x, y, size, size),
                        juce::RectanglePlacement::centred, true);
        }
    }
private:
    juce::Image logoImage;
    float splashAlpha = 1.0f;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(LogoSplash)
};

class SwatchButton : public juce::Component
{
public:
    SwatchButton() = default;
    juce::Colour colour;
    bool selected = false;
    std::function<void()> onClick;
    void paint(juce::Graphics& g) override
    {
        auto b = getLocalBounds().toFloat().reduced(selected ? 1.0f : 3.0f);
        g.setColour(colour);
        g.fillEllipse(b);
        if (selected)
        {
            g.setColour(colour);
            g.drawEllipse(getLocalBounds().toFloat().reduced(0.8f), 1.6f);
        }
    }
    void mouseDown(const juce::MouseEvent&) override { if (onClick) onClick(); }
};

//==============================================================================
struct Knob
{
    juce::Slider slider;
    juce::Label label;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> attachment;

    void init(juce::Component& parent, juce::AudioProcessorValueTreeState& apvts,
              const char* id, const juce::String& text, int decimals = 1)
    {
        label.setText(text, juce::dontSendNotification);
        label.setFont(juce::Font(12.5f));
        label.setColour(juce::Label::textColourId, juce::Colour(0xff444444));
        label.setJustificationType(juce::Justification::centred);
        parent.addAndMakeVisible(label);
        slider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        slider.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 76, 18);
        slider.setNumDecimalPlacesToDisplay(decimals);
        parent.addAndMakeVisible(slider);
        attach(apvts, id);
    }
    void attach(juce::AudioProcessorValueTreeState& apvts, const char* id)
    {
        attachment.reset();
        attachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
            apvts, id, slider);
    }
    void setBounds(juce::Rectangle<int> area)
    {
        label.setBounds(area.removeFromTop(16));
        slider.setBounds(area);
    }
};

struct Combo
{
    juce::ComboBox box;
    juce::Label label;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> attachment;

    void init(juce::Component& parent, juce::AudioProcessorValueTreeState& apvts,
              const char* id, const juce::String& text, juce::StringArray items)
    {
        label.setText(text, juce::dontSendNotification);
        label.setFont(juce::Font(12.5f));
        label.setColour(juce::Label::textColourId, juce::Colour(0xff444444));
        parent.addAndMakeVisible(label);
        box.addItemList(items, 1);
        parent.addAndMakeVisible(box);
        attach(apvts, id);
    }
    void attach(juce::AudioProcessorValueTreeState& apvts, const char* id)
    {
        attachment.reset();
        attachment = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
            apvts, id, box);
    }
    void setBounds(juce::Rectangle<int> area)
    {
        label.setBounds(area.removeFromTop(16));
        box.setBounds(area.removeFromTop(28));
    }
};

struct Toggle
{
    juce::ToggleButton button;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> attachment;
    void init(juce::Component& parent, juce::AudioProcessorValueTreeState& apvts,
              const char* id, const juce::String& text)
    {
        button.setButtonText(text);
        parent.addAndMakeVisible(button);
        attach(apvts, id);
    }
    void attach(juce::AudioProcessorValueTreeState& apvts, const char* id)
    {
        attachment.reset();
        attachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
            apvts, id, button);
    }
    void setBounds(juce::Rectangle<int> area) { button.setBounds(area); }
};

inline void styleSectionLabel(juce::Label& label, const juce::String& text)
{
    label.setText(text, juce::dontSendNotification);
    label.setFont(juce::Font(14.0f, juce::Font::bold));
    label.setColour(juce::Label::textColourId, juce::Colour(0xff2b2b2b));
}

class PowerButton : public juce::Component
{
public:
    PowerButton() = default;
    bool on = true;
    juce::Colour accent { 0xff00a8b8 };
    std::function<void()> onClick;
    void paint(juce::Graphics& g) override
    {
        const auto colour = on ? accent : juce::Colour(0xffbbbbbb);
        auto b = getLocalBounds().toFloat().reduced(1.0f);
        g.setColour(juce::Colours::white);
        g.fillEllipse(b);
        g.setColour(colour);
        g.drawEllipse(b, 1.4f);
        // Power symbol: arc with a gap at the top plus a vertical line.
        const auto centre = b.getCentre();
        const float r = b.getWidth() * 0.28f;
        juce::Path arc;
        arc.addCentredArc(centre.x, centre.y + 1.0f, r, r, 0.0f,
                          juce::MathConstants<float>::pi * 0.35f,
                          juce::MathConstants<float>::pi * 1.65f, true);
        g.strokePath(arc, juce::PathStrokeType(1.8f, juce::PathStrokeType::curved,
                                               juce::PathStrokeType::rounded));
        g.drawLine(centre.x, centre.y - r - 2.0f, centre.x, centre.y + 1.0f, 1.8f);
    }
    void mouseDown(const juce::MouseEvent&) override { if (onClick) onClick(); }
};

//==============================================================================
// Beginner-mode panel: white rounded panel with accent outline covering the
// content area. Each editor fills it with a few big plain-language controls
// (mapped to real parameters) and one-click preset buttons, and shows it
// only in Principiante mode via EditorBase::onUiModeChanged.
class BeginnerPanel : public juce::Component
{
public:
    BeginnerPanel() = default;
    juce::Colour accent { 0xff00a8b8 };
    void setTitle(const juce::String& text) { title = text; repaint(); }
    void paint(juce::Graphics& g) override
    {
        auto b = getLocalBounds().toFloat().reduced(1.0f);
        g.setColour(juce::Colours::white);
        g.fillRoundedRectangle(b, 16.0f);
        g.setColour(accent);
        g.drawRoundedRectangle(b, 16.0f, 1.4f);
        if (title.isNotEmpty())
        {
            g.setColour(juce::Colour(0xff2b2b2b));
            g.setFont(juce::Font(17.0f, juce::Font::bold));
            g.drawText(title, getLocalBounds().removeFromTop(40).reduced(20, 0),
                       juce::Justification::centredLeft);
        }
    }
private:
    juce::String title;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(BeginnerPanel)
};

//==============================================================================
// Editor base: header (logo, title, power button, track pill), footer colour swatches,
// logo splash. Derived editors call EditorBase::paint/resized first and
// initSize() at the end of their constructor. Content area is between
// y=86 and height-52.
class EditorBase : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    EditorBase(ProcessorBase& p, const juce::String& title, const juce::String& subtitle)
        : juce::AudioProcessorEditor(&p), proc(p)
    {
        lookAndFeel.setAccent(proc.accentColour());
        setLookAndFeel(&lookAndFeel);
        lastAccentIndex = proc.accentIndex();
        logoImage = loadTintedLogo(proc.accentColour());

        titleLabel.setText(title, juce::dontSendNotification);
        titleLabel.setFont(juce::Font(34.0f, juce::Font::bold));
        titleLabel.setColour(juce::Label::textColourId, proc.accentColour());
        addAndMakeVisible(titleLabel);

        subtitleLabel.setText(subtitle, juce::dontSendNotification);
        subtitleLabel.setFont(juce::Font(13.5f));
        subtitleLabel.setColour(juce::Label::textColourId, juce::Colour(0xff777777));
        addAndMakeVisible(subtitleLabel);

        trackLabel.setFont(juce::Font(13.0f));
        trackLabel.setColour(juce::Label::textColourId, juce::Colour(0xff2b2b2b));
        trackLabel.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(trackLabel);
        updateTrackLabel();

        powerButton.accent = proc.accentColour();
        powerButton.on = proc.isPowered();
        powerButton.onClick = [this]
        {
            if (auto* param = proc.parameters.getParameter("power"))
                param->setValueNotifyingHost(proc.isPowered() ? 0.0f : 1.0f);
        };
        addAndMakeVisible(powerButton);

        // Principiante / Avanzado toggle, clearly visible in the header.
        modeButton.setButtonText(isBeginnerMode() ? "Modo: Principiante"
                                                  : "Modo: Avanzado");
        modeButton.onClick = [this]
        {
            if (auto* param = proc.parameters.getParameter("uiMode"))
                param->setValueNotifyingHost(isBeginnerMode() ? 1.0f : 0.0f);
        };
        addAndMakeVisible(modeButton);
        lastBeginnerMode = isBeginnerMode();

        colourLabel.setText("Colour", juce::dontSendNotification);
        colourLabel.setFont(juce::Font(12.5f));
        colourLabel.setColour(juce::Label::textColourId, juce::Colour(0xff777777));
        addAndMakeVisible(colourLabel);

        // Small footer credit at the bottom of every pack plug-in, next to
        // the Jzare name.
        footerLabel.setText("JZARE   usado para \"principito\" album de Jzare and Hennesey",
                            juce::dontSendNotification);
        footerLabel.setFont(juce::Font(11.0f));
        footerLabel.setColour(juce::Label::textColourId, juce::Colour(0xff999999));
        footerLabel.setJustificationType(juce::Justification::centredRight);
        addAndMakeVisible(footerLabel);

        for (int i = 0; i < 8; ++i)
        {
            swatches[(size_t) i].colour = accentColours()[(size_t) i];
            swatches[(size_t) i].selected = (i == lastAccentIndex);
            swatches[(size_t) i].onClick = [this, i]
            {
                if (auto* param = proc.parameters.getParameter("accent"))
                    param->setValueNotifyingHost(static_cast<float>(i) / 7.0f);
            };
            addAndMakeVisible(swatches[(size_t) i]);
        }

        splash.setLogoImage(logoImage);
        addAndMakeVisible(splash);
        splash.toFront(false);
        startTimerHz(30);
    }

    ~EditorBase() override { setLookAndFeel(nullptr); }

    void initSize(int w, int h) { setSize(w, h); }
    juce::Colour accent() const { return proc.accentColour(); }

    bool isBeginnerMode() const
    {
        return proc.parameters.getParameter("uiMode") != nullptr
            && proc.paramValue("uiMode") < 0.5f;
    }
    // Derived editors override this to show/hide their BeginnerPanel.
    virtual void onUiModeChanged(bool) {}
    // Call at the end of the derived constructor so the saved mode applies.
    void applyUiMode() { onUiModeChanged(isBeginnerMode()); }

    void drawPanel(juce::Graphics& g, juce::Rectangle<int> area) const
    {
        auto b = area.toFloat();
        g.setColour(juce::Colours::white);
        g.fillRoundedRectangle(b, 16.0f);
        g.setColour(accent());
        g.drawRoundedRectangle(b, 16.0f, 1.2f);
    }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(juce::Colour(0xfffdfefe));
        if (logoImage.isValid())
            g.drawImage(logoImage, 24.0f, 6.0f, 66.0f, 66.0f, 0, 0,
                        logoImage.getWidth(), logoImage.getHeight());
        g.setColour(accent().withAlpha(0.5f));
        g.drawLine(16.0f, 80.0f, static_cast<float>(getWidth() - 16), 80.0f, 1.0f);
        // Track pill
        auto pill = trackLabel.getBounds().expanded(14, 4).toFloat();
        g.setColour(juce::Colours::white);
        g.fillRoundedRectangle(pill, pill.getHeight() * 0.5f);
        g.setColour(accent());
        g.drawRoundedRectangle(pill, pill.getHeight() * 0.5f, 1.2f);
        g.fillEllipse(pill.getX() + 10.0f, pill.getCentreY() - 3.0f, 6.0f, 6.0f);
    }

    void resized() override
    {
        titleLabel.setBounds(104, 8, 340, 40);
        subtitleLabel.setBounds(106, 48, 340, 20);
        trackLabel.setBounds(getWidth() - 230, 24, 180, 24);
        powerButton.setBounds(getWidth() - 286, 19, 34, 34);
        modeButton.setBounds(getWidth() - 470, 22, 170, 30);
        colourLabel.setBounds(24, getHeight() - 40, 52, 24);
        for (int i = 0; i < 8; ++i)
            swatches[(size_t) i].setBounds(80 + i * 34, getHeight() - 42, 28, 28);
        // Right of the colour swatches, clear of them (they end at x=352).
        footerLabel.setBounds(364, getHeight() - 40,
                              juce::jmax(0, getWidth() - 388), 24);
        splash.setBounds(getLocalBounds());
    }

    virtual void onTimerTick() {}

protected:
    ProcessorBase& proc;

private:
    void timerCallback() override
    {
        if (splashAlpha > 0.0f)
        {
            ++splashTicks;
            splashAlpha = juce::jmax(0.0f, 1.0f - static_cast<float>(splashTicks) / 45.0f);
            splash.setSplashAlpha(splashAlpha);
            if (splashAlpha <= 0.0f)
                splash.setVisible(false);
        }
        updateTrackLabel();
        if (isBeginnerMode() != lastBeginnerMode)
        {
            lastBeginnerMode = isBeginnerMode();
            modeButton.setButtonText(lastBeginnerMode ? "Modo: Principiante"
                                                      : "Modo: Avanzado");
            onUiModeChanged(lastBeginnerMode);
            repaint();
        }
        if (powerButton.on != proc.isPowered() || powerButton.accent != accent())
        {
            powerButton.on = proc.isPowered();
            powerButton.accent = accent();
            powerButton.repaint();
        }
        if (proc.accentIndex() != lastAccentIndex)
        {
            lastAccentIndex = proc.accentIndex();
            lookAndFeel.setAccent(accent());
            logoImage = loadTintedLogo(accent());
            splash.setLogoImage(logoImage);
            titleLabel.setColour(juce::Label::textColourId, accent());
            for (int i = 0; i < 8; ++i)
                swatches[(size_t) i].selected = (i == lastAccentIndex);
            sendLookAndFeelChange();
            repaint();
        }
        onTimerTick();
    }

    void updateTrackLabel()
    {
        const auto name = proc.getTrackName();
        const auto text = "Track: " + (name.isEmpty() ? juce::String::fromUTF8("\xe2\x80\x94") : name);
        if (text != lastTrackText)
        {
            lastTrackText = text;
            trackLabel.setText(text, juce::dontSendNotification);
        }
    }

    LookAndFeel lookAndFeel;
    PowerButton powerButton;
    juce::TextButton modeButton;
    bool lastBeginnerMode = false;
    juce::Label titleLabel, subtitleLabel, trackLabel, colourLabel, footerLabel;
    std::array<SwatchButton, 8> swatches;
    juce::Image logoImage;
    LogoSplash splash;
    float splashAlpha = 1.0f;
    int splashTicks = 0;
    int lastAccentIndex = 0;
    juce::String lastTrackText;
};

} // namespace jzare
