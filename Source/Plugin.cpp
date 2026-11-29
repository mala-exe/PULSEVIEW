#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>
#include <array>
#include <atomic>
#include <cmath>
#include "Eq.h"

using APVTS = juce::AudioProcessorValueTreeState;
static constexpr int numBands = 8;

static juce::String pid(const char* name, int band) { return juce::String(name) + juce::String(band); }
static const juce::StringArray typeNames { "Bell", "Low Shelf", "High Shelf", "Low Cut", "High Cut", "Notch" };

static APVTS::ParameterLayout makeLayout()
{
    APVTS::ParameterLayout layout;
    auto skewed = [](float lo, float hi, float centre) {
        juce::NormalisableRange<float> r(lo, hi);
        r.setSkewForCentre(centre);
        return r;
    };
    const float defaults[numBands] = { 40, 100, 250, 600, 1500, 3500, 8000, 14000 };
    for (int b = 0; b < numBands; ++b)
    {
        const auto n = " " + juce::String(b + 1);
        layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID { pid("on", b), 1 }, "On" + n, false));
        layout.add(std::make_unique<juce::AudioParameterChoice>(juce::ParameterID { pid("type", b), 1 }, "Type" + n, typeNames, 0));
        layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID { pid("freq", b), 1 }, "Freq" + n,
                                                               skewed(20.0f, 20000.0f, 632.0f), defaults[b]));
        layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID { pid("gain", b), 1 }, "Gain" + n,
                                                               juce::NormalisableRange<float>(-18.0f, 18.0f), 0.0f));
        layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID { pid("q", b), 1 }, "Q" + n,
                                                               skewed(0.1f, 18.0f, 1.0f), 0.71f));
        layout.add(std::make_unique<juce::AudioParameterInt>(juce::ParameterID { pid("steps", b), 1 }, "Steps" + n, 0, 65535, 65535));
    }
    layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID { "out", 1 }, "Output",
                                                           juce::NormalisableRange<float>(-18.0f, 18.0f), 0.0f));
    layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID { "bypass", 1 }, "Bypass", false));
    return layout;
}

class Processor : public juce::AudioProcessor
{
public:
    static constexpr int fftSize = 4096;

    Processor() : AudioProcessor(BusesProperties()
                      .withInput("Input", juce::AudioChannelSet::stereo(), true)
                      .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
                  params(*this, nullptr, "CURVA", makeLayout())
    {
        for (int b = 0; b < numBands; ++b)
        {
            auto& r = raw[(size_t) b];
            r.on = params.getRawParameterValue(pid("on", b));
            r.type = params.getRawParameterValue(pid("type", b));
            r.freq = params.getRawParameterValue(pid("freq", b));
            r.gain = params.getRawParameterValue(pid("gain", b));
            r.q = params.getRawParameterValue(pid("q", b));
            r.steps = params.getRawParameterValue(pid("steps", b));
        }
        outParam = params.getRawParameterValue("out");
        bypassParam = params.getRawParameterValue("bypass");
        for (auto& v : scopePre) v = 0.0f;
        for (auto& v : scopePost) v = 0.0f;
    }

    bool isBusesLayoutSupported(const BusesLayout& layouts) const override
    {
        const auto out = layouts.getMainOutputChannelSet();
        return out == layouts.getMainInputChannelSet()
            && (out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo());
    }

    void prepareToPlay(double sr, int) override
    {
        rate = sr;
        for (int b = 0; b < numBands; ++b)
        {
            auto& band = bands[(size_t) b];
            const auto& r = raw[(size_t) b];
            band.freq = r.freq->load();
            band.gain = r.gain->load();
            band.q = r.q->load();
            band.type = (int) r.type->load();
            band.wet = 0;
            for (auto& s : band.state) s.reset();
        }
        output = juce::Decibels::decibelsToGain((double) outParam->load());
    }
    void releaseResources() override {}
    juce::AudioProcessorParameter* getBypassParameter() const override { return params.getParameter("bypass"); }

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;
        const int channels = juce::jmin(2, buffer.getNumChannels());
        const int samples = buffer.getNumSamples();
        if (channels == 0) return;

        bool playing = false;
        double ppq = 0, bpm = 120;
        if (auto* head = getPlayHead())
            if (auto position = head->getPosition())
            {
                if (auto v = position->getBpm()) bpm = *v;
                if (auto v = position->getPpqPosition())
                {
                    ppq = *v;
                    playing = position->getIsPlaying();
                }
            }

        const bool bypass = bypassParam->load() > 0.5f;
        const double targetOut = bypass ? 1.0 : juce::Decibels::decibelsToGain((double) outParam->load());
        const double smooth = 1.0 - std::exp(-16.0 / (0.02 * rate));    // parametri: 20 ms
        const double gate = 1.0 - std::exp(-1.0 / (0.003 * rate));      // passi: 3 ms, senza click

        float peak = 0;
        int pos = scopePos.load();
        for (int start = 0; start < samples; start += 16)
        {
            const int length = juce::jmin(16, samples - start);
            for (int b = 0; b < numBands; ++b)
            {
                auto& band = bands[(size_t) b];
                const auto& r = raw[(size_t) b];
                const int type = (int) r.type->load();
                if (type != band.type)
                {
                    band.type = type;
                    for (auto& s : band.state) s.reset();
                    band.wet = 0;
                }
                band.freq *= std::pow((double) r.freq->load() / band.freq, smooth);
                band.gain += smooth * (r.gain->load() - band.gain);
                band.q += smooth * (r.q->load() - band.q);
                band.coeffs = eq::make(band.type, band.freq, band.gain, band.q, rate);
                band.enabled = ! bypass && r.on->load() > 0.5f;
                band.mask = (int) r.steps->load();
            }

            for (int i = start; i < start + length; ++i)
            {
                const int step = playing ? eq::stepAt(ppq + i * bpm / (60.0 * rate)) : -1;
                double value[2] { 0, 0 };
                float mono = 0;
                for (int c = 0; c < channels; ++c)
                {
                    value[c] = buffer.getSample(c, i);
                    mono += (float) value[c] / (float) channels;
                }
                scopePre[(size_t) pos].store(mono, std::memory_order_relaxed);

                for (auto& band : bands)
                {
                    const bool active = band.enabled && (step < 0 || ((band.mask >> step) & 1) != 0);
                    band.wet += gate * ((active ? 1.0 : 0.0) - band.wet);
                    if (! band.enabled && band.wet < 1.0e-5) { band.wet = 0; continue; }
                    for (int c = 0; c < channels; ++c)
                    {
                        const double y = band.state[(size_t) c].process(value[c], band.coeffs);
                        value[c] += band.wet * (y - value[c]);
                    }
                }

                output += 0.002 * (targetOut - output);
                mono = 0;
                for (int c = 0; c < channels; ++c)
                {
                    const float y = (float) (value[c] * output);
                    buffer.setSample(c, i, y);
                    peak = juce::jmax(peak, std::abs(y));
                    mono += y / (float) channels;
                }
                scopePost[(size_t) pos].store(mono, std::memory_order_relaxed);
                pos = (pos + 1) % fftSize;
            }
        }
        scopePos = pos;
        peakOut = juce::jmax(peakOut.load(), peak);
        currentStep = playing ? eq::stepAt(ppq) : -1;
    }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "CURVA"; }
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

    // confronto A/B di tutte le bande
    void switchAB()
    {
        ab[(size_t) slot] = params.copyState();
        slot = 1 - slot;
        if (ab[(size_t) slot].isValid()) params.replaceState(ab[(size_t) slot].createCopy());
    }

    APVTS params;
    std::array<std::atomic<float>, fftSize> scopePre, scopePost;
    std::atomic<int> scopePos { 0 }, currentStep { -1 };
    std::atomic<float> peakOut { 0.0f };
    int slot = 0, selected = 0;
    bool analyzer = true;

private:
    struct Raw { std::atomic<float>*on, *type, *freq, *gain, *q, *steps; };
    struct Band
    {
        eq::Coeffs coeffs;
        std::array<eq::State, 2> state;
        double freq = 1000, gain = 0, q = 0.71, wet = 0;
        int type = 0, mask = 65535;
        bool enabled = false;
    };
    std::array<Raw, numBands> raw {};
    std::array<Band, numBands> bands;
    std::array<juce::ValueTree, 2> ab;
    std::atomic<float>* outParam = nullptr;
    std::atomic<float>* bypassParam = nullptr;
    double rate = 44100, output = 1;
};

static juce::Colour bandColour(int b)
{
    const juce::uint32 colours[numBands] = { 0xfff43f5e, 0xfffb923c, 0xfffacc15, 0xff34d399,
                                             0xff22d3ee, 0xffa78bfa, 0xfff472b6, 0xff93c5fd };
    return juce::Colour(colours[b]);
}

struct Look : juce::LookAndFeel_V4
{
    void drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height, float pos,
                          float startAngle, float endAngle, juce::Slider& slider) override
    {
        const auto area = juce::Rectangle<int>(x, y, width, height).toFloat().reduced(3.0f);
        const float radius = juce::jmin(area.getWidth(), area.getHeight()) * 0.5f;
        const auto c = area.getCentre();
        const float angle = startAngle + pos * (endAngle - startAngle);
        const auto colour = slider.findColour(juce::Slider::rotarySliderFillColourId)
                                .withMultipliedAlpha(slider.isEnabled() ? 1.0f : 0.3f);
        auto point = [&c](float a, float r) { return juce::Point<float>(c.x + std::sin(a) * r, c.y - std::cos(a) * r); };
        auto circle = [&c](float r) { return juce::Rectangle<float>(c.x - r, c.y - r, r * 2.0f, r * 2.0f); };

        juce::Path track, value;
        track.addCentredArc(c.x, c.y, radius, radius, 0.0f, startAngle, endAngle, true);
        value.addCentredArc(c.x, c.y, radius, radius, 0.0f, startAngle, angle, true);
        g.setColour(juce::Colour(0xff08060c));
        g.strokePath(track, juce::PathStrokeType(4.0f));
        g.setColour(colour);
        g.strokePath(value, juce::PathStrokeType(4.0f));
        g.setGradientFill(juce::ColourGradient(juce::Colour(0xff8f899c), c.x, c.y - radius * 0.8f,
                                               juce::Colour(0xff1b1822), c.x, c.y + radius * 0.8f, false));
        g.fillEllipse(circle(radius * 0.76f));
        g.setColour(juce::Colour(0xff252130));
        g.fillEllipse(circle(radius * 0.64f));
        g.setColour(colour);
        g.drawLine({ point(angle, radius * 0.25f), point(angle, radius * 0.6f) }, 3.0f);
    }
};

class Editor : public juce::AudioProcessorEditor, private juce::Timer
{
    static constexpr int fftSize = Processor::fftSize, bins = fftSize / 2;

public:
    explicit Editor(Processor& p) : AudioProcessorEditor(p), proc(p)
    {
        dbPre.fill(-120.0f);
        dbPost.fill(-120.0f);
        look.setColour(juce::Slider::textBoxTextColourId, juce::Colour(0xfff1eef8));
        look.setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
        look.setColour(juce::TextButton::buttonColourId, juce::Colour(0xff25212f));
        look.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xff4c2f8f));
        look.setColour(juce::ComboBox::backgroundColourId, juce::Colour(0xff25212f));
        look.setColour(juce::ComboBox::outlineColourId, juce::Colour(0x33ffffff));
        look.setColour(juce::PopupMenu::backgroundColourId, juce::Colour(0xff25212f));
        look.setColour(juce::PopupMenu::highlightedBackgroundColourId, juce::Colour(0xff6d28d9));
        setLookAndFeel(&look);

        for (auto* s : { &freq, &gain, &q, &out })
        {
            s->setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
            s->setTextBoxStyle(juce::Slider::TextBoxRight, false, 78, 20);
            addAndMakeVisible(s);
        }
        out.setColour(juce::Slider::rotarySliderFillColourId, juce::Colour(0xffa78bfa));
        outLink = std::make_unique<APVTS::SliderAttachment>(proc.params, "out", out);

        typeBox.addItemList(typeNames, 1);
        addAndMakeVisible(typeBox);

        analyzerButton.setClickingTogglesState(true);
        analyzerButton.setToggleState(proc.analyzer, juce::dontSendNotification);
        analyzerButton.onClick = [this] { proc.analyzer = analyzerButton.getToggleState(); };
        bypassButton.setClickingTogglesState(true);
        bypassLink = std::make_unique<APVTS::ButtonAttachment>(proc.params, "bypass", bypassButton);
        abButton.setButtonText(proc.slot == 0 ? "A" : "B");
        abButton.onClick = [this] { proc.switchAB(); abButton.setButtonText(proc.slot == 0 ? "A" : "B"); };
        allButton.onClick = [this] { setValue("steps", proc.selected, 65535.0f); };
        invertButton.onClick = [this] { setValue("steps", proc.selected, (float) (65535 ^ (int) value("steps", proc.selected))); };
        for (auto* b : { &analyzerButton, &bypassButton, &abButton, &allButton, &invertButton }) addAndMakeVisible(b);

        select(proc.selected);
        setSize(900, 610);
        startTimerHz(30);
    }

    ~Editor() override { setLookAndFeel(nullptr); }

    void paint(juce::Graphics& g) override
    {
        g.setGradientFill(juce::ColourGradient::vertical(juce::Colour(0xff15121f), 0.0f, juce::Colour(0xff0a0810), 610.0f));
        g.fillAll();
        g.setColour(juce::Colour(0xff0b0910));
        g.fillRect(0, 0, 900, 44);
        g.setColour(juce::Colour(0x99a78bfa));
        g.fillRect(0, 43, 900, 1);
        text(g, "CURVA", { 18, 0, 100, 44 }, 22.0f, juce::Colour(0xfff1eef8), juce::Justification::centredLeft, true);
        text(g, "PARAMETRIC EQ", { 108, 2, 140, 44 }, 11.0f, juce::Colour(0xff8b849c), juce::Justification::centredLeft);

        drawGraph(g);
        drawMeter(g);

        for (int b = 0; b < numBands; ++b)
        {
            const auto r = chip(b);
            const bool on = value("on", b) > 0.5f, sel = on && b == proc.selected;
            g.setColour(juce::Colour(sel ? 0xff221d30 : 0xff17141f));
            g.fillRoundedRectangle(r.toFloat(), 6.0f);
            g.setColour(sel ? bandColour(b) : juce::Colour(0x18ffffff));
            g.drawRoundedRectangle(r.toFloat(), 6.0f, 1.0f);
            g.setColour(on ? bandColour(b) : juce::Colour(0xff4b4658));
            g.fillEllipse((float) r.getX() + 10.0f, (float) r.getCentreY() - 5.0f, 10.0f, 10.0f);
            text(g, on ? typeNames[(int) value("type", b)].toUpperCase() : juce::String("+ ADD"), r.withTrimmedLeft(27), 11.0f,
                 juce::Colour(on ? 0xffddd6ee : 0xff6f687f), juce::Justification::centredLeft);
        }

        g.setColour(juce::Colour(0xff191622));
        g.fillRoundedRectangle(46.0f, 468.0f, 808.0f, 130.0f, 10.0f);
        g.setColour(juce::Colour(0x18ffffff));
        g.drawRoundedRectangle(46.0f, 468.0f, 808.0f, 130.0f, 10.0f, 1.0f);

        const int s = proc.selected;
        const bool on = value("on", s) > 0.5f;
        const auto colour = bandColour(s);
        text(g, "BAND " + juce::String(s + 1), { 66, 478, 120, 18 }, 12.0f, colour, juce::Justification::centredLeft, true);
        const char* labels[] = { "FREQ", "GAIN", "Q", "OUTPUT" };
        const int xs[] = { 214, 372, 530, 706 };
        for (int i = 0; i < 4; ++i)
            text(g, labels[i], { xs[i], 474, 100, 14 }, 10.0f, juce::Colour(0xff8b849c), juce::Justification::centredLeft);

        // STEPS: la banda suona solo nei sedicesimi accesi
        text(g, "STEPS", { 66, 552, 60, 30 }, 13.0f, colour, juce::Justification::centredLeft, true);
        const int mask = (int) value("steps", s), now = proc.currentStep;
        for (int i = 0; i < 16; ++i)
        {
            const auto r = cell(i).toFloat();
            const bool lit = on && ((mask >> i) & 1) != 0;
            g.setColour(lit ? colour.withAlpha(i == now ? 1.0f : 0.72f) : juce::Colour(i % 4 == 0 ? 0xff322c42 : 0xff262131));
            g.fillRoundedRectangle(r, 5.0f);
            if (i == now)
            {
                g.setColour(juce::Colours::white);
                g.drawRoundedRectangle(r, 5.0f, 2.0f);
            }
            text(g, juce::String(i + 1), cell(i), 10.0f, juce::Colour(lit ? 0xff0a0810 : 0xff6f687f), juce::Justification::centred);
        }
    }

    void resized() override
    {
        abButton.setBounds(650, 10, 34, 25);
        analyzerButton.setBounds(690, 10, 90, 25);
        bypassButton.setBounds(786, 10, 98, 25);
        typeBox.setBounds(64, 504, 128, 28);
        freq.setBounds(214, 488, 142, 52);
        gain.setBounds(372, 488, 142, 52);
        q.setBounds(530, 488, 142, 52);
        out.setBounds(706, 488, 142, 52);
        allButton.setBounds(730, 554, 40, 28);
        invertButton.setBounds(774, 554, 74, 28);
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        const auto p = e.getPosition();
        const int hit = bandAt(p.toFloat());
        if (hit >= 0)
        {
            select(hit);
            if (e.mods.isPopupMenu()) { setValue("on", hit, 0.0f); return; }
            dragging = hit;
            for (auto* name : { "freq", "gain" }) proc.params.getParameter(pid(name, hit))->beginChangeGesture();
            return;
        }
        for (int b = 0; b < numBands; ++b)
            if (chip(b).contains(p))
            {
                if (value("on", b) < 0.5f) add(b, (float) fx(450.0f), 0.0f);
                else if (e.mods.isPopupMenu()) setValue("on", b, 0.0f);
                select(b);
                return;
            }
        for (int i = 0; i < 16; ++i)
            if (cell(i).contains(p) && value("on", proc.selected) > 0.5f)
            {
                painting = (((int) value("steps", proc.selected) >> i) & 1) != 0 ? 0 : 1;
                paintStep(i);
                return;
            }
    }

    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (dragging >= 0)
        {
            drag("freq", dragging, (float) fx((float) e.x));
            const int type = (int) value("type", dragging);
            if (type <= eq::highShelf) drag("gain", dragging, (float) dbAt((float) e.y));
        }
        else if (painting >= 0)
            for (int i = 0; i < 16; ++i)
                if (cell(i).contains(e.getPosition())) paintStep(i);
    }

    void mouseUp(const juce::MouseEvent&) override
    {
        if (dragging >= 0)
            for (auto* name : { "freq", "gain" }) proc.params.getParameter(pid(name, dragging))->endChangeGesture();
        dragging = painting = -1;
    }

    void mouseDoubleClick(const juce::MouseEvent& e) override
    {
        const auto p = e.position;
        if (! graph().contains(p)) return;
        const int hit = bandAt(p);
        if (hit >= 0) { setValue("on", hit, 0.0f); return; }
        for (int b = 0; b < numBands; ++b)
            if (value("on", b) < 0.5f)
            {
                add(b, (float) fx(p.x), (float) dbAt(p.y));
                select(b);
                return;
            }
    }

    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override
    {
        int b = bandAt(e.position);
        if (b < 0 && graph().contains(e.position)) b = proc.selected;
        if (b >= 0 && value("on", b) > 0.5f)
            setValue("q", b, juce::jlimit(0.1f, 18.0f, value("q", b) * std::pow(2.0f, wheel.deltaY)));
    }

private:
    static juce::Rectangle<float> graph() { return { 46.0f, 62.0f, 808.0f, 340.0f }; }
    static juce::Rectangle<int> chip(int b) { return { 46 + b * 101 + b / 2, 428, 95, 30 }; }
    static juce::Rectangle<int> cell(int i) { return { 132 + i * 36 + (i / 4) * 6, 554, 32, 28 }; }

    static float xOf(double f) { return 46.0f + (float) (std::log(f / 20.0) / std::log(1000.0)) * 808.0f; }
    static double fx(float x) { return juce::jlimit(20.0, 20000.0, 20.0 * std::pow(1000.0, (x - 46.0f) / 808.0)); }
    static float yOf(double db) { return 232.0f - (float) db * (170.0f / 18.0f); }
    static double dbAt(float y) { return juce::jlimit(-18.0, 18.0, (232.0 - y) * (18.0 / 170.0)); }

    double sampleRate() const { return proc.getSampleRate() > 0 ? proc.getSampleRate() : 44100.0; }
    float value(const char* name, int b) const { return proc.params.getRawParameterValue(pid(name, b))->load(); }

    // dentro un gesto gia' aperto
    void drag(const char* name, int b, float v)
    {
        auto* p = proc.params.getParameter(pid(name, b));
        p->setValueNotifyingHost(p->convertTo0to1(v));
    }
    void setValue(const char* name, int b, float v)
    {
        auto* p = proc.params.getParameter(pid(name, b));
        p->beginChangeGesture();
        drag(name, b, v);
        p->endChangeGesture();
    }

    void add(int b, float frequency, float db)
    {
        const int type = frequency < 40.0f ? eq::lowCut : (frequency > 12000.0f ? eq::highShelf : eq::bell);
        setValue("type", b, (float) type);
        setValue("freq", b, frequency);
        setValue("gain", b, type == eq::lowCut ? 0.0f : db);
        setValue("q", b, type == eq::bell ? 1.0f : 0.71f);
        setValue("steps", b, 65535.0f);
        setValue("on", b, 1.0f);
    }

    void paintStep(int i)
    {
        const int mask = (int) value("steps", proc.selected);
        const int next = painting == 1 ? (mask | (1 << i)) : (mask & ~(1 << i));
        if (next != mask) setValue("steps", proc.selected, (float) next);
    }

    void select(int b)
    {
        proc.selected = b;
        freqLink.reset();
        gainLink.reset();
        qLink.reset();
        typeLink.reset();
        for (auto* s : { &freq, &gain, &q }) s->setColour(juce::Slider::rotarySliderFillColourId, bandColour(b));
        freqLink = std::make_unique<APVTS::SliderAttachment>(proc.params, pid("freq", b), freq);
        gainLink = std::make_unique<APVTS::SliderAttachment>(proc.params, pid("gain", b), gain);
        qLink = std::make_unique<APVTS::SliderAttachment>(proc.params, pid("q", b), q);
        typeLink = std::make_unique<APVTS::ComboBoxAttachment>(proc.params, pid("type", b), typeBox);

        // l'aggancio al parametro imposta il testo: lo riscrivo leggibile
        freq.textFromValueFunction = [](double v) {
            return v >= 1000.0 ? juce::String(v / 1000.0, 2) + " kHz" : juce::String(juce::roundToInt(v)) + " Hz";
        };
        gain.textFromValueFunction = [](double v) { return juce::String(v, 1) + " dB"; };
        q.textFromValueFunction = [](double v) { return juce::String(v, 2); };
        out.textFromValueFunction = gain.textFromValueFunction;
        for (auto* s : { &freq, &gain, &q, &out }) s->updateText();
        repaint();
    }

    int bandAt(juce::Point<float> p) const
    {
        for (int b = numBands - 1; b >= 0; --b)
            if (value("on", b) > 0.5f && p.getDistanceFrom(dot(b)) < 13.0f) return b;
        return -1;
    }
    juce::Point<float> dot(int b) const
    {
        const int type = (int) value("type", b);
        return { xOf(value("freq", b)), yOf(type <= eq::highShelf ? value("gain", b) : 0.0f) };
    }

    static void text(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, float size, juce::Colour c,
                     juce::Justification j, bool bold = false)
    {
        g.setColour(c);
        g.setFont(juce::Font(juce::FontOptions(size, bold ? juce::Font::bold : juce::Font::plain)));
        g.drawText(s, r, j);
    }

    void drawGraph(juce::Graphics& g)
    {
        const auto r = graph();
        const double sr = sampleRate();
        g.setColour(juce::Colour(0xff08060d));
        g.fillRoundedRectangle(r, 8.0f);

        const double marks[] = { 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000 };
        const char* names[] = { "20", "50", "100", "200", "500", "1k", "2k", "5k", "10k", "20k" };
        for (int i = 0; i < 10; ++i)
        {
            const float x = xOf(marks[i]);
            g.setColour(juce::Colour(0x10ffffff));
            g.drawVerticalLine((int) x, r.getY(), r.getBottom());
            text(g, names[i], { juce::jlimit(46, 824, (int) x - 15), 404, 30, 16 }, 10.0f, juce::Colour(0xff8b849c), juce::Justification::centred);
        }
        for (int db = -12; db <= 12; db += 6)
        {
            g.setColour(juce::Colour(db == 0 ? 0x30ffffff : 0x10ffffff));
            g.drawHorizontalLine((int) yOf(db), r.getX(), r.getRight());
            text(g, (db > 0 ? "+" : "") + juce::String(db), { 8, (int) yOf(db) - 7, 32, 14 }, 10.0f,
                 juce::Colour(0xff8b849c), juce::Justification::centredRight);
        }

        juce::Graphics::ScopedSaveState clip(g);
        g.reduceClipRegion(r.toNearestInt());

        if (proc.analyzer)
        {
            const auto before = spectrum(dbPre, sr), after = spectrum(dbPost, sr);
            g.setColour(juce::Colour(0x22ffffff));
            g.strokePath(before, juce::PathStrokeType(1.0f));
            auto filled = after;
            filled.lineTo(r.getRight(), r.getBottom());
            filled.lineTo(r.getX(), r.getBottom());
            filled.closeSubPath();
            g.setGradientFill(juce::ColourGradient(juce::Colour(0x668b5cf6), 0.0f, r.getY(),
                                                   juce::Colour(0x088b5cf6), 0.0f, r.getBottom(), false));
            g.fillPath(filled);
            g.setColour(juce::Colour(0x888b5cf6));
            g.strokePath(after, juce::PathStrokeType(1.0f));
        }

        constexpr int points = 405;
        std::array<double, points> total {};
        const bool bypass = bypassButton.getToggleState();
        for (int b = 0; b < numBands; ++b)
        {
            if (value("on", b) < 0.5f) continue;
            const auto c = eq::make((int) value("type", b), value("freq", b), value("gain", b), value("q", b), sr);
            juce::Path line;
            for (int i = 0; i < points; ++i)
            {
                const float x = r.getX() + (float) i * 2.0f;
                const double db = juce::Decibels::gainToDecibels(std::abs(eq::response(c, fx(x), sr)), -60.0);
                total[(size_t) i] += db;
                if (i == 0) line.startNewSubPath(x, yOf(db));
                else line.lineTo(x, yOf(db));
            }
            auto area = line;
            area.lineTo(r.getRight(), yOf(0));
            area.lineTo(r.getX(), yOf(0));
            area.closeSubPath();
            g.setColour(bandColour(b).withAlpha(b == proc.selected ? 0.22f : 0.08f));
            g.fillPath(area);
            g.setColour(bandColour(b).withAlpha(0.55f));
            g.strokePath(line, juce::PathStrokeType(1.0f));
        }

        juce::Path sum;
        for (int i = 0; i < points; ++i)
        {
            const float x = r.getX() + (float) i * 2.0f, y = yOf(bypass ? 0.0 : total[(size_t) i]);
            if (i == 0) sum.startNewSubPath(x, y);
            else sum.lineTo(x, y);
        }
        g.setColour(juce::Colour(0x30ffffff));
        g.strokePath(sum, juce::PathStrokeType(7.0f));
        g.setColour(juce::Colour(0xfffff6d6));
        g.strokePath(sum, juce::PathStrokeType(2.2f));

        bool any = false;
        for (int b = 0; b < numBands; ++b)
        {
            if (value("on", b) < 0.5f) continue;
            any = true;
            const auto p = dot(b);
            if (b == proc.selected)
            {
                g.setColour(bandColour(b).withAlpha(0.6f));
                g.drawEllipse(p.x - 16.0f, p.y - 16.0f, 32.0f, 32.0f, 2.0f);
            }
            g.setColour(bandColour(b));
            g.fillEllipse(p.x - 11.0f, p.y - 11.0f, 22.0f, 22.0f);
            text(g, juce::String(b + 1), { (int) p.x - 11, (int) p.y - 11, 22, 22 }, 11.0f, juce::Colour(0xff0a0810),
                 juce::Justification::centred, true);
        }
        if (! any)
            text(g, "Double-click to add a band", r.toNearestInt().withTrimmedBottom(260), 14.0f, juce::Colour(0xff8b849c),
                 juce::Justification::centred);
    }

    juce::Path spectrum(const std::array<float, bins>& db, double sr) const
    {
        const auto r = graph();
        juce::Path path;
        for (int px = 0; px <= 808; px += 3)
        {
            const double f0 = 20.0 * std::pow(1000.0, px / 808.0), f1 = 20.0 * std::pow(1000.0, (px + 3) / 808.0);
            const double b0 = juce::jlimit(0.0, bins - 2.0, f0 * fftSize / sr);
            const int i0 = (int) b0, i1 = juce::jlimit(i0, bins - 1, (int) (f1 * fftSize / sr));
            const float frac = (float) (b0 - i0);
            float v = db[(size_t) i0] * (1.0f - frac) + db[(size_t) i0 + 1] * frac;
            for (int i = i0 + 1; i <= i1; ++i) v = juce::jmax(v, db[(size_t) i]);
            // inclinazione di 3 dB per ottava, per leggere meglio gli acuti
            v += 3.0f * (float) std::log2(f0 / 1000.0);
            const float t = juce::jlimit(0.0f, 1.0f, (v + 90.0f) / 90.0f);
            const float x = r.getX() + (float) px, y = r.getBottom() - t * r.getHeight();
            if (px == 0) path.startNewSubPath(x, y);
            else path.lineTo(x, y);
        }
        return path;
    }

    void drawMeter(juce::Graphics& g)
    {
        g.setColour(juce::Colour(0xff08060c));
        g.fillRoundedRectangle(866.0f, 62.0f, 18.0f, 340.0f, 4.0f);
        const float db = juce::Decibels::gainToDecibels(level, -48.0f);
        const int lit = juce::roundToInt(juce::jlimit(0.0f, 1.0f, (db + 48.0f) / 48.0f) * 40.0f);
        for (int i = 0; i < 40; ++i)
        {
            const juce::Colour c(i > 35 ? 0xfffb7185 : (i > 29 ? 0xfffbbf24 : 0xff34d399));
            g.setColour(c.withAlpha(i < lit ? 1.0f : 0.1f));
            g.fillRect(870.0f, 392.0f - (float) i * 8.2f, 10.0f, 6.0f);
        }
    }

    void analyse(const std::array<std::atomic<float>, fftSize>& source, std::array<float, bins>& db)
    {
        const int start = proc.scopePos;
        for (int i = 0; i < fftSize; ++i)
            work[(size_t) i] = source[(size_t) ((start + i) % fftSize)].load(std::memory_order_relaxed);
        std::fill(work.begin() + fftSize, work.end(), 0.0f);
        window.multiplyWithWindowingTable(work.data(), (size_t) fftSize);
        fft.performFrequencyOnlyForwardTransform(work.data());
        for (int i = 0; i < bins; ++i)
        {
            const float now = juce::Decibels::gainToDecibels(work[(size_t) i] / (fftSize * 0.25f), -120.0f);
            db[(size_t) i] = juce::jmax(now, db[(size_t) i] - 1.5f);
        }
    }

    void timerCallback() override
    {
        analyse(proc.scopePre, dbPre);
        analyse(proc.scopePost, dbPost);
        level = juce::jmax(proc.peakOut.exchange(0.0f), level * 0.85f);
        const int s = proc.selected;
        const bool on = value("on", s) > 0.5f;
        const int type = (int) value("type", s);
        freq.setEnabled(on);
        q.setEnabled(on);
        gain.setEnabled(on && type <= eq::highShelf);
        typeBox.setEnabled(on);
        allButton.setEnabled(on);
        invertButton.setEnabled(on);
        repaint();
    }

    Look look; // dichiarato per primo: distrutto per ultimo
    Processor& proc;
    juce::Slider freq, gain, q, out;
    juce::ComboBox typeBox;
    juce::TextButton abButton { "A" }, analyzerButton { "ANALYZER" }, bypassButton { "BYPASS" },
                     allButton { "ALL" }, invertButton { "INVERT" };
    std::unique_ptr<APVTS::SliderAttachment> freqLink, gainLink, qLink, outLink;
    std::unique_ptr<APVTS::ComboBoxAttachment> typeLink;
    std::unique_ptr<APVTS::ButtonAttachment> bypassLink;
    juce::dsp::FFT fft { 12 };
    juce::dsp::WindowingFunction<float> window { (size_t) fftSize, juce::dsp::WindowingFunction<float>::hann, false };
    std::array<float, fftSize * 2> work {};
    std::array<float, bins> dbPre {}, dbPost {};
    float level = 0;
    int dragging = -1, painting = -1;
};

juce::AudioProcessorEditor* Processor::createEditor() { return new Editor(*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Processor(); }
