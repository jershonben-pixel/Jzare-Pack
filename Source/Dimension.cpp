// Jzare Dimension - stereo width & depth imager (Jzare Pack).
// Mid/side width (0% mono .. 200% extra-wide), a depth control that adds
// decorrelated early reflections with allpass diffusion (mono-compatible,
// lowpassed, no harsh comb filtering), a Linkwitz-Riley bass-mono
// crossover, balance, mono check, right-channel phase invert, and
// correlation / width / level meters with a goniometer view.
// Original Jzare identity only.

#include "Common.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

class DimensionEditor;

namespace
{
// Early-reflection tap times (ms) and gains. Prime-ish, different per ear
// and with alternating signs, so the reflections decorrelate the two
// channels, largely cancel in mono (the dry signal stays intact) and do
// not produce a single strong comb-filter notch.
constexpr std::array<float, 5> tapMsL  { 7.3f, 13.7f, 23.9f, 37.1f, 53.3f };
constexpr std::array<float, 5> tapMsR  { 9.1f, 17.3f, 29.7f, 43.9f, 61.7f };
constexpr std::array<float, 5> tapGainL { 0.55f, -0.42f, 0.32f, -0.24f, 0.17f };
constexpr std::array<float, 5> tapGainR { -0.52f, 0.44f, -0.30f, 0.22f, -0.16f };

float coeffForTime(double seconds, double sampleRate)
{
    return static_cast<float>(
        std::exp(-1.0 / juce::jmax(1.0, seconds * sampleRate)));
}

// Schroeder allpass diffuser section (preallocated circular buffer).
struct Allpass
{
    Allpass() = default;

    void prepare(double sampleRate, double delayMs, float coefficient)
    {
        const int size = juce::jmax(1, static_cast<int>(
            std::round(sampleRate * delayMs * 0.001)));
        buffer.assign(static_cast<size_t>(size), 0.0f);
        position = 0;
        g = coefficient;
    }

    void reset()
    {
        std::fill(buffer.begin(), buffer.end(), 0.0f);
        position = 0;
    }

    float process(float x)
    {
        if (buffer.empty())
            return x;
        const float delayed = buffer[static_cast<size_t>(position)];
        const float y = delayed - g * x;
        buffer[static_cast<size_t>(position)] = x + g * y;
        if (++position >= static_cast<int>(buffer.size()))
            position = 0;
        return y;
    }

    std::vector<float> buffer;
    int position = 0;
    float g = 0.4f;
};
} // namespace

//==============================================================================
class DimensionProcessor : public jzare::ProcessorBase
{
public:
    DimensionProcessor()
        : jzare::ProcessorBase(createParameterLayout())
    {
        for (auto& value : gonioRing)
            value.store(0.0f);
    }

    const juce::String getName() const override { return "Jzare Dimension"; }

    juce::AudioProcessorEditor* createEditor() override;

    void prepare(double sampleRate, int /*samplesPerBlock*/) override
    {
        const double sr = juce::jmax(1000.0, sampleRate);

        // Smoothing: ~25 ms for continuous controls, ~15 ms for toggles so
        // switching never clicks.
        smoothCoeff = coeffForTime(0.025, sr);
        toggleCoeff = coeffForTime(0.015, sr);
        meterDecay  = std::exp(-1.0 / juce::jmax(1.0, 0.35 * sr));

        // Depth delay lines: 120 ms covers the longest tap plus diffusion.
        delaySize = juce::jmax(64, static_cast<int>(std::ceil(sr * 0.12)));
        delayL.assign(static_cast<size_t>(delaySize), 0.0f);
        delayR.assign(static_cast<size_t>(delaySize), 0.0f);
        delayPosition = 0;
        for (size_t i = 0; i < tapMsL.size(); ++i)
        {
            tapOffsetL[i] = juce::jlimit(1, delaySize - 1, static_cast<int>(
                std::round(sr * tapMsL[i] * 0.001)));
            tapOffsetR[i] = juce::jlimit(1, delaySize - 1, static_cast<int>(
                std::round(sr * tapMsR[i] * 0.001)));
        }

        // Allpass diffusion, different lengths per ear.
        allpassL[0].prepare(sr, 3.7, 0.45f);
        allpassL[1].prepare(sr, 5.3, 0.35f);
        allpassR[0].prepare(sr, 4.3, 0.45f);
        allpassR[1].prepare(sr, 6.1, 0.35f);

        // Ambience source shaping: no bass mud, no harsh top.
        srcMidHp.c  = jzare::makeBiquad(3, 160.0,  0.0, 0.7071, sr);
        srcMidLp.c  = jzare::makeBiquad(4, 7000.0, 0.0, 0.7071, sr);
        srcSideHp.c = jzare::makeBiquad(3, 160.0,  0.0, 0.7071, sr);
        srcSideLp.c = jzare::makeBiquad(4, 7000.0, 0.0, 0.7071, sr);
        srcMidHp.reset(); srcMidLp.reset();
        srcSideHp.reset(); srcSideLp.reset();

        // Wet low-pass (one-pole, ~5.5 kHz) keeps reflections behind the dry.
        wetLpCoeff = static_cast<float>(1.0 - std::exp(
            -juce::MathConstants<double>::twoPi * 5500.0 / sr));
        wetLpStateL = 0.0f;
        wetLpStateR = 0.0f;
        feedbackL = 0.0f;
        feedbackR = 0.0f;

        // Bass-mono crossover state.
        bassFreqSmoothed = paramValue("bassFreq");
        setCrossover(bassFreqSmoothed, sr);
        for (auto& f : lpL) f.reset();
        for (auto& f : lpR) f.reset();
        for (auto& f : hpL) f.reset();
        for (auto& f : hpR) f.reset();

        // Snap smoothed values to the current settings (no ramp on load).
        widthSmoothed   = paramValue("width") * 0.01f;
        depthSmoothed   = paramValue("depth") * 0.01f;
        bassAmtSmoothed = paramValue("bassMono") > 0.5f ? 1.0f : 0.0f;
        monoAmtSmoothed = paramValue("monoCheck") > 0.5f ? 1.0f : 0.0f;
        invertGainSmoothed = paramValue("invertR") > 0.5f ? -1.0f : 1.0f;
        balanceGainL = balanceGainFor(paramValue("balance") * 0.01f, true);
        balanceGainR = balanceGainFor(paramValue("balance") * 0.01f, false);

        sumLR = sumLL = sumRR = sumMid = sumSide = 0.0;
        gonioPosition = 0;
        gonioCounter = 0;
        correlation.store(0.0f);
        widthRatio.store(0.0f);
        peakL.store(0.0f);
        peakR.store(0.0f);
    }

    void processBlock(juce::AudioBuffer<float>& buffer,
                      juce::MidiBuffer& /*midiMessages*/) override
    {
        juce::ScopedNoDenormals noDenormals;

        const int numChannels = buffer.getNumChannels();
        const int numSamples = buffer.getNumSamples();
        if (numChannels <= 0 || numSamples <= 0)
            return;

        for (int ch = getTotalNumInputChannels(); ch < numChannels; ++ch)
            buffer.clear(ch, 0, numSamples);

        float* left = buffer.getWritePointer(0);
        float* right = numChannels > 1 ? buffer.getWritePointer(1) : nullptr;

        blockPeakL = 0.0f;
        blockPeakR = 0.0f;

        if (!isPowered())
        {
            // Bypass: dry signal passes through untouched, meters still
            // show what is coming in.
            for (int i = 0; i < numSamples; ++i)
                accumulateMeters(left[i], right != nullptr ? right[i] : left[i]);
            publishMeters();
            return;
        }

        const double sr = juce::jmax(1000.0, currentSampleRate);
        const float widthTarget   = juce::jlimit(0.0f, 2.0f, paramValue("width") * 0.01f);
        const float depthTarget   = juce::jlimit(0.0f, 1.0f, paramValue("depth") * 0.01f);
        const float bassAmtTarget = paramValue("bassMono") > 0.5f ? 1.0f : 0.0f;
        const float monoAmtTarget = paramValue("monoCheck") > 0.5f ? 1.0f : 0.0f;
        const float invertTarget  = paramValue("invertR") > 0.5f ? -1.0f : 1.0f;

        // Bass crossover frequency: smoothed per block, coefficients only
        // recomputed when it actually moved.
        const float bassFreqTarget = juce::jlimit(20.0f, 400.0f, paramValue("bassFreq"));
        const float freqBlend = 1.0f - coeffForTime(0.05,
            sr / juce::jmax(1, numSamples));
        bassFreqSmoothed += (bassFreqTarget - bassFreqSmoothed) * freqBlend;
        if (std::abs(bassFreqSmoothed - crossoverFreq) > 0.05f)
            setCrossover(bassFreqSmoothed, sr);

        // Balance gains ramped linearly across the block.
        const float balance = juce::jlimit(-1.0f, 1.0f, paramValue("balance") * 0.01f);
        const float balanceTargetL = balanceGainFor(balance, true);
        const float balanceTargetR = balanceGainFor(balance, false);
        const float balanceStepL = (balanceTargetL - balanceGainL)
                                 / static_cast<float>(numSamples);
        const float balanceStepR = (balanceTargetR - balanceGainR)
                                 / static_cast<float>(numSamples);

        for (int i = 0; i < numSamples; ++i)
        {
            const float inL = left[i];
            const float inRraw = right != nullptr ? right[i] : inL;

            // Smooth every continuous control (no zipper noise, no clicks).
            widthSmoothed   = smoothCoeff * widthSmoothed
                            + (1.0f - smoothCoeff) * widthTarget;
            depthSmoothed   = smoothCoeff * depthSmoothed
                            + (1.0f - smoothCoeff) * depthTarget;
            bassAmtSmoothed = toggleCoeff * bassAmtSmoothed
                            + (1.0f - toggleCoeff) * bassAmtTarget;
            monoAmtSmoothed = toggleCoeff * monoAmtSmoothed
                            + (1.0f - toggleCoeff) * monoAmtTarget;
            invertGainSmoothed = toggleCoeff * invertGainSmoothed
                               + (1.0f - toggleCoeff) * invertTarget;
            balanceGainL += balanceStepL;
            balanceGainR += balanceStepR;

            // Phase invert (right) passes smoothly through zero.
            const float inR = inRraw * invertGainSmoothed;

            const float mid  = 0.5f * (inL + inR);
            const float side = 0.5f * (inL - inR);

            //--- Depth: decorrelated early reflections -------------------
            // Source is mostly mid (so the ambience survives width = 0 and
            // cancels gracefully in mono) plus a little side for air.
            const float midShaped = static_cast<float>(
                srcMidLp.process(srcMidHp.process(mid)));
            const float sideShaped = static_cast<float>(
                srcSideLp.process(srcSideHp.process(side)));
            const float srcL = 0.85f * midShaped + 0.40f * sideShaped;
            const float srcR = 0.85f * midShaped - 0.40f * sideShaped;

            // Cross-coupled, depth-scaled feedback gives a short, diffuse
            // tail; loop gain stays far below unity, so it is always stable.
            const float feedbackGain = 0.30f * depthSmoothed;
            delayL[static_cast<size_t>(delayPosition)] = srcL + feedbackGain * feedbackR;
            delayR[static_cast<size_t>(delayPosition)] = srcR + feedbackGain * feedbackL;

            float wetL = 0.0f;
            float wetR = 0.0f;
            for (size_t t = 0; t < tapMsL.size(); ++t)
            {
                int idxL = delayPosition - tapOffsetL[t];
                if (idxL < 0) idxL += delaySize;
                int idxR = delayPosition - tapOffsetR[t];
                if (idxR < 0) idxR += delaySize;
                wetL += tapGainL[t] * delayL[static_cast<size_t>(idxL)];
                wetR += tapGainR[t] * delayR[static_cast<size_t>(idxR)];
            }
            if (++delayPosition >= delaySize)
                delayPosition = 0;

            // Diffusion, then a gentle low-pass so reflections sit behind.
            wetL = allpassL[1].process(allpassL[0].process(wetL * 0.45f));
            wetR = allpassR[1].process(allpassR[0].process(wetR * 0.45f));
            wetLpStateL += wetLpCoeff * (wetL - wetLpStateL);
            wetLpStateR += wetLpCoeff * (wetR - wetLpStateR);
            feedbackL = wetLpStateL;
            feedbackR = wetLpStateR;

            // Depth amount: smoothstep wet mix, dry eases back very slightly
            // at high settings so the source feels further away, not louder.
            const float d = depthSmoothed;
            const float wetGain = 0.45f * d * d * (3.0f - 2.0f * d);
            const float dryGain = 1.0f - 0.08f * d * d;

            // The wet follows the width control up to 100%, so width = 0
            // really is mono even with depth up.
            const float wetMid  = 0.5f * (wetLpStateL + wetLpStateR);
            const float wetSide = 0.5f * (wetLpStateL - wetLpStateR)
                                * juce::jmin(1.0f, widthSmoothed);
            const float wetOutL = (wetMid + wetSide) * wetGain;
            const float wetOutR = (wetMid - wetSide) * wetGain;

            //--- Width: mid/side, 100% = original ------------------------
            float outL = (mid + widthSmoothed * side) * dryGain + wetOutL;
            float outR = (mid - widthSmoothed * side) * dryGain + wetOutR;

            //--- Bass mono: Linkwitz-Riley 4th-order crossover -----------
            // Two cascaded Butterworth sections per path; low + high sum
            // flat and in phase. The low band is summed to mono, the high
            // band keeps the full stereo image. Crossfaded by bass amount
            // so toggling never clicks (filters always run).
            const float lowL = static_cast<float>(lpL[1].process(lpL[0].process(outL)));
            const float lowR = static_cast<float>(lpR[1].process(lpR[0].process(outR)));
            const float highL = static_cast<float>(hpL[1].process(hpL[0].process(outL)));
            const float highR = static_cast<float>(hpR[1].process(hpR[0].process(outR)));
            const float lowMono = 0.5f * (lowL + lowR);
            const float crossedL = highL + lowMono;
            const float crossedR = highR + lowMono;
            outL += bassAmtSmoothed * (crossedL - outL);
            outR += bassAmtSmoothed * (crossedR - outR);

            //--- Balance, then mono check --------------------------------
            outL *= balanceGainL;
            outR *= balanceGainR;

            const float mono = 0.5f * (outL + outR);
            outL += monoAmtSmoothed * (mono - outL);
            outR += monoAmtSmoothed * (mono - outR);

            left[i] = outL;
            if (right != nullptr)
                right[i] = outR;

            accumulateMeters(outL, outR);
        }

        publishMeters();
    }

    // Read by the editor meters.
    std::atomic<float> correlation { 0.0f }; // -1 .. +1
    std::atomic<float> widthRatio  { 0.0f }; // side RMS / mid RMS
    std::atomic<float> peakL       { 0.0f }; // linear, per block
    std::atomic<float> peakR       { 0.0f };

    // Copy the most recent goniometer points (oldest first, decimated).
    int copyGonioPoints(std::array<juce::Point<float>, 512>& points) const
    {
        const int writePos = gonioWritePos.load();
        int count = 0;
        for (int k = 0; k < 512; ++k)
        {
            // 1024 stored pairs, take every second one.
            int index = writePos - 1024 + k * 2;
            index = ((index % 1024) + 1024) % 1024;
            points[static_cast<size_t>(count++)] = {
                gonioRing[static_cast<size_t>(index * 2)].load(),
                gonioRing[static_cast<size_t>(index * 2 + 1)].load() };
        }
        return count;
    }

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout()
    {
        juce::AudioProcessorValueTreeState::ParameterLayout layout;
        layout.add(jzare::floatParameter("width", "Width", 0.0f, 200.0f, 100.0f));
        layout.add(jzare::floatParameter("depth", "Depth", 0.0f, 100.0f, 0.0f));
        layout.add(jzare::boolParameter("bassMono", "Bass Mono", true));
        layout.add(jzare::floatParameter("bassFreq", "Bass Mono Frequency",
                                         20.0f, 400.0f, 120.0f, 120.0f));
        layout.add(jzare::floatParameter("balance", "Balance",
                                         -100.0f, 100.0f, 0.0f));
        layout.add(jzare::boolParameter("monoCheck", "Mono Check", false));
        layout.add(jzare::boolParameter("invertR", "Invert R Phase", false));
        layout.add(jzare::powerParameter());
        layout.add(jzare::accentParameter());
        layout.add(jzare::beginnerModeParameter());
        layout.add(jzare::uiStyleParameter());
        return layout;
    }

    // Balance law: centre is unity on both sides, the opposite side fades
    // out with a cosine as the knob moves to either extreme.
    static float balanceGainFor(float balance, bool isLeft)
    {
        const float amount = isLeft ? juce::jmax(0.0f, balance)
                                    : juce::jmax(0.0f, -balance);
        return std::cos(amount * juce::MathConstants<float>::halfPi);
    }

    void setCrossover(float freq, double sampleRate)
    {
        crossoverFreq = freq;
        const auto lp = jzare::makeBiquad(4, freq, 0.0, 0.7071, sampleRate);
        const auto hp = jzare::makeBiquad(3, freq, 0.0, 0.7071, sampleRate);
        for (auto& f : lpL) f.c = lp;
        for (auto& f : lpR) f.c = lp;
        for (auto& f : hpL) f.c = hp;
        for (auto& f : hpR) f.c = hp;
    }

    void accumulateMeters(float l, float r)
    {
        blockPeakL = juce::jmax(blockPeakL, std::abs(l));
        blockPeakR = juce::jmax(blockPeakR, std::abs(r));

        const double keep = meterDecay;
        const double add = 1.0 - meterDecay;
        const double mid = 0.5 * (static_cast<double>(l) + r);
        const double side = 0.5 * (static_cast<double>(l) - r);
        sumLR   = keep * sumLR   + add * static_cast<double>(l) * r;
        sumLL   = keep * sumLL   + add * static_cast<double>(l) * l;
        sumRR   = keep * sumRR   + add * static_cast<double>(r) * r;
        sumMid  = keep * sumMid  + add * mid * mid;
        sumSide = keep * sumSide + add * side * side;

        // Goniometer ring: store every second sample (~43 ms of trace).
        if (++gonioCounter >= 2)
        {
            gonioCounter = 0;
            gonioRing[static_cast<size_t>(gonioPosition * 2)].store(l);
            gonioRing[static_cast<size_t>(gonioPosition * 2 + 1)].store(r);
            gonioPosition = (gonioPosition + 1) & 1023;
        }
    }

    void publishMeters()
    {
        peakL.store(blockPeakL);
        peakR.store(blockPeakR);
        gonioWritePos.store(gonioPosition);

        const double energy = std::sqrt(sumLL * sumRR);
        correlation.store(energy > 1.0e-12
            ? juce::jlimit(-1.0f, 1.0f, static_cast<float>(sumLR / energy))
            : 0.0f);
        widthRatio.store(sumMid > 1.0e-12
            ? juce::jlimit(0.0f, 3.0f,
                           static_cast<float>(std::sqrt(sumSide / sumMid)))
            : 0.0f);
    }

    // Smoothing / control state.
    float smoothCoeff = 0.0f;
    float toggleCoeff = 0.0f;
    float widthSmoothed = 1.0f;
    float depthSmoothed = 0.0f;
    float bassAmtSmoothed = 1.0f;
    float monoAmtSmoothed = 0.0f;
    float invertGainSmoothed = 1.0f;
    float balanceGainL = 1.0f;
    float balanceGainR = 1.0f;
    float bassFreqSmoothed = 120.0f;
    float crossoverFreq = -1.0f;

    // Depth ambience state (preallocated in prepare()).
    std::vector<float> delayL, delayR;
    int delaySize = 0;
    int delayPosition = 0;
    std::array<int, 5> tapOffsetL {};
    std::array<int, 5> tapOffsetR {};
    std::array<Allpass, 2> allpassL, allpassR;
    jzare::Biquad srcMidHp, srcMidLp, srcSideHp, srcSideLp;
    float wetLpCoeff = 0.0f;
    float wetLpStateL = 0.0f, wetLpStateR = 0.0f;
    float feedbackL = 0.0f, feedbackR = 0.0f;

    // Bass-mono crossover filters.
    std::array<jzare::Biquad, 2> lpL, lpR, hpL, hpR;

    // Meter state.
    double meterDecay = 0.0;
    double sumLR = 0.0, sumLL = 0.0, sumRR = 0.0, sumMid = 0.0, sumSide = 0.0;
    float blockPeakL = 0.0f, blockPeakR = 0.0f;
    std::array<std::atomic<float>, 2048> gonioRing {};
    std::atomic<int> gonioWritePos { 0 };
    int gonioPosition = 0;
    int gonioCounter = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DimensionProcessor)
};

//==============================================================================
// Meter panel: goniometer (vectorscope) on top, then correlation, width
// and L/R level bars. White panel, thin accent lines only.
class DimensionMeters : public juce::Component
{
public:
    DimensionMeters() = default;

    void setRealisticStyle(bool realistic)
    {
        realisticStyle = realistic;
        repaint();
    }

    void setState(float correlationValue, float widthValue,
                  float peakLeft, float peakRight,
                  const std::array<juce::Point<float>, 512>& gonioPoints,
                  int gonioCount, juce::Colour accentColour)
    {
        correlation = juce::jlimit(-1.0f, 1.0f, correlationValue);
        width = juce::jlimit(0.0f, 3.0f, widthValue);
        levelL = peakLeft;
        levelR = peakRight;
        points = gonioPoints;
        pointCount = juce::jlimit(0, 512, gonioCount);
        accent = accentColour;
        repaint();
    }

    void paint(juce::Graphics& g) override
    {
        const auto bounds = getLocalBounds().toFloat();
        if (realisticStyle)
        {
            // Inset hardware meter bridge: brushed light-grey face,
            // bevelled outer frame, accent line inside the bezel.
            g.setGradientFill(juce::ColourGradient(
                juce::Colour(0xfff5f7f8), bounds.getTopLeft(),
                juce::Colour(0xffe2e7e9), bounds.getBottomLeft(), false));
            g.fillRoundedRectangle(bounds, 12.0f);
            g.setColour(juce::Colour(0xff9aa3a8));
            g.drawRoundedRectangle(bounds.reduced(0.7f), 12.0f, 1.4f);
            g.setColour(juce::Colours::white.withAlpha(0.9f));
            g.drawRoundedRectangle(bounds.reduced(2.3f), 10.0f, 1.0f);
            g.setColour(accent.withAlpha(0.8f));
            g.drawRoundedRectangle(bounds.reduced(4.0f), 9.0f, 1.0f);
        }
        else
        {
            g.setColour(juce::Colours::white);
            g.fillRoundedRectangle(bounds, 12.0f);
            g.setColour(accent);
            g.drawRoundedRectangle(bounds.reduced(0.6f), 12.0f, 1.2f);
        }

        auto inner = getLocalBounds().reduced(16, 12);

        auto header = inner.removeFromTop(20);
        g.setColour(juce::Colour(0xff2b2b2b));
        g.setFont(juce::Font(13.0f, juce::Font::bold));
        g.drawText("GONIOMETER", header, juce::Justification::centredLeft);
        g.setColour(juce::Colour(0xff777777));
        g.setFont(juce::Font(11.5f));
        g.drawText("L / R image", header, juce::Justification::centredRight);
        inner.removeFromTop(6);

        // --- Goniometer plot (square) ---
        const int plotSize = juce::jmin(inner.getWidth(), 216);
        auto plot = juce::Rectangle<int>(
            inner.getX() + (inner.getWidth() - plotSize) / 2,
            inner.getY(), plotSize, plotSize);
        inner.removeFromTop(plotSize + 12);

        const auto plotF = plot.toFloat();
        const auto centre = plotF.getCentre();
        const float half = plotSize * 0.5f;

        g.setColour(realisticStyle ? juce::Colour(0xffeef1f2)
                                    : juce::Colours::white);
        g.fillRoundedRectangle(plotF, 10.0f);
        g.setColour(realisticStyle ? juce::Colour(0xff9aa3a8)
                                    : juce::Colour(0xffd8d8d8));
        g.drawRoundedRectangle(plotF.reduced(0.6f), 10.0f,
                               realisticStyle ? 1.3f : 1.0f);
        if (realisticStyle)
        {
            // Inset shadow along the top and left of the display glass.
            g.setColour(juce::Colours::black.withAlpha(0.10f));
            g.drawLine(plotF.getX() + 8.0f, plotF.getY() + 2.0f,
                       plotF.getRight() - 8.0f, plotF.getY() + 2.0f, 1.4f);
            g.drawLine(plotF.getX() + 2.0f, plotF.getY() + 8.0f,
                       plotF.getX() + 2.0f, plotF.getBottom() - 8.0f, 1.4f);
            g.setColour(juce::Colours::white.withAlpha(0.9f));
            g.drawLine(plotF.getX() + 8.0f, plotF.getBottom() - 2.0f,
                       plotF.getRight() - 8.0f, plotF.getBottom() - 2.0f, 1.0f);
        }
        g.setColour(accent.withAlpha(0.45f));
        g.drawEllipse(plotF.reduced(8.0f), 1.0f);

        // Axes: vertical = mono, horizontal = out of phase,
        // diagonals = hard left / hard right.
        const float diag = (half - 8.0f) * 0.7071f;
        g.setColour(accent.withAlpha(0.20f));
        g.drawLine(centre.x, plotF.getY() + 8.0f,
                   centre.x, plotF.getBottom() - 8.0f, 1.0f);
        g.drawLine(plotF.getX() + 8.0f, centre.y,
                   plotF.getRight() - 8.0f, centre.y, 1.0f);
        g.setColour(accent.withAlpha(0.35f));
        g.drawLine(centre.x - diag, centre.y - diag,
                   centre.x + diag, centre.y + diag, 1.0f);
        g.drawLine(centre.x + diag, centre.y - diag,
                   centre.x - diag, centre.y + diag, 1.0f);

        g.setColour(juce::Colour(0xff777777));
        g.setFont(juce::Font(11.0f, juce::Font::bold));
        g.drawText("L", juce::Rectangle<int>(plot.getX() + 10, plot.getY() + 6, 20, 16),
                   juce::Justification::centredLeft);
        g.drawText("R", juce::Rectangle<int>(plot.getRight() - 30, plot.getY() + 6, 20, 16),
                   juce::Justification::centredRight);
        g.drawText("MONO", juce::Rectangle<int>(plot.getCentreX() - 30,
                                               plot.getY() + 6, 60, 16),
                   juce::Justification::centred);

        // Trace: x = side (R-L)/2, y = mid (L+R)/2, so mono is vertical.
        if (pointCount > 1)
        {
            juce::Path trace;
            const float scale = (half - 10.0f) * 0.95f;
            for (int i = 0; i < pointCount; ++i)
            {
                const auto p = points[static_cast<size_t>(i)];
                const float x = centre.x + juce::jlimit(-1.0f, 1.0f,
                    0.5f * (p.y - p.x)) * scale;
                const float y = centre.y - juce::jlimit(-1.0f, 1.0f,
                    0.5f * (p.x + p.y)) * scale;
                if (i == 0)
                    trace.startNewSubPath(x, y);
                else
                    trace.lineTo(x, y);
            }
            g.setColour(accent.withAlpha(0.55f));
            g.strokePath(trace, juce::PathStrokeType(1.2f,
                juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }

        // --- Bars ---
        drawCorrelationBar(g, inner.removeFromTop(42));
        inner.removeFromTop(6);
        drawWidthBar(g, inner.removeFromTop(42));
        inner.removeFromTop(6);
        drawLevelBar(g, inner.removeFromTop(22), "L", levelL);
        inner.removeFromTop(4);
        drawLevelBar(g, inner.removeFromTop(22), "R", levelR);
    }

private:
    void drawBarShell(juce::Graphics& g, juce::Rectangle<float> bar) const
    {
        g.setColour(realisticStyle ? juce::Colour(0xffeef1f2)
                                    : juce::Colours::white);
        g.fillRoundedRectangle(bar, 6.0f);
        g.setColour(realisticStyle ? juce::Colour(0xff9aa3a8)
                                    : juce::Colour(0xffd8d8d8));
        g.drawRoundedRectangle(bar.reduced(0.6f), 6.0f,
                               realisticStyle ? 1.2f : 1.0f);
        if (realisticStyle)
        {
            g.setColour(juce::Colours::white.withAlpha(0.9f));
            g.drawLine(bar.getX() + 3.0f, bar.getY() + 1.6f,
                       bar.getRight() - 3.0f, bar.getY() + 1.6f, 1.0f);
        }
    }

    void drawCorrelationBar(juce::Graphics& g, juce::Rectangle<int> area) const
    {
        auto header = area.removeFromTop(18);
        g.setColour(juce::Colour(0xff2b2b2b));
        g.setFont(juce::Font(12.0f, juce::Font::bold));
        g.drawText("CORRELATION", header, juce::Justification::centredLeft);
        g.setColour(accent);
        g.setFont(juce::Font(13.0f, juce::Font::bold));
        g.drawText(juce::String(correlation, 2), header,
                   juce::Justification::centredRight);

        auto labels = area.removeFromBottom(14);
        const auto bar = area.toFloat().reduced(0.0f, 2.0f);
        drawBarShell(g, bar);

        const float centreX = bar.getCentreX();
        const float markerX = centreX + correlation * bar.getWidth() * 0.5f;
        auto fill = juce::Rectangle<float>(
            juce::jmin(centreX, markerX), bar.getY(),
            std::abs(markerX - centreX), bar.getHeight());
        g.setColour(accent.withAlpha(0.16f));
        g.fillRoundedRectangle(fill, 6.0f);
        g.setColour(accent.withAlpha(0.45f));
        g.drawLine(centreX, bar.getY() + 2.0f, centreX, bar.getBottom() - 2.0f, 1.0f);
        g.setColour(accent);
        g.drawLine(markerX, bar.getY() + 2.0f, markerX, bar.getBottom() - 2.0f, 2.4f);

        g.setColour(juce::Colour(0xff777777));
        g.setFont(juce::Font(10.5f));
        g.drawText("-1", labels.withWidth(30), juce::Justification::centredLeft);
        g.drawText("0", labels, juce::Justification::centred);
        g.drawText("+1", labels.withTrimmedLeft(labels.getWidth() - 30),
                   juce::Justification::centredRight);
    }

    void drawWidthBar(juce::Graphics& g, juce::Rectangle<int> area) const
    {
        auto header = area.removeFromTop(18);
        g.setColour(juce::Colour(0xff2b2b2b));
        g.setFont(juce::Font(12.0f, juce::Font::bold));
        g.drawText("WIDTH  (side / mid)", header, juce::Justification::centredLeft);
        g.setColour(accent);
        g.setFont(juce::Font(13.0f, juce::Font::bold));
        g.drawText(juce::String(width, 2), header, juce::Justification::centredRight);

        auto labels = area.removeFromBottom(14);
        const auto bar = area.toFloat().reduced(0.0f, 2.0f);
        drawBarShell(g, bar);

        // Scale 0 .. 2, with a tick at 1.0 (equal mid and side energy).
        const float proportion = juce::jlimit(0.0f, 1.0f, width * 0.5f);
        const float markerX = bar.getX() + proportion * bar.getWidth();
        if (markerX > bar.getX() + 1.0f)
        {
            g.setColour(accent.withAlpha(0.16f));
            g.fillRoundedRectangle(bar.withRight(markerX), 6.0f);
        }
        g.setColour(accent.withAlpha(0.45f));
        const float tickX = bar.getCentreX();
        g.drawLine(tickX, bar.getY() + 2.0f, tickX, bar.getBottom() - 2.0f, 1.0f);
        g.setColour(accent);
        g.drawLine(markerX, bar.getY() + 2.0f, markerX, bar.getBottom() - 2.0f, 2.4f);

        g.setColour(juce::Colour(0xff777777));
        g.setFont(juce::Font(10.5f));
        g.drawText("0 mono", labels.withWidth(52), juce::Justification::centredLeft);
        g.drawText("1", labels, juce::Justification::centred);
        g.drawText("2", labels.withTrimmedLeft(labels.getWidth() - 30),
                   juce::Justification::centredRight);
    }

    void drawLevelBar(juce::Graphics& g, juce::Rectangle<int> area,
                      const juce::String& name, float peak) const
    {
        g.setColour(juce::Colour(0xff2b2b2b));
        g.setFont(juce::Font(12.0f, juce::Font::bold));
        g.drawText(name, area.removeFromLeft(18), juce::Justification::centredLeft);

        const float db = juce::jlimit(-60.0f, 0.0f,
            20.0f * std::log10(juce::jmax(1.0e-5f, peak)));
        g.setColour(juce::Colour(0xff777777));
        g.setFont(juce::Font(11.0f));
        g.drawText(juce::String(db, 0) + " dB", area.removeFromRight(52),
                   juce::Justification::centredRight);

        const auto bar = area.toFloat().reduced(2.0f, 3.0f);
        drawBarShell(g, bar);
        const float proportion = (db + 60.0f) / 60.0f;
        if (proportion > 0.005f)
        {
            g.setColour(accent.withAlpha(0.35f));
            g.fillRoundedRectangle(
                bar.withWidth(bar.getWidth() * proportion), 6.0f);
            g.setColour(accent);
            const float edgeX = bar.getX() + bar.getWidth() * proportion;
            g.drawLine(edgeX, bar.getY() + 2.0f, edgeX, bar.getBottom() - 2.0f, 2.0f);
        }
    }

    float correlation = 0.0f;
    float width = 0.0f;
    float levelL = 0.0f;
    float levelR = 0.0f;
    std::array<juce::Point<float>, 512> points {};
    int pointCount = 0;
    bool realisticStyle = false;
    juce::Colour accent { 0xff00a8b8 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DimensionMeters)
};

//==============================================================================
class DimensionEditor : public jzare::EditorBase
{
public:
    explicit DimensionEditor(DimensionProcessor& processor)
        : jzare::EditorBase(processor, "JZARE DIMENSION",
                            "Stereo width & depth imager  |  Jzare Pack 1.5.0"),
          dimension(processor)
    {
        addAndMakeVisible(meters);

        widthKnob.init(*this, dimension.parameters, "width", "Width %", 0);
        depthKnob.init(*this, dimension.parameters, "depth", "Depth %", 0);
        bassKnob.init(*this, dimension.parameters, "bassFreq", "Bass Mono Hz", 0);
        balanceKnob.init(*this, dimension.parameters, "balance", "Balance", 0);

        bassToggle.init(*this, dimension.parameters, "bassMono", "Bass Mono");
        invertToggle.init(*this, dimension.parameters, "invertR", "Invert R");

        monoButton.setButtonText("MONO CHECK");
        monoButton.setClickingTogglesState(true);
        addAndMakeVisible(monoButton);
        monoAttachment = std::make_unique<
            juce::AudioProcessorValueTreeState::ButtonAttachment>(
                dimension.parameters, "monoCheck", monoButton);

        jzare::styleSectionLabel(imageTitle, "STEREO IMAGE");
        addAndMakeVisible(imageTitle);
        jzare::styleSectionLabel(bassTitle, "BASS & BALANCE");
        addAndMakeVisible(bassTitle);

        monoHint.setText("hear it in mono", juce::dontSendNotification);
        monoHint.setFont(juce::Font(11.0f));
        monoHint.setColour(juce::Label::textColourId, juce::Colour(0xff999999));
        monoHint.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(monoHint);

        balanceHint.setText("L          C          R", juce::dontSendNotification);
        balanceHint.setFont(juce::Font(11.0f));
        balanceHint.setColour(juce::Label::textColourId, juce::Colour(0xff999999));
        balanceHint.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(balanceHint);

        //--- Beginner mode: big plain-Spanish controls over the controls
        // area only, so the goniometer/meters stay visible on the right.
        // Every control drives the real parameters, so switching modes
        // never loses settings.
        beginnerPanel.setTitle(juce::String::fromUTF8("Espacio est\xc3\xa9" "reo f\xc3\xa1" "cil"));
        beginnerPanel.accent = accent();
        addAndMakeVisible(beginnerPanel);

        beginnerIntro.setText(juce::String::fromUTF8("Mueve los controles grandes o toca un ajuste r\xc3\xa1" "pido."),
                              juce::dontSendNotification);
        beginnerIntro.setFont(juce::Font(13.0f));
        beginnerIntro.setColour(juce::Label::textColourId,
                                juce::Colour(0xff777777));
        beginnerPanel.addAndMakeVisible(beginnerIntro);

        beginnerWidthKnob.init(beginnerPanel, dimension.parameters,
                               "width", "Amplitud", 0);
        beginnerDepthKnob.init(beginnerPanel, dimension.parameters,
                               "depth", "Profundidad / Espacio", 0);
        beginnerBassKnob.init(beginnerPanel, dimension.parameters,
                              "bassFreq", "Graves firmes", 0);
        for (auto* knob : { &beginnerWidthKnob, &beginnerDepthKnob,
                            &beginnerBassKnob })
        {
            knob->label.setFont(juce::Font(16.0f, juce::Font::bold));
            knob->label.setColour(juce::Label::textColourId,
                                  juce::Colour(0xff2b2b2b));
            knob->slider.setTextBoxStyle(juce::Slider::TextBoxBelow,
                                         false, 84, 24);
        }
        // Dragging Amplitud/Profundidad must be audible even if mono check
        // was left on in Avanzado; Graves firmes needs bass mono active.
        beginnerWidthKnob.slider.onDragStart = [this]
        {
            jzare::applyParameterValues(dimension.parameters,
                                        { { "monoCheck", 0.0f } });
        };
        beginnerDepthKnob.slider.onDragStart = [this]
        {
            jzare::applyParameterValues(dimension.parameters,
                                        { { "monoCheck", 0.0f } });
        };
        beginnerBassKnob.slider.onDragStart = [this]
        {
            jzare::applyParameterValues(dimension.parameters,
                                        { { "bassMono", 1.0f } });
        };

        const auto makeHint = [this](juce::Label& label, const char* text)
        {
            label.setText(juce::String::fromUTF8(text),
                          juce::dontSendNotification);
            label.setFont(juce::Font(11.5f));
            label.setColour(juce::Label::textColourId,
                            juce::Colour(0xff777777));
            label.setJustificationType(juce::Justification::centredTop);
            beginnerPanel.addAndMakeVisible(label);
        };
        makeHint(beginnerWidthHint,
                 "0 = mono " "\xc2\xb7" " 100 = normal\n200 = muy amplio");
        makeHint(beginnerDepthHint,
                 "M" "\xc3\xa1" "s alto = sonido m" "\xc3\xa1" "s\nlejos y con m" "\xc3\xa1" "s aire");
        makeHint(beginnerBassHint,
                 "Graves en el centro,\nfirmes y sin tambalear");

        beginnerPresetsTitle.setText(juce::String::fromUTF8("Ajustes r\xc3\xa1" "pidos \xe2\x80\x94 un toque y listo"),
                                     juce::dontSendNotification);
        beginnerPresetsTitle.setFont(juce::Font(14.0f, juce::Font::bold));
        beginnerPresetsTitle.setColour(juce::Label::textColourId,
                                       juce::Colour(0xff2b2b2b));
        beginnerPanel.addAndMakeVisible(beginnerPresetsTitle);

        const std::array<const char*, 5> presetNames {
            "Mono", "Natural", "Amplio", "Muy amplio", "Profundo"
        };
        for (size_t i = 0; i < beginnerPresetButtons.size(); ++i)
        {
            auto& button = beginnerPresetButtons[i];
            button.setButtonText(presetNames[i]);
            button.onClick = [this, i]
            {
                auto& apvts = dimension.parameters;
                switch (i)
                {
                    case 0: // Mono
                        jzare::applyParameterValues(apvts, {
                            { "width", 0.0f }, { "depth", 0.0f },
                            { "bassMono", 1.0f }, { "bassFreq", 120.0f },
                            { "balance", 0.0f }, { "monoCheck", 0.0f },
                            { "invertR", 0.0f } });
                        break;
                    case 1: // Natural
                        jzare::applyParameterValues(apvts, {
                            { "width", 100.0f }, { "depth", 10.0f },
                            { "bassMono", 1.0f }, { "bassFreq", 100.0f },
                            { "balance", 0.0f }, { "monoCheck", 0.0f },
                            { "invertR", 0.0f } });
                        break;
                    case 2: // Amplio
                        jzare::applyParameterValues(apvts, {
                            { "width", 140.0f }, { "depth", 20.0f },
                            { "bassMono", 1.0f }, { "bassFreq", 120.0f },
                            { "balance", 0.0f }, { "monoCheck", 0.0f },
                            { "invertR", 0.0f } });
                        break;
                    case 3: // Muy amplio
                        jzare::applyParameterValues(apvts, {
                            { "width", 185.0f }, { "depth", 30.0f },
                            { "bassMono", 1.0f }, { "bassFreq", 140.0f },
                            { "balance", 0.0f }, { "monoCheck", 0.0f },
                            { "invertR", 0.0f } });
                        break;
                    default: // Profundo
                        jzare::applyParameterValues(apvts, {
                            { "width", 120.0f }, { "depth", 75.0f },
                            { "bassMono", 1.0f }, { "bassFreq", 110.0f },
                            { "balance", 0.0f }, { "monoCheck", 0.0f },
                            { "invertR", 0.0f } });
                        break;
                }
            };
            beginnerPanel.addAndMakeVisible(button);
        }

        initSize(920, 620);
        applyUiMode();
        applyUiStyle();
    }

    void paintContent(juce::Graphics& g) override
    {
        drawPanel(g, controlsPanel);
        drawPanel(g, meterPanel);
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
            frame(controlsPanel);
            frame(meterPanel);
        }
        g.setColour(accent().withAlpha(0.35f));
        g.drawLine(static_cast<float>(controlsPanel.getX() + 24), 350.0f,
                   static_cast<float>(controlsPanel.getRight() - 24), 350.0f,
                   1.0f);
    }

    void layoutContent(int width, int height) override
    {
        // Content area: y = 86 .. height - 52. Panel rects derive from
        // the content size, floored at the 920 x 620 design size so the
        // scrolling content never shrinks the layout on a small laptop
        // window; extra room goes to the meter panel.
        const int panelHeight = juce::jmax(452, height - 168);
        const int meterX = juce::jmax(568, width - 352);
        controlsPanel = { 24, 98, meterX - 48, panelHeight };
        meterPanel = { meterX, 98,
                       juce::jmax(328, width - meterX - 24), panelHeight };
        meters.setBounds(meterPanel.reduced(14));

        imageTitle.setBounds(48, 112, 220, 18);
        widthKnob.setBounds({ 64, 134, 196, 204 });
        depthKnob.setBounds({ 300, 134, 196, 204 });

        bassTitle.setBounds(48, 360, 240, 18);
        bassKnob.setBounds({ 64, 382, 148, 152 });
        balanceKnob.setBounds({ 236, 382, 148, 152 });
        balanceHint.setBounds(236, 532, 148, 16);

        bassToggle.setBounds({ 404, 398, 120, 26 });
        invertToggle.setBounds({ 404, 432, 120, 26 });
        monoButton.setBounds(404, 472, 120, 38);
        monoHint.setBounds(404, 514, 120, 16);

        // Beginner panel covers the controls area only; meters stay live.
        beginnerPanel.setBounds(controlsPanel);
        beginnerIntro.setBounds(20, 40, 480, 20);

        const std::array<jzare::Knob*, 3> beginnerKnobs {
            &beginnerWidthKnob, &beginnerDepthKnob, &beginnerBassKnob
        };
        const std::array<juce::Label*, 3> beginnerHints {
            &beginnerWidthHint, &beginnerDepthHint, &beginnerBassHint
        };
        for (size_t i = 0; i < beginnerKnobs.size(); ++i)
        {
            const int x = 20 + static_cast<int>(i) * 164;
            beginnerKnobs[i]->label.setBounds(x - 12, 64, 176, 24);
            beginnerKnobs[i]->slider.setBounds(x, 88, 152, 190);
            beginnerHints[i]->setBounds(x, 280, 152, 30);
        }

        beginnerPresetsTitle.setBounds(20, 314, 480, 20);
        for (size_t i = 0; i < beginnerPresetButtons.size(); ++i)
        {
            if (i < 3)
                beginnerPresetButtons[i].setBounds(
                    20 + static_cast<int>(i) * 164, 338, 152, 42);
            else
                beginnerPresetButtons[i].setBounds(
                    20 + static_cast<int>(i - 3) * 246, 388, 234, 42);
        }
    }

    void onUiModeChanged(bool beginner) override
    {
        beginnerPanel.setVisible(beginner);
        if (beginner)
            beginnerPanel.toFront(false);
    }

    void onUiStyleChanged(bool realistic) override
    {
        meters.setRealisticStyle(realistic);
        repaint();
    }

    void onTimerTick() override
    {
        if (beginnerPanel.accent != accent())
        {
            beginnerPanel.accent = accent();
            beginnerPanel.repaint();
        }

        // Readable meters: quick attack, gentle fall-back at 30 Hz.
        displayedCorrelation += (dimension.correlation.load()
                                 - displayedCorrelation) * 0.35f;
        displayedWidth += (dimension.widthRatio.load() - displayedWidth) * 0.35f;
        displayedPeakL = juce::jmax(dimension.peakL.load(), displayedPeakL * 0.82f);
        displayedPeakR = juce::jmax(dimension.peakR.load(), displayedPeakR * 0.82f);

        std::array<juce::Point<float>, 512> gonioPoints {};
        const int count = dimension.copyGonioPoints(gonioPoints);
        meters.setState(displayedCorrelation, displayedWidth,
                        displayedPeakL, displayedPeakR,
                        gonioPoints, count, accent());
    }

private:
    DimensionProcessor& dimension;

    DimensionMeters meters;
    jzare::Knob widthKnob;
    jzare::Knob depthKnob;
    jzare::Knob bassKnob;
    jzare::Knob balanceKnob;
    jzare::Toggle bassToggle;
    jzare::Toggle invertToggle;
    juce::TextButton monoButton;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment>
        monoAttachment;
    juce::Label imageTitle;
    juce::Label bassTitle;
    juce::Label monoHint;
    juce::Label balanceHint;

    jzare::BeginnerPanel beginnerPanel;
    juce::Label beginnerIntro;
    jzare::Knob beginnerWidthKnob;
    jzare::Knob beginnerDepthKnob;
    jzare::Knob beginnerBassKnob;
    juce::Label beginnerWidthHint;
    juce::Label beginnerDepthHint;
    juce::Label beginnerBassHint;
    juce::Label beginnerPresetsTitle;
    std::array<juce::TextButton, 5> beginnerPresetButtons;

    juce::Rectangle<int> controlsPanel;
    juce::Rectangle<int> meterPanel;

    float displayedCorrelation = 0.0f;
    float displayedWidth = 0.0f;
    float displayedPeakL = 0.0f;
    float displayedPeakR = 0.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DimensionEditor)
};

juce::AudioProcessorEditor* DimensionProcessor::createEditor()
{
    return new DimensionEditor(*this);
}

//==============================================================================
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new DimensionProcessor();
}
