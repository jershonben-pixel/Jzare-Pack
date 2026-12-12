// Jzare Spectrum - spectrogram and audio analyzer (Jzare Pack).
// Passes audio through unchanged while analyzing it: scrolling
// spectrogram, spectrum curve with peak hold, waveform, level meters,
// LUFS-style loudness, stereo goniometer and correlation. White
// minimalist interface, accent colour only in thin lines.

#include "Common.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

class SpectrumEditor;

//==============================================================================
class SpectrumProcessor : public jzare::ProcessorBase
{
public:
    SpectrumProcessor()
        : jzare::ProcessorBase(createParameterLayout())
    {
    }

    const juce::String getName() const override { return "Jzare Spectrum"; }
    juce::AudioProcessorEditor* createEditor() override;

    static constexpr int historySize = 32768; // power of two

    void prepare(double sampleRate, int /*samplesPerBlock*/) override
    {
        const double sr = juce::jmax(1000.0, sampleRate);
        for (int ch = 0; ch < 2; ++ch)
        {
            // K-weighting approximation: high shelf (+4 dB at 1.68 kHz)
            // followed by a 38 Hz high-pass, per channel.
            shelf[ch].c = jzare::makeBiquad(1, 1680.0, 4.0, 0.707, sr);
            shelf[ch].reset();
            highPass[ch].c = jzare::makeBiquad(3, 38.0, 0.0, 0.5, sr);
            highPass[ch].reset();
        }
        writePos.store(0);
        totalWritten.store(0);
        resetMeasurements();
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

        if (!isPowered())
            return; // bypassed: audio passes, analysis stops

        if (resetRequested.exchange(false))
            resetMeasurements();

        const float* left = buffer.getReadPointer(0);
        const float* right = numChannels > 1 ? buffer.getReadPointer(1) : left;
        const double sr = juce::jmax(1000.0, currentSampleRate);

        float peakL = 0.0f, peakR = 0.0f, truePeak = 0.0f;
        double sumSqL = 0.0, sumSqR = 0.0, sumLR = 0.0;
        double kSumSq = 0.0;
        int pos = writePos.load(std::memory_order_relaxed);
        float prevL = lastSampleL, prevR = lastSampleR;

        for (int i = 0; i < numSamples; ++i)
        {
            const float l = left[i];
            const float r = right[i];
            monoHistory[(size_t) pos] = 0.5f * (l + r);
            leftHistory[(size_t) pos] = l;
            rightHistory[(size_t) pos] = r;
            pos = (pos + 1) & (historySize - 1);

            peakL = juce::jmax(peakL, std::abs(l));
            peakR = juce::jmax(peakR, std::abs(r));
            // Simple inter-sample (true-peak-ish) estimate from midpoints.
            truePeak = juce::jmax(truePeak,
                                  juce::jmax(std::abs(0.5f * (prevL + l)),
                                             std::abs(0.5f * (prevR + r))));
            prevL = l; prevR = r;
            sumSqL += (double) l * l;
            sumSqR += (double) r * r;
            sumLR += (double) l * r;

            const double kl = highPass[0].process(shelf[0].process(l));
            const double kr = highPass[1].process(shelf[1].process(r));
            kSumSq += kl * kl + kr * kr;
        }
        lastSampleL = prevL; lastSampleR = prevR;
        writePos.store(pos, std::memory_order_relaxed);
        totalWritten.fetch_add(numSamples, std::memory_order_relaxed);

        const double n = (double) numSamples;
        peakDbL.store(linearToDb(peakL));
        peakDbR.store(linearToDb(peakR));
        rmsDbL.store(linearToDb((float) std::sqrt(sumSqL / n)));
        rmsDbR.store(linearToDb((float) std::sqrt(sumSqR / n)));
        truePeakDb.store(linearToDb(juce::jmax(truePeak, juce::jmax(peakL, peakR))));
        if (peakL >= 0.999f || peakR >= 0.999f)
            clipped.store(true);

        // Correlation and balance from exponentially averaged energies.
        const double aCorr = 1.0 - std::exp(-n / (0.30 * sr));
        avgLR += aCorr * (sumLR / n - avgLR);
        avgLL += aCorr * (sumSqL / n - avgLL);
        avgRR += aCorr * (sumSqR / n - avgRR);
        const double denom = std::sqrt(juce::jmax(1.0e-12, avgLL * avgRR));
        correlation.store((float) juce::jlimit(-1.0, 1.0, avgLR / denom));
        const double balDenom = juce::jmax(1.0e-12, avgLL + avgRR);
        balance.store((float) juce::jlimit(-1.0, 1.0, (avgRR - avgLL) / balDenom));

        // Loudness: momentary (400 ms), short-term (3 s), integrated.
        const double blockMs = kSumSq / n; // summed over both channels
        const double aMom = 1.0 - std::exp(-n / (0.40 * sr));
        const double aShort = 1.0 - std::exp(-n / (3.0 * sr));
        momentaryMs += aMom * (blockMs - momentaryMs);
        shortTermMs += aShort * (blockMs - shortTermMs);
        integratedSumSq += kSumSq;
        integratedSamples += numSamples;
        momentaryLufs.store(msToLufs(momentaryMs));
        shortTermLufs.store(msToLufs(shortTermMs));
        integratedLufs.store(integratedSamples > 0
                                 ? msToLufs(integratedSumSq / (double) integratedSamples)
                                 : -70.0f);
    }

    // ---- data read by the editor (message thread) ----
    void copyLatestMono(float* dest, int count) const
    {
        const int end = writePos.load(std::memory_order_relaxed);
        for (int i = 0; i < count; ++i)
            dest[i] = monoHistory[(size_t) ((end - count + i) & (historySize - 1))];
    }
    void copyLatestStereo(std::vector<float>& outL, std::vector<float>& outR,
                          int count) const
    {
        outL.resize((size_t) count);
        outR.resize((size_t) count);
        const int end = writePos.load(std::memory_order_relaxed);
        for (int i = 0; i < count; ++i)
        {
            const size_t idx = (size_t) ((end - count + i) & (historySize - 1));
            outL[(size_t) i] = leftHistory[idx];
            outR[(size_t) i] = rightHistory[idx];
        }
    }
    long long getTotalWritten() const { return totalWritten.load(std::memory_order_relaxed); }
    void requestReset() { resetRequested.store(true); clipped.store(false); }

    std::atomic<float> peakDbL { -70.0f }, peakDbR { -70.0f };
    std::atomic<float> rmsDbL { -70.0f }, rmsDbR { -70.0f };
    std::atomic<float> truePeakDb { -70.0f };
    std::atomic<float> correlation { 0.0f }, balance { 0.0f };
    std::atomic<float> momentaryLufs { -70.0f }, shortTermLufs { -70.0f };
    std::atomic<float> integratedLufs { -70.0f };
    std::atomic<bool> clipped { false };

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout()
    {
        juce::AudioProcessorValueTreeState::ParameterLayout layout;
        layout.add(jzare::choiceParameter("fftSize", "FFT Size",
                                          { "512", "1024", "2048", "4096", "8192" }, 2));
        layout.add(jzare::choiceParameter("window", "Window",
                                          { "Hann", "Hamming", "Blackman" }, 0));
        layout.add(jzare::floatParameter("freqMin", "Freq Min", 20.0f, 1000.0f, 20.0f, 100.0f));
        layout.add(jzare::floatParameter("freqMax", "Freq Max", 1000.0f, 20000.0f, 20000.0f, 8000.0f));
        layout.add(jzare::floatParameter("floorDb", "Floor", -120.0f, -40.0f, -90.0f));
        layout.add(jzare::floatParameter("speed", "Speed", 0.25f, 4.0f, 1.0f, 1.0f));
        layout.add(jzare::floatParameter("smoothing", "Smoothing", 0.0f, 100.0f, 50.0f));
        layout.add(jzare::choiceParameter("tilt", "Tilt",
                                          { "0 dB/oct", "+3 dB/oct", "+4.5 dB/oct" }, 0));
        layout.add(jzare::boolParameter("peakHold", "Peak Hold", true));
        layout.add(jzare::boolParameter("freeze", "Freeze", false));
        layout.add(jzare::beginnerModeParameter());
        layout.add(jzare::uiStyleParameter());
        layout.add(jzare::powerParameter());
        layout.add(jzare::accentParameter());
        return layout;
    }

    static float linearToDb(float linear)
    {
        return juce::jmax(-70.0f, 20.0f * std::log10(juce::jmax(1.0e-9f, linear)));
    }
    static float msToLufs(double meanSquare)
    {
        if (meanSquare <= 1.0e-12)
            return -70.0f;
        return juce::jmax(-70.0f, (float) (-0.691 + 10.0 * std::log10(meanSquare)));
    }
    void resetMeasurements()
    {
        avgLR = avgLL = avgRR = 0.0;
        momentaryMs = shortTermMs = 0.0;
        integratedSumSq = 0.0;
        integratedSamples = 0;
        momentaryLufs.store(-70.0f);
        shortTermLufs.store(-70.0f);
        integratedLufs.store(-70.0f);
        clipped.store(false);
    }

    std::array<float, historySize> monoHistory {};
    std::array<float, historySize> leftHistory {};
    std::array<float, historySize> rightHistory {};
    std::atomic<int> writePos { 0 };
    std::atomic<long long> totalWritten { 0 };
    std::atomic<bool> resetRequested { false };

    jzare::Biquad shelf[2], highPass[2];
    float lastSampleL = 0.0f, lastSampleR = 0.0f;
    double avgLR = 0.0, avgLL = 0.0, avgRR = 0.0;
    double momentaryMs = 0.0, shortTermMs = 0.0;
    double integratedSumSq = 0.0;
    long long integratedSamples = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SpectrumProcessor)
};

//==============================================================================
// Main analysis view: spectrogram waterfall, spectrum curve, waveform or
// stereo goniometer, depending on the selected tab. White background,
// thin accent lines, grey grid.
class SpectrumView : public juce::Component
{
public:
    SpectrumView() = default;

    enum Mode { spectrogram = 0, spectrum, waveform, stereo };

    void setMode(int newMode) { mode = newMode; repaint(); }
    void setAccent(juce::Colour c) { accent = c; repaint(); }
    void setRealisticStyle(bool realistic)
    {
        realisticStyle = realistic;
        repaint();
    }
    void setRange(float minHz, float maxHz, float floor)
    {
        freqMin = juce::jmax(10.0f, minHz);
        freqMax = juce::jmax(freqMin * 1.5f, maxHz);
        floorDb = floor;
    }
    void setSpectrum(const std::vector<float>& db, const std::vector<float>& peak,
                     int fft, double sampleRate, bool showPeak)
    {
        spectrumDb = db;
        peakHoldDb = peak;
        fftSize = fft;
        sr = sampleRate;
        showPeakHold = showPeak;
        repaint();
    }
    void setWaveform(std::vector<float> l, std::vector<float> r)
    {
        waveL = std::move(l);
        waveR = std::move(r);
        if (mode == waveform || mode == stereo)
            repaint();
    }
    void setFrozen(bool f) { frozen = f; repaint(); }
    void setPowered(bool p) { powered = p; repaint(); }

    // Scroll the waterfall left and paint the newest column(s) at the right.
    void pushSpectrogramColumn(const std::vector<float>& db, int fft,
                               double sampleRate, int pixels)
    {
        ensureSpectrogramImage();
        if (!spectrogramImage.isValid() || db.empty() || pixels <= 0)
            return;
        const int w = spectrogramImage.getWidth();
        const int h = spectrogramImage.getHeight();
        pixels = juce::jmin(pixels, w);
        spectrogramImage.moveImageSection(0, 0, pixels, 0, w - pixels, h);

        for (int x = w - pixels; x < w; ++x)
            for (int y = 0; y < h; ++y)
            {
                const float freq = yToFreq((float) y, (float) h);
                const float value = dbAtFrequency(db, fft, sampleRate, freq);
                const float t = juce::jlimit(0.0f, 1.0f,
                                             (value - floorDb) / (0.0f - floorDb));
                auto colour = juce::Colours::white.interpolatedWith(
                    accent, std::pow(t, 0.65f));
                if (t > 0.92f)
                    colour = accent.darker(0.35f);
                spectrogramImage.setPixelAt(x, y, colour);
            }
        if (mode == spectrogram)
            repaint();
    }

    float hoverFrequency() const
    {
        if (!hoverInside || (mode != spectrogram && mode != spectrum))
            return 0.0f;
        const auto plot = plotBounds();
        const float prop = ((float) hoverPos.x - plot.getX()) / (float) plot.getWidth();
        if (mode == spectrum)
            return xPropToFreq(juce::jlimit(0.0f, 1.0f, prop));
        const float yProp = ((float) hoverPos.y - plot.getY()) / (float) plot.getHeight();
        return yToFreq(yProp * (float) plot.getHeight(), (float) plot.getHeight());
    }
    float hoverDb() const
    {
        if (!hoverInside || spectrumDb.empty())
            return floorDb;
        if (mode == spectrum)
        {
            const auto plot = plotBounds();
            const float prop = ((float) hoverPos.y - plot.getY()) / (float) plot.getHeight();
            return juce::jlimit(floorDb, 0.0f, prop * floorDb);
        }
        return dbAtFrequency(spectrumDb, fftSize, sr, hoverFrequency());
    }
    bool isHovering() const { return hoverInside; }

    void resized() override { spectrogramImage = juce::Image(); }

    void mouseMove(const juce::MouseEvent& e) override
    {
        hoverPos = e.getPosition();
        hoverInside = plotBounds().contains(hoverPos);
        repaint();
    }
    void mouseExit(const juce::MouseEvent&) override
    {
        hoverInside = false;
        repaint();
    }

    void paint(juce::Graphics& g) override
    {
        auto bounds = getLocalBounds().toFloat();
        if (realisticStyle)
        {
            // Inset hardware display: brushed light-grey face, bevelled
            // outer frame, accent line kept just inside the bezel.
            g.setGradientFill(juce::ColourGradient(
                juce::Colour(0xfff5f7f8), bounds.getTopLeft(),
                juce::Colour(0xffe2e7e9), bounds.getBottomLeft(), false));
            g.fillRoundedRectangle(bounds, 16.0f);
            g.setColour(juce::Colour(0xff9aa3a8));
            g.drawRoundedRectangle(bounds.reduced(0.7f), 16.0f, 1.4f);
            g.setColour(juce::Colours::white.withAlpha(0.9f));
            g.drawRoundedRectangle(bounds.reduced(2.3f), 14.0f, 1.0f);
            g.setColour(accent.withAlpha(0.8f));
            g.drawRoundedRectangle(bounds.reduced(4.0f), 12.0f, 1.0f);
        }
        else
        {
            g.setColour(juce::Colours::white);
            g.fillRoundedRectangle(bounds, 16.0f);
            g.setColour(accent);
            g.drawRoundedRectangle(bounds.reduced(0.6f), 16.0f, 1.2f);
        }

        const auto plot = plotBounds();
        g.saveState();
        g.reduceClipRegion(plot);

        if (mode == spectrogram)
            paintSpectrogram(g, plot);
        else if (mode == spectrum)
            paintSpectrum(g, plot);
        else if (mode == waveform)
            paintWaveform(g, plot);
        else
            paintStereo(g, plot);

        g.restoreState();
        paintGridLabels(g, plot);

        if (hoverInside && (mode == spectrogram || mode == spectrum))
        {
            g.setColour(accent.withAlpha(0.55f));
            g.drawLine((float) hoverPos.x, (float) plot.getY(),
                       (float) hoverPos.x, (float) plot.getBottom(), 1.0f);
            if (mode == spectrogram)
                g.drawLine((float) plot.getX(), (float) hoverPos.y,
                           (float) plot.getRight(), (float) hoverPos.y, 1.0f);
        }
        if (!powered || frozen)
        {
            g.setColour(juce::Colours::white.withAlpha(0.55f));
            g.fillRoundedRectangle(bounds, 16.0f);
            g.setColour(juce::Colour(0xff777777));
            g.setFont(juce::Font(15.0f, juce::Font::bold));
            g.drawText(!powered ? "Power off" : "Freeze", getLocalBounds(),
                       juce::Justification::centred);
        }
    }

private:
    juce::Rectangle<int> plotBounds() const
    {
        // Leave room for frequency labels (bottom) and dB labels (left).
        return getLocalBounds().reduced(14).withTrimmedLeft(34).withTrimmedBottom(22);
    }
    float xPropToFreq(float prop) const
    {
        return freqMin * std::pow(freqMax / freqMin, prop);
    }
    float freqToXProp(float freq) const
    {
        return std::log(juce::jmax(freqMin, freq) / freqMin)
             / std::log(freqMax / freqMin);
    }
    float yToFreq(float y, float height) const
    {
        // Top of the spectrogram is the highest frequency.
        const float prop = 1.0f - juce::jlimit(0.0f, 1.0f, y / juce::jmax(1.0f, height));
        return xPropToFreq(prop);
    }
    static float dbAtFrequency(const std::vector<float>& db, int fft,
                               double sampleRate, float freq)
    {
        if (db.empty() || fft <= 0 || sampleRate <= 0)
            return -120.0f;
        const float binFloat = freq * (float) fft / (float) sampleRate;
        const int bin = juce::jlimit(0, (int) db.size() - 1, (int) std::round(binFloat));
        return db[(size_t) bin];
    }
    void ensureSpectrogramImage()
    {
        const auto plot = plotBounds();
        if (!spectrogramImage.isValid()
            || spectrogramImage.getWidth() != plot.getWidth()
            || spectrogramImage.getHeight() != plot.getHeight())
        {
            spectrogramImage = juce::Image(juce::Image::RGB,
                                           juce::jmax(1, plot.getWidth()),
                                           juce::jmax(1, plot.getHeight()), true);
            juce::Graphics ig(spectrogramImage);
            ig.fillAll(juce::Colours::white);
        }
    }

    void paintSpectrogram(juce::Graphics& g, juce::Rectangle<int> plot)
    {
        ensureSpectrogramImage();
        g.drawImageAt(spectrogramImage, plot.getX(), plot.getY());
    }

    void paintSpectrum(juce::Graphics& g, juce::Rectangle<int> plot)
    {
        // Grid: decades and dB lines.
        g.setFont(juce::Font(10.5f));
        for (float f : { 20.0f, 50.0f, 100.0f, 200.0f, 500.0f, 1000.0f,
                         2000.0f, 5000.0f, 10000.0f, 20000.0f })
        {
            if (f < freqMin || f > freqMax)
                continue;
            const float x = plot.getX() + freqToXProp(f) * (float) plot.getWidth();
            g.setColour(juce::Colour(0xffe4e4e4));
            g.drawLine(x, (float) plot.getY(), x, (float) plot.getBottom(), 1.0f);
        }
        for (float db = 0.0f; db >= floorDb; db -= 12.0f)
        {
            const float y = plot.getY() + (db / floorDb) * (float) plot.getHeight();
            g.setColour(juce::Colour(0xffe4e4e4));
            g.drawLine((float) plot.getX(), y, (float) plot.getRight(), y, 1.0f);
        }
        if (spectrumDb.empty())
            return;

        const auto curve = [this, plot](const std::vector<float>& db)
        {
            juce::Path path;
            const int steps = juce::jmax(2, plot.getWidth());
            for (int i = 0; i <= steps; ++i)
            {
                const float prop = (float) i / (float) steps;
                const float freq = xPropToFreq(prop);
                const float value = juce::jlimit(floorDb, 6.0f,
                    dbAtFrequency(db, fftSize, sr, freq));
                const float x = plot.getX() + prop * (float) plot.getWidth();
                const float y = plot.getY()
                    + juce::jlimit(0.0f, 1.0f, value / floorDb) * (float) plot.getHeight();
                if (i == 0)
                    path.startNewSubPath(x, y);
                else
                    path.lineTo(x, y);
            }
            return path;
        };

        if (showPeakHold && !peakHoldDb.empty())
        {
            g.setColour(accent.withAlpha(0.35f));
            g.strokePath(curve(peakHoldDb), juce::PathStrokeType(1.2f));
        }
        auto path = curve(spectrumDb);
        g.setColour(accent.withAlpha(0.10f));
        juce::Path fill = path;
        fill.lineTo((float) plot.getRight(), (float) plot.getBottom());
        fill.lineTo((float) plot.getX(), (float) plot.getBottom());
        fill.closeSubPath();
        g.fillPath(fill);
        g.setColour(accent);
        g.strokePath(path, juce::PathStrokeType(1.8f, juce::PathStrokeType::curved,
                                                juce::PathStrokeType::rounded));
    }

    void paintWaveform(juce::Graphics& g, juce::Rectangle<int> plot)
    {
        const float midY = (float) plot.getCentreY();
        g.setColour(juce::Colour(0xffe4e4e4));
        g.drawLine((float) plot.getX(), midY, (float) plot.getRight(), midY, 1.0f);
        for (float level : { 0.5f, -0.5f })
        {
            const float y = midY - level * (float) plot.getHeight() * 0.48f;
            g.drawLine((float) plot.getX(), y, (float) plot.getRight(), y, 1.0f);
        }
        if (waveL.empty())
            return;
        const auto drawChannel = [this, &g, plot, midY](
                                     const std::vector<float>& data, float alpha)
        {
            const int columns = juce::jmax(1, plot.getWidth());
            const int perColumn = juce::jmax(1, (int) data.size() / columns);
            g.setColour(accent.withAlpha(alpha));
            for (int x = 0; x < columns; ++x)
            {
                float lo = 1.0f, hi = -1.0f;
                const int start = x * perColumn;
                for (int i = start; i < juce::jmin((int) data.size(), start + perColumn); ++i)
                {
                    lo = juce::jmin(lo, data[(size_t) i]);
                    hi = juce::jmax(hi, data[(size_t) i]);
                }
                if (hi < lo)
                    continue;
                const float px = (float) (plot.getX() + x);
                const float y1 = midY - hi * (float) plot.getHeight() * 0.48f;
                const float y2 = midY - lo * (float) plot.getHeight() * 0.48f;
                g.drawLine(px, y1, px, juce::jmax(y1 + 1.0f, y2), 1.0f);
            }
        };
        drawChannel(waveR, 0.35f);
        drawChannel(waveL, 0.95f);
    }

    void paintStereo(juce::Graphics& g, juce::Rectangle<int> plot)
    {
        const auto centre = plot.getCentre().toFloat();
        const float radius = (float) juce::jmin(plot.getWidth(), plot.getHeight()) * 0.46f;
        g.setColour(juce::Colour(0xffd8d8d8));
        g.drawEllipse(centre.x - radius, centre.y - radius, radius * 2, radius * 2, 1.0f);
        g.setColour(juce::Colour(0xffe4e4e4));
        g.drawLine(centre.x - radius, centre.y, centre.x + radius, centre.y, 1.0f);
        g.drawLine(centre.x, centre.y - radius, centre.x, centre.y + radius, 1.0f);
        // Mono (L=R) diagonal and side (L=-R) diagonal.
        g.setColour(accent.withAlpha(0.45f));
        g.drawLine(centre.x, centre.y - radius, centre.x, centre.y + radius, 1.2f);
        g.setColour(juce::Colour(0xffcccccc));
        g.drawLine(centre.x - radius, centre.y, centre.x + radius, centre.y, 1.0f);
        g.setColour(juce::Colour(0xff999999));
        g.setFont(juce::Font(11.0f));
        g.drawText("L", (int) (centre.x - radius - 4), (int) (centre.y - radius - 18), 24, 16,
                   juce::Justification::centred);
        g.drawText("R", (int) (centre.x + radius - 20), (int) (centre.y - radius - 18), 24, 16,
                   juce::Justification::centred);
        g.drawText("Mono", (int) centre.x - 24, (int) (centre.y - radius - 18), 48, 16,
                   juce::Justification::centred);

        if (waveL.empty())
            return;
        g.setColour(accent.withAlpha(0.75f));
        const int step = juce::jmax(1, (int) waveL.size() / 900);
        for (size_t i = 0; i < waveL.size(); i += (size_t) step)
        {
            // Rotate 45 degrees: vertical = mono, horizontal = side.
            const float mono = 0.7071f * (waveL[i] + waveR[i]);
            const float side = 0.7071f * (waveR[i] - waveL[i]);
            const float x = centre.x + side * radius;
            const float y = centre.y - mono * radius;
            g.fillEllipse(x - 1.1f, y - 1.1f, 2.2f, 2.2f);
        }
    }

    void paintGridLabels(juce::Graphics& g, juce::Rectangle<int> plot)
    {
        g.setFont(juce::Font(10.5f));
        g.setColour(juce::Colour(0xff999999));
        if (mode == spectrogram || mode == spectrum)
        {
            for (float f : { 20.0f, 50.0f, 100.0f, 200.0f, 500.0f, 1000.0f,
                             2000.0f, 5000.0f, 10000.0f, 20000.0f })
            {
                if (f < freqMin || f > freqMax)
                    continue;
                const juce::String text = f >= 1000.0f
                    ? juce::String(f / 1000.0f, f >= 10000.0f ? 0 : 1) + "k"
                    : juce::String((int) f);
                if (mode == spectrum)
                {
                    const int x = plot.getX()
                        + (int) (freqToXProp(f) * (float) plot.getWidth());
                    g.drawText(text, x - 18, plot.getBottom() + 4, 36, 14,
                               juce::Justification::centred);
                }
                else
                {
                    const float yProp = 1.0f - freqToXProp(f);
                    const int y = plot.getY()
                        + (int) (yProp * (float) plot.getHeight());
                    g.drawText(text, plot.getX() - 38, y - 7, 34, 14,
                               juce::Justification::centredRight);
                }
            }
            if (mode == spectrum)
                for (float db = 0.0f; db >= floorDb; db -= 12.0f)
                {
                    const int y = plot.getY()
                        + (int) ((db / floorDb) * (float) plot.getHeight());
                    g.drawText(juce::String((int) db), plot.getX() - 38, y - 7, 34, 14,
                               juce::Justification::centredRight);
                }
        }
    }

    int mode = spectrogram;
    juce::Colour accent { 0xff00a8b8 };
    float freqMin = 20.0f, freqMax = 20000.0f, floorDb = -90.0f;
    std::vector<float> spectrumDb, peakHoldDb, waveL, waveR;
    int fftSize = 2048;
    double sr = 44100.0;
    bool showPeakHold = true, frozen = false, powered = true;
    juce::Image spectrogramImage;
    juce::Point<int> hoverPos;
    bool hoverInside = false;
    bool realisticStyle = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SpectrumView)
};

//==============================================================================
class SpectrumEditor : public jzare::EditorBase
{
public:
    explicit SpectrumEditor(SpectrumProcessor& processor)
        : jzare::EditorBase(processor, "JZARE SPECTRUM",
                            "Spectrogram and analyzer  |  Jzare Pack 1.5.0"),
          spectrum(processor)
    {
        for (int order = 9; order <= 13; ++order)
            ffts.push_back(std::make_unique<juce::dsp::FFT>(order));
        fftData.assign(16384, 0.0f);
        monoSnapshot.assign(8192, 0.0f);

        const char* tabNames[4] = { "Espectrograma", "Espectro",
                                    "Forma de onda", "Estereo" };
        for (int i = 0; i < 4; ++i)
        {
            tabs[(size_t) i].setButtonText(tabNames[i]);
            tabs[(size_t) i].setClickingTogglesState(true);
            tabs[(size_t) i].setRadioGroupId(7101);
            tabs[(size_t) i].setToggleState(i == 0, juce::dontSendNotification);
            tabs[(size_t) i].onClick = [this, i] { setView(i); };
            addAndMakeVisible(tabs[(size_t) i]);
        }
        addAndMakeVisible(view);
        view.setAccent(accent());

        fftCombo.init(*this, spectrum.parameters, "fftSize", "FFT Size",
                      { "512", "1024", "2048", "4096", "8192" });
        windowCombo.init(*this, spectrum.parameters, "window", "Window",
                         { "Hann", "Hamming", "Blackman" });
        tiltCombo.init(*this, spectrum.parameters, "tilt", "Tilt",
                       { "0 dB/oct", "+3 dB/oct", "+4.5 dB/oct" });
        freqMinKnob.init(*this, spectrum.parameters, "freqMin", "Freq Min", 0);
        freqMaxKnob.init(*this, spectrum.parameters, "freqMax", "Freq Max", 0);
        floorKnob.init(*this, spectrum.parameters, "floorDb", "Floor dB", 0);
        speedKnob.init(*this, spectrum.parameters, "speed", "Speed", 2);
        smoothingKnob.init(*this, spectrum.parameters, "smoothing", "Smoothing", 0);
        peakHoldToggle.init(*this, spectrum.parameters, "peakHold", "Peak Hold");
        freezeToggle.init(*this, spectrum.parameters, "freeze", "Freeze");

        resetButton.setButtonText("Reset");
        resetButton.onClick = [this] { doReset(); };
        addAndMakeVisible(resetButton);

        // ---- Beginner panel: the analyzer display and the level panel
        // stay visible above it; this panel replaces the tab row and the
        // advanced controls row with big plain-Spanish controls. ----
        beginnerPanel.setTitle("Modo Principiante");
        beginnerPanel.accent = accent();
        addAndMakeVisible(beginnerPanel);

        beginnerHint.setText(juce::String::fromUTF8(
            "Elige una vista, ajusta a tu gusto o toca un bot" "\xc3\xb3" "n listo."),
            juce::dontSendNotification);
        beginnerHint.setFont(juce::Font(12.5f));
        beginnerHint.setColour(juce::Label::textColourId, juce::Colour(0xff777777));
        beginnerHint.setJustificationType(juce::Justification::centredRight);
        beginnerPanel.addAndMakeVisible(beginnerHint);

        const juce::String beginnerViewNames[4] = {
            "Espectrograma", "Espectro", "Forma de onda",
            juce::String::fromUTF8("Est" "\xc3\xa9" "reo")
        };
        for (int i = 0; i < 4; ++i)
        {
            auto& button = beginnerViewButtons[(size_t) i];
            button.setButtonText(beginnerViewNames[i]);
            button.setClickingTogglesState(true);
            button.setRadioGroupId(7102);
            button.setToggleState(i == 0, juce::dontSendNotification);
            button.onClick = [this, i] { setView(i); };
            beginnerPanel.addAndMakeVisible(button);
        }

        // Congelar = the real freeze parameter.
        beginnerFreeze.init(beginnerPanel, spectrum.parameters, "freeze", "Congelar");
        beginnerResetButton.setButtonText("Reiniciar medidas");
        beginnerResetButton.onClick = [this] { doReset(); };
        beginnerPanel.addAndMakeVisible(beginnerResetButton);

        // Sensibilidad drives the real floorDb parameter, inverted so
        // dragging right shows quieter sounds (floor down to -120 dB).
        sensLabel.setText("Sensibilidad", juce::dontSendNotification);
        sensLabel.setFont(juce::Font(14.0f, juce::Font::bold));
        sensLabel.setColour(juce::Label::textColourId, juce::Colour(0xff2b2b2b));
        beginnerPanel.addAndMakeVisible(sensLabel);
        sensSlider.setSliderStyle(juce::Slider::LinearHorizontal);
        sensSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        sensSlider.setRange(40.0, 120.0, 1.0);
        sensSlider.setValue(-spectrum.paramValue("floorDb"),
                            juce::dontSendNotification);
        sensSlider.onValueChange = [this]
        {
            jzare::applyParameterValues(spectrum.parameters,
                { { "floorDb", -(float) sensSlider.getValue() } });
        };
        beginnerPanel.addAndMakeVisible(sensSlider);

        // Velocidad is the real speed parameter, attached directly.
        speedLabel.setText("Velocidad", juce::dontSendNotification);
        speedLabel.setFont(juce::Font(14.0f, juce::Font::bold));
        speedLabel.setColour(juce::Label::textColourId, juce::Colour(0xff2b2b2b));
        beginnerPanel.addAndMakeVisible(speedLabel);
        speedSlider.setSliderStyle(juce::Slider::LinearHorizontal);
        speedSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        beginnerPanel.addAndMakeVisible(speedSlider);
        speedAttachment = std::make_unique<
            juce::AudioProcessorValueTreeState::SliderAttachment>(
                spectrum.parameters, "speed", speedSlider);

        // One-click presets: view + FFT + frequency range + floor etc.,
        // all through the real parameters so Advanced shows the same.
        beginnerPresetButtons[0].setButtonText(
            juce::String::fromUTF8("Ver la m" "\xc3\xba" "sica"));
        beginnerPresetButtons[0].onClick = [this]
        {
            setView(0); // Espectrograma
            jzare::applyParameterValues(spectrum.parameters,
                { { "fftSize", 2.0f }, { "freqMin", 20.0f },
                  { "freqMax", 20000.0f }, { "floorDb", -90.0f },
                  { "speed", 1.0f }, { "smoothing", 50.0f },
                  { "peakHold", 1.0f }, { "freeze", 0.0f } });
        };
        beginnerPresetButtons[1].setButtonText("Ver la voz");
        beginnerPresetButtons[1].onClick = [this]
        {
            setView(1); // Espectro
            jzare::applyParameterValues(spectrum.parameters,
                { { "fftSize", 3.0f }, { "freqMin", 80.0f },
                  { "freqMax", 8000.0f }, { "floorDb", -80.0f },
                  { "smoothing", 70.0f }, { "peakHold", 1.0f },
                  { "freeze", 0.0f } });
        };
        beginnerPresetButtons[2].setButtonText("Revisar graves");
        beginnerPresetButtons[2].onClick = [this]
        {
            setView(1); // Espectro
            jzare::applyParameterValues(spectrum.parameters,
                { { "fftSize", 4.0f }, { "freqMin", 20.0f },
                  { "freqMax", 1000.0f }, { "floorDb", -90.0f },
                  { "smoothing", 60.0f }, { "peakHold", 1.0f },
                  { "freeze", 0.0f } });
        };
        for (auto& button : beginnerPresetButtons)
            beginnerPanel.addAndMakeVisible(button);

        initSize(1100, 780);
        applyUiMode();
        applyUiStyle();
    }

    void onUiModeChanged(bool beginner) override
    {
        beginnerMode = beginner;
        beginnerPanel.accent = accent();
        beginnerPanel.setVisible(beginner);
        for (auto& tab : tabs)
            tab.setVisible(!beginner);
        setAdvancedVisible(!beginner);
        // The display moves between modes, so re-run the content layout
        // at the current content size (guarded for pre-initSize calls).
        if (contentWidth() > 0 && contentHeight() > 0)
            layoutContent(contentWidth(), contentHeight());
        repaint();
    }

    void onUiStyleChanged(bool realistic) override
    {
        view.setRealisticStyle(realistic);
        repaint();
    }

    void paintContent(juce::Graphics& g) override
    {
        drawPanel(g, rightPanel);
        if (!beginnerMode)
            drawPanel(g, controlsPanel);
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
            frame(rightPanel);
            if (!beginnerMode)
                frame(controlsPanel);
        }
        paintRightPanel(g);
    }

    void layoutContent(int width, int height) override
    {
        for (int i = 0; i < 4; ++i)
            tabs[(size_t) i].setBounds(24 + i * 190, 94, 180, 34);

        // Panel rects derive from the content size, floored at the
        // 1100 x 780 design size so the scrolling content never shrinks
        // the layout on a small laptop window; extra room goes to the
        // display and the right-hand levels panel.
        const int viewWidth = juce::jmax(752, width - 348);
        const int rightX = 24 + viewWidth + 16;
        const int rightWidth = juce::jmax(284, width - rightX - 24);
        const int panelWidth = juce::jmax(1052, width - 48);
        const int beginnerY = juce::jmax(534, height - 246);
        const int controlsY = juce::jmax(578, height - 202);

        if (beginnerMode)
        {
            // Display moves up into the tab row's space; the beginner
            // panel takes the controls row, taller.
            view.setBounds(24, 94, viewWidth, beginnerY - 110);
            rightPanel = { rightX, 94, rightWidth, beginnerY - 110 };
            beginnerPanel.setBounds(24, beginnerY, panelWidth, 176);
            beginnerHint.setBounds(512, 8, 520, 28);
            for (int i = 0; i < 4; ++i)
                beginnerViewButtons[(size_t) i].setBounds(
                    20 + i * 158, 46, 150, 42);
            beginnerFreeze.setBounds({ 660, 46, 150, 42 });
            beginnerResetButton.setBounds(826, 46, 206, 42);
            sensLabel.setBounds(20, 102, 280, 18);
            sensSlider.setBounds(20, 122, 280, 32);
            speedLabel.setBounds(320, 102, 280, 18);
            speedSlider.setBounds(320, 122, 280, 32);
            for (int i = 0; i < 3; ++i)
                beginnerPresetButtons[(size_t) i].setBounds(
                    624 + i * 140, 102, 132, 52);
        }
        else
        {
            view.setBounds(24, 138, viewWidth, controlsY - 154);
            rightPanel = { rightX, 138, rightWidth, controlsY - 154 };
        }
        controlsPanel = { 24, controlsY, panelWidth, 132 };

        fftCombo.setBounds({ 40, controlsY + 14, 118, 52 });
        windowCombo.setBounds({ 168, controlsY + 14, 118, 52 });
        tiltCombo.setBounds({ 296, controlsY + 14, 118, 52 });
        freqMinKnob.setBounds({ 428, controlsY + 12, 96, 108 });
        freqMaxKnob.setBounds({ 528, controlsY + 12, 96, 108 });
        floorKnob.setBounds({ 628, controlsY + 12, 96, 108 });
        speedKnob.setBounds({ 728, controlsY + 12, 96, 108 });
        smoothingKnob.setBounds({ 828, controlsY + 12, 96, 108 });
        peakHoldToggle.setBounds({ 940, controlsY + 22, 120, 26 });
        freezeToggle.setBounds({ 940, controlsY + 54, 120, 26 });
        resetButton.setBounds(940, controlsY + 88, 112, 30);
    }

    void onTimerTick() override
    {
        const bool powered = spectrum.isPowered();
        const bool frozen = spectrum.paramValue("freeze") > 0.5f;
        view.setPowered(powered);
        view.setFrozen(frozen);
        view.setAccent(accent());
        view.setRange(spectrum.paramValue("freqMin"),
                      spectrum.paramValue("freqMax"),
                      spectrum.paramValue("floorDb"));
        if (beginnerPanel.accent != accent())
        {
            beginnerPanel.accent = accent();
            beginnerPanel.repaint();
        }
        // Keep Sensibilidad in step when floorDb changes elsewhere
        // (Advanced knob, preset, automation) without fighting a drag.
        if (!sensSlider.isMouseButtonDown())
            sensSlider.setValue(-spectrum.paramValue("floorDb"),
                                juce::dontSendNotification);

        if (powered && !frozen)
            runAnalysis();

        // Meter peak holds decay slowly.
        holdPeakL = juce::jmax(spectrum.peakDbL.load(), holdPeakL - 0.08f);
        holdPeakR = juce::jmax(spectrum.peakDbR.load(), holdPeakR - 0.08f);
        holdTruePeak = juce::jmax(spectrum.truePeakDb.load(), holdTruePeak - 0.08f);
        // rightPanel is in content coordinates; with the scrolling
        // content it no longer maps onto an editor repaint rect.
        repaint();
    }

private:
    // The view is not a parameter (tab selection only), so both the
    // Advanced tabs and the Beginner view buttons go through here and
    // stay in sync whichever mode set it.
    void setView(int index)
    {
        currentView = index;
        view.setMode(index);
        for (int i = 0; i < 4; ++i)
        {
            tabs[(size_t) i].setToggleState(i == index,
                                            juce::dontSendNotification);
            beginnerViewButtons[(size_t) i].setToggleState(
                i == index, juce::dontSendNotification);
        }
    }

    void setAdvancedVisible(bool visible)
    {
        fftCombo.box.setVisible(visible);
        fftCombo.label.setVisible(visible);
        windowCombo.box.setVisible(visible);
        windowCombo.label.setVisible(visible);
        tiltCombo.box.setVisible(visible);
        tiltCombo.label.setVisible(visible);
        for (auto* knob : { &freqMinKnob, &freqMaxKnob, &floorKnob,
                            &speedKnob, &smoothingKnob })
        {
            knob->slider.setVisible(visible);
            knob->label.setVisible(visible);
        }
        peakHoldToggle.button.setVisible(visible);
        freezeToggle.button.setVisible(visible);
        resetButton.setVisible(visible);
    }

    void doReset()
    {
        spectrum.requestReset();
        holdPeakL = holdPeakR = holdTruePeak = -70.0f;
        std::fill(peakHoldDb.begin(), peakHoldDb.end(), -120.0f);
    }

    void runAnalysis()
    {
        const int fftIndex = juce::jlimit(0, 4,
            (int) std::round(spectrum.paramValue("fftSize")));
        const int fftSize = 512 << fftIndex;
        const int bins = fftSize / 2;
        const double sr = juce::jmax(1000.0, spectrum.currentSampleRate);
        const float floorDb = spectrum.paramValue("floorDb");
        const float smoothing = spectrum.paramValue("smoothing") / 100.0f;
        const int windowType = juce::jlimit(0, 2,
            (int) std::round(spectrum.paramValue("window")));
        const float tiltValues[3] = { 0.0f, 3.0f, 4.5f };
        const float tilt = tiltValues[juce::jlimit(0, 2,
            (int) std::round(spectrum.paramValue("tilt")))];

        // If no new audio arrived since the last frame (transport stopped),
        // let the analysis decay to silence instead of repeating samples.
        const long long total = spectrum.getTotalWritten();
        const bool newAudio = (total != lastTotalWritten);
        lastTotalWritten = total;
        spectrum.copyLatestMono(monoSnapshot.data(), fftSize);
        if (!newAudio)
            std::fill(monoSnapshot.begin(), monoSnapshot.begin() + fftSize, 0.0f);

        float coherentGain = 0.5f; // Hann
        for (int i = 0; i < fftSize; ++i)
        {
            const float phase = juce::MathConstants<float>::twoPi
                              * (float) i / (float) (fftSize - 1);
            float w = 0.5f - 0.5f * std::cos(phase);                 // Hann
            if (windowType == 1)
                w = 0.54f - 0.46f * std::cos(phase);                 // Hamming
            else if (windowType == 2)
                w = 0.42f - 0.5f * std::cos(phase)
                  + 0.08f * std::cos(2.0f * phase);                  // Blackman
            fftData[(size_t) i] = monoSnapshot[(size_t) i] * w;
        }
        if (windowType == 1) coherentGain = 0.54f;
        if (windowType == 2) coherentGain = 0.42f;
        std::fill(fftData.begin() + fftSize, fftData.begin() + 2 * fftSize, 0.0f);
        ffts[(size_t) fftIndex]->performFrequencyOnlyForwardTransform(fftData.data());

        if ((int) spectrumDb.size() != bins)
        {
            spectrumDb.assign((size_t) bins, -120.0f);
            peakHoldDb.assign((size_t) bins, -120.0f);
        }
        const float alpha = 1.0f - smoothing * 0.92f;
        float bestDb = -120.0f;
        int bestBin = 0;
        for (int bin = 0; bin < bins; ++bin)
        {
            const float freq = (float) bin * (float) sr / (float) fftSize;
            const float magnitude = fftData[(size_t) bin]
                                  / ((float) fftSize * 0.5f * coherentGain);
            float db = 20.0f * std::log10(juce::jmax(1.0e-9f, magnitude));
            if (freq > 10.0f)
                db += tilt * std::log2(freq / 1000.0f);
            db = juce::jlimit(-120.0f, 12.0f, db);
            float& smoothed = spectrumDb[(size_t) bin];
            smoothed += alpha * (db - smoothed);
            float& peak = peakHoldDb[(size_t) bin];
            peak = juce::jmax(smoothed, peak - 0.15f);
            if (freq >= 20.0f && freq <= 20000.0f && smoothed > bestDb)
            {
                bestDb = smoothed;
                bestBin = bin;
            }
        }
        dominantFreq = (float) bestBin * (float) sr / (float) fftSize;
        dominantDb = bestDb;

        view.setSpectrum(spectrumDb, peakHoldDb, fftSize, sr,
                         spectrum.paramValue("peakHold") > 0.5f);

        scrollAccumulator += spectrum.paramValue("speed") * 2.0f;
        const int pixels = (int) scrollAccumulator;
        if (pixels > 0)
        {
            scrollAccumulator -= (float) pixels;
            view.pushSpectrogramColumn(spectrumDb, fftSize, sr, pixels);
        }

        std::vector<float> waveL, waveR;
        spectrum.copyLatestStereo(waveL, waveR, 8192);
        view.setWaveform(std::move(waveL), std::move(waveR));
        (void) floorDb;
    }

    static juce::String formatDb(float db)
    {
        if (db <= -69.5f)
            return "-inf";
        return juce::String(db, 1);
    }
    static juce::String formatFreq(float freq)
    {
        if (freq <= 0.0f)
            return "-";
        if (freq >= 1000.0f)
            return juce::String(freq / 1000.0f, 2) + " kHz";
        return juce::String(freq, 0) + " Hz";
    }

    void paintRightPanel(juce::Graphics& g)
    {
        auto area = rightPanel.reduced(18, 14);
        const auto dark = juce::Colour(0xff2b2b2b);
        const auto grey = juce::Colour(0xff777777);
        const auto accentColour = accent();

        const auto title = [&g, &area, dark](const juce::String& text)
        {
            g.setColour(dark);
            g.setFont(juce::Font(13.0f, juce::Font::bold));
            g.drawText(text, area.removeFromTop(20),
                       juce::Justification::centredLeft);
        };
        const auto line = [&g, &area, dark, grey](const juce::String& label,
                                                  const juce::String& value)
        {
            auto row = area.removeFromTop(20);
            g.setColour(grey);
            g.setFont(juce::Font(12.5f));
            g.drawText(label, row, juce::Justification::centredLeft);
            g.setColour(dark);
            g.setFont(juce::Font(12.5f, juce::Font::bold));
            g.drawText(value, row, juce::Justification::centredRight);
        };
        const bool realistic = isRealisticStyle();
        const auto meterBar = [&g, accentColour, realistic](juce::Rectangle<int> row,
                                                 const juce::String& label,
                                                 float peakDb, float rmsDb,
                                                 float holdDb)
        {
            g.setColour(juce::Colour(0xff777777));
            g.setFont(juce::Font(12.5f, juce::Font::bold));
            g.drawText(label, row.removeFromLeft(20), juce::Justification::centredLeft);
            auto valueArea = row.removeFromRight(52);
            auto bar = row.toFloat().reduced(2.0f, 5.0f);
            g.setColour(realistic ? juce::Colour(0xffeef1f2)
                                  : juce::Colours::white);
            g.fillRoundedRectangle(bar, 5.0f);
            g.setColour(realistic ? juce::Colour(0xff9aa3a8)
                                  : juce::Colour(0xffd8d8d8));
            g.drawRoundedRectangle(bar.reduced(0.6f), 5.0f,
                                   realistic ? 1.2f : 1.0f);
            if (realistic)
            {
                g.setColour(juce::Colours::white.withAlpha(0.9f));
                g.drawLine(bar.getX() + 3.0f, bar.getY() + 1.6f,
                           bar.getRight() - 3.0f, bar.getY() + 1.6f, 1.0f);
            }
            const auto prop = [](float db)
            {
                return juce::jlimit(0.0f, 1.0f, (db + 60.0f) / 60.0f);
            };
            if (peakDb > -60.0f)
            {
                g.setColour(accentColour.withAlpha(0.18f));
                g.fillRoundedRectangle(bar.withWidth(bar.getWidth() * prop(peakDb)),
                                       5.0f);
            }
            const float rmsX = bar.getX() + bar.getWidth() * prop(rmsDb);
            g.setColour(accentColour);
            g.drawLine(rmsX, bar.getY() + 2.0f, rmsX, bar.getBottom() - 2.0f, 2.0f);
            const float holdX = bar.getX() + bar.getWidth() * prop(holdDb);
            g.setColour(accentColour.darker(0.3f));
            g.drawLine(holdX, bar.getY() + 1.0f, holdX, bar.getBottom() - 1.0f, 1.4f);
            g.setColour(juce::Colour(0xff2b2b2b));
            g.setFont(juce::Font(12.0f, juce::Font::bold));
            g.drawText(formatDb(peakDb), valueArea, juce::Justification::centredRight);
        };

        title("NIVELES  (peak / RMS)");
        meterBar(area.removeFromTop(24), "L", spectrum.peakDbL.load(),
                 spectrum.rmsDbL.load(), holdPeakL);
        meterBar(area.removeFromTop(24), "R", spectrum.peakDbR.load(),
                 spectrum.rmsDbR.load(), holdPeakR);
        {
            auto row = area.removeFromTop(22);
            g.setColour(grey);
            g.setFont(juce::Font(12.5f));
            g.drawText("Peak hold L/R", row, juce::Justification::centredLeft);
            g.setColour(dark);
            g.setFont(juce::Font(12.5f, juce::Font::bold));
            g.drawText(formatDb(holdPeakL) + " / " + formatDb(holdPeakR) + " dB",
                       row.withTrimmedRight(24), juce::Justification::centredRight);
            const bool clipped = spectrum.clipped.load();
            auto dot = row.removeFromRight(18).toFloat().reduced(3.0f);
            g.setColour(clipped ? juce::Colour(0xffd93a2b) : juce::Colours::white);
            g.fillEllipse(dot);
            g.setColour(clipped ? juce::Colour(0xffd93a2b)
                                : juce::Colour(0xffd8d8d8));
            g.drawEllipse(dot, 1.2f);
        }
        line("Pico verdadero", formatDb(holdTruePeak) + " dBTP");
        area.removeFromTop(8);

        title("LOUDNESS  (LUFS)");
        line("Momentaneo", formatDb(spectrum.momentaryLufs.load()));
        line("Corto plazo", formatDb(spectrum.shortTermLufs.load()));
        line("Integrado", formatDb(spectrum.integratedLufs.load()));
        area.removeFromTop(8);

        title("ESTEREO");
        const auto centreBar = [&g, &area, accentColour, grey, realistic](
                                   const juce::String& label, float value,
                                   const juce::String& leftText,
                                   const juce::String& rightText)
        {
            auto row = area.removeFromTop(34);
            auto header = row.removeFromTop(16);
            g.setColour(grey);
            g.setFont(juce::Font(12.5f));
            g.drawText(label, header, juce::Justification::centredLeft);
            g.setColour(juce::Colour(0xff2b2b2b));
            g.setFont(juce::Font(12.5f, juce::Font::bold));
            g.drawText(juce::String(value, 2), header,
                       juce::Justification::centredRight);
            auto bar = row.toFloat().reduced(1.0f, 3.0f);
            g.setColour(realistic ? juce::Colour(0xffeef1f2)
                                  : juce::Colours::white);
            g.fillRoundedRectangle(bar, 5.0f);
            g.setColour(realistic ? juce::Colour(0xff9aa3a8)
                                  : juce::Colour(0xffd8d8d8));
            g.drawRoundedRectangle(bar.reduced(0.6f), 5.0f,
                                   realistic ? 1.2f : 1.0f);
            if (realistic)
            {
                g.setColour(juce::Colours::white.withAlpha(0.9f));
                g.drawLine(bar.getX() + 3.0f, bar.getY() + 1.6f,
                           bar.getRight() - 3.0f, bar.getY() + 1.6f, 1.0f);
            }
            const float centreX = bar.getCentreX();
            g.setColour(juce::Colour(0xffcccccc));
            g.drawLine(centreX, bar.getY() + 2.0f, centreX, bar.getBottom() - 2.0f, 1.0f);
            const float x = centreX + juce::jlimit(-1.0f, 1.0f, value)
                                      * bar.getWidth() * 0.48f;
            g.setColour(accentColour);
            g.fillEllipse(x - 4.0f, bar.getCentreY() - 4.0f, 8.0f, 8.0f);
            g.setColour(grey);
            g.setFont(juce::Font(10.0f));
            g.drawText(leftText, (int) bar.getX(), (int) bar.getBottom() - 1, 40, 12,
                       juce::Justification::centredLeft);
            g.drawText(rightText, (int) bar.getRight() - 40,
                       (int) bar.getBottom() - 1, 40, 12,
                       juce::Justification::centredRight);
        };
        centreBar("Correlacion", spectrum.correlation.load(), "-1", "+1");
        centreBar("Balance", spectrum.balance.load(), "L", "R");
        area.removeFromTop(4);

        title("LECTURA");
        line("Frecuencia dominante",
             formatFreq(dominantFreq) + "  " + formatDb(dominantDb) + " dB");
        if (view.isHovering() && view.hoverFrequency() > 0.0f)
            line("Cursor", formatFreq(view.hoverFrequency()) + "  "
                               + formatDb(view.hoverDb()) + " dB");
        else
            line("Cursor", "-");
    }

    SpectrumProcessor& spectrum;
    SpectrumView view;
    std::array<juce::TextButton, 4> tabs;
    jzare::Combo fftCombo, windowCombo, tiltCombo;
    jzare::Knob freqMinKnob, freqMaxKnob, floorKnob, speedKnob, smoothingKnob;
    jzare::Toggle peakHoldToggle, freezeToggle;
    juce::TextButton resetButton;
    juce::Rectangle<int> rightPanel, controlsPanel;

    bool beginnerMode = false;
    int currentView = 0;
    jzare::BeginnerPanel beginnerPanel;
    juce::Label beginnerHint, sensLabel, speedLabel;
    std::array<juce::TextButton, 4> beginnerViewButtons;
    std::array<juce::TextButton, 3> beginnerPresetButtons;
    jzare::Toggle beginnerFreeze;
    juce::TextButton beginnerResetButton;
    juce::Slider sensSlider, speedSlider;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>
        speedAttachment;

    std::vector<std::unique_ptr<juce::dsp::FFT>> ffts;
    std::vector<float> fftData, monoSnapshot, spectrumDb, peakHoldDb;
    float scrollAccumulator = 0.0f;
    long long lastTotalWritten = -1;
    float dominantFreq = 0.0f, dominantDb = -120.0f;
    float holdPeakL = -70.0f, holdPeakR = -70.0f, holdTruePeak = -70.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SpectrumEditor)
};

juce::AudioProcessorEditor* SpectrumProcessor::createEditor()
{
    return new SpectrumEditor(*this);
}

//==============================================================================
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new SpectrumProcessor();
}
