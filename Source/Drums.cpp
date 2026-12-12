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
    for (int i = 0; i < numDrums; ++i)
        if (drumInfos[(size_t) i].midiNote == note)
            return i;
    return -1;
}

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

        // Pad click queued from the UI.
        const int pending = pendingDrum.exchange(-1);
        if (pending >= 0)
            startVoice(pending, pendingVelocity.load());

        // Render in segments between MIDI events for sample-accurate hits.
        int renderedUpTo = 0;
        for (const auto metadata : midiMessages)
        {
            const auto message = metadata.getMessage();
            const int eventPos = juce::jlimit(0, numSamples, metadata.samplePosition);

            if (eventPos > renderedUpTo)
            {
                renderSegment(buffer, renderedUpTo, eventPos);
                renderedUpTo = eventPos;
            }

            if (message.isNoteOn())
            {
                const int index = drumIndexForNote(message.getNoteNumber());
                if (index >= 0)
                    startVoice(index, message.getFloatVelocity());
            }
            else if (message.isController()
                     && (message.getControllerNumber() == 120
                         || message.getControllerNumber() == 123))
            {
                for (auto& voice : voices)
                    voice.active = false;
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

        const float volume = paramValue(drumParamId(index, "vol").c_str()) / 100.0f;
        const float tuneSemitones = paramValue(drumParamId(index, "tune").c_str());
        const float pan = juce::jlimit(-1.0f, 1.0f,
                                       paramValue(drumParamId(index, "pan").c_str()) / 50.0f);

        auto& v = *chosen;
        v = Voice {};
        v.active = true;
        v.type = index;
        v.duration = durationFor(index);
        v.tuneFactor = std::pow(2.0f, tuneSemitones / 12.0f);
        // Velocity sensitive, with a gentle curve so soft hits stay audible.
        v.gain = volume * std::pow(juce::jlimit(0.0f, 1.0f, velocity), 0.7f);
        // Constant-power pan law.
        const float angle = (pan + 1.0f) * juce::MathConstants<float>::pi * 0.25f;
        v.panLeft = std::cos(angle);
        v.panRight = std::sin(angle);
        v.noiseState = 22222u + static_cast<juce::uint32>(++triggerCounter * 7919);

        const double hpFreq = juce::jlimit(20.0, sr * 0.45,
                                           highpassFreqFor(index, v.tuneFactor));
        v.hpAlpha = std::exp(-juce::MathConstants<double>::twoPi * hpFreq / sr);
        const double lpFreq = juce::jlimit(100.0, sr * 0.45,
                                           (index == 1 ? 8500.0 : 12000.0)
                                               * static_cast<double>(v.tuneFactor));
        v.lpCoeff = 1.0 - std::exp(-juce::MathConstants<double>::twoPi * lpFreq / sr);
    }

    float renderVoiceSample(Voice& v, double sr)
    {
        const double t = v.time;
        const double tune = static_cast<double>(v.tuneFactor);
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
                sample = sineAt(freq) * std::exp(-t / 0.115) * 0.95;
                sample += v.highpass(v.nextNoise()) * std::exp(-t * 220.0) * 0.25;
                break;
            }
            case 1: // Snare: noise burst + ~190 Hz body tone.
            {
                const double noise = v.lowpass(v.highpass(v.nextNoise()));
                sample = noise * std::exp(-t / 0.055) * 0.75;
                const double freq = (172.0 + 28.0 * std::exp(-t * 60.0)) * tune;
                sample += sineAt(freq) * std::exp(-t / 0.038) * 0.55;
                break;
            }
            case 2: // Closed hat: short highpassed noise, ~0.05 s.
            {
                sample = v.highpass(v.nextNoise()) * std::exp(-t / 0.016) * 0.55;
                break;
            }
            case 3: // Open hat: same family, ~0.4 s ring.
            {
                sample = v.highpass(v.nextNoise()) * std::exp(-t / 0.115) * 0.50;
                break;
            }
            case 4: case 5: case 6: // Toms: sine pitch drop.
            {
                const double base = (v.type == 4 ? 110.0 : v.type == 5 ? 140.0 : 180.0);
                const double freq = base * (1.0 + 0.55 * std::exp(-t * 26.0)) * tune;
                sample = sineAt(freq) * std::exp(-t / 0.19) * 0.85;
                sample += v.highpass(v.nextNoise()) * std::exp(-t * 180.0) * 0.10;
                break;
            }
            case 7: // Crash: bright highpassed noise, ~1.2 s wash.
            {
                const double noise = v.lowpass(v.highpass(v.nextNoise()));
                const double attack = juce::jmin(1.0, t / 0.003);
                sample = noise * attack * std::exp(-t / 0.36) * 0.70;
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
                    const double decay = std::exp(-t / (0.30 - 0.035 * static_cast<double>(i)));
                    tone += std::sin(v.partialPhases[i]) * levels[i] * decay;
                }
                sample = tone;
                sample += v.highpass(v.nextNoise()) * std::exp(-t / 0.09) * 0.16;
                break;
            }
            default:
                break;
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
    bool selected = false;
    std::function<juce::Colour()> accentProvider;
    std::function<void(int)> onClicked;

    void flash()
    {
        flashAmount = 1.0f;
        repaint();
    }

    // Returns true while the hit flash is still fading (needs repaints).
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

        g.setColour(juce::Colours::white);
        g.fillRoundedRectangle(bounds, 14.0f);
        if (selected)
        {
            g.setColour(accent.withAlpha(0.10f));
            g.fillRoundedRectangle(bounds, 14.0f);
        }
        if (flashAmount > 0.0f)
        {
            g.setColour(accent.withAlpha(0.28f * flashAmount));
            g.fillRoundedRectangle(bounds, 14.0f);
        }
        g.setColour(selected ? accent : accent.withAlpha(0.45f));
        g.drawRoundedRectangle(bounds, 14.0f, selected ? 2.4f : 1.1f);

        // Original thin-line artwork: concentric circles evoking a drum head
        // (two rings + centre dot) or a cymbal (three rings + bell).
        const float cx = bounds.getCentreX();
        const float cy = bounds.getY() + bounds.getHeight() * 0.40f;
        const float maxRadius = juce::jmin(bounds.getWidth(), bounds.getHeight()) * 0.30f
                                * (1.0f + 0.06f * flashAmount);
        const int rings = info.isCymbal ? 3 : 2;
        g.setColour(accent.withAlpha(selected ? 0.95f : 0.65f));
        for (int i = 0; i < rings; ++i)
        {
            const float radius = maxRadius * (1.0f - 0.30f * static_cast<float>(i));
            g.drawEllipse(cx - radius, cy - radius, radius * 2.0f, radius * 2.0f,
                          i == 0 ? 1.6f : 1.1f);
        }
        g.fillEllipse(cx - 2.5f, cy - 2.5f, 5.0f, 5.0f);

        g.setColour(juce::Colour(0xff2b2b2b));
        g.setFont(juce::Font(15.0f, juce::Font::bold));
        g.drawText(info.name,
                   bounds.withTrimmedTop(bounds.getHeight() * 0.72f)
                         .removeFromTop(20.0f),
                   juce::Justification::centred);
        g.setColour(juce::Colour(0xff999999));
        g.setFont(juce::Font(11.0f));
        g.drawText("MIDI " + juce::String(info.midiNote),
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
class DrumsEditor : public jzare::EditorBase
{
public:
    explicit DrumsEditor(DrumsProcessor& p)
        : jzare::EditorBase(p, "JZARE DRUMS",
                            "Synthesized drum kit  |  Jzare Pack 1.0.0"),
          drums(p)
    {
        jzare::styleSectionLabel(padsLabel, "KIT");
        addAndMakeVisible(padsLabel);
        jzare::styleSectionLabel(controlsLabel, "DRUM");
        addAndMakeVisible(controlsLabel);

        selectedLabel.setFont(juce::Font(17.0f, juce::Font::bold));
        selectedLabel.setColour(juce::Label::textColourId, juce::Colour(0xff2b2b2b));
        selectedLabel.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(selectedLabel);

        hintLabel.setText("Click a pad to hear it.\n"
                          "Play the kit from your MIDI keyboard or piano roll.",
                          juce::dontSendNotification);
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

        volumeKnob.init(*this, drums.parameters, "drum0vol", "Volume", 0);
        tuneKnob.init(*this, drums.parameters, "drum0tune", "Tune (st)", 1);
        panKnob.init(*this, drums.parameters, "drum0pan", "Pan", 0);
        masterKnob.init(*this, drums.parameters, "master", "Master", 0);

        selectDrum(0);
        initSize(980, 640);
    }

    void paint(juce::Graphics& g) override
    {
        jzare::EditorBase::paint(g);
        drawPanel(g, padsPanel);
        drawPanel(g, controlsPanel);
    }

    void resized() override
    {
        jzare::EditorBase::resized();

        // Content area: y = 86 .. height - 52.
        auto content = juce::Rectangle<int>(16, 86, getWidth() - 32,
                                            getHeight() - 86 - 52);
        controlsPanel = content.removeFromRight(322);
        content.removeFromRight(14);
        padsPanel = content;

        auto padsArea = padsPanel.reduced(16);
        padsLabel.setBounds(padsArea.removeFromTop(22));
        padsArea.removeFromTop(8);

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

        auto controls = controlsPanel.reduced(16);
        controlsLabel.setBounds(controls.removeFromTop(22));
        selectedLabel.setBounds(controls.removeFromTop(28));
        controls.removeFromTop(6);

        const int knobGap = 12;
        const int knobW = (controls.getWidth() - knobGap) / 2;
        const int knobH = 148;
        auto row1 = controls.removeFromTop(knobH);
        volumeKnob.setBounds(row1.removeFromLeft(knobW));
        row1.removeFromLeft(knobGap);
        tuneKnob.setBounds(row1);
        controls.removeFromTop(10);
        auto row2 = controls.removeFromTop(knobH);
        panKnob.setBounds(row2.removeFromLeft(knobW));
        row2.removeFromLeft(knobGap);
        masterKnob.setBounds(row2);

        controls.removeFromTop(14);
        hintLabel.setBounds(controls.removeFromTop(44));
    }

    void onTimerTick() override
    {
        for (auto& pad : pads)
            pad.tickFlash();
    }

private:
    void selectDrum(int index)
    {
        selected = juce::jlimit(0, numDrums - 1, index);
        for (int i = 0; i < numDrums; ++i)
            pads[(size_t) i].selected = (i == selected);

        volumeKnob.attach(drums.parameters, drumParamId(selected, "vol").c_str());
        tuneKnob.attach(drums.parameters, drumParamId(selected, "tune").c_str());
        panKnob.attach(drums.parameters, drumParamId(selected, "pan").c_str());

        const auto& info = drumInfos[(size_t) selected];
        selectedLabel.setText(juce::String(info.name) + "  -  MIDI "
                                  + juce::String(info.midiNote),
                              juce::dontSendNotification);
        repaint();
    }

    DrumsProcessor& drums;
    std::array<DrumPad, numDrums> pads;
    jzare::Knob volumeKnob, tuneKnob, panKnob, masterKnob;
    juce::Label padsLabel, controlsLabel, selectedLabel, hintLabel;
    juce::Rectangle<int> padsPanel, controlsPanel;
    int selected = 0;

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
