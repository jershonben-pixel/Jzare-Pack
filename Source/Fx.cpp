// Jzare FX - preset sections plus a manual effect chain (Jzare Pack).
// Presets are organised in sections (Drums, Bajos, Guitarras, MIDI and
// General); every preset simply sets the manual parameters, which stay
// fully editable afterwards. Chain:
// Gate -> Tone -> Mid -> Comp -> Drive -> Chorus -> Delay -> Reverb ->
// Width -> Output. Every stage has its own on/off toggle and amount, plus
// a small "character" row (comp attack, chorus rate, delay time/feedback,
// reverb size) so presets can differ in feel, not only in amount.
// Audio quality notes: parameters are smoothed, the drive uses ADAA
// (antiderivative antialiasing) instead of a raw waveshaper, chorus/delay
// taps use cubic/linear interpolation, feedback paths are damped and
// soft-clipped, a DC blocker guards the output, and processBlock performs
// no allocations (all buffers are sized in prepare()).

#include "Common.h"

#include <array>
#include <cmath>
#include <cstddef>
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

// Catmull-Rom cubic interpolation: noticeably cleaner than linear for the
// modulated chorus tap (less high-frequency dulling while it moves).
inline float readCubic(const std::vector<float>& buffer, int writePos,
                       float delaySamples)
{
    const int size = static_cast<int>(buffer.size());
    if (size <= 0)
        return 0.0f;

    float readPos = static_cast<float>(writePos) - delaySamples;
    while (readPos < 0.0f)
        readPos += static_cast<float>(size);

    const int index1 = static_cast<int>(readPos) % size;
    const float fraction = readPos - std::floor(readPos);
    auto at = [&buffer, size](int index)
    {
        index %= size;
        if (index < 0)
            index += size;
        return buffer[static_cast<size_t>(index)];
    };
    const float y0 = at(index1 - 1), y1 = at(index1);
    const float y2 = at(index1 + 1), y3 = at(index1 + 2);
    const float f2 = fraction * fraction;
    const float f3 = f2 * fraction;
    return y1 + 0.5f * fraction * (y2 - y0)
         + f2 * (y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3)
         + f3 * (-0.5f * y0 + 1.5f * y1 - 1.5f * y2 + 0.5f * y3);
}

// Numerically stable log(cosh(u)), the antiderivative of tanh(u).
inline double logCosh(double u)
{
    const double a = std::abs(u);
    return a - 0.6931471805599453 + std::log1p(std::exp(-2.0 * a));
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

        float output = buffer[static_cast<size_t>(index)];
        if (std::abs(output) < 1.0e-15f)
            output = 0.0f; // flush denormals / endless tails
        filterStore = output * damp2 + filterStore * damp1;
        if (std::abs(filterStore) < 1.0e-15f)
            filterStore = 0.0f;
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

        float buffered = buffer[static_cast<size_t>(index)];
        if (std::abs(buffered) < 1.0e-15f)
            buffered = 0.0f;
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
        for (auto& bell : midBell)    bell.reset();

        gateEnvelope = 0.0f;
        gateGainDb = 0.0f;
        gateEnvAttackCoeff  = static_cast<float>(std::exp(-1.0 / (0.001 * sr)));
        gateEnvReleaseCoeff = static_cast<float>(std::exp(-1.0 / (0.090 * sr)));
        gateOpenCoeff       = static_cast<float>(std::exp(-1.0 / (0.0005 * sr)));
        gateCloseCoeff      = static_cast<float>(std::exp(-1.0 / (0.060 * sr)));

        compEnvelope = 0.0f;
        compGainDb = 0.0f;
        compSmoothCoeff = static_cast<float>(std::exp(-1.0 / (0.005 * sr)));

        drivePrevInput = { 0.0f, 0.0f };

        // Chorus delay lines: base 18 ms plus up to +/-7 ms of modulation.
        const int chorusSize = static_cast<int>(std::ceil(0.060 * sr)) + 4;
        for (auto& buffer : chorusBuffer)
            buffer.assign(static_cast<size_t>(chorusSize), 0.0f);
        chorusWritePos = 0;
        chorusPhase = 0.0;

        // Feedback delay lines (up to 900 ms tap, buffer with headroom).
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

        dcPrevIn = { 0.0f, 0.0f };
        dcPrevOut = { 0.0f, 0.0f };
        dcCoeff = static_cast<float>(
            std::exp(-juce::MathConstants<double>::twoPi * 8.0 / sr));

        outputGain = juce::Decibels::decibelsToGain(paramValue("output"));
        outputSmoothCoeff = static_cast<float>(std::exp(-1.0 / (0.010 * sr)));

        snapSmoothedParameters();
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

        const bool gateOn    = paramValue("gateOn")    > 0.5f;
        const bool toneOn    = paramValue("toneOn")    > 0.5f;
        const bool midOn     = paramValue("midOn")     > 0.5f;
        const bool compOn    = paramValue("compOn")    > 0.5f;
        const bool driveOn   = paramValue("driveOn")   > 0.5f;
        const bool chorusOn  = paramValue("chorusOn")  > 0.5f;
        const bool delayOn   = paramValue("delayOn")   > 0.5f;
        const bool reverbOn  = paramValue("reverbOn")  > 0.5f;
        const bool widthOn   = paramValue("widthOn")   > 0.5f;

        // Smooth every continuous parameter once per block (~20 ms) so knob
        // moves and preset loads never click or zipper.
        const float smooth = static_cast<float>(
            1.0 - std::exp(-static_cast<double>(numSamples) / (0.020 * sr)));
        auto towards = [smooth](float& current, float target)
        {
            current += smooth * (target - current);
        };
        towards(sGate,       juce::jlimit(0.0f, 100.0f, paramValue("gateAmt")));
        towards(sTone,       juce::jlimit(-100.0f, 100.0f, paramValue("tone")));
        towards(sMid,        juce::jlimit(-100.0f, 100.0f, paramValue("midAmt")));
        towards(sComp,       juce::jlimit(0.0f, 100.0f, paramValue("compAmt")));
        towards(sCompAtk,    juce::jlimit(0.0f, 100.0f, paramValue("compAtk")));
        towards(sDrive,      juce::jlimit(0.0f, 100.0f, paramValue("driveAmt")));
        towards(sChorus,     juce::jlimit(0.0f, 100.0f, paramValue("chorusAmt")));
        towards(sChorusRate, juce::jlimit(0.05f, 5.0f, paramValue("chorusRate")));
        towards(sDelay,      juce::jlimit(0.0f, 100.0f, paramValue("delayAmt")));
        towards(sDelayTime,  juce::jlimit(40.0f, 900.0f, paramValue("delayTime")));
        towards(sDelayFb,    juce::jlimit(0.0f, 80.0f, paramValue("delayFb")));
        towards(sReverb,     juce::jlimit(0.0f, 100.0f, paramValue("reverbAmt")));
        towards(sReverbSize, juce::jlimit(0.0f, 100.0f, paramValue("reverbSize")));
        towards(sWidth,      juce::jlimit(-100.0f, 100.0f, paramValue("widthAmt")));

        // --- Gate: downward expander. Amount raises the threshold from
        // -60 dB (essentially open) to -12 dB (tight).
        const float gateThresholdDb = -60.0f + (sGate / 100.0f) * 48.0f;

        // --- Tone: low shelf (200 Hz) + high shelf (6 kHz). Negative is
        // darker/warmer (more lows, fewer highs), positive is brighter.
        const float tone = sTone / 100.0f;
        const auto lowCoeffs  = jzare::makeBiquad(1, 200.0,  -tone * 5.0, 0.707, sr);
        const auto highCoeffs = jzare::makeBiquad(2, 6000.0,  tone * 7.0, 0.707, sr);
        // --- Mid: broad bell at 900 Hz (body / scoop), +/-8 dB.
        const auto midCoeffs = jzare::makeBiquad(0, 900.0, (sMid / 100.0f) * 8.0, 0.9, sr);
        for (int channel = 0; channel < 2; ++channel)
        {
            const auto ch = static_cast<size_t>(channel);
            lowShelf[ch].c  = lowCoeffs;
            highShelf[ch].c = highCoeffs;
            midBell[ch].c   = midCoeffs;
        }

        // --- Comp: amount drives threshold, ratio and makeup together;
        // attack is its own character control (0.3 ms .. 60 ms, log) so
        // drum presets can let transients through while glue presets grab.
        const float compAmount = sComp / 100.0f;
        const float compThresholdDb = -6.0f - compAmount * 24.0f;
        const float compRatio = 1.0f + compAmount * 7.0f;
        const float compMakeupDb = compAmount * 6.0f;
        const double attackMs = 0.3 * std::pow(200.0, sCompAtk / 100.0);
        const float compAttackCoeff = static_cast<float>(
            std::exp(-1.0 / (attackMs * 0.001 * sr)));
        const double releaseMs = 160.0 - compAmount * 80.0;
        const float compReleaseCoeff = static_cast<float>(
            std::exp(-1.0 / (releaseMs * 0.001 * sr)));

        // --- Drive: tanh waveshaper with ADAA antialiasing (below).
        const float driveAmount = sDrive / 100.0f;
        const float driveGain = 1.0f + driveAmount * driveAmount * 24.0f;
        const float driveCompensation = 1.0f / (1.0f + driveAmount * 2.0f);
        const float driveMix = driveAmount;

        // --- Chorus: 18 ms base, rate from character control.
        const float chorusAmount = sChorus / 100.0f;
        const float chorusBaseSamples  = static_cast<float>(0.018 * sr);
        const float chorusDepthSamples = static_cast<float>(chorusAmount * 0.007 * sr);
        const float chorusMix = chorusAmount * 0.5f;
        const double chorusPhaseInc =
            juce::MathConstants<double>::twoPi * sChorusRate / sr;

        // --- Delay: stereo feedback delay with a little cross-feed so
        // repeats bounce gently between sides; time/feedback are character
        // controls and the tap is interpolated, so time changes glide.
        const float delayAmount = sDelay / 100.0f;
        const float delaySamples = juce::jmax(
            1.0f, static_cast<float>(sDelayTime * 0.001 * sr));
        const float delayFeedback = juce::jlimit(0.0f, 0.8f, sDelayFb / 100.0f);
        const float delayMix = delayAmount * 0.45f;

        // --- Reverb: mix from amount; size drives comb feedback (decay
        // length) and damping (brightness of the tail).
        const float reverbAmount = sReverb / 100.0f;
        const float sizeNorm = sReverbSize / 100.0f;
        const float reverbMix = reverbAmount * 0.7f * (1.15f - 0.3f * sizeNorm);
        const float combFeedback = 0.72f + 0.20f * sizeNorm;
        const float combDamp1 = 0.45f - 0.30f * sizeNorm;
        for (auto& channelCombs : combs)
            for (auto& comb : channelCombs)
            {
                comb.feedback = combFeedback;
                comb.damp1 = combDamp1;
                comb.damp2 = 1.0f - combDamp1;
            }

        // --- Width: mid/side balance. 0 = untouched, +100 = side doubled,
        // -100 = mono (handy for bass and lo-fi presets).
        const float sideGain = 1.0f + sWidth / 100.0f;

        const float outputTargetGain =
            juce::Decibels::decibelsToGain(paramValue("output"));

        float* channelData[2] = { buffer.getWritePointer(0),
                                  numChannels > 1 ? buffer.getWritePointer(1) : nullptr };

        for (int sample = 0; sample < numSamples; ++sample)
        {
            float x[2] = { channelData[0][sample],
                           numChannels > 1 ? channelData[1][sample] : channelData[0][sample] };

            // Gate (stereo-linked expander; state always tracked).
            {
                const float peak = juce::jmax(std::abs(x[0]),
                                              numChannels > 1 ? std::abs(x[1]) : 0.0f);
                const float coeff = (peak > gateEnvelope) ? gateEnvAttackCoeff
                                                           : gateEnvReleaseCoeff;
                gateEnvelope = coeff * gateEnvelope + (1.0f - coeff) * peak;
                if (gateEnvelope < 1.0e-9f)
                    gateEnvelope = 0.0f;

                float targetGainDb = 0.0f;
                if (gateOn)
                {
                    const float envelopeDb =
                        20.0f * std::log10(juce::jmax(1.0e-6f, gateEnvelope));
                    if (envelopeDb < gateThresholdDb)
                        targetGainDb = juce::jmax(
                            -36.0f, (envelopeDb - gateThresholdDb) * 1.5f);
                }
                const float gainCoeff = (targetGainDb > gateGainDb)
                                            ? gateOpenCoeff : gateCloseCoeff;
                gateGainDb = gainCoeff * gateGainDb
                           + (1.0f - gainCoeff) * targetGainDb;
                if (gateOn)
                {
                    const float gain = juce::Decibels::decibelsToGain(gateGainDb);
                    for (int channel = 0; channel < numChannels; ++channel)
                        x[channel] *= gain;
                }
            }

            // Tone + Mid (filters always run so their state stays warm).
            for (int channel = 0; channel < numChannels; ++channel)
            {
                const auto ch = static_cast<size_t>(channel);
                double y = lowShelf[ch].process(x[channel]);
                y = highShelf[ch].process(y);
                if (toneOn)
                    x[channel] = static_cast<float>(y);
                const double m = midBell[ch].process(x[channel]);
                if (midOn)
                    x[channel] = static_cast<float>(m);
            }

            // Compressor (stereo-linked feedforward detector, soft knee).
            {
                const float peak = juce::jmax(std::abs(x[0]),
                                              numChannels > 1 ? std::abs(x[1]) : 0.0f);
                const float coeff = (peak > compEnvelope) ? compAttackCoeff
                                                           : compReleaseCoeff;
                compEnvelope = coeff * compEnvelope + (1.0f - coeff) * peak;
                if (compEnvelope < 1.0e-9f)
                    compEnvelope = 0.0f;

                const float envelopeDb =
                    20.0f * std::log10(juce::jmax(1.0e-6f, compEnvelope));
                const float overDb = envelopeDb - compThresholdDb;
                constexpr float kneeDb = 6.0f;
                const float slope = 1.0f - 1.0f / compRatio;
                float targetGainDb = 0.0f;
                if (overDb > kneeDb * 0.5f)
                    targetGainDb = -overDb * slope;
                else if (overDb > -kneeDb * 0.5f)
                {
                    const float t = overDb + kneeDb * 0.5f;
                    targetGainDb = -slope * t * t / (2.0f * kneeDb);
                }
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

            // Drive with first-order ADAA: averaging tanh over the interval
            // between samples suppresses aliasing far better than a raw
            // waveshaper, with no oversampling latency.
            for (int channel = 0; channel < numChannels; ++channel)
            {
                const auto ch = static_cast<size_t>(channel);
                const float input = x[channel];
                if (driveOn && driveAmount > 0.001f)
                {
                    const double g = driveGain;
                    const double dx = static_cast<double>(input)
                                    - static_cast<double>(drivePrevInput[ch]);
                    double wet;
                    if (std::abs(dx) < 1.0e-5)
                        wet = std::tanh(g * 0.5 * (input + drivePrevInput[ch]));
                    else
                        wet = (logCosh(g * input) - logCosh(g * drivePrevInput[ch]))
                            / (g * dx);
                    wet *= driveCompensation;
                    x[channel] = input * (1.0f - driveMix)
                               + static_cast<float>(wet) * driveMix;
                }
                drivePrevInput[ch] = input;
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
                    const float wet = readCubic(line, chorusWritePos, tap);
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

            // Delay (feedback lines always fed; mix applied only when on).
            {
                float delayed[2] = { 0.0f, 0.0f };
                for (int channel = 0; channel < numChannels; ++channel)
                    delayed[channel] = readInterpolated(
                        delayBuffer[static_cast<size_t>(channel)],
                        delayWritePos, delaySamples);

                for (int channel = 0; channel < numChannels; ++channel)
                {
                    const auto ch = static_cast<size_t>(channel);
                    auto& line = delayBuffer[ch];
                    if (line.empty())
                        continue;
                    // Gentle low-pass in the feedback path darkens repeats;
                    // a touch of the opposite side gives ping-pong feel.
                    const float other = (numChannels > 1) ? delayed[1 - channel]
                                                          : delayed[channel];
                    const float feedbackIn = delayed[channel] * 0.75f
                                           + other * 0.25f;
                    delayDampState[ch] += 0.45f * (feedbackIn - delayDampState[ch]);
                    if (std::abs(delayDampState[ch]) < 1.0e-15f)
                        delayDampState[ch] = 0.0f;
                    line[static_cast<size_t>(delayWritePos)] =
                        x[channel]
                        + delayFeedback * std::tanh(delayDampState[ch]);
                    if (delayOn)
                        x[channel] += delayMix * delayed[channel];
                }
                if (!delayBuffer[0].empty()
                    && ++delayWritePos >= static_cast<int>(delayBuffer[0].size()))
                    delayWritePos = 0;
            }

            // Reverb (always fed; mix applied only when on).
            for (int channel = 0; channel < numChannels; ++channel)
            {
                const float wet = processReverb(channel, x[channel]);
                if (reverbOn)
                    x[channel] += reverbMix * wet;
            }

            // Stereo width (mid/side), after the space effects so it also
            // widens or mono-ises the tails.
            if (widthOn && numChannels > 1)
            {
                const float mid  = 0.5f * (x[0] + x[1]);
                const float side = 0.5f * (x[0] - x[1]) * sideGain;
                x[0] = mid + side;
                x[1] = mid - side;
            }

            // DC blocker + smoothed output level.
            outputGain = outputSmoothCoeff * outputGain
                       + (1.0f - outputSmoothCoeff) * outputTargetGain;
            for (int channel = 0; channel < numChannels; ++channel)
            {
                const auto ch = static_cast<size_t>(channel);
                const float y = x[channel] - dcPrevIn[ch] + dcCoeff * dcPrevOut[ch];
                dcPrevIn[ch] = x[channel];
                dcPrevOut[ch] = (std::abs(y) < 1.0e-15f) ? 0.0f : y;
                channelData[channel][sample] = dcPrevOut[ch] * outputGain;
            }
        }
    }

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout()
    {
        // Original parameter IDs are unchanged so old projects load with the
        // same sound; new stages default to off / neutral and the character
        // defaults reproduce the previous fixed values (attack ~5 ms,
        // chorus 0.6 Hz, delay 375 ms / 35% feedback, reverb size ~old).
        juce::AudioProcessorValueTreeState::ParameterLayout layout;
        layout.add(jzare::powerParameter());
        layout.add(jzare::boolParameter("gateOn", "Gate On", false));
        layout.add(jzare::floatParameter("gateAmt", "Gate Amount", 0.0f, 100.0f, 0.0f));
        layout.add(jzare::boolParameter("toneOn", "Tone On", true));
        layout.add(jzare::floatParameter("tone", "Tone", -100.0f, 100.0f, 0.0f));
        layout.add(jzare::boolParameter("midOn", "Mid On", false));
        layout.add(jzare::floatParameter("midAmt", "Mid Amount", -100.0f, 100.0f, 0.0f));
        layout.add(jzare::boolParameter("compOn", "Comp On", true));
        layout.add(jzare::floatParameter("compAmt", "Comp Amount", 0.0f, 100.0f, 25.0f));
        layout.add(jzare::floatParameter("compAtk", "Comp Attack", 0.0f, 100.0f, 53.0f));
        layout.add(jzare::boolParameter("driveOn", "Drive On", true));
        layout.add(jzare::floatParameter("driveAmt", "Drive Amount", 0.0f, 100.0f, 0.0f));
        layout.add(jzare::boolParameter("chorusOn", "Chorus On", true));
        layout.add(jzare::floatParameter("chorusAmt", "Chorus Amount", 0.0f, 100.0f, 15.0f));
        layout.add(jzare::floatParameter("chorusRate", "Chorus Rate", 0.05f, 5.0f, 0.6f, 0.6f));
        layout.add(jzare::boolParameter("delayOn", "Delay On", true));
        layout.add(jzare::floatParameter("delayAmt", "Delay Amount", 0.0f, 100.0f, 15.0f));
        layout.add(jzare::floatParameter("delayTime", "Delay Time", 40.0f, 900.0f, 375.0f, 300.0f));
        layout.add(jzare::floatParameter("delayFb", "Delay Feedback", 0.0f, 80.0f, 35.0f));
        layout.add(jzare::boolParameter("reverbOn", "Reverb On", true));
        layout.add(jzare::floatParameter("reverbAmt", "Reverb Amount", 0.0f, 100.0f, 25.0f));
        layout.add(jzare::floatParameter("reverbSize", "Reverb Size", 0.0f, 100.0f, 55.0f));
        layout.add(jzare::boolParameter("widthOn", "Width On", false));
        layout.add(jzare::floatParameter("widthAmt", "Width Amount", -100.0f, 100.0f, 0.0f));
        layout.add(jzare::floatParameter("output", "Output", -24.0f, 24.0f, 0.0f));
        layout.add(jzare::accentParameter());
        // Appended last so existing parameter order is unchanged.
        layout.add(jzare::beginnerModeParameter());
        layout.add(jzare::uiStyleParameter());
        return layout;
    }

    void snapSmoothedParameters()
    {
        sGate       = juce::jlimit(0.0f, 100.0f, paramValue("gateAmt"));
        sTone       = juce::jlimit(-100.0f, 100.0f, paramValue("tone"));
        sMid        = juce::jlimit(-100.0f, 100.0f, paramValue("midAmt"));
        sComp       = juce::jlimit(0.0f, 100.0f, paramValue("compAmt"));
        sCompAtk    = juce::jlimit(0.0f, 100.0f, paramValue("compAtk"));
        sDrive      = juce::jlimit(0.0f, 100.0f, paramValue("driveAmt"));
        sChorus     = juce::jlimit(0.0f, 100.0f, paramValue("chorusAmt"));
        sChorusRate = juce::jlimit(0.05f, 5.0f, paramValue("chorusRate"));
        sDelay      = juce::jlimit(0.0f, 100.0f, paramValue("delayAmt"));
        sDelayTime  = juce::jlimit(40.0f, 900.0f, paramValue("delayTime"));
        sDelayFb    = juce::jlimit(0.0f, 80.0f, paramValue("delayFb"));
        sReverb     = juce::jlimit(0.0f, 100.0f, paramValue("reverbAmt"));
        sReverbSize = juce::jlimit(0.0f, 100.0f, paramValue("reverbSize"));
        sWidth      = juce::jlimit(-100.0f, 100.0f, paramValue("widthAmt"));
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
    std::array<jzare::Biquad, 2> midBell;

    float gateEnvelope = 0.0f;
    float gateGainDb = 0.0f;
    float gateEnvAttackCoeff = 0.0f;
    float gateEnvReleaseCoeff = 0.0f;
    float gateOpenCoeff = 0.0f;
    float gateCloseCoeff = 0.0f;

    float compEnvelope = 0.0f;
    float compGainDb = 0.0f;
    float compSmoothCoeff = 0.0f;

    std::array<float, 2> drivePrevInput { 0.0f, 0.0f };

    std::array<std::vector<float>, 2> chorusBuffer;
    int chorusWritePos = 0;
    double chorusPhase = 0.0;

    std::array<std::vector<float>, 2> delayBuffer;
    int delayWritePos = 0;
    std::array<float, 2> delayDampState { 0.0f, 0.0f };

    std::array<std::array<CombFilter, 8>, 2> combs;
    std::array<std::array<AllpassFilter, 4>, 2> allpasses;

    std::array<float, 2> dcPrevIn { 0.0f, 0.0f };
    std::array<float, 2> dcPrevOut { 0.0f, 0.0f };
    float dcCoeff = 0.995f;

    float outputGain = 1.0f;
    float outputSmoothCoeff = 0.0f;

    // Smoothed parameter values (snapped in prepare, eased per block).
    float sGate = 0.0f, sTone = 0.0f, sMid = 0.0f;
    float sComp = 25.0f, sCompAtk = 53.0f, sDrive = 0.0f;
    float sChorus = 15.0f, sChorusRate = 0.6f;
    float sDelay = 15.0f, sDelayTime = 375.0f, sDelayFb = 35.0f;
    float sReverb = 25.0f, sReverbSize = 55.0f, sWidth = 0.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(FxProcessor)
};

//==============================================================================
namespace
{
// One preset = a full snapshot of the manual chain. Field groups, in order:
//   name,
//   gateOn, gateAmt,  toneOn, tone,  midOn, midAmt,
//   compOn, compAmt, compAtk,  driveOn, driveAmt,
//   chorusOn, chorusAmt, chorusRate,
//   delayOn, delayAmt, delayTime, delayFb,
//   reverbOn, reverbAmt, reverbSize,
//   widthOn, widthAmt,  output
struct FxPreset
{
    const char* name = "";
    bool gateOn = false;   float gateAmt = 0.0f;
    bool toneOn = true;    float tone = 0.0f;
    bool midOn = false;    float midAmt = 0.0f;
    bool compOn = true;    float compAmt = 0.0f;  float compAtk = 53.0f;
    bool driveOn = false;  float driveAmt = 0.0f;
    bool chorusOn = false; float chorusAmt = 0.0f; float chorusRate = 0.6f;
    bool delayOn = false;  float delayAmt = 0.0f;  float delayTime = 375.0f;
    float delayFb = 35.0f;
    bool reverbOn = false; float reverbAmt = 0.0f; float reverbSize = 55.0f;
    bool widthOn = false;  float widthAmt = 0.0f;
    float output = 0.0f;
};

//--- Drums -------------------------------------------------------------------
constexpr std::array<FxPreset, 6> drumsPresets { {
    { "Drums",      true, 35.0f, true, 15.0f, true, -5.0f,  true, 55.0f, 65.0f, true, 20.0f, false, 0.0f, 0.6f,  true, 5.0f, 375.0f, 25.0f,  true, 15.0f, 40.0f, true, 5.0f,   -2.0f },
    { "Punch",      true, 45.0f, true, 20.0f, true, -12.0f, true, 70.0f, 80.0f, true, 30.0f, false, 0.0f, 0.6f,  false, 0.0f, 375.0f, 25.0f, true, 10.0f, 35.0f, true, 8.0f,   -3.0f },
    { "Room",       true, 20.0f, true, 5.0f,  true, 0.0f,   true, 45.0f, 55.0f, true, 12.0f, false, 0.0f, 0.6f,  true, 8.0f, 180.0f, 15.0f,  true, 55.0f, 60.0f, true, 25.0f,  -2.0f },
    { "808 Glue",   true, 10.0f, true, -15.0f, true, 5.0f,  true, 65.0f, 15.0f, true, 35.0f, false, 0.0f, 0.6f,  false, 0.0f, 375.0f, 25.0f, true, 5.0f, 30.0f,  true, -60.0f, -2.0f },
    { "Lo-Fi Kit",  true, 30.0f, true, -50.0f, true, -5.0f, true, 55.0f, 35.0f, true, 45.0f, true, 25.0f, 0.4f,  true, 12.0f, 280.0f, 30.0f, true, 25.0f, 45.0f, true, -20.0f, -4.0f },
    { "Crisp Hats", true, 55.0f, true, 45.0f, true, -8.0f,  true, 35.0f, 45.0f, true, 8.0f,  true, 12.0f, 0.8f,  true, 10.0f, 220.0f, 20.0f, true, 18.0f, 40.0f, true, 35.0f,  -1.0f },
} };

//--- Bajos (bass) -------------------------------------------------------------
constexpr std::array<FxPreset, 6> bassPresets { {
    { "Bass",  true, 15.0f, true, -20.0f, true, 8.0f,   true, 50.0f, 40.0f, true, 15.0f, false, 0.0f, 0.6f,  false, 0.0f, 375.0f, 25.0f, true, 5.0f, 30.0f,  true, -70.0f,  0.0f },
    { "Deep",  true, 5.0f,  true, -30.0f, true, 6.0f,   true, 55.0f, 30.0f, true, 10.0f, false, 0.0f, 0.6f,  false, 0.0f, 375.0f, 25.0f, true, 3.0f, 25.0f,  true, -80.0f,  0.0f },
    { "Growl", true, 10.0f, true, 0.0f,   true, 25.0f,  true, 50.0f, 45.0f, true, 55.0f, false, 0.0f, 0.6f,  false, 0.0f, 375.0f, 25.0f, true, 6.0f, 30.0f,  true, -50.0f, -3.0f },
    { "Round", true, 5.0f,  true, -20.0f, true, 12.0f,  true, 45.0f, 60.0f, true, 18.0f, true, 8.0f, 0.3f,   false, 0.0f, 375.0f, 25.0f, true, 10.0f, 40.0f, true, -40.0f, -1.0f },
    { "Sub",   false, 0.0f, true, -40.0f, true, -10.0f, true, 60.0f, 20.0f, true, 5.0f,  false, 0.0f, 0.6f,  false, 0.0f, 375.0f, 25.0f, false, 0.0f, 30.0f, true, -100.0f, 0.0f },
    { "Funk",  true, 35.0f, true, 15.0f,  true, 18.0f,  true, 60.0f, 70.0f, true, 25.0f, true, 15.0f, 1.2f,  true, 8.0f, 160.0f, 15.0f,  true, 8.0f, 35.0f,  true, -30.0f, -2.0f },
} };

//--- Guitarras (guitars) -------------------------------------------------------
constexpr std::array<FxPreset, 7> guitarPresets { {
    { "Acoustic Guitar", true, 10.0f, true, 15.0f,  true, -5.0f,  true, 35.0f, 50.0f, false, 0.0f,  true, 10.0f, 0.5f,  true, 10.0f, 375.0f, 25.0f, true, 30.0f, 55.0f, true, 15.0f, 0.0f },
    { "Electric Guitar", true, 20.0f, true, 10.0f,  true, 10.0f,  true, 30.0f, 45.0f, true, 35.0f,  true, 20.0f, 0.6f,  true, 25.0f, 375.0f, 30.0f, true, 20.0f, 45.0f, true, 10.0f, -2.0f },
    { "Clean",           true, 15.0f, true, 20.0f,  true, -8.0f,  true, 35.0f, 50.0f, true, 5.0f,   true, 30.0f, 0.5f,  true, 20.0f, 320.0f, 30.0f, true, 35.0f, 55.0f, true, 30.0f, -1.0f },
    { "Crunch",          true, 25.0f, true, 10.0f,  true, 15.0f,  true, 40.0f, 40.0f, true, 60.0f,  false, 0.0f, 0.6f,  true, 12.0f, 280.0f, 25.0f, true, 18.0f, 45.0f, true, 5.0f,  -4.0f },
    { "Lead",            true, 20.0f, true, 25.0f,  true, 20.0f,  true, 55.0f, 35.0f, true, 70.0f,  true, 15.0f, 0.7f,  true, 35.0f, 420.0f, 40.0f, true, 30.0f, 60.0f, true, 20.0f, -5.0f },
    { "Ambient Guitar",  true, 5.0f,  true, -5.0f,  true, -10.0f, true, 25.0f, 60.0f, true, 15.0f,  true, 55.0f, 0.35f, true, 60.0f, 560.0f, 55.0f, true, 75.0f, 85.0f, true, 60.0f, -5.0f },
    { "Acoustic Shine",  true, 20.0f, true, 35.0f,  true, -12.0f, true, 40.0f, 55.0f, true, 3.0f,   true, 18.0f, 0.45f, true, 15.0f, 300.0f, 22.0f, true, 40.0f, 60.0f, true, 35.0f, -1.0f },
} };

//--- MIDI (synths and keys played from MIDI) -----------------------------------
constexpr std::array<FxPreset, 6> midiPresets { {
    { "Synth Pad",  false, 0.0f, true, -10.0f, true, -8.0f,  true, 30.0f, 70.0f, true, 8.0f,  true, 60.0f, 0.25f, true, 30.0f, 480.0f, 40.0f, true, 70.0f, 85.0f, true, 65.0f,  -4.0f },
    { "Pluck",      true, 25.0f, true, 20.0f,  true, 5.0f,   true, 45.0f, 40.0f, true, 10.0f, true, 20.0f, 0.9f,  true, 40.0f, 300.0f, 45.0f, true, 35.0f, 55.0f, true, 30.0f,  -2.0f },
    { "Keys",       true, 10.0f, true, 15.0f,  true, -5.0f,  true, 35.0f, 50.0f, true, 6.0f,  true, 25.0f, 0.6f,  true, 18.0f, 340.0f, 28.0f, true, 45.0f, 65.0f, true, 40.0f,  -1.0f },
    { "Arp Glow",   true, 20.0f, true, 25.0f,  true, 0.0f,   true, 40.0f, 45.0f, true, 15.0f, true, 35.0f, 1.4f,  true, 55.0f, 375.0f, 55.0f, true, 50.0f, 70.0f, true, 55.0f,  -4.0f },
    { "Wide Lead",  true, 15.0f, true, 20.0f,  true, 12.0f,  true, 50.0f, 35.0f, true, 35.0f, true, 40.0f, 0.8f,  true, 30.0f, 420.0f, 38.0f, true, 40.0f, 60.0f, true, 80.0f,  -4.0f },
    { "Mono Synth", true, 20.0f, true, 0.0f,   true, 18.0f,  true, 55.0f, 30.0f, true, 45.0f, false, 0.0f, 0.6f,  true, 15.0f, 260.0f, 30.0f, true, 20.0f, 45.0f, true, -80.0f, -3.0f },
} };

//--- General (vocals and everything else; original presets kept) ----------------
constexpr std::array<FxPreset, 10> generalPresets { {
    { "Vocals",  true, 30.0f,  true, 20.0f,  true, 8.0f,   true, 45.0f, 40.0f, true, 8.0f,  true, 8.0f, 0.5f,   true, 20.0f, 375.0f, 30.0f, true, 35.0f, 60.0f, true, 10.0f, 0.0f },
    { "Piano",   true, 5.0f,   true, 10.0f,  true, -6.0f,  true, 20.0f, 65.0f, false, 0.0f, true, 5.0f, 0.4f,   true, 12.0f, 340.0f, 25.0f, true, 40.0f, 65.0f, true, 25.0f, 0.0f },
    { "Lo-Fi",   true, 15.0f,  true, -55.0f, true, -5.0f,  true, 30.0f, 35.0f, true, 30.0f, true, 35.0f, 0.35f, true, 15.0f, 300.0f, 35.0f, true, 20.0f, 45.0f, true, -25.0f, -3.0f },
    { "Ambient", false, 0.0f,  true, -10.0f, true, -10.0f, true, 15.0f, 75.0f, false, 0.0f, true, 45.0f, 0.3f,  true, 55.0f, 620.0f, 60.0f, true, 80.0f, 90.0f, true, 70.0f, -4.0f },
    { "Rock",    true, 20.0f,  true, 20.0f,  true, 10.0f,  true, 40.0f, 45.0f, true, 65.0f, true, 10.0f, 0.6f,  true, 20.0f, 320.0f, 30.0f, true, 15.0f, 45.0f, true, 15.0f, -4.0f },
    { "Pop",     true, 25.0f,  true, 25.0f,  true, 5.0f,   true, 50.0f, 40.0f, true, 10.0f, true, 15.0f, 0.7f,  true, 25.0f, 375.0f, 35.0f, true, 30.0f, 55.0f, true, 35.0f, -1.0f },
    { "Jazz",    true, 10.0f,  true, -15.0f, true, 8.0f,   true, 25.0f, 60.0f, true, 8.0f,  true, 10.0f, 0.45f, true, 10.0f, 300.0f, 22.0f, true, 35.0f, 60.0f, true, 20.0f, 0.0f },
    { "Hip-Hop", true, 30.0f,  true, -25.0f, true, 6.0f,   true, 60.0f, 25.0f, true, 25.0f, false, 0.0f, 0.6f,  true, 20.0f, 375.0f, 35.0f, true, 20.0f, 50.0f, true, 20.0f, -2.0f },
    { "Ballad",  true, 15.0f,  true, 5.0f,   true, 0.0f,   true, 35.0f, 55.0f, false, 0.0f, true, 25.0f, 0.5f,  true, 35.0f, 460.0f, 42.0f, true, 55.0f, 75.0f, true, 45.0f, -2.0f },
    { "Live",    true, 20.0f,  true, 10.0f,  true, 0.0f,   true, 30.0f, 50.0f, true, 5.0f,  true, 12.0f, 0.6f,  true, 30.0f, 380.0f, 38.0f, true, 45.0f, 70.0f, true, 40.0f, -1.0f },
} };

struct FxCategory
{
    const char* name;
    const char* description;
    const FxPreset* presets;
    int count;
};

// Not constexpr: the entries hold pointers into the preset arrays
// above, which some MSVC versions reject in a constexpr initializer.
const std::array<FxCategory, 5> fxCategories { {
    { "Drums",     "Punch, room and glue for kits and loops.",
      drumsPresets.data(),   static_cast<int>(drumsPresets.size()) },
    { "Bajos",     "Deep, round and growling bass, kept centred and solid.",
      bassPresets.data(),    static_cast<int>(bassPresets.size()) },
    { "Guitarras", "From acoustic shine to crunch, lead and ambient wash.",
      guitarPresets.data(),  static_cast<int>(guitarPresets.size()) },
    { "MIDI",      "For synths and keys played from MIDI: pads, plucks and arps.",
      midiPresets.data(),    static_cast<int>(midiPresets.size()) },
    { "General",   "Vocals, piano and full-mix starting points.",
      generalPresets.data(), static_cast<int>(generalPresets.size()) },
} };

constexpr int maxPresetsPerCategory = 10;

// Beginner mode: one-click sounds that simply load an existing section
// preset (category index, preset index into fxCategories), so Principiante
// and Avanzado always share the exact same settings. Labels are UTF-8
// escapes so the source stays plain ASCII.
struct BeginnerPresetChoice
{
    const char* label;
    int category;
    int preset;
};

constexpr std::array<BeginnerPresetChoice, 6> beginnerPresets { {
    { "Bater\xc3\xad" "a con pegada", 0, 1 }, // Drums > Punch
    { "Bajo profundo",                1, 1 }, // Bajos > Deep
    { "Guitarra limpia",              2, 2 }, // Guitarras > Clean
    { "Guitarra con garra",           2, 3 }, // Guitarras > Crunch
    { "Voz",                          4, 0 }, // General > Vocals
    { "Ambiente",                     4, 3 }, // General > Ambient
} };
} // namespace

//==============================================================================
class FxEditor : public jzare::EditorBase
{
public:
    explicit FxEditor(FxProcessor& processor)
        : jzare::EditorBase(processor, "JZARE FX",
                            "Drums, bass, guitars, MIDI and more  |  Jzare Pack 1.5.0")
    {
        jzare::styleSectionLabel(presetSectionLabel, "PRESET LIBRARY");
        addAndMakeVisible(presetSectionLabel);

        // Category tabs: one apartado per instrument family.
        for (size_t i = 0; i < categoryButtons.size(); ++i)
        {
            auto& button = categoryButtons[i];
            button.setButtonText(fxCategories[i].name);
            button.setClickingTogglesState(true);
            button.setRadioGroupId(1001);
            button.onClick = [this, i] { selectCategory(static_cast<int>(i)); };
            addAndMakeVisible(button);
        }

        // Preset buttons are reused per category (largest section has 10).
        for (size_t i = 0; i < presetButtons.size(); ++i)
        {
            auto& button = presetButtons[i];
            button.setClickingTogglesState(true);
            button.setRadioGroupId(1002);
            button.onClick = [this, i]
            {
                const auto& category = fxCategories[static_cast<size_t>(selectedCategory)];
                if (static_cast<int>(i) < category.count)
                {
                    appliedCategory = selectedCategory;
                    appliedPreset = static_cast<int>(i);
                    applyPreset(category.presets[i]);
                    refreshPresetButtons();
                }
            };
            addAndMakeVisible(button);
        }

        presetHintLabel.setFont(juce::Font(13.0f));
        presetHintLabel.setColour(juce::Label::textColourId,
                                  juce::Colour(0xff777777));
        presetHintLabel.setJustificationType(juce::Justification::centredLeft);
        addAndMakeVisible(presetHintLabel);

        jzare::styleSectionLabel(manualSectionLabel, "MANUAL CHAIN");
        addAndMakeVisible(manualSectionLabel);

        static constexpr std::array<const char*, 9> toggleIds {
            "gateOn", "toneOn", "midOn", "compOn", "driveOn",
            "chorusOn", "delayOn", "reverbOn", "widthOn"
        };
        static constexpr std::array<const char*, 9> amountIds {
            "gateAmt", "tone", "midAmt", "compAmt", "driveAmt",
            "chorusAmt", "delayAmt", "reverbAmt", "widthAmt"
        };
        static constexpr std::array<const char*, 9> effectNames {
            "Gate", "Tone", "Mid", "Comp", "Drive",
            "Chorus", "Delay", "Reverb", "Width"
        };
        static constexpr std::array<const char*, 9> knobNames {
            "Amount", "Tone", "Mid", "Amount", "Amount",
            "Amount", "Amount", "Amount", "Width"
        };
        static constexpr std::array<const char*, 10> captions {
            "Clean Up", "Dark / Bright", "Body", "Glue", "Warmth",
            "Movement", "Echo", "Space", "Stereo", "Level"
        };

        for (size_t i = 0; i < toggles.size(); ++i)
        {
            toggles[i].init(*this, proc.parameters, toggleIds[i], effectNames[i]);
            knobs[i].init(*this, proc.parameters, amountIds[i], knobNames[i], 0);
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

        characterLabel.setText("CHARACTER", juce::dontSendNotification);
        characterLabel.setFont(juce::Font(12.0f, juce::Font::bold));
        characterLabel.setColour(juce::Label::textColourId,
                                 juce::Colour(0xff777777));
        addAndMakeVisible(characterLabel);

        static constexpr std::array<const char*, 5> characterIds {
            "compAtk", "chorusRate", "delayTime", "delayFb", "reverbSize"
        };
        static constexpr std::array<const char*, 5> characterNames {
            "Comp Attack", "Chorus Rate", "Delay Time", "Delay Feedback",
            "Reverb Size"
        };
        static constexpr std::array<int, 5> characterDecimals { 0, 2, 0, 0, 0 };
        for (size_t i = 0; i < characterKnobs.size(); ++i)
            characterKnobs[i].init(*this, proc.parameters, characterIds[i],
                                   characterNames[i], characterDecimals[i]);

        flowLabel.setText(
            "Signal flow:  Gate  >  Tone  >  Mid  >  Comp  >  Drive  >  "
            "Chorus  >  Delay  >  Reverb  >  Width  >  Output",
            juce::dontSendNotification);
        flowLabel.setFont(juce::Font(12.5f));
        flowLabel.setColour(juce::Label::textColourId, juce::Colour(0xff999999));
        flowLabel.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(flowLabel);

        // --- Beginner mode panel (Principiante): big plain-Spanish controls
        // bound to the real parameters, plus one-click sounds that load the
        // existing section presets. Covers the content area only, so the
        // header mode toggle, power and colour swatches stay reachable.
        beginnerPanel.setTitle("Modo Principiante");
        beginnerPanel.accent = accent();
        addChildComponent(beginnerPanel);

        beginnerHint.setText(
            juce::String::fromUTF8(
                "Elige un sonido con un toque, o mueve los controles "
                "grandes. Todo queda guardado tambi\xc3\xa9" "n en Avanzado."),
            juce::dontSendNotification);
        beginnerHint.setFont(juce::Font(14.0f));
        beginnerHint.setColour(juce::Label::textColourId,
                               juce::Colour(0xff777777));
        beginnerPanel.addAndMakeVisible(beginnerHint);

        jzare::styleSectionLabel(beginnerPresetLabel, "SONIDOS LISTOS");
        beginnerPanel.addAndMakeVisible(beginnerPresetLabel);
        jzare::styleSectionLabel(beginnerKnobLabel, "CONTROLES GRANDES");
        beginnerPanel.addAndMakeVisible(beginnerKnobLabel);

        for (size_t i = 0; i < beginnerPresetButtons.size(); ++i)
        {
            auto& button = beginnerPresetButtons[i];
            button.setButtonText(
                juce::String::fromUTF8(beginnerPresets[i].label));
            button.setClickingTogglesState(true);
            button.setRadioGroupId(1003);
            button.onClick = [this, i]
            {
                const auto& choice = beginnerPresets[i];
                const auto& category =
                    fxCategories[static_cast<size_t>(choice.category)];
                if (choice.preset < category.count)
                {
                    appliedCategory = choice.category;
                    appliedPreset = choice.preset;
                    selectCategory(choice.category);
                    applyPreset(category.presets[choice.preset]);
                    beginnerHint.setText(
                        juce::String::fromUTF8(choice.label)
                            + juce::String::fromUTF8(
                                  " cargado. Mueve los controles grandes "
                                  "a tu gusto."),
                        juce::dontSendNotification);
                }
            };
            beginnerPanel.addAndMakeVisible(button);
        }

        // Each big knob is the real parameter (same attachment mechanism as
        // the manual chain, so both modes stay in sync). Moving a knob in
        // Principiante also switches its stage on, so e.g. Espacio always
        // does something even if Reverb was off in Avanzado; preset loads
        // and Avanzado edits do not trigger this (the beginner slider is
        // not being dragged then), so no setting is changed behind the
        // user's back.
        static constexpr std::array<const char*, 8> beginnerIds {
            "compAmt", "driveAmt", "tone", "chorusAmt",
            "delayAmt", "reverbAmt", "widthAmt", "output"
        };
        static constexpr std::array<const char*, 8> beginnerOnIds {
            "compOn", "driveOn", "toneOn", "chorusOn",
            "delayOn", "reverbOn", "widthOn", nullptr
        };
        static constexpr std::array<const char*, 8> beginnerNames {
            "Fuerza", "Garra", "Brillo", "Movimiento",
            "Eco", "Espacio", "Ancho", "Volumen"
        };
        static constexpr std::array<const char*, 8> beginnerCaptionText {
            "pega y une el sonido",
            "calor y distorsi\xc3\xb3" "n",
            "oscuro o brillante",
            "movimiento suave",
            "repeticiones",
            "sala y ambiente",
            "mono o est\xc3\xa9" "reo",
            "nivel final"
        };
        for (size_t i = 0; i < beginnerKnobs.size(); ++i)
        {
            beginnerKnobs[i].init(beginnerPanel, proc.parameters,
                                  beginnerIds[i], beginnerNames[i],
                                  i == 7 ? 1 : 0);
            beginnerKnobs[i].label.setFont(juce::Font(16.0f, juce::Font::bold));
            beginnerKnobs[i].label.setColour(juce::Label::textColourId,
                                             juce::Colour(0xff2b2b2b));
            beginnerKnobs[i].slider.setTextBoxStyle(
                juce::Slider::TextBoxBelow, false, 90, 22);
            if (beginnerOnIds[i] != nullptr)
            {
                const char* onId = beginnerOnIds[i];
                beginnerKnobs[i].slider.onValueChange = [this, i, onId]
                {
                    auto& slider = beginnerKnobs[i].slider;
                    if (beginnerPanel.isVisible()
                        && (slider.isMouseButtonDown()
                            || slider.hasKeyboardFocus(true))
                        && std::abs(slider.getValue()) > 0.5)
                        setParameterValue(onId, 1.0f);
                };
            }
            beginnerCaptions[i].setText(
                juce::String::fromUTF8(beginnerCaptionText[i]),
                juce::dontSendNotification);
            beginnerCaptions[i].setFont(juce::Font(12.0f));
            beginnerCaptions[i].setColour(juce::Label::textColourId,
                                          juce::Colour(0xff999999));
            beginnerCaptions[i].setJustificationType(
                juce::Justification::centred);
            beginnerPanel.addAndMakeVisible(beginnerCaptions[i]);
        }

        beginnerFooter.setText(
            juce::String::fromUTF8(
                "Sin perder nada: en Avanzado ves y ajustas todo el detalle."),
            juce::dontSendNotification);
        beginnerFooter.setFont(juce::Font(13.0f));
        beginnerFooter.setColour(juce::Label::textColourId,
                                 juce::Colour(0xff999999));
        beginnerFooter.setJustificationType(juce::Justification::centred);
        beginnerPanel.addAndMakeVisible(beginnerFooter);

        selectCategory(0);
        initSize(1180, 780);
        applyUiMode();
        applyUiStyle();
    }

    void onUiStyleChanged(bool /*realistic*/) override
    {
        beginnerPanel.repaint();
        repaint();
    }

    void paintContent(juce::Graphics& g) override
    {
        drawPanel(g, presetPanelBounds());
        drawPanel(g, manualPanelBounds());

        if (isRealisticStyle())
        {
            // Inset hardware frames inside both panels: dark shadow line
            // near the top/left edge, light bevel near the bottom/right.
            // Minimalista keeps the flat drawPanel look only.
            for (const auto panel : { presetPanelBounds(), manualPanelBounds() })
            {
                const auto inset = panel.toFloat().reduced(6.0f);
                g.setColour(juce::Colours::black.withAlpha(0.10f));
                g.drawRoundedRectangle(inset, 12.0f, 1.4f);
                g.setColour(juce::Colours::white.withAlpha(0.85f));
                g.drawLine(inset.getX() + 14.0f, inset.getBottom() - 0.8f,
                           inset.getRight() - 14.0f, inset.getBottom() - 0.8f,
                           1.2f);
                g.drawLine(inset.getRight() - 0.8f, inset.getY() + 14.0f,
                           inset.getRight() - 0.8f, inset.getBottom() - 14.0f,
                           1.2f);
            }
        }

        // Thin dividers between the effect columns (accent only).
        const auto manual = manualPanelBounds();
        const int columnWidth = (manual.getWidth() - 40) / 10;
        for (int i = 1; i < 10; ++i)
        {
            const float x = static_cast<float>(manual.getX() + 20 + i * columnWidth);
            g.setColour(accent().withAlpha(i == 9 ? 0.45f : 0.18f));
            g.drawLine(x, static_cast<float>(manual.getY() + 46),
                       x, static_cast<float>(manual.getBottom() - 150), 1.0f);
        }
        g.setColour(accent().withAlpha(0.18f));
        g.drawLine(static_cast<float>(manual.getX() + 20),
                   static_cast<float>(manual.getY() + 264),
                   static_cast<float>(manual.getRight() - 20),
                   static_cast<float>(manual.getY() + 264), 1.0f);
    }

    void layoutContent(int width, int height) override
    {
        // Stored for presetPanelBounds()/manualPanelBounds(), which
        // paintContent() also needs (it receives no size).
        storedContentWidth = width;
        storedContentHeight = height;

        const auto preset = presetPanelBounds();
        presetSectionLabel.setBounds(preset.getX() + 20, preset.getY() + 12, 240, 20);

        const int tabWidth = (preset.getWidth() - 40 - 4 * 10) / 5;
        for (size_t i = 0; i < categoryButtons.size(); ++i)
            categoryButtons[i].setBounds(
                preset.getX() + 20 + static_cast<int>(i) * (tabWidth + 10),
                preset.getY() + 38, tabWidth, 34);

        const int presetWidth = (preset.getWidth() - 40 - 4 * 10) / 5;
        for (size_t i = 0; i < presetButtons.size(); ++i)
        {
            const int column = static_cast<int>(i) % 5;
            const int row = static_cast<int>(i) / 5;
            presetButtons[i].setBounds(
                preset.getX() + 20 + column * (presetWidth + 10),
                preset.getY() + 82 + row * 44, presetWidth, 36);
        }
        presetHintLabel.setBounds(preset.getX() + 20, preset.getY() + 168,
                                  preset.getWidth() - 40, 20);

        const auto manual = manualPanelBounds();
        manualSectionLabel.setBounds(manual.getX() + 20, manual.getY() + 12, 240, 20);

        const int columnWidth = (manual.getWidth() - 40) / 10;
        for (size_t i = 0; i < toggles.size(); ++i)
        {
            const int columnX = manual.getX() + 20 + static_cast<int>(i) * columnWidth;
            toggles[i].setBounds({ columnX + 8, manual.getY() + 44,
                                   columnWidth - 16, 28 });
            knobs[i].setBounds({ columnX + 8, manual.getY() + 80,
                                 columnWidth - 16, 156 });
            captionLabels[i].setBounds(columnX + 4, manual.getY() + 240,
                                       columnWidth - 8, 18);
        }

        const int outputX = manual.getX() + 20 + 9 * columnWidth;
        outputKnob.setBounds({ outputX + 8, manual.getY() + 80,
                               columnWidth - 16, 156 });
        captionLabels[9].setBounds(outputX + 4, manual.getY() + 240,
                                   columnWidth - 8, 18);

        characterLabel.setBounds(manual.getX() + 20, manual.getY() + 272, 140, 18);
        const int characterAreaX = manual.getX() + 170;
        const int characterWidth = (manual.getWidth() - 170 - 20) / 5;
        for (size_t i = 0; i < characterKnobs.size(); ++i)
            characterKnobs[i].setBounds(
                { characterAreaX + static_cast<int>(i) * characterWidth,
                  manual.getY() + 268, characterWidth - 16, 96 });

        flowLabel.setBounds(manual.getX() + 20, manual.getBottom() - 30,
                            manual.getWidth() - 40, 20);

        // Beginner panel covers both advanced panels (content area only).
        beginnerPanel.setBounds(24, 94, width - 48, 622);
        const int innerWidth = beginnerPanel.getWidth() - 48;

        beginnerHint.setBounds(24, 44, innerWidth, 22);
        beginnerPresetLabel.setBounds(24, 80, 300, 20);

        const int presetButtonWidth = (innerWidth - 2 * 14) / 3;
        for (size_t i = 0; i < beginnerPresetButtons.size(); ++i)
        {
            const int column = static_cast<int>(i) % 3;
            const int row = static_cast<int>(i) / 3;
            beginnerPresetButtons[i].setBounds(
                24 + column * (presetButtonWidth + 14),
                106 + row * 74, presetButtonWidth, 60);
        }

        beginnerKnobLabel.setBounds(24, 262, 300, 20);
        const int beginnerColumnWidth = innerWidth / 8;
        for (size_t i = 0; i < beginnerKnobs.size(); ++i)
        {
            const int columnX = 24 + static_cast<int>(i) * beginnerColumnWidth;
            beginnerKnobs[i].setBounds({ columnX + 6, 290,
                                         beginnerColumnWidth - 12, 210 });
            beginnerCaptions[i].setBounds(columnX + 2, 504,
                                          beginnerColumnWidth - 4, 20);
        }
        beginnerFooter.setBounds(24, 556, innerWidth, 22);
    }

    void onUiModeChanged(bool beginner) override
    {
        beginnerPanel.setVisible(beginner);
        if (beginner)
            beginnerPanel.toFront(false);
        repaint();
    }

    void onTimerTick() override
    {
        if (beginnerPanel.accent != accent())
        {
            beginnerPanel.accent = accent();
            beginnerPanel.repaint();
        }
        // Keep the one-click sound highlight honest if a preset was loaded
        // from the advanced library instead.
        for (size_t i = 0; i < beginnerPresetButtons.size(); ++i)
        {
            const bool selected =
                appliedCategory == beginnerPresets[i].category
                && appliedPreset == beginnerPresets[i].preset;
            if (beginnerPresetButtons[i].getToggleState() != selected)
                beginnerPresetButtons[i].setToggleState(
                    selected, juce::dontSendNotification);
        }
    }

private:
    juce::Rectangle<int> presetPanelBounds() const
    {
        return { 24, 94, storedContentWidth - 48, 196 };
    }

    juce::Rectangle<int> manualPanelBounds() const
    {
        return { 24, 302, storedContentWidth - 48, 414 };
    }

    void selectCategory(int index)
    {
        selectedCategory = juce::jlimit(
            0, static_cast<int>(fxCategories.size()) - 1, index);
        for (size_t i = 0; i < categoryButtons.size(); ++i)
            categoryButtons[i].setToggleState(
                static_cast<int>(i) == selectedCategory,
                juce::dontSendNotification);
        presetHintLabel.setText(
            fxCategories[static_cast<size_t>(selectedCategory)].description,
            juce::dontSendNotification);
        refreshPresetButtons();
    }

    void refreshPresetButtons()
    {
        const auto& category = fxCategories[static_cast<size_t>(selectedCategory)];
        for (size_t i = 0; i < presetButtons.size(); ++i)
        {
            const bool visible = static_cast<int>(i) < category.count;
            presetButtons[i].setVisible(visible);
            if (visible)
            {
                presetButtons[i].setButtonText(category.presets[i].name);
                presetButtons[i].setToggleState(
                    appliedCategory == selectedCategory
                        && appliedPreset == static_cast<int>(i),
                    juce::dontSendNotification);
            }
        }
    }

    void setParameterValue(const char* id, float value)
    {
        if (auto* param = proc.parameters.getParameter(id))
            param->setValueNotifyingHost(param->convertTo0to1(value));
    }

    void applyPreset(const FxPreset& preset)
    {
        setParameterValue("gateOn",     preset.gateOn   ? 1.0f : 0.0f);
        setParameterValue("gateAmt",    preset.gateAmt);
        setParameterValue("toneOn",     preset.toneOn   ? 1.0f : 0.0f);
        setParameterValue("tone",       preset.tone);
        setParameterValue("midOn",      preset.midOn    ? 1.0f : 0.0f);
        setParameterValue("midAmt",     preset.midAmt);
        setParameterValue("compOn",     preset.compOn   ? 1.0f : 0.0f);
        setParameterValue("compAmt",    preset.compAmt);
        setParameterValue("compAtk",    preset.compAtk);
        setParameterValue("driveOn",    preset.driveOn  ? 1.0f : 0.0f);
        setParameterValue("driveAmt",   preset.driveAmt);
        setParameterValue("chorusOn",   preset.chorusOn ? 1.0f : 0.0f);
        setParameterValue("chorusAmt",  preset.chorusAmt);
        setParameterValue("chorusRate", preset.chorusRate);
        setParameterValue("delayOn",    preset.delayOn  ? 1.0f : 0.0f);
        setParameterValue("delayAmt",   preset.delayAmt);
        setParameterValue("delayTime",  preset.delayTime);
        setParameterValue("delayFb",    preset.delayFb);
        setParameterValue("reverbOn",   preset.reverbOn ? 1.0f : 0.0f);
        setParameterValue("reverbAmt",  preset.reverbAmt);
        setParameterValue("reverbSize", preset.reverbSize);
        setParameterValue("widthOn",    preset.widthOn  ? 1.0f : 0.0f);
        setParameterValue("widthAmt",   preset.widthAmt);
        setParameterValue("output",     preset.output);

        presetHintLabel.setText(
            juce::String(preset.name)
                + " loaded - the manual chain below stays fully editable.",
            juce::dontSendNotification);
    }

    juce::Label presetSectionLabel, manualSectionLabel;
    std::array<juce::TextButton, 5> categoryButtons;
    std::array<juce::TextButton, maxPresetsPerCategory> presetButtons;
    juce::Label presetHintLabel;
    std::array<jzare::Toggle, 9> toggles;
    std::array<jzare::Knob, 9> knobs;
    jzare::Knob outputKnob;
    std::array<juce::Label, 10> captionLabels;
    juce::Label characterLabel;
    std::array<jzare::Knob, 5> characterKnobs;
    juce::Label flowLabel;

    jzare::BeginnerPanel beginnerPanel;
    juce::Label beginnerHint, beginnerPresetLabel, beginnerKnobLabel;
    juce::Label beginnerFooter;
    std::array<juce::TextButton, 6> beginnerPresetButtons;
    std::array<jzare::Knob, 8> beginnerKnobs;
    std::array<juce::Label, 8> beginnerCaptions;

    // Named so they do not hide EditorBase::contentWidth()/contentHeight().
    int storedContentWidth = 1180;
    int storedContentHeight = 780;
    int selectedCategory = 0;
    int appliedCategory = -1;
    int appliedPreset = -1;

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
