#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>
#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include "Air.h"

using APVTS = juce::AudioProcessorValueTreeState;

static APVTS::ParameterLayout makeLayout()
{
    APVTS::ParameterLayout layout;
    layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID { "mid", 1 }, "Mid Air",
                                                           juce::NormalisableRange<float>(0.0f, 100.0f, 0.1f), 0.0f));
    layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID { "high", 1 }, "High Air",
                                                           juce::NormalisableRange<float>(0.0f, 100.0f, 0.1f), 0.0f));
    layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID { "out", 1 }, "Output",
                                                           juce::NormalisableRange<float>(-12.0f, 12.0f, 0.1f), 0.0f));
    layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID { "bypass", 1 }, "Bypass", false));
    return layout;
}

class Processor : public juce::AudioProcessor
{
public:
    Processor() : AudioProcessor(BusesProperties()
                      .withInput("Input", juce::AudioChannelSet::stereo(), true)
                      .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
                  params(*this, nullptr, "LUMEN", makeLayout())
    {
        midParam = params.getRawParameterValue("mid");
        highParam = params.getRawParameterValue("high");
        outParam = params.getRawParameterValue("out");
        bypassParam = params.getRawParameterValue("bypass");
        for (auto& v : scopeIn) v = 0.0f;
        for (auto& v : scopeOut) v = 0.0f;
    }

    juce::AudioProcessorParameter* getBypassParameter() const override { return params.getParameter("bypass"); }

    // confronto A/B: salva le manopole nello slot attuale e carica l'altro
    void switchAB()
    {
        const char* ids[] = { "mid", "high", "out" };
        for (int i = 0; i < 3; ++i)
        {
            auto* p = params.getParameter(ids[i]);
            ab[slot][i] = p->getValue();
            p->setValueNotifyingHost(ab[1 - slot][i] < 0.0f ? ab[slot][i] : ab[1 - slot][i]);
        }
        slot = 1 - slot;
    }

    bool isBusesLayoutSupported(const BusesLayout& layouts) const override
    {
        const auto out = layouts.getMainOutputChannelSet();
        return out == layouts.getMainInputChannelSet()
            && (out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo());
    }

    void prepareToPlay(double sr, int) override
    {
        for (auto& c : channels) c.prepare(sr);
        midSmooth.reset(sr, 0.03);
        highSmooth.reset(sr, 0.03);
        outSmooth.reset(sr, 0.03);
        midSmooth.setCurrentAndTargetValue(midParam->load() / 100.0f);
        highSmooth.setCurrentAndTargetValue(highParam->load() / 100.0f);
        outSmooth.setCurrentAndTargetValue(juce::Decibels::decibelsToGain(outParam->load()));
    }
    void releaseResources() override {}

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;
        const bool off = bypassParam->load() > 0.5f;
        midSmooth.setTargetValue(off ? 0.0f : midParam->load() / 100.0f);
        highSmooth.setTargetValue(off ? 0.0f : highParam->load() / 100.0f);
        outSmooth.setTargetValue(off ? 1.0f : juce::Decibels::decibelsToGain(outParam->load()));

        const int numChannels = juce::jmin(2, buffer.getNumChannels());
        if (numChannels == 0) return;
        float in = 0, out = 0;
        int pos = scopePos.load();
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            const double mid = midSmooth.getNextValue(), high = highSmooth.getNextValue();
            const float gain = outSmooth.getNextValue();
            float monoIn = 0, monoOut = 0;
            for (int c = 0; c < numChannels; ++c)
            {
                float* data = buffer.getWritePointer(c);
                const float dry = data[i];
                const float wet = (float) channels[(size_t) c].process(dry, mid, high) * gain;
                data[i] = wet;
                in = juce::jmax(in, std::abs(dry));
                out = juce::jmax(out, std::abs(wet));
                monoIn += dry / (float) numChannels;
                monoOut += wet / (float) numChannels;
            }
            scopeIn[(size_t) pos].store(monoIn, std::memory_order_relaxed);
            scopeOut[(size_t) pos].store(monoOut, std::memory_order_relaxed);
            pos = (pos + 1) % fftSize;
        }
        scopePos = pos;
        peakIn = juce::jmax(peakIn.load(), in);
        peakOut = juce::jmax(peakOut.load(), out);
    }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "LUMEN"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& data) override
    {
        if (auto xml = params.copyState().createXml()) copyXmlToBinary(*xml, data);
    }
    void setStateInformation(const void* data, int size) override
    {
        if (auto xml = getXmlFromBinary(data, size))
            if (xml->hasTagName(params.state.getType())) params.replaceState(juce::ValueTree::fromXml(*xml));
    }

    static constexpr int fftSize = 2048;
    APVTS params;
    std::array<std::atomic<float>, fftSize> scopeIn, scopeOut;
    std::atomic<int> scopePos { 0 };
    std::atomic<float> peakIn { 0.0f }, peakOut { 0.0f };
    int slot = 0;

private:
    float ab[2][3] { { -1.0f, -1.0f, -1.0f }, { -1.0f, -1.0f, -1.0f } };
    std::atomic<float>* bypassParam = nullptr;
    std::atomic<float>* midParam = nullptr;
    std::atomic<float>* highParam = nullptr;
    std::atomic<float>* outParam = nullptr;
    std::array<air::Channel, 2> channels;
    juce::SmoothedValue<float> midSmooth, highSmooth, outSmooth;
};

// manopole metalliche con arco dei valori e tacche
struct Look : juce::LookAndFeel_V4
{
    void drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height, float pos,
                          float startAngle, float endAngle, juce::Slider& slider) override
    {
        const auto area = juce::Rectangle<int>(x, y, width, height).toFloat().reduced(4.0f);
        const float radius = juce::jmin(area.getWidth(), area.getHeight()) * 0.5f;
        const auto c = area.getCentre();
        const float angle = startAngle + pos * (endAngle - startAngle);
        const juce::Colour colour = slider.findColour(juce::Slider::rotarySliderFillColourId);
        auto point = [&c](float a, float r) { return juce::Point<float>(c.x + std::sin(a) * r, c.y - std::cos(a) * r); };
        auto circle = [&c](float r) { return juce::Rectangle<float>(c.x - r, c.y - r, r * 2.0f, r * 2.0f); };

        g.setColour(juce::Colours::white.withAlpha(0.22f));
        for (int i = 0; i <= 20; ++i)
        {
            const float a = startAngle + (endAngle - startAngle) * (float) i / 20.0f;
            g.drawLine({ point(a, radius * 0.94f), point(a, radius) }, 1.0f);
        }

        juce::Path track, value;
        track.addCentredArc(c.x, c.y, radius * 0.86f, radius * 0.86f, 0.0f, startAngle, endAngle, true);
        value.addCentredArc(c.x, c.y, radius * 0.86f, radius * 0.86f, 0.0f, startAngle, angle, true);
        g.setColour(juce::Colour(0xff08060c));
        g.strokePath(track, juce::PathStrokeType(4.0f));
        g.setColour(colour.withAlpha(0.28f));
        g.strokePath(value, juce::PathStrokeType(9.0f));
        g.setColour(colour);
        g.strokePath(value, juce::PathStrokeType(3.0f));

        // ombra, ghiera e calotta
        g.setColour(juce::Colours::black.withAlpha(0.55f));
        g.fillEllipse(circle(radius * 0.74f).translated(0.0f, radius * 0.08f));
        g.setGradientFill(juce::ColourGradient(juce::Colour(0xff8f899c), c.x, c.y - radius * 0.72f,
                                               juce::Colour(0xff1b1822), c.x, c.y + radius * 0.72f, false));
        g.fillEllipse(circle(radius * 0.72f));
        g.setGradientFill(juce::ColourGradient(juce::Colour(0xff35303f), c.x - radius * 0.4f, c.y - radius * 0.5f,
                                               juce::Colour(0xff18151f), c.x + radius * 0.4f, c.y + radius * 0.5f, false));
        g.fillEllipse(circle(radius * 0.62f));
        g.setColour(juce::Colours::white.withAlpha(0.05f)); // metallo spazzolato
        for (float r = radius * 0.12f; r < radius * 0.6f; r += 3.0f)
            g.drawEllipse(circle(r), 0.6f);

        g.setColour(colour);
        g.drawLine({ point(angle, radius * 0.3f), point(angle, radius * 0.58f) }, 3.0f);
    }
};

class Editor : public juce::AudioProcessorEditor, private juce::Timer
{
    static constexpr int fftSize = Processor::fftSize, bins = fftSize / 2;

public:
    explicit Editor(Processor& p) : AudioProcessorEditor(p), proc(p)
    {
        dbIn.fill(-100.0f);
        dbOut.fill(-100.0f);
        look.setColour(juce::Slider::textBoxTextColourId, juce::Colour(0xfff1eef8));
        look.setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
        look.setColour(juce::TextButton::buttonColourId, juce::Colour(0xff25212f));
        look.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xffc026d3));
        look.setColour(juce::TextButton::textColourOffId, juce::Colour(0xffcfc9dc));
        look.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
        setLookAndFeel(&look);

        setup(mid, juce::Colour(0xff22d3ee), " %");
        setup(high, juce::Colour(0xfff472b6), " %");
        setup(out, juce::Colour(0xffa78bfa), " dB");
        midLink = std::make_unique<APVTS::SliderAttachment>(proc.params, "mid", mid);
        highLink = std::make_unique<APVTS::SliderAttachment>(proc.params, "high", high);
        outLink = std::make_unique<APVTS::SliderAttachment>(proc.params, "out", out);

        bypass.setClickingTogglesState(true);
        bypassLink = std::make_unique<APVTS::ButtonAttachment>(proc.params, "bypass", bypass);
        ab.setButtonText(proc.slot == 0 ? "A" : "B");
        ab.onClick = [this] { proc.switchAB(); ab.setButtonText(proc.slot == 0 ? "A" : "B"); };
        addAndMakeVisible(bypass);
        addAndMakeVisible(ab);

        setSize(760, 500);
        startTimerHz(30);
    }

    ~Editor() override { setLookAndFeel(nullptr); }

    void paint(juce::Graphics& g) override
    {
        g.setGradientFill(juce::ColourGradient::vertical(juce::Colour(0xff1d1a25), 0.0f, juce::Colour(0xff100e15), 500.0f));
        g.fillAll();

        // barra in alto
        g.setColour(juce::Colour(0xff0c0a11));
        g.fillRect(0, 0, 760, 44);
        g.setColour(juce::Colour(0xffa78bfa).withAlpha(0.6f));
        g.fillRect(0, 43, 760, 1);
        g.setColour(juce::Colour(0xfff1eef8));
        g.setFont(juce::Font(juce::FontOptions(22.0f, juce::Font::bold)));
        g.drawText("LUMEN", 18, 0, 100, 44, juce::Justification::centredLeft);
        g.setColour(juce::Colour(0xff8b849c));
        g.setFont(juce::Font(juce::FontOptions(11.0f)));
        g.drawText("AIR ENHANCER", 108, 2, 140, 44, juce::Justification::centredLeft);

        drawDisplay(g);
        drawMeter(g, { 16.0f, 56.0f, 22.0f, 244.0f }, levelIn, "IN");
        drawMeter(g, { 722.0f, 56.0f, 22.0f, 244.0f }, levelOut, "OUT");

        section(g, { 16, 312, 274, 174 }, "MID AIR", "3.5 kHz +", juce::Colour(0xff22d3ee));
        section(g, { 298, 312, 274, 174 }, "HIGH AIR", "10 kHz +", juce::Colour(0xfff472b6));
        section(g, { 580, 312, 164, 174 }, "OUTPUT", "", juce::Colour(0xffa78bfa));
    }

    void resized() override
    {
        ab.setBounds(610, 10, 40, 25);
        bypass.setBounds(658, 10, 86, 25);
        mid.setBounds(83, 340, 140, 142);
        high.setBounds(365, 340, 140, 142);
        out.setBounds(607, 354, 110, 124);
    }

private:
    void setup(juce::Slider& s, juce::Colour colour, const char* suffix)
    {
        s.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        s.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 80, 18);
        s.setTextValueSuffix(suffix);
        s.setColour(juce::Slider::rotarySliderFillColourId, colour);
        s.setDoubleClickReturnValue(true, 0.0);
        addAndMakeVisible(s);
    }

    static void section(juce::Graphics& g, juce::Rectangle<int> r, const char* title, const char* detail, juce::Colour c)
    {
        g.setGradientFill(juce::ColourGradient::vertical(juce::Colour(0xff262232), (float) r.getY(),
                                                         juce::Colour(0xff191620), (float) r.getBottom()));
        g.fillRoundedRectangle(r.toFloat(), 8.0f);
        g.setColour(juce::Colours::white.withAlpha(0.09f));
        g.drawRoundedRectangle(r.toFloat(), 8.0f, 1.0f);
        g.setColour(c);
        g.fillRoundedRectangle((float) r.getX() + 12.0f, (float) r.getY() + 11.0f, 3.0f, 12.0f, 1.5f);
        g.setFont(juce::Font(juce::FontOptions(13.0f, juce::Font::bold)));
        g.drawText(title, r.getX() + 21, r.getY() + 7, 120, 20, juce::Justification::centredLeft);
        g.setColour(juce::Colour(0xff7d768e));
        g.setFont(juce::Font(juce::FontOptions(11.0f)));
        g.drawText(detail, r.getRight() - 92, r.getY() + 7, 80, 20, juce::Justification::centredRight);
    }

    static void drawMeter(juce::Graphics& g, juce::Rectangle<float> r, float level, const char* name)
    {
        g.setColour(juce::Colour(0xff08060c));
        g.fillRoundedRectangle(r, 4.0f);
        const float db = juce::Decibels::gainToDecibels(level, -48.0f);
        const int steps = 36;
        const int lit = juce::roundToInt(juce::jlimit(0.0f, 1.0f, (db + 48.0f) / 48.0f) * (float) steps);
        const float h = (r.getHeight() - 22.0f) / (float) steps;
        for (int i = 0; i < steps; ++i)
        {
            const juce::Colour c(i > 32 ? 0xfffb7185 : (i > 26 ? 0xfffbbf24 : 0xff34d399));
            g.setColour(c.withAlpha(i < lit ? 1.0f : 0.1f));
            g.fillRect(r.getX() + 5.0f, r.getBottom() - 18.0f - (float) (i + 1) * h, r.getWidth() - 10.0f, h - 2.0f);
        }
        g.setColour(juce::Colour(0xff8b849c));
        g.setFont(juce::Font(juce::FontOptions(10.0f)));
        g.drawText(name, r.withTop(r.getBottom() - 16.0f), juce::Justification::centred);
    }

    void drawDisplay(juce::Graphics& g)
    {
        const juce::Rectangle<float> r(48.0f, 56.0f, 664.0f, 244.0f);
        g.setColour(juce::Colour(0xff08060c));
        g.fillRoundedRectangle(r, 8.0f);

        const double sr = proc.getSampleRate() > 0 ? proc.getSampleRate() : 44100.0;
        auto xOf = [&r](double f) { return r.getX() + (float) (std::log(f / 30.0) / std::log(20000.0 / 30.0)) * r.getWidth(); };

        // griglia in Hz
        g.setFont(juce::Font(juce::FontOptions(10.0f)));
        const double marks[] = { 50, 100, 200, 500, 1000, 2000, 5000, 10000 };
        const char* labels[] = { "50", "100", "200", "500", "1k", "2k", "5k", "10k" };
        for (int i = 0; i < 8; ++i)
        {
            const float x = xOf(marks[i]);
            g.setColour(juce::Colours::white.withAlpha(0.07f));
            g.drawVerticalLine((int) x, r.getY() + 4.0f, r.getBottom() - 16.0f);
            g.setColour(juce::Colour(0xff6f687f));
            g.drawText(labels[i], (int) x - 20, (int) r.getBottom() - 15, 40, 12, juce::Justification::centred);
        }

        // spettro: grigio = ingresso, colore = uscita
        auto spectrum = [&](const std::array<float, bins>& db)
        {
            juce::Path path;
            path.startNewSubPath(r.getX(), r.getBottom() - 18.0f);
            for (int px = 0; px <= (int) r.getWidth(); px += 3)
            {
                const double f0 = 30.0 * std::pow(20000.0 / 30.0, (double) px / r.getWidth());
                const double f1 = 30.0 * std::pow(20000.0 / 30.0, (double) (px + 3) / r.getWidth());
                const double b0 = juce::jlimit(0.0, bins - 2.0, f0 * fftSize / sr);
                const int i0 = (int) b0, i1 = juce::jlimit(i0, bins - 1, (int) (f1 * fftSize / sr));
                const float frac = (float) (b0 - i0);
                float v = db[(size_t) i0] * (1.0f - frac) + db[(size_t) i0 + 1] * frac;
                for (int i = i0 + 1; i <= i1; ++i) v = juce::jmax(v, db[(size_t) i]);
                const float t = juce::jlimit(0.0f, 1.0f, (v + 90.0f) / 90.0f);
                path.lineTo(r.getX() + (float) px, r.getBottom() - 18.0f - t * (r.getHeight() - 26.0f));
            }
            path.lineTo(r.getRight(), r.getBottom() - 18.0f);
            path.closeSubPath();
            return path;
        };
        const auto after = spectrum(dbOut), before = spectrum(dbIn);
        g.setGradientFill(juce::ColourGradient(juce::Colour(0xaa22d3ee), r.getX(), r.getY(),
                                               juce::Colour(0xaaf472b6), r.getRight(), r.getY(), false));
        g.fillPath(after);
        g.setColour(juce::Colour(0xcc332e40));
        g.fillPath(before);
        g.setColour(juce::Colours::white.withAlpha(0.35f));
        g.strokePath(before, juce::PathStrokeType(1.0f));

        // curva del boost impostato (parte lineare del filtro)
        const float zero = r.getBottom() - 40.0f, perDb = (r.getHeight() - 62.0f) / 15.0f;
        g.setColour(juce::Colour(0xff6f687f));
        for (int db = 0; db <= 12; db += 6)
        {
            const float y = zero - (float) db * perDb;
            g.drawText("+" + juce::String(db) + " dB", (int) r.getRight() - 50, (int) y - 12, 44, 12,
                       juce::Justification::centredRight);
        }
        const bool off = bypass.getToggleState();
        const double m = off ? 0.0 : mid.getValue() / 100.0, h = off ? 0.0 : high.getValue() / 100.0;
        juce::Path curve;
        for (int px = 0; px <= (int) r.getWidth(); px += 3)
        {
            const double f = juce::jmin(30.0 * std::pow(20000.0 / 30.0, (double) px / r.getWidth()), sr * 0.49);
            auto highPass = [&](double fc)
            {
                const double w = std::tan(juce::MathConstants<double>::pi * f / sr)
                                 / std::tan(juce::MathConstants<double>::pi * juce::jmin(fc, sr * 0.45) / sr);
                return std::complex<double>(0.0, w) / std::complex<double>(1.0, w);
            };
            const auto total = 1.0 + m * m * 1.4 * highPass(3500.0) + h * h * 2.2 * highPass(10000.0);
            const float y = zero - (float) (20.0 * std::log10(std::abs(total))) * perDb;
            if (px == 0) curve.startNewSubPath(r.getX(), y);
            else curve.lineTo(r.getX() + (float) px, y);
        }
        g.setColour(juce::Colour(0xfff1eef8).withAlpha(0.2f));
        g.strokePath(curve, juce::PathStrokeType(6.0f));
        g.setColour(juce::Colour(0xfff1eef8));
        g.strokePath(curve, juce::PathStrokeType(2.0f));

        g.setColour(juce::Colours::white.withAlpha(0.1f));
        g.drawRoundedRectangle(r, 8.0f, 1.0f);
    }

    void analyse(const std::array<std::atomic<float>, fftSize>& source, std::array<float, bins>& db)
    {
        std::array<float, fftSize * 2> data {};
        const int start = proc.scopePos;
        for (int i = 0; i < fftSize; ++i)
            data[(size_t) i] = source[(size_t) ((start + i) % fftSize)].load(std::memory_order_relaxed);
        window.multiplyWithWindowingTable(data.data(), (size_t) fftSize);
        fft.performFrequencyOnlyForwardTransform(data.data());
        for (int i = 0; i < bins; ++i)
        {
            const float now = juce::Decibels::gainToDecibels(data[(size_t) i] / (fftSize * 0.25f), -100.0f);
            db[(size_t) i] = juce::jmax(now, db[(size_t) i] - 1.8f);
        }
    }

    void timerCallback() override
    {
        analyse(proc.scopeIn, dbIn);
        analyse(proc.scopeOut, dbOut);
        levelIn = juce::jmax(proc.peakIn.exchange(0.0f), levelIn * 0.85f);
        levelOut = juce::jmax(proc.peakOut.exchange(0.0f), levelOut * 0.85f);
        repaint();
    }

    Look look; // dichiarato per primo: distrutto per ultimo
    Processor& proc;
    juce::Slider mid, high, out;
    juce::TextButton bypass { "BYPASS" }, ab { "A" };
    std::unique_ptr<APVTS::SliderAttachment> midLink, highLink, outLink;
    std::unique_ptr<APVTS::ButtonAttachment> bypassLink;
    juce::dsp::FFT fft { 11 };
    juce::dsp::WindowingFunction<float> window { (size_t) fftSize, juce::dsp::WindowingFunction<float>::hann, false };
    std::array<float, bins> dbIn {}, dbOut {};
    float levelIn = 0, levelOut = 0;
};

juce::AudioProcessorEditor* Processor::createEditor() { return new Editor(*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Processor(); }
