// Jzare Comp - optical / modern compressor (Jzare Pack).
// Two engines in one white hardware-style front panel:
//   - Optico:  classic Gain + Peak Reduction + Compress/Limit behaviour,
//              program-dependent two-stage release (original Jzare Comp).
//   - Moderno: threshold, ratio, attack, release, soft knee, makeup,
//              parallel mix, sidechain high-pass, stereo link, lookahead
//              (latency reported to the host) and optional auto makeup.
// Original Jzare identity and artwork only, drawn with JUCE graphics.

#include "Common.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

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
        sampleRateHz = sr;

        // Classic optical ballistics (fixed, as in the original design).
        opticalAttackCoeff = coeffForTime(0.010, sr);   // ~10 ms detector attack
        fastReleaseCoeff   = coeffForTime(0.060, sr);   // ~60 ms first release stage
        slowReleaseCoeff   = coeffForTime(0.600, sr);   // ~600 ms second release stage
        memoryBuildCoeff   = coeffForTime(0.250, sr);
        memoryDecayCoeff   = coeffForTime(1.500, sr);
        opticalGrAttackCoeff  = coeffForTime(0.003, sr);
        opticalGrReleaseCoeff = coeffForTime(0.010, sr);

        makeupCoeff = coeffForTime(0.020, sr);
        mixCoeff    = coeffForTime(0.020, sr);
        delaySmoothingCoeff = coeffForTime(0.020, sr);

        // Lookahead delay lines (allocated here, never in processBlock).
        maxDelaySamples = static_cast<int>(std::ceil(0.010 * sr)) + 4;
        delayLeft.assign(static_cast<size_t>(maxDelaySamples), 0.0f);
        delayRight.assign(static_cast<size_t>(maxDelaySamples), 0.0f);
        delayWritePos = 0;
        smoothedDelaySamples = lookaheadSamplesFor(paramValue("lookahead"));
        setLatencySamples(static_cast<int>(std::round(smoothedDelaySamples)));

        for (auto& ch : channels)
            ch.reset();

        smoothedMakeupDb = paramValue("gain");
        smoothedMix = paramValue("mix") * 0.01f;
        parametersSnapped = false;
        lastScFreqHz = -1.0f;

        gainReductionDb.store(0.0f);
        inputLevelDb.store(-60.0f);
        outputLevelDb.store(-60.0f);

        // Real-time waveform ring buffer: ~375 points/second regardless
        // of sample rate (one point per ~128 samples at 48 kHz), so the
        // 1024-point ring holds roughly 2.7 seconds of history.
        waveSamplesPerPoint = juce::jmax(32, static_cast<int>(sr / 375.0));
        waveAccumInPeak = 0.0f;
        waveAccumOutPeak = 0.0f;
        waveAccumGrDb = 0.0f;
        waveAccumCount = 0;
        for (int i = 0; i < waveCapacity; ++i)
        {
            waveInputPeak[static_cast<size_t>(i)].store(0.0f);
            waveOutputPeak[static_cast<size_t>(i)].store(0.0f);
            waveGainReductionDb[static_cast<size_t>(i)].store(0.0f);
            waveThresholdDb[static_cast<size_t>(i)].store(-18.0f);
        }
        waveWriteIndex.store(0u);
    }

    void processBlock(juce::AudioBuffer<float>& buffer,
                      juce::MidiBuffer& /*midiMessages*/) override
    {
        juce::ScopedNoDenormals noDenormals;

        const int numChannels = buffer.getNumChannels();
        const int numSamples = buffer.getNumSamples();

        if (numChannels <= 0 || numSamples <= 0 || delayLeft.empty())
            return; // not prepared yet

        // Clear any output channels that have no matching input.
        for (int ch = getTotalNumInputChannels(); ch < numChannels; ++ch)
            buffer.clear(ch, 0, numSamples);

        const bool powered = isPowered();
        const bool modern = static_cast<int>(std::round(paramValue("engine"))) >= 1;
        const bool limitMode = static_cast<int>(std::round(paramValue("mode"))) >= 1;
        const bool autoMakeup = paramValue("automakeup") > 0.5f;

        // ---- Block-rate parameter targets -------------------------------
        const float gainTargetDb = juce::jlimit(0.0f, 40.0f, paramValue("gain"));
        const float peakReduction = juce::jlimit(0.0f, 100.0f, paramValue("peak"));
        const float thresholdTarget = juce::jlimit(-60.0f, 0.0f, paramValue("threshold"));
        const float ratioTarget = juce::jlimit(1.0f, 20.0f, paramValue("ratio"));
        const float attackMs = juce::jlimit(0.1f, 300.0f, paramValue("attack"));
        const float releaseMs = juce::jlimit(10.0f, 2000.0f, paramValue("release"));
        const float kneeTarget = juce::jlimit(0.0f, 24.0f, paramValue("knee"));
        const float mixTarget = juce::jlimit(0.0f, 100.0f, paramValue("mix")) * 0.01f;
        const float scFreqTarget = juce::jlimit(20.0f, 500.0f, paramValue("sc_hp"));
        const float linkTarget = juce::jlimit(0.0f, 100.0f, paramValue("link")) * 0.01f;
        const float lookaheadMs = juce::jlimit(0.0f, 10.0f, paramValue("lookahead"));

        // Smooth the continuous parameters at block rate (20 ms) so host
        // automation never zippers; snap on the first block after prepare.
        const float paramCoeff = parametersSnapped
            ? static_cast<float>(std::exp(-static_cast<double>(numSamples)
                                          / (0.020 * sampleRateHz)))
            : 0.0f;

        auto smoothParam = [paramCoeff](float& state, float target)
        {
            state = paramCoeff * state + (1.0f - paramCoeff) * target;
        };
        smoothParam(smoothedThresholdDb, thresholdTarget);
        smoothParam(smoothedRatio, ratioTarget);
        smoothParam(smoothedKneeDb, kneeTarget);
        smoothParam(smoothedScFreqHz, scFreqTarget);
        smoothParam(smoothedLink, linkTarget);
        parametersSnapped = true;

        // Sidechain high-pass (detector only): refresh coefficients only
        // when the smoothed frequency has actually moved.
        if (std::abs(smoothedScFreqHz - lastScFreqHz) > 0.05f)
        {
            lastScFreqHz = smoothedScFreqHz;
            const auto coeffs = jzare::makeBiquad(3, smoothedScFreqHz, 0.0, 0.7071,
                                                  sampleRateHz);
            channels[0].scFilter.c = coeffs;
            channels[1].scFilter.c = coeffs;
        }

        // Lookahead: report the latency to the host whenever it changes.
        const float targetDelaySamples = lookaheadSamplesFor(lookaheadMs);
        const int targetLatency = static_cast<int>(std::round(targetDelaySamples));
        if (targetLatency != getLatencySamples())
            setLatencySamples(targetLatency);

        // ---- Effective static-curve settings for the active engine ------
        float thresholdDb, ratio, kneeDb;
        if (modern)
        {
            thresholdDb = smoothedThresholdDb;
            ratio = smoothedRatio;
            kneeDb = smoothedKneeDb;
        }
        else
        {
            // Peak Reduction maps linearly onto threshold:
            // 0 -> +10 dB (effectively no compression), 100 -> -30 dB.
            thresholdDb = 10.0f - 0.4f * peakReduction;
            ratio = limitMode ? 20.0f : 3.0f;
            kneeDb = limitMode ? 4.0f : 12.0f;
        }
        const float slope = 1.0f - 1.0f / juce::jmax(1.0f, ratio);

        // Makeup: manual Gain knob, or an estimate of the average
        // reduction when Auto Makeup is on.
        const float makeupTargetDb = autoMakeup
            ? juce::jlimit(0.0f, 24.0f, -thresholdDb * slope * 0.55f)
            : gainTargetDb;

        // Modern ballistics coefficients (dB-domain gain smoothing).
        const float attackCoeff = coeffForTime(attackMs * 0.001, sampleRateHz);
        const float releaseCoeff = coeffForTime(releaseMs * 0.001, sampleRateHz);

        float* left = buffer.getWritePointer(0);
        float* right = numChannels > 1 ? buffer.getWritePointer(1) : nullptr;

        float blockInputPeak = 0.0f;
        float blockOutputPeak = 0.0f;
        float blockMinGainReductionDb = 0.0f;

        for (int i = 0; i < numSamples; ++i)
        {
            const float inL = left[i];
            const float inR = right != nullptr ? right[i] : inL;
            blockInputPeak = juce::jmax(blockInputPeak,
                                        juce::jmax(std::abs(inL), std::abs(inR)));

            // Lookahead delay: the detector sees the undelayed input,
            // the audio path (wet and dry alike, so parallel mix stays
            // phase-aligned) is delayed by the same amount.
            delayLeft[static_cast<size_t>(delayWritePos)] = inL;
            delayRight[static_cast<size_t>(delayWritePos)] = inR;

            smoothedDelaySamples = delaySmoothingCoeff * smoothedDelaySamples
                + (1.0f - delaySmoothingCoeff) * targetDelaySamples;
            if (std::abs(smoothedDelaySamples - targetDelaySamples) < 0.01f)
                smoothedDelaySamples = targetDelaySamples;

            const float delayedL = readDelay(delayLeft, smoothedDelaySamples);
            const float delayedR = readDelay(delayRight, smoothedDelaySamples);
            delayWritePos = (delayWritePos + 1) % maxDelaySamples;

            // Detector per channel, through the sidechain high-pass.
            const float detL = static_cast<float>(channels[0].scFilter.process(inL));
            const float detR = static_cast<float>(channels[1].scFilter.process(inR));

            const float grL = channelGainReduction(channels[0], detL, modern,
                                                   thresholdDb, slope, kneeDb,
                                                   attackCoeff, releaseCoeff);
            const float grR = channelGainReduction(channels[1], detR, modern,
                                                   thresholdDb, slope, kneeDb,
                                                   attackCoeff, releaseCoeff);

            // Stereo link: blend each channel's reduction towards the
            // deeper of the two (100% = fully linked, image never shifts).
            const float linkedGr = juce::jmin(grL, grR);
            const float finalGrL = smoothedLink * linkedGr
                                 + (1.0f - smoothedLink) * grL;
            const float finalGrR = smoothedLink * linkedGr
                                 + (1.0f - smoothedLink) * grR;

            smoothedMakeupDb = makeupCoeff * smoothedMakeupDb
                             + (1.0f - makeupCoeff) * makeupTargetDb;
            smoothedMix = mixCoeff * smoothedMix
                        + (1.0f - mixCoeff) * mixTarget;

            float outL, outR;
            if (powered)
            {
                const float wetL = delayedL
                    * dbToLinear(finalGrL + smoothedMakeupDb);
                const float wetR = delayedR
                    * dbToLinear(finalGrR + smoothedMakeupDb);
                outL = delayedL * (1.0f - smoothedMix) + wetL * smoothedMix;
                outR = delayedR * (1.0f - smoothedMix) + wetR * smoothedMix;
            }
            else
            {
                // Bypassed: dry signal (still lookahead-delayed so it
                // stays aligned with the reported latency).
                outL = delayedL;
                outR = delayedR;
            }

            left[i] = outL;
            if (right != nullptr)
                right[i] = outR;

            blockOutputPeak = juce::jmax(blockOutputPeak,
                                         juce::jmax(std::abs(outL), std::abs(outR)));
            blockMinGainReductionDb = juce::jmin(blockMinGainReductionDb,
                                                 juce::jmin(finalGrL, finalGrR));

            // Waveform history: input peak BEFORE compression, output
            // peak AFTER makeup/mix, deepest GR of the interval. When
            // powered off this is live pass-through (in == out, GR 0).
            // No allocations or locks: plain accumulators plus atomic
            // stores into the fixed ring every waveSamplesPerPoint.
            waveAccumInPeak = juce::jmax(waveAccumInPeak,
                                         juce::jmax(std::abs(inL), std::abs(inR)));
            waveAccumOutPeak = juce::jmax(waveAccumOutPeak,
                                          juce::jmax(std::abs(outL), std::abs(outR)));
            if (powered)
                waveAccumGrDb = juce::jmin(waveAccumGrDb,
                                           juce::jmin(finalGrL, finalGrR));
            if (++waveAccumCount >= waveSamplesPerPoint)
            {
                const unsigned int writePos =
                    waveWriteIndex.load(std::memory_order_relaxed);
                const auto slot = static_cast<size_t>(writePos % waveCapacity);
                waveInputPeak[slot].store(waveAccumInPeak, std::memory_order_relaxed);
                waveOutputPeak[slot].store(waveAccumOutPeak, std::memory_order_relaxed);
                waveGainReductionDb[slot].store(powered ? waveAccumGrDb : 0.0f,
                                                std::memory_order_relaxed);
                waveThresholdDb[slot].store(thresholdDb, std::memory_order_relaxed);
                waveWriteIndex.store(writePos + 1u, std::memory_order_release);
                waveAccumInPeak = 0.0f;
                waveAccumOutPeak = 0.0f;
                waveAccumGrDb = 0.0f;
                waveAccumCount = 0;
            }
        }

        gainReductionDb.store(powered ? blockMinGainReductionDb : 0.0f);
        inputLevelDb.store(juce::jmax(-60.0f, linearToDb(blockInputPeak)));
        outputLevelDb.store(juce::jmax(-60.0f, linearToDb(blockOutputPeak)));
    }

    // Read by the editor meters.
    std::atomic<float> gainReductionDb { 0.0f };  // negative or zero
    std::atomic<float> inputLevelDb { -60.0f };
    std::atomic<float> outputLevelDb { -60.0f };

    // Real-time waveform history (lock-free ring, written by the audio
    // thread, read by the editor timer/paint; every field is atomic so
    // the snapshot never locks or races the audio thread).
    static constexpr int waveCapacity = 1024;
    std::array<std::atomic<float>, waveCapacity> waveInputPeak {};
    std::array<std::atomic<float>, waveCapacity> waveOutputPeak {};
    std::array<std::atomic<float>, waveCapacity> waveGainReductionDb {};
    std::array<std::atomic<float>, waveCapacity> waveThresholdDb {};
    std::atomic<unsigned int> waveWriteIndex { 0u }; // total points written (wraps safely)

private:
    struct ChannelState
    {
        jzare::Biquad scFilter;
        float envelopeLinear = 0.0f;      // optical detector envelope
        float releaseMemory = 0.0f;       // optical program-dependent release
        float gainReductionDbState = 0.0f; // smoothed GR (dB domain)

        void reset()
        {
            scFilter.reset();
            envelopeLinear = 0.0f;
            releaseMemory = 0.0f;
            gainReductionDbState = 0.0f;
        }
    };

    // One channel of detection + static curve + ballistics.
    // Returns the smoothed gain reduction in dB (<= 0).
    float channelGainReduction(ChannelState& ch, float detectorSample, bool modern,
                               float thresholdDb, float slope, float kneeDb,
                               float attackCoeff, float releaseCoeff)
    {
        const float detector = std::abs(detectorSample);
        float targetGrDb;

        if (modern)
        {
            targetGrDb = staticCurveGrDb(linearToDb(detector),
                                         thresholdDb, slope, kneeDb);
            // Attack/release ballistics directly on the gain in dB:
            // smooth, click-free, and independent of signal level.
            const float coeff = targetGrDb < ch.gainReductionDbState
                                    ? attackCoeff : releaseCoeff;
            ch.gainReductionDbState = coeff * ch.gainReductionDbState
                                    + (1.0f - coeff) * targetGrDb;
        }
        else
        {
            const float detectorDb = linearToDb(detector);

            // Program-dependent memory: the longer the signal stays above
            // threshold, the more the release leans on the slow stage.
            // Brief peaks keep the fast release; sustained loud passages
            // release slowly, giving the classic optical character.
            if (detectorDb > thresholdDb)
                ch.releaseMemory = memoryBuildCoeff * ch.releaseMemory
                                 + (1.0f - memoryBuildCoeff) * 1.0f;
            else
                ch.releaseMemory = memoryDecayCoeff * ch.releaseMemory;

            const float opticalReleaseCoeff = fastReleaseCoeff
                + ch.releaseMemory * (slowReleaseCoeff - fastReleaseCoeff);
            const float envCoeff = detector > ch.envelopeLinear
                                       ? opticalAttackCoeff
                                       : opticalReleaseCoeff;
            ch.envelopeLinear = envCoeff * ch.envelopeLinear
                              + (1.0f - envCoeff) * detector;
            if (ch.envelopeLinear < 1.0e-9f)
                ch.envelopeLinear = 0.0f;

            targetGrDb = staticCurveGrDb(linearToDb(ch.envelopeLinear),
                                         thresholdDb, slope, kneeDb);

            // Light extra smoothing so gain changes never click; the
            // envelope above dominates the timing.
            const float coeff = targetGrDb < ch.gainReductionDbState
                                    ? opticalGrAttackCoeff
                                    : opticalGrReleaseCoeff;
            ch.gainReductionDbState = coeff * ch.gainReductionDbState
                                    + (1.0f - coeff) * targetGrDb;
        }

        if (std::abs(ch.gainReductionDbState) < 1.0e-6f)
            ch.gainReductionDbState = 0.0f;
        return ch.gainReductionDbState;
    }

    // Soft-knee static curve: gain reduction (dB, <= 0) for a detector
    // level in dB. Continuous in value and slope across the knee.
    static float staticCurveGrDb(float levelDb, float thresholdDb,
                                 float slope, float kneeDb)
    {
        const float overDb = levelDb - thresholdDb;
        if (kneeDb <= 0.01f)
            return overDb > 0.0f ? -slope * overDb : 0.0f;
        if (2.0f * overDb > kneeDb)
            return -slope * overDb;
        if (2.0f * std::abs(overDb) <= kneeDb)
        {
            const float kneeTerm = overDb + 0.5f * kneeDb;
            return -slope * kneeTerm * kneeTerm / (2.0f * kneeDb);
        }
        return 0.0f;
    }

    float readDelay(const std::vector<float>& buffer, float delaySamples) const
    {
        const int size = maxDelaySamples;
        float readPos = static_cast<float>(delayWritePos) - delaySamples;
        while (readPos < 0.0f)
            readPos += static_cast<float>(size);
        const int index0 = static_cast<int>(readPos) % size;
        const int index1 = (index0 + 1) % size;
        const float frac = readPos - std::floor(readPos);
        return buffer[static_cast<size_t>(index0)] * (1.0f - frac)
             + buffer[static_cast<size_t>(index1)] * frac;
    }

    float lookaheadSamplesFor(float lookaheadMs) const
    {
        return juce::jlimit(0.0f, 10.0f, lookaheadMs) * 0.001f
             * static_cast<float>(sampleRateHz);
    }

    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout()
    {
        juce::AudioProcessorValueTreeState::ParameterLayout layout;
        // Original parameters (IDs unchanged, old presets keep working).
        layout.add(jzare::floatParameter("gain", "Gain", 0.0f, 40.0f, 0.0f));
        layout.add(jzare::floatParameter("peak", "Peak Reduction",
                                         0.0f, 100.0f, 30.0f));
        layout.add(jzare::choiceParameter("mode", "Mode",
                                          { "Compress", "Limit" }, 0));
        // Engine selector: classic optical behaviour or the modern set.
        // Built with add() rather than a braced list: StringArray has no
        // initializer_list<String> constructor, so a mixed
        // { String, const char* } list relies on its variadic template
        // constructor deduction, which MSVC may reject.
        juce::StringArray engineChoices;
        engineChoices.add(juce::String::fromUTF8("\xc3\x93ptico"));
        engineChoices.add("Moderno");
        layout.add(jzare::choiceParameter("engine", "Engine",
                                          engineChoices, 0));
        // Modern controls.
        layout.add(jzare::floatParameter("threshold", "Threshold",
                                         -60.0f, 0.0f, -18.0f));
        layout.add(jzare::floatParameter("ratio", "Ratio",
                                         1.0f, 20.0f, 4.0f, 4.0f));
        layout.add(jzare::floatParameter("attack", "Attack",
                                         0.1f, 300.0f, 10.0f, 10.0f));
        layout.add(jzare::floatParameter("release", "Release",
                                         10.0f, 2000.0f, 200.0f, 200.0f));
        layout.add(jzare::floatParameter("knee", "Knee", 0.0f, 24.0f, 6.0f));
        layout.add(jzare::floatParameter("mix", "Mix", 0.0f, 100.0f, 100.0f));
        layout.add(jzare::floatParameter("sc_hp", "Sidechain High-Pass",
                                         20.0f, 500.0f, 20.0f, 100.0f));
        layout.add(jzare::floatParameter("link", "Stereo Link",
                                         0.0f, 100.0f, 100.0f));
        layout.add(jzare::floatParameter("lookahead", "Lookahead",
                                         0.0f, 10.0f, 0.0f, 2.0f));
        layout.add(jzare::boolParameter("automakeup", "Auto Makeup", false));
        layout.add(jzare::beginnerModeParameter());
        layout.add(jzare::uiStyleParameter());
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

    double sampleRateHz = 44100.0;
    std::array<ChannelState, 2> channels;

    // Optical ballistics.
    float opticalAttackCoeff = 0.0f;
    float fastReleaseCoeff = 0.0f;
    float slowReleaseCoeff = 0.0f;
    float memoryBuildCoeff = 0.0f;
    float memoryDecayCoeff = 0.0f;
    float opticalGrAttackCoeff = 0.0f;
    float opticalGrReleaseCoeff = 0.0f;

    // Smoothing.
    float makeupCoeff = 0.0f;
    float mixCoeff = 0.0f;
    float delaySmoothingCoeff = 0.0f;
    float smoothedMakeupDb = 0.0f;
    float smoothedMix = 1.0f;
    float smoothedThresholdDb = -18.0f;
    float smoothedRatio = 4.0f;
    float smoothedKneeDb = 6.0f;
    float smoothedScFreqHz = 20.0f;
    float smoothedLink = 1.0f;
    float lastScFreqHz = -1.0f;
    bool parametersSnapped = false;

    // Lookahead delay lines.
    std::vector<float> delayLeft;
    std::vector<float> delayRight;
    int maxDelaySamples = 1;
    int delayWritePos = 0;
    float smoothedDelaySamples = 0.0f;

    // Waveform downsampling accumulators (audio thread only).
    int waveSamplesPerPoint = 128;
    int waveAccumCount = 0;
    float waveAccumInPeak = 0.0f;
    float waveAccumOutPeak = 0.0f;
    float waveAccumGrDb = 0.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(CompProcessor)
};

//==============================================================================
// Chunky hardware knob look: white/silver cap, knurled edge, accent pointer.
class HardwareKnobLookAndFeel : public juce::LookAndFeel_V4
{
public:
    HardwareKnobLookAndFeel() = default;

    void drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height,
                          float sliderPos, float rotaryStartAngle, float rotaryEndAngle,
                          juce::Slider& slider) override
    {
        const float radius = juce::jmin(width, height) * 0.5f - 2.0f;
        const auto centre = juce::Point<float>(x + width * 0.5f, y + height * 0.5f);
        const auto bounds = juce::Rectangle<float>(centre.x - radius, centre.y - radius,
                                                   radius * 2.0f, radius * 2.0f);
        const float alpha = slider.isEnabled() ? 1.0f : 0.45f;

        // Soft drop shadow (Realista only; Minimalista stays flat).
        if (realistic)
        {
            g.setColour(juce::Colour(0xff9db8bc).withAlpha(0.35f * alpha));
            g.fillEllipse(bounds.translated(0.0f, 3.0f));
        }

        // Knurled rim: short radial teeth around the cap (Realista only).
        g.setColour(juce::Colour(0xffc9d4d6).withAlpha(alpha));
        for (int i = 0; realistic && i < 36; ++i)
        {
            const float angle = juce::MathConstants<float>::twoPi
                              * static_cast<float>(i) / 36.0f;
            const auto outer = centre.getPointOnCircumference(radius, angle);
            const auto inner = centre.getPointOnCircumference(radius - 3.5f, angle);
            g.drawLine(inner.x, inner.y, outer.x, outer.y, 1.6f);
        }

        // Cap with a gentle vertical gradient (white hardware finish).
        juce::ColourGradient cap(juce::Colours::white.withAlpha(alpha),
                                 centre.x, bounds.getY(),
                                 juce::Colour(0xffe8f0f1).withAlpha(alpha),
                                 centre.x, bounds.getBottom(), false);
        g.setGradientFill(cap);
        g.fillEllipse(bounds.reduced(2.0f));
        g.setColour(juce::Colour(0xffb9c8ca).withAlpha(alpha));
        g.drawEllipse(bounds.reduced(2.0f), 1.2f);

        // Inner ring in the accent colour.
        g.setColour(accent.withAlpha(0.55f * alpha));
        g.drawEllipse(bounds.reduced(radius * 0.30f), 1.1f);

        // Pointer line from centre towards the value.
        const float angle = rotaryStartAngle
                          + sliderPos * (rotaryEndAngle - rotaryStartAngle);
        const auto pointerOuter = centre.getPointOnCircumference(radius - 5.0f, angle);
        const auto pointerInner = centre.getPointOnCircumference(radius * 0.34f, angle);
        g.setColour(accent.withAlpha(alpha));
        g.drawLine(pointerInner.x, pointerInner.y, pointerOuter.x, pointerOuter.y,
                   juce::jmax(2.0f, radius * 0.07f));
        g.fillEllipse(centre.x - 2.5f, centre.y - 2.5f, 5.0f, 5.0f);
    }

    juce::Colour accent { 0xff00a8b8 };
    bool realistic = false; // Minimalista: flat cap, no shadow/knurling
};

//==============================================================================
// A labelled hardware knob: engraved label on top, tick scale around the
// cap, numeric value readout underneath. Wraps a rotary Slider attached to
// the APVTS; tick marks and text are painted here, the cap by the LnF above.
class HardwareKnob : public juce::Component
{
public:
    HardwareKnob() = default;

    void init(juce::Component& parent, juce::AudioProcessorValueTreeState& apvts,
              const char* id, const juce::String& text, double defaultValue,
              std::function<juce::String(double)> formatter)
    {
        labelText = text;
        formatValue = std::move(formatter);

        slider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        slider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        slider.setRotaryParameters(juce::MathConstants<float>::pi * 1.25f,
                                   juce::MathConstants<float>::pi * 2.75f, true);
        slider.setDoubleClickReturnValue(true, defaultValue);
        slider.setPopupDisplayEnabled(true, true, &parent);
        addAndMakeVisible(slider);
        parent.addAndMakeVisible(*this);

        attachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
            apvts, id, slider);
        refreshValueText();
    }

    void setKnobEnabled(bool shouldBeEnabled)
    {
        if (knobEnabled == shouldBeEnabled)
            return; // called every timer tick; only repaint on change
        knobEnabled = shouldBeEnabled;
        slider.setEnabled(shouldBeEnabled);
        setAlpha(shouldBeEnabled ? 1.0f : 0.38f);
        repaint();
    }

    void setAccent(juce::Colour colour)
    {
        if (accent != colour)
        {
            accent = colour;
            repaint();
        }
    }

    void refreshValueText()
    {
        const auto text = formatValue ? formatValue(slider.getValue())
                                      : juce::String(slider.getValue(), 1);
        if (text != valueText)
        {
            valueText = text;
            repaint();
        }
    }

    void resized() override
    {
        const int labelHeight = 17;
        const int valueHeight = 17;
        const int diameter = juce::jmin(getWidth() - 16,
                                        getHeight() - labelHeight - valueHeight - 8);
        slider.setBounds((getWidth() - diameter) / 2, labelHeight + 4,
                         diameter, diameter);
    }

    void paint(juce::Graphics& g) override
    {
        // Engraved label.
        g.setColour(juce::Colour(0xff2b3a3c));
        g.setFont(juce::Font(12.0f, juce::Font::bold));
        g.drawText(labelText, getLocalBounds().removeFromTop(17),
                   juce::Justification::centred);

        // Tick scale around the cap (11 ticks, longer at the ends/centre).
        const auto sliderBounds = slider.getBounds().toFloat();
        const auto centre = sliderBounds.getCentre();
        const float capRadius = sliderBounds.getWidth() * 0.5f - 2.0f;
        const auto rotary = slider.getRotaryParameters();

        for (int i = 0; i <= 10; ++i)
        {
            const float proportion = static_cast<float>(i) / 10.0f;
            const float angle = rotary.startAngleRadians
                + proportion * (rotary.endAngleRadians - rotary.startAngleRadians);
            const bool major = (i == 0 || i == 5 || i == 10);
            const auto outer = centre.getPointOnCircumference(capRadius + 7.0f, angle);
            const auto inner = centre.getPointOnCircumference(
                capRadius + (major ? 2.5f : 4.5f), angle);
            g.setColour(major ? accent.withAlpha(0.85f)
                              : juce::Colour(0xff9fb4b7));
            g.drawLine(inner.x, inner.y, outer.x, outer.y, major ? 1.8f : 1.2f);
        }

        // Value readout in a small engraved window.
        auto valueArea = getLocalBounds().removeFromBottom(17)
                             .withSizeKeepingCentre(juce::jmin(getWidth(), 84), 16);
        g.setColour(juce::Colour(0xfff2f7f7));
        g.fillRoundedRectangle(valueArea.toFloat(), 4.0f);
        g.setColour(juce::Colour(0xffcfdcde));
        g.drawRoundedRectangle(valueArea.toFloat().reduced(0.5f), 4.0f, 1.0f);
        g.setColour(juce::Colour(0xff2b3a3c));
        g.setFont(juce::Font(11.5f, juce::Font::bold));
        g.drawText(valueText, valueArea, juce::Justification::centred);
    }

private:
    juce::Slider slider;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> attachment;
    juce::String labelText;
    juce::String valueText;
    std::function<juce::String(double)> formatValue;
    juce::Colour accent { 0xff00a8b8 };
    bool knobEnabled = true;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(HardwareKnob)
};

//==============================================================================
// Hardware toggle switch: white plate, vertical slot, chunky lever that
// points up (on) or down (off), option labels engraved on the plate.
// State is synced from the parameter by the editor; clicks write back
// through the onToggle callback.
class HardwareToggle : public juce::ToggleButton
{
public:
    HardwareToggle() = default;

    juce::String titleText;
    juce::String onText;    // lever up
    juce::String offText;   // lever down
    juce::Colour accent { 0xff00a8b8 };
    std::function<void(bool)> onToggle;

    void setAccent(juce::Colour colour)
    {
        if (accent != colour)
        {
            accent = colour;
            repaint();
        }
    }

    void clicked() override
    {
        if (onToggle)
            onToggle(getToggleState());
    }

    void paintButton(juce::Graphics& g, bool highlighted, bool) override
    {
        const float alpha = isEnabled() ? 1.0f : 0.38f;
        auto bounds = getLocalBounds().toFloat();

        // Title above the plate.
        g.setColour(juce::Colour(0xff2b3a3c).withAlpha(alpha));
        g.setFont(juce::Font(12.0f, juce::Font::bold));
        g.drawText(titleText, bounds.removeFromTop(17.0f),
                   juce::Justification::centred);

        // Plate.
        auto plate = bounds.reduced(4.0f, 2.0f);
        juce::ColourGradient plateGradient(
            juce::Colours::white.withAlpha(alpha), plate.getCentreX(), plate.getY(),
            juce::Colour(0xffe9f1f2).withAlpha(alpha), plate.getCentreX(),
            plate.getBottom(), false);
        g.setGradientFill(plateGradient);
        g.fillRoundedRectangle(plate, 10.0f);
        g.setColour((highlighted && isEnabled() ? accent
                                                : juce::Colour(0xffb9c8ca))
                        .withAlpha(alpha));
        g.drawRoundedRectangle(plate.reduced(0.6f), 10.0f, 1.3f);

        const bool on = getToggleState();
        const float centreX = plate.getCentreX();

        // Option labels, the active one in accent.
        g.setFont(juce::Font(11.5f, juce::Font::bold));
        g.setColour((on ? accent : juce::Colour(0xff8aa0a3)).withAlpha(alpha));
        g.drawText(onText,
                   juce::Rectangle<float>(plate.getX(), plate.getY() + 5.0f,
                                          plate.getWidth(), 15.0f),
                   juce::Justification::centred);
        g.setColour((!on ? accent : juce::Colour(0xff8aa0a3)).withAlpha(alpha));
        g.drawText(offText,
                   juce::Rectangle<float>(plate.getX(), plate.getBottom() - 20.0f,
                                          plate.getWidth(), 15.0f),
                   juce::Justification::centred);

        // Slot.
        const float slotTop = plate.getY() + 24.0f;
        const float slotBottom = plate.getBottom() - 24.0f;
        auto slot = juce::Rectangle<float>(centreX - 7.0f, slotTop,
                                           14.0f, slotBottom - slotTop);
        g.setColour(juce::Colour(0xffd7e2e3).withAlpha(alpha));
        g.fillRoundedRectangle(slot, 7.0f);
        g.setColour(juce::Colour(0xffb9c8ca).withAlpha(alpha));
        g.drawRoundedRectangle(slot.reduced(0.5f), 7.0f, 1.0f);

        // Lever: chunky bat handle pointing up or down from the pivot.
        const float pivotY = plate.getCentreY();
        const float leverLength = (slotBottom - slotTop) * 0.5f - 4.0f;
        const float tipY = on ? pivotY - leverLength : pivotY + leverLength;
        g.setColour(juce::Colour(0xff9db8bc).withAlpha(0.5f * alpha));
        g.drawLine(centreX + 1.5f, pivotY + 2.0f, centreX + 1.5f, tipY + 2.0f, 7.0f);
        juce::ColourGradient leverGradient(
            juce::Colours::white.withAlpha(alpha), centreX - 5.0f, pivotY,
            juce::Colour(0xffcfdcde).withAlpha(alpha), centreX + 5.0f, pivotY, false);
        g.setGradientFill(leverGradient);
        juce::Path lever;
        lever.addRoundedRectangle(centreX - 5.0f, juce::jmin(pivotY, tipY),
                                  10.0f, std::abs(tipY - pivotY) + 6.0f, 5.0f);
        g.fillPath(lever);
        g.setColour(juce::Colour(0xffa9bcbe).withAlpha(alpha));
        g.strokePath(lever, juce::PathStrokeType(1.0f));

        // Pivot nut with accent centre.
        g.setColour(juce::Colour(0xffe8f0f1).withAlpha(alpha));
        g.fillEllipse(centreX - 8.0f, pivotY - 8.0f, 16.0f, 16.0f);
        g.setColour(juce::Colour(0xffa9bcbe).withAlpha(alpha));
        g.drawEllipse(centreX - 8.0f, pivotY - 8.0f, 16.0f, 16.0f, 1.1f);
        g.setColour(accent.withAlpha(alpha));
        g.fillEllipse(centreX - 3.0f, pivotY - 3.0f, 6.0f, 6.0f);

        // Indicator lamp next to the active label.
        const float lampY = on ? plate.getY() + 12.5f : plate.getBottom() - 12.5f;
        const float lampX = plate.getRight() - 16.0f;
        g.setColour(accent.withAlpha(0.25f * alpha));
        g.fillEllipse(lampX - 6.0f, lampY - 6.0f, 12.0f, 12.0f);
        g.setColour(accent.withAlpha(alpha));
        g.fillEllipse(lampX - 3.0f, lampY - 3.0f, 6.0f, 6.0f);
    }

private:
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(HardwareToggle)
};

//==============================================================================
// Big VU-style gain-reduction meter: white face, accent needle resting at
// 0 dB on the right and swinging left as reduction increases, printed
// scale markings, pivot cap and a small active lamp. Needle motion is a
// lightly damped spring, ticked by the editor timer.
class VuMeter : public juce::Component
{
public:
    VuMeter() = default;

    void setTarget(float gainReductionDbValue, juce::Colour accentColour,
                   bool powered)
    {
        targetDb = juce::jlimit(-20.0f, 0.0f, gainReductionDbValue);
        accent = accentColour;
        isPowered = powered;
    }

    // Called at ~30 Hz by the editor.
    void tick()
    {
        const float stiffness = 0.16f;
        const float damping = 0.72f;
        needleVelocity += (targetDb - needleDb) * stiffness;
        needleVelocity *= damping;
        needleDb += needleVelocity;
        needleDb = juce::jlimit(-21.0f, 0.6f, needleDb);
        repaint();
    }

    void paint(juce::Graphics& g) override
    {
        auto bounds = getLocalBounds().toFloat();

        // Bezel.
        juce::ColourGradient bezel(juce::Colours::white, bounds.getCentreX(),
                                   bounds.getY(),
                                   juce::Colour(0xffe4eeee), bounds.getCentreX(),
                                   bounds.getBottom(), false);
        g.setGradientFill(bezel);
        g.fillRoundedRectangle(bounds, 14.0f);
        g.setColour(juce::Colour(0xffa9bcbe));
        g.drawRoundedRectangle(bounds.reduced(0.7f), 14.0f, 1.6f);

        // Face.
        auto face = bounds.reduced(10.0f);
        juce::ColourGradient faceGradient(juce::Colour(0xfffdfefe),
                                          face.getCentreX(), face.getY(),
                                          juce::Colour(0xfff0f6f6),
                                          face.getCentreX(), face.getBottom(),
                                          false);
        g.setGradientFill(faceGradient);
        g.fillRoundedRectangle(face, 9.0f);
        g.setColour(accent.withAlpha(0.65f));
        g.drawRoundedRectangle(face.reduced(0.6f), 9.0f, 1.2f);

        // Needle geometry: pivot below centre, swing -44..+44 degrees.
        const auto pivot = juce::Point<float>(face.getCentreX(),
                                              face.getBottom() - 26.0f);
        const float scaleRadius = juce::jmin(face.getWidth() * 0.42f,
                                             face.getHeight() - 58.0f);
        const float maxAngle = juce::MathConstants<float>::pi * 0.245f;

        auto angleForDb = [maxAngle](float grDb)
        {
            // Square-root scale expands the first few dB, like a real VU.
            const float proportion = std::sqrt(juce::jlimit(0.0f, 1.0f,
                                                            -grDb / 20.0f));
            return maxAngle * (1.0f - 2.0f * proportion);
        };

        // Scale arc.
        juce::Path arc;
        arc.addCentredArc(pivot.x, pivot.y, scaleRadius, scaleRadius, 0.0f,
                          angleForDb(-20.0f), angleForDb(0.0f), true);
        g.setColour(juce::Colour(0xffb9c8ca));
        g.strokePath(arc, juce::PathStrokeType(1.4f));

        // Deep-reduction zone highlighted in accent.
        juce::Path zone;
        zone.addCentredArc(pivot.x, pivot.y, scaleRadius, scaleRadius, 0.0f,
                           angleForDb(-20.0f), angleForDb(-10.0f), true);
        g.setColour(accent.withAlpha(0.75f));
        g.strokePath(zone, juce::PathStrokeType(3.2f));

        // Ticks and numbers: 0 1 2 3 5 7 10 15 20.
        const float tickValues[] = { 0.0f, -1.0f, -2.0f, -3.0f, -5.0f,
                                     -7.0f, -10.0f, -15.0f, -20.0f };
        g.setFont(juce::Font(12.5f, juce::Font::bold));
        for (float tickDb : tickValues)
        {
            const float angle = angleForDb(tickDb);
            const auto outer = pivot.getPointOnCircumference(scaleRadius + 5.0f, angle);
            const auto inner = pivot.getPointOnCircumference(scaleRadius - 5.0f, angle);
            g.setColour(tickDb <= -10.0f ? accent : juce::Colour(0xff5a6d70));
            g.drawLine(inner.x, inner.y, outer.x, outer.y, 1.7f);

            const auto labelPos = pivot.getPointOnCircumference(scaleRadius + 17.0f,
                                                                angle);
            g.setColour(juce::Colour(0xff2b3a3c));
            g.drawText(juce::String(static_cast<int>(-tickDb)),
                       juce::Rectangle<float>(labelPos.x - 14.0f, labelPos.y - 8.0f,
                                              28.0f, 16.0f),
                       juce::Justification::centred);
        }

        // Face text.
        g.setColour(accent);
        g.setFont(juce::Font(17.0f, juce::Font::bold));
        g.drawText("JZARE",
                   juce::Rectangle<float>(face.getX(), face.getY() + 46.0f,
                                          face.getWidth(), 22.0f),
                   juce::Justification::centred);
        g.setColour(juce::Colour(0xff7b8f92));
        g.setFont(juce::Font(11.0f, juce::Font::bold));
        g.drawText(juce::String::fromUTF8("REDUCCI\xc3\x93N DE GANANCIA  -dB"),
                   juce::Rectangle<float>(face.getX(), face.getY() + 68.0f,
                                          face.getWidth(), 16.0f),
                   juce::Justification::centred);

        // Needle with counterweight tail.
        const float needleAngle = angleForDb(juce::jlimit(-20.0f, 0.0f, needleDb));
        const auto tip = pivot.getPointOnCircumference(scaleRadius + 2.0f, needleAngle);
        const auto tail = pivot.getPointOnCircumference(16.0f,
                                                        needleAngle
                                                            + juce::MathConstants<float>::pi);
        g.setColour(juce::Colour(0xff9db8bc).withAlpha(0.45f));
        g.drawLine(tail.x + 1.5f, tail.y + 1.5f, tip.x + 1.5f, tip.y + 1.5f, 2.4f);
        g.setColour(accent);
        g.drawLine(tail.x, tail.y, tip.x, tip.y, 2.4f);

        // Pivot cap.
        g.setColour(juce::Colours::white);
        g.fillEllipse(pivot.x - 11.0f, pivot.y - 11.0f, 22.0f, 22.0f);
        g.setColour(juce::Colour(0xffa9bcbe));
        g.drawEllipse(pivot.x - 11.0f, pivot.y - 11.0f, 22.0f, 22.0f, 1.3f);
        g.setColour(accent);
        g.fillEllipse(pivot.x - 4.0f, pivot.y - 4.0f, 8.0f, 8.0f);

        // Numeric readout and active lamp along the bottom of the face.
        g.setColour(juce::Colour(0xff2b3a3c));
        g.setFont(juce::Font(13.0f, juce::Font::bold));
        g.drawText(juce::String(targetDb, 1) + " dB",
                   juce::Rectangle<float>(face.getX() + 14.0f,
                                          face.getBottom() - 24.0f, 80.0f, 18.0f),
                   juce::Justification::centredLeft);

        const bool active = isPowered && targetDb < -0.5f;
        const float lampX = face.getRight() - 30.0f;
        const float lampY = face.getBottom() - 15.0f;
        if (active)
        {
            g.setColour(accent.withAlpha(0.28f));
            g.fillEllipse(lampX - 8.0f, lampY - 8.0f, 16.0f, 16.0f);
        }
        g.setColour(active ? accent : juce::Colour(0xffcfdcde));
        g.fillEllipse(lampX - 4.5f, lampY - 4.5f, 9.0f, 9.0f);
        g.setColour(juce::Colour(0xffa9bcbe));
        g.drawEllipse(lampX - 4.5f, lampY - 4.5f, 9.0f, 9.0f, 1.0f);
    }

private:
    float targetDb = 0.0f;
    float needleDb = 0.0f;
    float needleVelocity = 0.0f;
    bool isPowered = true;
    juce::Colour accent { 0xff00a8b8 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VuMeter)
};

//==============================================================================
// Input / output horizontal bar meters with peak-hold ticks and scale.
class LevelBars : public juce::Component
{
public:
    LevelBars() = default;

    void setLevels(float inDb, float outDb, float inPeakDb, float outPeakDb,
                   juce::Colour accentColour)
    {
        inputDb = inDb;
        outputDb = outDb;
        inputPeakDb = inPeakDb;
        outputPeakDb = outPeakDb;
        accent = accentColour;
        repaint();
    }

    void paint(juce::Graphics& g) override
    {
        auto bounds = getLocalBounds().toFloat();
        g.setColour(juce::Colours::white);
        g.fillRoundedRectangle(bounds, 10.0f);
        g.setColour(juce::Colour(0xffcfdcde));
        g.drawRoundedRectangle(bounds.reduced(0.6f), 10.0f, 1.1f);

        auto inner = bounds.reduced(14.0f, 10.0f);
        auto scaleArea = inner.removeFromBottom(15.0f);
        const float rowHeight = inner.getHeight() * 0.5f;

        drawBar(g, inner.removeFromTop(rowHeight), "IN", inputDb, inputPeakDb);
        drawBar(g, inner, "OUT", outputDb, outputPeakDb);

        // Scale numbers under the bars, aligned with the bar track.
        const float trackX = bounds.getX() + 14.0f + 38.0f;
        const float trackWidth = bounds.getWidth() - 28.0f - 38.0f - 44.0f;
        const float scaleValues[] = { -40.0f, -20.0f, -12.0f, -6.0f, -3.0f, 0.0f };
        g.setFont(juce::Font(10.0f));
        g.setColour(juce::Colour(0xff8aa0a3));
        for (float value : scaleValues)
        {
            const float x = trackX + proportionForDb(value) * trackWidth;
            g.drawText(juce::String(static_cast<int>(value)),
                       juce::Rectangle<float>(x - 14.0f, scaleArea.getY(),
                                              28.0f, scaleArea.getHeight()),
                       juce::Justification::centred);
        }
    }

private:
    static float proportionForDb(float db)
    {
        return juce::jlimit(0.0f, 1.0f, (db + 60.0f) / 60.0f);
    }

    void drawBar(juce::Graphics& g, juce::Rectangle<float> row,
                 const juce::String& name, float levelDb, float peakDb)
    {
        g.setColour(juce::Colour(0xff2b3a3c));
        g.setFont(juce::Font(11.5f, juce::Font::bold));
        g.drawText(name, row.removeFromLeft(38.0f), juce::Justification::centredLeft);

        auto readout = row.removeFromRight(44.0f);
        auto track = row.reduced(0.0f, row.getHeight() * 0.5f - 6.0f);

        g.setColour(juce::Colour(0xfff0f6f6));
        g.fillRoundedRectangle(track, 5.0f);
        g.setColour(juce::Colour(0xffcfdcde));
        g.drawRoundedRectangle(track.reduced(0.5f), 5.0f, 1.0f);

        // Segment ticks every 6 dB.
        for (float db = -54.0f; db < 0.0f; db += 6.0f)
        {
            const float x = track.getX() + proportionForDb(db) * track.getWidth();
            g.setColour(juce::Colour(0xffd7e2e3));
            g.drawLine(x, track.getY() + 2.0f, x, track.getBottom() - 2.0f, 1.0f);
        }

        const float fillWidth = proportionForDb(levelDb) * track.getWidth();
        if (fillWidth > 2.0f)
        {
            auto fill = track.withWidth(fillWidth);
            juce::ColourGradient fillGradient(accent.withAlpha(0.35f),
                                              fill.getX(), fill.getCentreY(),
                                              accent, fill.getRight(),
                                              fill.getCentreY(), false);
            g.setGradientFill(fillGradient);
            g.fillRoundedRectangle(fill, 5.0f);
        }

        // Peak-hold tick.
        const float peakX = track.getX()
                          + proportionForDb(peakDb) * track.getWidth();
        g.setColour(accent);
        g.drawLine(peakX, track.getY() + 1.0f, peakX, track.getBottom() - 1.0f, 2.0f);

        g.setColour(juce::Colour(0xff2b3a3c));
        g.setFont(juce::Font(11.0f, juce::Font::bold));
        g.drawText(levelDb <= -59.5f ? juce::String("-inf")
                                     : juce::String(levelDb, 1),
                   readout, juce::Justification::centredRight);
    }

    float inputDb = -60.0f;
    float outputDb = -60.0f;
    float inputPeakDb = -60.0f;
    float outputPeakDb = -60.0f;
    juce::Colour accent { 0xff00a8b8 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(LevelBars)
};

//==============================================================================
// Big plain-language knob for Principiante mode: large title, chunky cap
// (drawn by the editor's hardware look-and-feel), value readout and a
// one-line hint in simple Spanish. It is a macro control: the editor's
// onChange callback writes the real parameter(s) behind it, and
// setValueFromParam() reflects parameter changes (presets, host
// automation, Advanced-mode edits) back onto the knob.
class BeginnerKnob : public juce::Component
{
public:
    BeginnerKnob() = default;

    std::function<void(double)> onChange;

    void init(juce::Component& parent, const juce::String& title,
              const juce::String& hint, double minValue, double maxValue,
              std::function<juce::String(double)> formatter)
    {
        formatValue = std::move(formatter);

        titleLabel.setText(title, juce::dontSendNotification);
        titleLabel.setFont(juce::Font(20.0f, juce::Font::bold));
        titleLabel.setColour(juce::Label::textColourId, juce::Colour(0xff2b3a3c));
        titleLabel.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(titleLabel);

        hintLabel.setText(hint, juce::dontSendNotification);
        hintLabel.setFont(juce::Font(12.5f));
        hintLabel.setColour(juce::Label::textColourId, juce::Colour(0xff7b8f92));
        hintLabel.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(hintLabel);

        valueLabel.setFont(juce::Font(16.0f, juce::Font::bold));
        valueLabel.setColour(juce::Label::textColourId, accent);
        valueLabel.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(valueLabel);

        slider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        slider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        slider.setRotaryParameters(juce::MathConstants<float>::pi * 1.25f,
                                   juce::MathConstants<float>::pi * 2.75f, true);
        slider.setRange(minValue, maxValue, 0.01);
        slider.onValueChange = [this]
        {
            refreshValueText();
            if (onChange)
                onChange(slider.getValue());
        };
        slider.onDragStart = [this] { dragging = true; };
        slider.onDragEnd = [this] { dragging = false; };
        addAndMakeVisible(slider);

        parent.addAndMakeVisible(*this);
        refreshValueText();
    }

    // Reflect the real parameter value without firing onChange, and never
    // fight the user's hand while the knob is being dragged.
    void setValueFromParam(double value)
    {
        if (!dragging)
            slider.setValue(value, juce::dontSendNotification);
        refreshValueText();
    }

    void setAccent(juce::Colour colour)
    {
        if (accent != colour)
        {
            accent = colour;
            valueLabel.setColour(juce::Label::textColourId, accent);
            repaint();
        }
    }

    void resized() override
    {
        auto area = getLocalBounds();
        titleLabel.setBounds(area.removeFromTop(30));
        hintLabel.setBounds(area.removeFromBottom(38));
        valueLabel.setBounds(area.removeFromBottom(26));
        const int diameter = juce::jmin(area.getWidth() - 16, area.getHeight());
        slider.setBounds(area.withSizeKeepingCentre(diameter, diameter));
    }

private:
    void refreshValueText()
    {
        const auto text = formatValue ? formatValue(slider.getValue())
                                      : juce::String(slider.getValue(), 0);
        if (text != valueLabel.getText())
            valueLabel.setText(text, juce::dontSendNotification);
    }

    juce::Slider slider;
    juce::Label titleLabel, hintLabel, valueLabel;
    std::function<juce::String(double)> formatValue;
    juce::Colour accent { 0xff00a8b8 };
    bool dragging = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(BeginnerKnob)
};

//==============================================================================
// Real-time scrolling waveform: input peak history (light grey) with the
// output peak history (accent) overlaid, the area between them tinted to
// show what the compressor removed, a dashed Threshold line (both
// polarities), a gain-reduction trace along the top and a dB grid.
// Reads the processor's lock-free ring; repainted by the editor timer
// at ~30 Hz in both Principiante and Avanzado modes.
class WaveformView : public juce::Component
{
public:
    WaveformView() = default;

    void setSource(CompProcessor& processor) { comp = &processor; }

    void setAccent(juce::Colour colour)
    {
        if (accent != colour)
        {
            accent = colour;
            repaint();
        }
    }

    void setRealistic(bool shouldBeRealistic)
    {
        if (realistic != shouldBeRealistic)
        {
            realistic = shouldBeRealistic;
            repaint();
        }
    }

    // Effective threshold in dB (modern Threshold, or the optical
    // equivalent derived from Peak Reduction by the editor).
    void setThresholdDb(float db) { thresholdDb = db; }

    void paint(juce::Graphics& g) override
    {
        auto bounds = getLocalBounds().toFloat();

        // Card: flat white in Minimalista, shaded hardware window in
        // Realista.
        if (realistic)
        {
            juce::ColourGradient card(juce::Colours::white, bounds.getCentreX(),
                                      bounds.getY(),
                                      juce::Colour(0xffe9f1f2), bounds.getCentreX(),
                                      bounds.getBottom(), false);
            g.setGradientFill(card);
        }
        else
        {
            g.setColour(juce::Colours::white);
        }
        g.fillRoundedRectangle(bounds, 10.0f);
        g.setColour(accent.withAlpha(realistic ? 0.55f : 0.35f));
        g.drawRoundedRectangle(bounds.reduced(0.6f), 10.0f, 1.1f);
        if (realistic)
        {
            g.setColour(juce::Colour(0xffd7e2e3));
            g.drawRoundedRectangle(bounds.reduced(4.0f), 7.0f, 1.0f);
        }

        // Title + legend.
        g.setColour(juce::Colour(0xff2b3a3c));
        g.setFont(juce::Font(11.5f, juce::Font::bold));
        g.drawText("FORMA DE ONDA EN TIEMPO REAL",
                   juce::Rectangle<float>(bounds.getX() + 12.0f, bounds.getY() + 3.0f,
                                          260.0f, 16.0f),
                   juce::Justification::centredLeft);
        g.setFont(juce::Font(10.5f, juce::Font::bold));
        float legendX = bounds.getRight() - 330.0f;
        auto legend = [&g, &legendX, &bounds](juce::Colour colour,
                                           const juce::String& text)
        {
            g.setColour(colour);
            g.fillRoundedRectangle(legendX, bounds.getY() + 7.0f, 14.0f, 8.0f, 2.0f);
            g.setColour(juce::Colour(0xff5a6d70));
            g.drawText(text,
                       juce::Rectangle<float>(legendX + 18.0f, bounds.getY() + 3.0f,
                                              76.0f, 16.0f),
                       juce::Justification::centredLeft);
            legendX += 96.0f;
        };
        legend(juce::Colour(0xffb9c8ca), "Entrada");
        legend(accent, "Salida");
        legend(juce::Colour(0xffff6b6b).withAlpha(0.55f),
               juce::String::fromUTF8("Reducci\xc3\xb3" "n"));

        // Plot area: dB labels on the left, GR band along the top.
        auto plot = bounds.reduced(38.0f, 0.0f);
        plot.removeFromTop(21.0f);
        plot.removeFromBottom(6.0f);
        plot.setX(bounds.getX() + 38.0f);
        plot.setWidth(bounds.getWidth() - 38.0f - 10.0f);
        const float grBandHeight = 15.0f;
        auto waveArea = plot.withTrimmedTop(grBandHeight + 3.0f);
        const float centreY = waveArea.getCentreY();
        const float halfHeight = waveArea.getHeight() * 0.5f;

        auto yForDb = [centreY, halfHeight](float db, float sign)
        {
            // 0 dB at the edge, -48 dB floor at the centre line.
            const float norm = juce::jlimit(0.0f, 1.0f, (db + 48.0f) / 48.0f);
            return centreY - sign * norm * halfHeight;
        };
        auto dbForPeak = [](float peak)
        {
            return 20.0f * std::log10(juce::jmax(1.0e-6f, peak));
        };

        // dB gridlines (both polarities) with labels on the left.
        const float gridDb[] = { 0.0f, -6.0f, -12.0f, -24.0f };
        g.setFont(juce::Font(9.5f));
        for (float db : gridDb)
        {
            for (float sign : { 1.0f, -1.0f })
            {
                const float y = yForDb(db, sign);
                g.setColour(juce::Colour(0xffd7e2e3).withAlpha(db == 0.0f ? 0.9f : 0.55f));
                g.drawLine(plot.getX(), y, plot.getRight(), y, 1.0f);
            }
            g.setColour(juce::Colour(0xff8aa0a3));
            g.drawText(juce::String(static_cast<int>(db)),
                       juce::Rectangle<float>(bounds.getX() + 4.0f,
                                              yForDb(db, 1.0f) - 7.0f, 30.0f, 14.0f),
                       juce::Justification::centredRight);
        }
        g.setColour(juce::Colour(0xffb9c8ca));
        g.drawLine(plot.getX(), centreY, plot.getRight(), centreY, 1.0f);

        if (comp == nullptr)
            return;

        // Snapshot the ring (atomics only, never locks the audio thread).
        const unsigned int writeIndex =
            comp->waveWriteIndex.load(std::memory_order_acquire);
        const int pointsToShow = juce::jmin(CompProcessor::waveCapacity,
                                            juce::jmax(128, static_cast<int>(plot.getWidth())));
        const int available = writeIndex < static_cast<unsigned int>(pointsToShow)
                                  ? static_cast<int>(writeIndex) : pointsToShow;
        if (available < 2)
            return;
        const float stepX = plot.getWidth() / static_cast<float>(pointsToShow - 1);
        const float startX = plot.getRight()
                           - stepX * static_cast<float>(available - 1);

        auto pointAt = [this, writeIndex, available](int i, int which)
        {
            const unsigned int index = writeIndex
                                     - static_cast<unsigned int>(available)
                                     + static_cast<unsigned int>(i);
            const auto slot = static_cast<size_t>(index % CompProcessor::waveCapacity);
            if (which == 0)
                return comp->waveInputPeak[slot].load(std::memory_order_relaxed);
            if (which == 1)
                return comp->waveOutputPeak[slot].load(std::memory_order_relaxed);
            return comp->waveGainReductionDb[slot].load(std::memory_order_relaxed);
        };

        // Gain-reduction trace in the top band (0 dB at its top edge,
        // -20 dB at its bottom), filled down from the top.
        {
            juce::Path grPath;
            grPath.startNewSubPath(startX, plot.getY());
            for (int i = 0; i < available; ++i)
            {
                const float gr = juce::jlimit(-20.0f, 0.0f, pointAt(i, 2));
                const float y = plot.getY() + (-gr / 20.0f) * grBandHeight;
                grPath.lineTo(startX + stepX * static_cast<float>(i), y);
            }
            grPath.lineTo(plot.getRight(), plot.getY());
            grPath.closeSubPath();
            g.setColour(juce::Colour(0xffff6b6b).withAlpha(0.30f));
            g.fillPath(grPath);
            g.setColour(juce::Colour(0xffff6b6b).withAlpha(0.8f));
            g.strokePath(grPath, juce::PathStrokeType(1.0f));
            g.setFont(juce::Font(9.5f, juce::Font::bold));
            g.setColour(juce::Colour(0xffc94f4f));
            g.drawText("GR", juce::Rectangle<float>(bounds.getX() + 4.0f,
                                                    plot.getY() - 1.0f, 30.0f, 14.0f),
                       juce::Justification::centredRight);
        }

        // Mirrored filled waveform path for one peak series.
        auto waveformPath = [&](int which)
        {
            juce::Path path;
            for (int i = 0; i < available; ++i)
            {
                const float x = startX + stepX * static_cast<float>(i);
                const float y = yForDb(dbForPeak(pointAt(i, which)), 1.0f);
                if (i == 0)
                    path.startNewSubPath(x, y);
                else
                    path.lineTo(x, y);
            }
            for (int i = available - 1; i >= 0; --i)
            {
                const float x = startX + stepX * static_cast<float>(i);
                path.lineTo(x, yForDb(dbForPeak(pointAt(i, which)), -1.0f));
            }
            path.closeSubPath();
            return path;
        };

        // Input first (light grey), then the removed area between input
        // and output peaks (upper and lower), then output on top.
        g.setColour(juce::Colour(0xffb9c8ca).withAlpha(0.45f));
        g.fillPath(waveformPath(0));

        for (float sign : { 1.0f, -1.0f })
        {
            juce::Path removed;
            for (int i = 0; i < available; ++i)
            {
                const float x = startX + stepX * static_cast<float>(i);
                const float y = yForDb(dbForPeak(pointAt(i, 0)), sign);
                if (i == 0)
                    removed.startNewSubPath(x, y);
                else
                    removed.lineTo(x, y);
            }
            for (int i = available - 1; i >= 0; --i)
            {
                const float x = startX + stepX * static_cast<float>(i);
                removed.lineTo(x, yForDb(dbForPeak(pointAt(i, 1)), sign));
            }
            removed.closeSubPath();
            g.setColour(juce::Colour(0xffff6b6b).withAlpha(0.28f));
            g.fillPath(removed);
        }

        const auto outputPath = waveformPath(1);
        g.setColour(accent.withAlpha(0.55f));
        g.fillPath(outputPath);
        g.setColour(accent.withAlpha(0.9f));
        g.strokePath(outputPath, juce::PathStrokeType(1.1f));

        // Dashed Threshold lines (both polarities) with label + value.
        const float thrDb = juce::jlimit(-48.0f, 6.0f, thresholdDb);
        const float dashLengths[] = { 6.0f, 4.0f };
        for (float sign : { 1.0f, -1.0f })
        {
            const float y = yForDb(thrDb, sign);
            juce::Path line;
            line.startNewSubPath(plot.getX(), y);
            line.lineTo(plot.getRight(), y);
            juce::Path dashed;
            juce::PathStrokeType(1.3f).createDashedStroke(
                dashed, line, dashLengths, 2);
            g.setColour(juce::Colour(0xffc94f4f).withAlpha(0.85f));
            g.fillPath(dashed);
        }
        g.setFont(juce::Font(10.0f, juce::Font::bold));
        g.setColour(juce::Colour(0xffc94f4f));
        g.drawText("Threshold " + juce::String(thresholdDb, 1) + " dB",
                   juce::Rectangle<float>(plot.getRight() - 150.0f,
                                          yForDb(thrDb, 1.0f) - 16.0f,
                                          146.0f, 14.0f),
                   juce::Justification::centredRight);
    }

private:
    CompProcessor* comp = nullptr;
    juce::Colour accent { 0xff00a8b8 };
    float thresholdDb = -18.0f;
    bool realistic = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(WaveformView)
};

//==============================================================================
class CompEditor : public jzare::EditorBase
{
public:
    explicit CompEditor(CompProcessor& processor)
        : jzare::EditorBase(processor, "JZARE COMP",
                            juce::String::fromUTF8(
                                "Compresor \xc3\xb3ptico / moderno  |  Jzare Pack 1.5.0")),
          comp(processor)
    {
        knobLookAndFeel.accent = accent();

        addAndMakeVisible(vuMeter);
        addAndMakeVisible(levelBars);
        // Advanced-mode waveform (the Principiante panel covers it and
        // shows its own copy, so it is visible in both modes).
        waveformView.setSource(comp);
        waveformView.setAccent(accent());
        addAndMakeVisible(waveformView);

        auto dbText = [](double v) { return juce::String(v, 1) + " dB"; };
        auto percentText = [](double v)
        {
            return juce::String(static_cast<int>(std::round(v))) + " %";
        };

        // Modern compression section.
        thresholdKnob.init(*this, comp.parameters, "threshold", "UMBRAL", -18.0, dbText);
        ratioKnob.init(*this, comp.parameters, "ratio", "RATIO", 4.0,
                       [](double v) { return juce::String(v, 1) + " : 1"; });
        attackKnob.init(*this, comp.parameters, "attack", "ATAQUE", 10.0,
                        [](double v)
                        {
                            return (v < 10.0 ? juce::String(v, 1)
                                             : juce::String(static_cast<int>(std::round(v))))
                                 + " ms";
                        });
        releaseKnob.init(*this, comp.parameters, "release",
                         juce::String::fromUTF8("LIBERACI\xc3\x93N"), 200.0,
                         [](double v)
                         {
                             return v >= 1000.0
                                 ? juce::String(v / 1000.0, 2) + " s"
                                 : juce::String(static_cast<int>(std::round(v))) + " ms";
                         });
        kneeKnob.init(*this, comp.parameters, "knee", "RODILLA", 6.0, dbText);
        scKnob.init(*this, comp.parameters, "sc_hp", "FILTRO SC", 20.0,
                    [](double v)
                    {
                        return juce::String(static_cast<int>(std::round(v))) + " Hz";
                    });
        linkKnob.init(*this, comp.parameters, "link", "ENLACE", 100.0, percentText);
        lookaheadKnob.init(*this, comp.parameters, "lookahead", "LOOKAHEAD", 0.0,
                           [](double v) { return juce::String(v, 1) + " ms"; });

        // Output / classic optical section.
        gainKnob.init(*this, comp.parameters, "gain", "GANANCIA", 0.0, dbText);
        peakKnob.init(*this, comp.parameters, "peak",
                      juce::String::fromUTF8("REDUCCI\xc3\x93N"), 30.0,
                      [](double v)
                      {
                          return juce::String(static_cast<int>(std::round(v)));
                      });
        mixKnob.init(*this, comp.parameters, "mix", "MEZCLA", 100.0, percentText);

        for (auto* knob : allKnobs())
        {
            knob->setAccent(accent());
            // The chunky cap is drawn by our own look-and-feel; the
            // slider is the knob's child, so style it through the knob.
            knob->setLookAndFeel(&knobLookAndFeel);
        }

        // Toggle switches.
        setupToggle(modeToggle, "MODO", "MODERNO",
                    juce::String::fromUTF8("\xc3\x93PTICO"), "engine");
        setupToggle(compLimitToggle,
                    juce::String::fromUTF8("COMPRESI\xc3\x93N"),
                    "LIMITADOR", "COMPRESOR", "mode");
        setupToggle(autoMakeupToggle, "AUTO MAKEUP", "ON", "OFF", "automakeup");

        setupBeginnerPanel();

        syncFromParameters();
        initSize(1060, 740);
        applyUiMode();
        applyUiStyle();
    }

    ~CompEditor() override
    {
        for (auto* knob : allKnobs())
            knob->setLookAndFeel(nullptr);
        for (auto* knob : allBeginnerKnobs())
            knob->setLookAndFeel(nullptr);
    }

    // Principiante shows the beginner panel over the content area;
    // Avanzado hides it and the full hardware panel is untouched.
    // Switching only changes visibility: no setting is lost.
    void onUiModeChanged(bool beginner) override
    {
        beginnerPanel.accent = accent();
        beginnerPanel.setVisible(beginner);
        if (beginner)
            syncBeginnerKnobs();
        repaint();
    }

    void onUiStyleChanged(bool realistic) override
    {
        knobLookAndFeel.realistic = realistic;
        waveformView.setRealistic(realistic);
        beginnerWaveformView.setRealistic(realistic);
        repaint();
    }

    void paintContent(juce::Graphics& g) override
    {
        drawHardwarePanel(g);
    }

    void layoutContent(int width, int height) override
    {
        // Content area: y = 86 .. height - 52. The hardware panel lives
        // inside it; the EditorBase header/footer stay untouched.
        panel = { 16, 92, width - 32, height - 92 - 58 };

        // Left: metering section.
        vuMeter.setBounds(36, 130, 328, 200);
        levelBars.setBounds(36, 342, 328, 88);
        modeToggle.setBounds(96, 444, 208, 122);

        // Centre: modern compression knobs, 4 x 2.
        const int centreX = 396;
        const int knobW = 86;
        const int row1Y = 130;
        const int row2Y = 292;
        const int knobH = 152;
        thresholdKnob.setBounds(centreX, row1Y, knobW, knobH);
        ratioKnob.setBounds(centreX + knobW, row1Y, knobW, knobH);
        attackKnob.setBounds(centreX + knobW * 2, row1Y, knobW, knobH);
        releaseKnob.setBounds(centreX + knobW * 3, row1Y, knobW, knobH);
        kneeKnob.setBounds(centreX, row2Y, knobW, knobH);
        scKnob.setBounds(centreX + knobW, row2Y, knobW, knobH);
        linkKnob.setBounds(centreX + knobW * 2, row2Y, knobW, knobH);
        lookaheadKnob.setBounds(centreX + knobW * 3, row2Y, knobW, knobH);

        // Right: output / optical section.
        gainKnob.setBounds(756, row1Y, 132, knobH);
        peakKnob.setBounds(892, row1Y, 132, knobH);
        mixKnob.setBounds(756, row2Y, 132, knobH);
        compLimitToggle.setBounds(900, row2Y, 116, knobH);
        // Auto Makeup lives on the bottom plate, next to the lamps.
        autoMakeupToggle.setBounds(892, 462, 132, 110);

        // Real-time waveform strip across the bottom of the panel,
        // under the meters/knobs/lamps (design height 740).
        waveformView.setBounds(panel.getX() + 20, 584, panel.getWidth() - 40, 82);

        // Principiante panel covers the same content area as the
        // hardware panel; header and footer stay visible.
        beginnerPanel.setBounds(panel);
        const int innerW = beginnerPanel.getWidth();
        beginnerHint.setBounds(20, 40, innerW - 40, 24);

        const int margin = 24;
        const int gap = 12;
        const int cellW = (innerW - margin * 2 - gap * 4) / 5;
        auto cellX = [margin, gap, cellW](int index)
        {
            return margin + index * (cellW + gap);
        };

        const auto beginnerKnobs = allBeginnerKnobs();
        for (int i = 0; i < 5; ++i)
            beginnerKnobs[(size_t) i]->setBounds(cellX(i), 72, cellW, 244);

        presetLabel.setBounds(margin, 326, innerW - margin * 2, 24);
        for (int i = 0; i < 5; ++i)
        {
            presetButtons[(size_t) i].setBounds(cellX(i), 354, cellW, 54);
            presetHints[(size_t) i].setBounds(cellX(i), 412, cellW, 32);
        }
        beginnerNote.setBounds(margin, 452, innerW - margin * 2, 20);
        // Same real-time waveform inside the Principiante panel.
        beginnerWaveformView.setBounds(margin, 482, innerW - margin * 2, 92);
    }

    void onTimerTick() override
    {
        // Meters: fast attack, gentle fall-back, decaying peak holds.
        displayedInputDb = smoothLevel(displayedInputDb,
                                       comp.inputLevelDb.load());
        displayedOutputDb = smoothLevel(displayedOutputDb,
                                        comp.outputLevelDb.load());
        inputPeakDb = juce::jmax(comp.inputLevelDb.load(), inputPeakDb - 0.12f);
        outputPeakDb = juce::jmax(comp.outputLevelDb.load(), outputPeakDb - 0.12f);

        vuMeter.setTarget(comp.gainReductionDb.load(), accent(), comp.isPowered());
        vuMeter.tick();

        // Waveform (~30 Hz via this timer): effective threshold is the
        // modern Threshold, or the optical equivalent of Peak Reduction
        // (0 -> +10 dB, 100 -> -30 dB, as in the processor).
        const float effectiveThresholdDb = comp.paramValue("engine") > 0.5f
            ? comp.paramValue("threshold")
            : 10.0f - 0.4f * comp.paramValue("peak");
        for (auto* view : { &waveformView, &beginnerWaveformView })
        {
            view->setAccent(accent());
            view->setRealistic(isRealisticStyle());
            view->setThresholdDb(effectiveThresholdDb);
            view->repaint();
        }
        levelBars.setLevels(displayedInputDb, displayedOutputDb,
                            inputPeakDb, outputPeakDb, accent());

        syncFromParameters();

        for (auto* knob : allKnobs())
        {
            knob->setAccent(accent());
            knob->refreshValueText();
        }
        if (knobLookAndFeel.accent != accent())
        {
            knobLookAndFeel.accent = accent();
            repaint();
        }

        // Keep the Principiante panel in the chosen accent colour and
        // its big knobs reflecting the real parameters.
        if (beginnerPanel.accent != accent())
        {
            beginnerPanel.accent = accent();
            beginnerPanel.repaint();
        }
        for (auto* knob : allBeginnerKnobs())
            knob->setAccent(accent());
        syncBeginnerKnobs();
    }

private:
    std::array<HardwareKnob*, 11> allKnobs()
    {
        return { &thresholdKnob, &ratioKnob, &attackKnob, &releaseKnob,
                 &kneeKnob, &scKnob, &linkKnob, &lookaheadKnob,
                 &gainKnob, &peakKnob, &mixKnob };
    }

    std::array<BeginnerKnob*, 5> allBeginnerKnobs()
    {
        return { &fuerzaKnob, &pegadaKnob, &suavidadKnob,
                 &volumenKnob, &mezclaKnob };
    }

    // Principiante panel: five big macro knobs in plain Spanish plus
    // one-click presets. Every control writes the real parameters, so
    // Avanzado shows exactly the same settings afterwards.
    void setupBeginnerPanel()
    {
        beginnerPanel.accent = accent();
        beginnerPanel.setTitle(
            juce::String::fromUTF8("Principiante: controles f\xc3\xa1" "ciles"));
        addAndMakeVisible(beginnerPanel);
        beginnerPanel.setVisible(false); // applyUiMode() decides

        beginnerHint.setText(
            juce::String::fromUTF8(
                "Mueve los controles grandes o toca un ajuste listo. "
                "Nada se pierde al cambiar a Avanzado."),
            juce::dontSendNotification);
        beginnerHint.setFont(juce::Font(13.5f));
        beginnerHint.setColour(juce::Label::textColourId,
                               juce::Colour(0xff7b8f92));
        beginnerPanel.addAndMakeVisible(beginnerHint);

        auto percentText = [](double v)
        {
            return juce::String(static_cast<int>(std::round(v))) + " %";
        };

        // Fuerza drives both engines: Peak Reduction (Optico) and
        // Threshold (Moderno, 0 % = 0 dB, 100 % = -40 dB).
        fuerzaKnob.init(beginnerPanel, "Fuerza",
                        juce::String::fromUTF8(
                            "cu\xc3\xa1nto aprieta el sonido"),
                        0.0, 100.0, percentText);
        fuerzaKnob.onChange = [this](double v)
        {
            jzare::applyParameterValues(
                comp.parameters,
                { { "peak", static_cast<float>(v) },
                  { "threshold", -0.4f * static_cast<float>(v) } });
        };

        // Pegada is the ratio (Moderno, exponential 1:1..20:1); past
        // roughly 12:1 it also flips the Optico engine to Limitador.
        pegadaKnob.init(beginnerPanel, "Pegada",
                        "fuerza del freno en los picos",
                        0.0, 100.0, percentText);
        pegadaKnob.onChange = [this](double v)
        {
            const float ratio = static_cast<float>(std::pow(20.0, v / 100.0));
            jzare::applyParameterValues(
                comp.parameters,
                { { "ratio", ratio },
                  { "mode", ratio >= 12.0f ? 1.0f : 0.0f } });
        };

        // Suavidad softens the knee and slows the attack together
        // (Moderno; the Optico engine is already smooth by design).
        suavidadKnob.init(beginnerPanel, "Suavidad",
                          juce::String::fromUTF8(
                              "qu\xc3\xa9 tan suave entra"),
                          0.0, 100.0, percentText);
        suavidadKnob.onChange = [this](double v)
        {
            jzare::applyParameterValues(
                comp.parameters,
                { { "knee", static_cast<float>(v * 0.24) },
                  { "attack", static_cast<float>(std::pow(100.0, v / 100.0)) } });
        };

        // Volumen is the output Gain; touching it takes over from
        // Auto Makeup so the knob always does what it says.
        volumenKnob.init(beginnerPanel, "Volumen", "volumen de salida",
                         0.0, 40.0,
                         [](double v) { return juce::String(v, 1) + " dB"; });
        volumenKnob.onChange = [this](double v)
        {
            jzare::applyParameterValues(
                comp.parameters,
                { { "gain", static_cast<float>(v) },
                  { "automakeup", 0.0f } });
        };

        mezclaKnob.init(beginnerPanel, "Mezcla", "efecto + sonido original",
                        0.0, 100.0, percentText);
        mezclaKnob.onChange = [this](double v)
        {
            jzare::applyParameterValues(
                comp.parameters, { { "mix", static_cast<float>(v) } });
        };

        for (auto* knob : allBeginnerKnobs())
        {
            knob->setAccent(accent());
            knob->setLookAndFeel(&knobLookAndFeel);
        }

        presetLabel.setText("Ajustes listos (un toque):",
                            juce::dontSendNotification);
        presetLabel.setFont(juce::Font(15.0f, juce::Font::bold));
        presetLabel.setColour(juce::Label::textColourId,
                              juce::Colour(0xff2b3a3c));
        beginnerPanel.addAndMakeVisible(presetLabel);

        beginnerNote.setText(
            "Son los mismos controles del modo Avanzado, con nombres simples.",
            juce::dontSendNotification);
        beginnerNote.setFont(juce::Font(12.0f));
        beginnerNote.setColour(juce::Label::textColourId,
                               juce::Colour(0xff999999));
        beginnerNote.setJustificationType(juce::Justification::centred);
        beginnerPanel.addAndMakeVisible(beginnerNote);

        beginnerWaveformView.setSource(comp);
        beginnerWaveformView.setAccent(accent());
        beginnerPanel.addAndMakeVisible(beginnerWaveformView);

        setupBeginnerPresets();
        syncBeginnerKnobs();
    }

    void setupBeginnerPresets()
    {
        const char* names[5] = { "Suave", "Voz", "Pegada",
                                 "Limitador", "Paralelo" };
        const juce::String hints[5] = {
            "toque ligero y natural",
            "voz clara y presente",
            juce::String::fromUTF8("golpe y energ\xc3\xad" "a"),
            "techo firme, sin picos",
            "mezcla con el original"
        };

        for (int i = 0; i < 5; ++i)
        {
            auto& button = presetButtons[(size_t) i];
            button.setButtonText(names[i]);
            button.setColour(juce::TextButton::buttonColourId,
                             juce::Colour(0xffeef7f8));
            button.setColour(juce::TextButton::textColourOffId,
                             juce::Colour(0xff2b3a3c));
            beginnerPanel.addAndMakeVisible(button);

            auto& hint = presetHints[(size_t) i];
            hint.setText(hints[i], juce::dontSendNotification);
            hint.setFont(juce::Font(12.0f));
            hint.setColour(juce::Label::textColourId,
                           juce::Colour(0xff7b8f92));
            hint.setJustificationType(juce::Justification::centred);
            beginnerPanel.addAndMakeVisible(hint);
        }

        // Each preset sets the engine plus every relevant value, with
        // peak/threshold kept consistent so Fuerza reads the same in
        // either engine. engine: 0 = Optico, 1 = Moderno.
        presetButtons[0].onClick = [this] // Suave
        {
            jzare::applyParameterValues(comp.parameters, {
                { "engine", 1.0f }, { "mode", 0.0f },
                { "peak", 35.0f }, { "threshold", -14.0f },
                { "ratio", 2.0f }, { "attack", 30.0f },
                { "release", 250.0f }, { "knee", 18.0f },
                { "gain", 3.0f }, { "mix", 100.0f },
                { "sc_hp", 20.0f }, { "link", 100.0f },
                { "lookahead", 0.0f }, { "automakeup", 0.0f } });
        };
        presetButtons[1].onClick = [this] // Voz (Optico)
        {
            jzare::applyParameterValues(comp.parameters, {
                { "engine", 0.0f }, { "mode", 0.0f },
                { "peak", 55.0f }, { "threshold", -22.0f },
                { "ratio", 3.0f }, { "attack", 10.0f },
                { "release", 200.0f }, { "knee", 12.0f },
                { "gain", 6.0f }, { "mix", 100.0f },
                { "sc_hp", 60.0f }, { "link", 100.0f },
                { "lookahead", 0.0f }, { "automakeup", 0.0f } });
        };
        presetButtons[2].onClick = [this] // Pegada
        {
            jzare::applyParameterValues(comp.parameters, {
                { "engine", 1.0f }, { "mode", 0.0f },
                { "peak", 60.0f }, { "threshold", -24.0f },
                { "ratio", 6.0f }, { "attack", 20.0f },
                { "release", 120.0f }, { "knee", 4.0f },
                { "gain", 5.0f }, { "mix", 100.0f },
                { "sc_hp", 100.0f }, { "link", 100.0f },
                { "lookahead", 0.0f }, { "automakeup", 0.0f } });
        };
        presetButtons[3].onClick = [this] // Limitador
        {
            jzare::applyParameterValues(comp.parameters, {
                { "engine", 1.0f }, { "mode", 1.0f },
                { "peak", 30.0f }, { "threshold", -12.0f },
                { "ratio", 20.0f }, { "attack", 1.0f },
                { "release", 80.0f }, { "knee", 0.0f },
                { "gain", 9.0f }, { "mix", 100.0f },
                { "sc_hp", 20.0f }, { "link", 100.0f },
                { "lookahead", 3.0f }, { "automakeup", 0.0f } });
        };
        presetButtons[4].onClick = [this] // Paralelo
        {
            jzare::applyParameterValues(comp.parameters, {
                { "engine", 1.0f }, { "mode", 0.0f },
                { "peak", 75.0f }, { "threshold", -30.0f },
                { "ratio", 8.0f }, { "attack", 5.0f },
                { "release", 150.0f }, { "knee", 6.0f },
                { "gain", 12.0f }, { "mix", 50.0f },
                { "sc_hp", 60.0f }, { "link", 100.0f },
                { "lookahead", 0.0f }, { "automakeup", 0.0f } });
        };
    }

    // Reflect the real parameters on the big knobs (inverse of the
    // macro mappings above; Fuerza reads whichever engine is active).
    void syncBeginnerKnobs()
    {
        const bool modern = comp.paramValue("engine") > 0.5f;
        const double fuerza = modern
            ? juce::jlimit(0.0, 100.0,
                           -static_cast<double>(comp.paramValue("threshold"))
                               / 0.4)
            : static_cast<double>(comp.paramValue("peak"));
        fuerzaKnob.setValueFromParam(fuerza);

        const double ratio = juce::jmax(1.0,
                                        static_cast<double>(
                                            comp.paramValue("ratio")));
        pegadaKnob.setValueFromParam(
            juce::jlimit(0.0, 100.0,
                         100.0 * std::log(ratio) / std::log(20.0)));

        suavidadKnob.setValueFromParam(
            juce::jlimit(0.0, 100.0,
                         static_cast<double>(comp.paramValue("knee"))
                             / 0.24));
        volumenKnob.setValueFromParam(comp.paramValue("gain"));
        mezclaKnob.setValueFromParam(comp.paramValue("mix"));
    }

    void setupToggle(HardwareToggle& toggle, const juce::String& title,
                     const juce::String& onText, const juce::String& offText,
                     const char* parameterId)
    {
        toggle.titleText = title;
        toggle.onText = onText;
        toggle.offText = offText;
        toggle.accent = accent();
        toggle.setClickingTogglesState(true);
        toggle.onToggle = [this, parameterId](bool)
        {
            if (auto* param = comp.parameters.getParameter(parameterId))
            {
                // A click flips the parameter; deriving the new value from
                // the parameter itself is robust regardless of whether
                // JUCE toggles the button state before clicked() runs.
                // Normalised 0/1 maps onto both bool and 2-choice params.
                const bool on = !(comp.paramValue(parameterId) > 0.5f);
                const float normalised = on ? 1.0f : 0.0f;
                param->beginChangeGesture();
                param->setValueNotifyingHost(normalised);
                param->endChangeGesture();
            }
        };
        addAndMakeVisible(toggle);
    }

    static float smoothLevel(float displayed, float target)
    {
        const float blend = target > displayed ? 0.65f : 0.10f;
        return displayed + (target - displayed) * blend;
    }

    // Reflect parameter state in the switches and dim the controls that
    // do not apply to the active engine.
    void syncFromParameters()
    {
        const bool modern = comp.paramValue("engine") > 0.5f;
        const bool limit = comp.paramValue("mode") > 0.5f;
        const bool autoMakeup = comp.paramValue("automakeup") > 0.5f;

        modeToggle.setToggleState(modern, juce::dontSendNotification);
        compLimitToggle.setToggleState(limit, juce::dontSendNotification);
        autoMakeupToggle.setToggleState(autoMakeup, juce::dontSendNotification);
        for (auto* toggle : { &modeToggle, &compLimitToggle, &autoMakeupToggle })
            toggle->setAccent(accent());

        thresholdKnob.setKnobEnabled(modern);
        ratioKnob.setKnobEnabled(modern);
        attackKnob.setKnobEnabled(modern);
        releaseKnob.setKnobEnabled(modern);
        kneeKnob.setKnobEnabled(modern);
        peakKnob.setKnobEnabled(!modern);
        compLimitToggle.setEnabled(!modern);
        compLimitToggle.setAlpha(modern ? 0.38f : 1.0f);
        gainKnob.setKnobEnabled(!autoMakeup);

        // Repaint the panel only when a lamp / plate state changes.
        const int lampState = (modern ? 1 : 0) | (limit ? 2 : 0)
                            | (autoMakeup ? 4 : 0)
                            | (comp.paramValue("lookahead") > 0.05f ? 8 : 0)
                            | (comp.isPowered() ? 16 : 0);
        if (lampState != lastLampState)
        {
            lastLampState = lampState;
            repaint();
        }
    }

    void drawHardwarePanel(juce::Graphics& g)
    {
        auto bounds = panel.toFloat();
        const bool realistic = isRealisticStyle();

        if (realistic)
        {
            // Full hardware look: drop shadow, shaded body, bevel lines.
            g.setColour(juce::Colour(0xff9db8bc).withAlpha(0.35f));
            g.fillRoundedRectangle(bounds.translated(0.0f, 4.0f), 18.0f);
            juce::ColourGradient body(juce::Colours::white, bounds.getCentreX(),
                                      bounds.getY(),
                                      juce::Colour(0xffe6efef), bounds.getCentreX(),
                                      bounds.getBottom(), false);
            g.setGradientFill(body);
            g.fillRoundedRectangle(bounds, 18.0f);
            // Top highlight + inner bevel for a machined-panel feel.
            g.setColour(juce::Colours::white.withAlpha(0.8f));
            g.drawLine(bounds.getX() + 24.0f, bounds.getY() + 2.0f,
                       bounds.getRight() - 24.0f, bounds.getY() + 2.0f, 1.6f);
            g.setColour(accent().withAlpha(0.55f));
            g.drawRoundedRectangle(bounds.reduced(0.7f), 18.0f, 1.4f);
            g.setColour(juce::Colour(0xffc9d8da));
            g.drawRoundedRectangle(bounds.reduced(5.0f), 14.0f, 1.0f);
            g.setColour(juce::Colours::white.withAlpha(0.55f));
            g.drawRoundedRectangle(bounds.reduced(6.5f), 13.0f, 1.0f);

            // Corner + mid-edge screws.
            drawScrew(g, bounds.getX() + 20.0f, bounds.getY() + 20.0f, 0.6f);
            drawScrew(g, bounds.getRight() - 20.0f, bounds.getY() + 20.0f, 2.1f);
            drawScrew(g, bounds.getX() + 20.0f, bounds.getBottom() - 20.0f, 1.2f);
            drawScrew(g, bounds.getRight() - 20.0f, bounds.getBottom() - 20.0f, 2.8f);
            drawScrew(g, bounds.getCentreX(), bounds.getY() + 20.0f, 1.7f);
            drawScrew(g, bounds.getCentreX(), bounds.getBottom() - 20.0f, 0.3f);
        }
        else
        {
            // Minimalista: flat white panel, one thin accent outline,
            // no shading, bevels or screws.
            g.setColour(juce::Colours::white);
            g.fillRoundedRectangle(bounds, 18.0f);
            g.setColour(accent().withAlpha(0.45f));
            g.drawRoundedRectangle(bounds.reduced(0.6f), 18.0f, 1.1f);
        }

        // Section dividers (thin accent-tinted lines in Minimalista).
        g.setColour(realistic ? juce::Colour(0xffd7e2e3)
                              : accent().withAlpha(0.22f));
        g.drawLine(380.0f, bounds.getY() + 44.0f, 380.0f, 572.0f, 1.2f);
        g.drawLine(744.0f, bounds.getY() + 44.0f, 744.0f, 572.0f, 1.2f);
        g.drawLine(396.0f, 456.0f, bounds.getRight() - 24.0f, 456.0f, 1.2f);

        // Section labels (engraved, letter-spaced).
        drawSectionLabel(g, juce::String::fromUTF8("MEDICI\xc3\x93N"),
                         { 36, 104, 328, 20 });
        drawSectionLabel(g, juce::String::fromUTF8("COMPRESI\xc3\x93N MODERNA"),
                         { 396, 104, 344, 20 });
        drawSectionLabel(g, juce::String::fromUTF8("SALIDA / \xc3\x93PTICO"),
                         { 756, 104, 268, 20 });

        // Bottom plate (centre + right): mode summary and indicator lamps.
        const bool modern = comp.paramValue("engine") > 0.5f;
        const bool limit = comp.paramValue("mode") > 0.5f;
        const bool autoMakeup = comp.paramValue("automakeup") > 0.5f;
        const bool lookaheadOn = comp.paramValue("lookahead") > 0.05f;

        g.setColour(juce::Colour(0xff2b3a3c));
        g.setFont(juce::Font(15.0f, juce::Font::bold));
        g.drawText(modern ? juce::String::fromUTF8("MODO MODERNO")
                          : juce::String::fromUTF8("MODO \xc3\x93PTICO"),
                   juce::Rectangle<int>(420, 470, 260, 22),
                   juce::Justification::centredLeft);
        g.setColour(juce::Colour(0xff7b8f92));
        g.setFont(juce::Font(12.0f));
        g.drawText(modern
                       ? juce::String::fromUTF8(
                             "Umbral, ratio, ataque y liberaci\xc3\xb3n")
                       : juce::String::fromUTF8(
                             "Ganancia y reducci\xc3\xb3n de picos"),
                   juce::Rectangle<int>(420, 494, 300, 20),
                   juce::Justification::centredLeft);
        g.drawText(limit && !modern
                       ? juce::String::fromUTF8("Limitador 20:1")
                       : (!modern ? juce::String::fromUTF8("Compresor 3:1")
                                  : juce::String()),
                   juce::Rectangle<int>(420, 516, 260, 20),
                   juce::Justification::centredLeft);

        juce::ignoreUnused(autoMakeup); // shown by its toggle switch
        drawLamp(g, 648.0f, 486.0f, "LOOKAHEAD", lookaheadOn);
        drawLamp(g, 772.0f, 486.0f, "LIMIT", limit && !modern);
        drawLamp(g, 648.0f, 534.0f,
                 juce::String::fromUTF8("\xc3\x93PTICO"), !modern);
        drawLamp(g, 772.0f, 534.0f, "MODERNO", modern);
    }

    void drawSectionLabel(juce::Graphics& g, const juce::String& text,
                          juce::Rectangle<int> area)
    {
        auto font = juce::Font(13.0f, juce::Font::bold);
        font.setExtraKerningFactor(0.18f);
        g.setFont(font);
        g.setColour(juce::Colour(0xff5a6d70));
        g.drawText(text, area, juce::Justification::centred);
        // Small accent rules either side of the label.
        const float textWidth = font.getStringWidthFloat(text);
        const float centreX = static_cast<float>(area.getCentreX());
        const float y = static_cast<float>(area.getCentreY());
        g.setColour(accent().withAlpha(0.6f));
        g.drawLine(static_cast<float>(area.getX()) + 6.0f, y,
                   centreX - textWidth * 0.5f - 12.0f, y, 1.2f);
        g.drawLine(centreX + textWidth * 0.5f + 12.0f, y,
                   static_cast<float>(area.getRight()) - 6.0f, y, 1.2f);
    }

    void drawScrew(juce::Graphics& g, float centreX, float centreY, float slotAngle)
    {
        const float radius = 9.0f;
        g.setColour(juce::Colour(0xff9db8bc).withAlpha(0.4f));
        g.fillEllipse(centreX - radius, centreY - radius + 1.5f,
                      radius * 2.0f, radius * 2.0f);
        juce::ColourGradient head(juce::Colours::white, centreX - radius, centreY - radius,
                                  juce::Colour(0xffcfdcde), centreX + radius,
                                  centreY + radius, false);
        g.setGradientFill(head);
        g.fillEllipse(centreX - radius, centreY - radius, radius * 2.0f, radius * 2.0f);
        g.setColour(juce::Colour(0xffa9bcbe));
        g.drawEllipse(centreX - radius, centreY - radius, radius * 2.0f, radius * 2.0f,
                      1.1f);
        const auto slotStart = juce::Point<float>(centreX, centreY)
            .getPointOnCircumference(radius - 2.5f, slotAngle);
        const auto slotEnd = juce::Point<float>(centreX, centreY)
            .getPointOnCircumference(radius - 2.5f,
                                     slotAngle + juce::MathConstants<float>::pi);
        g.setColour(juce::Colour(0xff7b8f92));
        g.drawLine(slotStart.x, slotStart.y, slotEnd.x, slotEnd.y, 2.2f);
    }

    void drawLamp(juce::Graphics& g, float x, float centreY,
                  const juce::String& label, bool on)
    {
        if (on)
        {
            g.setColour(accent().withAlpha(0.25f));
            g.fillEllipse(x - 9.0f, centreY - 9.0f, 18.0f, 18.0f);
        }
        g.setColour(on ? accent() : juce::Colour(0xffd7e2e3));
        g.fillEllipse(x - 5.0f, centreY - 5.0f, 10.0f, 10.0f);
        g.setColour(juce::Colour(0xffa9bcbe));
        g.drawEllipse(x - 5.0f, centreY - 5.0f, 10.0f, 10.0f, 1.0f);
        g.setColour(on ? juce::Colour(0xff2b3a3c) : juce::Colour(0xff9fb4b7));
        g.setFont(juce::Font(11.5f, juce::Font::bold));
        g.drawText(label,
                   juce::Rectangle<float>(x + 12.0f, centreY - 9.0f, 92.0f, 18.0f),
                   juce::Justification::centredLeft);
    }

    CompProcessor& comp;

    HardwareKnobLookAndFeel knobLookAndFeel;
    VuMeter vuMeter;
    LevelBars levelBars;
    WaveformView waveformView;        // Avanzado (child of the editor)
    WaveformView beginnerWaveformView; // Principiante (child of beginnerPanel)

    HardwareKnob thresholdKnob, ratioKnob, attackKnob, releaseKnob;
    HardwareKnob kneeKnob, scKnob, linkKnob, lookaheadKnob;
    HardwareKnob gainKnob, peakKnob, mixKnob;

    HardwareToggle modeToggle, compLimitToggle, autoMakeupToggle;

    // Principiante mode (children of beginnerPanel).
    jzare::BeginnerPanel beginnerPanel;
    BeginnerKnob fuerzaKnob, pegadaKnob, suavidadKnob;
    BeginnerKnob volumenKnob, mezclaKnob;
    juce::Label beginnerHint, presetLabel, beginnerNote;
    std::array<juce::TextButton, 5> presetButtons;
    std::array<juce::Label, 5> presetHints;

    juce::Rectangle<int> panel;
    float displayedInputDb = -60.0f;
    float displayedOutputDb = -60.0f;
    float inputPeakDb = -60.0f;
    float outputPeakDb = -60.0f;
    int lastLampState = -1;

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
