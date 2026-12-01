#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <array>
#include <atomic>
#include "Engine.h"

using APVTS = juce::AudioProcessorValueTreeState;
using aura::numSources;

static juce::String pid(const char* name, int i) { return juce::String(name) + juce::String(i); }
static const juce::StringArray fxNames { "Off", "Orbit", "Breathe", "Trail", "Underwater", "Old Radio", "Ghost" };

static APVTS::ParameterLayout makeLayout()
{
    APVTS::ParameterLayout layout;
    auto number = [&layout](const juce::String& id, const juce::String& name, float lo, float hi, float def) {
        layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID { id, 1 }, name,
                                                               juce::NormalisableRange<float>(lo, hi), def));
    };
    for (int i = 0; i < numSources; ++i)
    {
        const auto n = " " + juce::String(i + 1);
        number(pid("pan", i), "Pan" + n, -1.0f, 1.0f, 0.0f);
        number(pid("height", i), "Height" + n, -1.0f, 1.0f, 0.0f);
        number(pid("dist", i), "Distance" + n, 0.0f, 1.0f, 0.0f);
        number(pid("width", i), "Width" + n, 0.0f, 2.0f, 1.0f);
        number(pid("amount", i), "FX Amount" + n, 0.0f, 1.0f, 0.5f);
        number(pid("vol", i), "Volume" + n, -24.0f, 12.0f, 0.0f);
        juce::NormalisableRange<float> cutRange(20.0f, 600.0f);
        cutRange.setSkewForCentre(120.0f);
        layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID { pid("cut", i), 1 }, "Low Cut" + n, cutRange, 20.0f));
        layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID { pid("mute", i), 1 }, "Mute" + n, false));
        layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID { pid("solo", i), 1 }, "Solo" + n, false));
        layout.add(std::make_unique<juce::AudioParameterChoice>(juce::ParameterID { pid("fx", i), 1 }, "FX" + n, fxNames, 0));
        layout.add(std::make_unique<juce::AudioParameterChoice>(juce::ParameterID { pid("prio", i), 1 }, "Priority" + n,
                                                                juce::StringArray { "High", "Normal", "Low" }, 1));
    }
    layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID { "space", 1 }, "Make Space", false));
    number("depth", "Space Depth", 0.0f, 12.0f, 6.0f);
    number("out", "Output", -18.0f, 12.0f, 0.0f);
    number("room", "Room Size", 0.0f, 1.0f, 0.6f);
    layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID { "mono", 1 }, "Mono Check", false));
    layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID { "bypass", 1 }, "Bypass", false));
    return layout;
}

class Processor : public juce::AudioProcessor
{
public:
    static constexpr int maxChunk = 1024;

    static BusesProperties buses()
    {
        auto b = BusesProperties().withInput("Main", juce::AudioChannelSet::stereo(), true)
                                  .withOutput("Output", juce::AudioChannelSet::stereo(), true);
        for (int i = 0; i < numSources; ++i)
            b = b.withInput("Input " + juce::String(i + 1), juce::AudioChannelSet::stereo(), true);
        return b;
    }

    Processor() : AudioProcessor(buses()), params(*this, nullptr, "AURA", makeLayout())
    {
        for (int i = 0; i < numSources; ++i)
        {
            auto& r = raw[(size_t) i];
            r = { params.getRawParameterValue(pid("pan", i)), params.getRawParameterValue(pid("height", i)),
                  params.getRawParameterValue(pid("dist", i)), params.getRawParameterValue(pid("width", i)),
                  params.getRawParameterValue(pid("amount", i)), params.getRawParameterValue(pid("fx", i)),
                  params.getRawParameterValue(pid("prio", i)), params.getRawParameterValue(pid("vol", i)),
                  params.getRawParameterValue(pid("cut", i)), params.getRawParameterValue(pid("mute", i)),
                  params.getRawParameterValue(pid("solo", i)) };
        }
        space = params.getRawParameterValue("space");
        depth = params.getRawParameterValue("depth");
        outGain = params.getRawParameterValue("out");
        bypass = params.getRawParameterValue("bypass");
        room = params.getRawParameterValue("room");
        mono = params.getRawParameterValue("mono");
        for (auto* table : { &average, &power, &reduction })
            for (auto& row : *table)
                for (auto& v : row) v = 0.0f;
        for (int i = 0; i < numSources; ++i) { level[(size_t) i] = 0; shownPan[(size_t) i] = 0; shownDist[(size_t) i] = 0; clash[(size_t) i] = 0; }
    }

    bool isBusesLayoutSupported(const BusesLayout& layouts) const override
    {
        const auto stereo = juce::AudioChannelSet::stereo();
        if (layouts.getMainInputChannelSet() != stereo || layouts.getMainOutputChannelSet() != stereo) return false;
        for (int i = 1; i < layouts.inputBuses.size(); ++i)
        {
            const auto& set = layouts.inputBuses.getReference(i);
            if (! set.isDisabled() && set != stereo && set != juce::AudioChannelSet::mono()) return false;
        }
        return true;
    }

    void prepareToPlay(double sr, int) override
    {
        engine.prepare(sr);
        reverb.setSampleRate(sr);
        roomNow = -1.0f;
        updateRoom();
        reverb.reset();
        mix.setSize(4, maxChunk);
        direct.setSize(2, maxChunk);
        gain.reset(sr, 0.02);
        gain.setCurrentAndTargetValue(juce::Decibels::decibelsToGain(outGain->load()));
        dry.reset(sr, 0.02);
        dry.setCurrentAndTargetValue(bypass->load() > 0.5f ? 1.0f : 0.0f);
        freeBeat = 0;
        rate = sr;
    }
    void releaseResources() override {}
    juce::AudioProcessorParameter* getBypassParameter() const override { return params.getParameter("bypass"); }
    double getTailLengthSeconds() const override { return 4.0; }

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;
        const int samples = buffer.getNumSamples();
        if (buffer.getNumChannels() < 2) return;

        double bpm = 120.0, beat = freeBeat;
        if (auto* head = getPlayHead())
            if (auto position = head->getPosition())
            {
                if (auto v = position->getBpm()) bpm = *v;
                if (auto v = position->getPpqPosition())
                    if (position->getIsPlaying()) beat = *v;
            }
        const double beatsPerSample = juce::jlimit(40.0, 300.0, bpm) / (60.0 * rate);
        freeBeat = beat + samples * beatsPerSample;

        aura::Settings settings[numSources];
        for (int i = 0; i < numSources; ++i)
        {
            const auto& r = raw[(size_t) i];
            settings[i] = { r.pan->load(), r.height->load(), r.dist->load(), r.width->load(), r.amount->load(),
                            (int) r.fx->load(), (int) r.prio->load(), r.vol->load(), r.cut->load(),
                            r.mute->load() > 0.5f, r.solo->load() > 0.5f };
        }
        gain.setTargetValue(juce::Decibels::decibelsToGain(outGain->load()));
        dry.setTargetValue(bypass->load() > 0.5f ? 1.0f : 0.0f);

        updateRoom();
        const bool monoCheck = mono->load() > 0.5f;
        float outPeak = 0;
        const float* inputs[numSources][2] {};
        for (int i = 0; i < numSources && i + 1 < getBusCount(true); ++i)
        {
            auto bus = getBusBuffer(buffer, true, i + 1);
            if (bus.getNumChannels() > 0) inputs[i][0] = bus.getReadPointer(0);
            if (bus.getNumChannels() > 1) inputs[i][1] = bus.getReadPointer(1);
        }

        // FL manda lo stesso segnale su tutti gli ingressi non collegati: le copie si ignorano
        {
            auto same = [samples](const float* a0, const float* a1, const float* b0, const float* b1) {
                float energy = 0;
                for (int n = 0; n < samples; ++n)
                {
                    if (std::abs(a0[n] - b0[n]) > 1.0e-6f) return false;
                    if (a1 != nullptr && b1 != nullptr && std::abs(a1[n] - b1[n]) > 1.0e-6f) return false;
                    energy = juce::jmax(energy, std::abs(a0[n]));
                }
                return energy > 1.0e-5f;
            };
            const unsigned off = hidden.load(), force = forced.load();
            const float* kept[numSources + 1][2] {};
            kept[0][0] = buffer.getReadPointer(0);
            kept[0][1] = buffer.getNumChannels() > 1 ? buffer.getReadPointer(1) : nullptr;
            int keptCount = 1;
            for (int i = 0; i < numSources; ++i)
            {
                if (inputs[i][0] == nullptr) continue;
                if ((off >> i) & 1u) { inputs[i][0] = inputs[i][1] = nullptr; continue; }
                if ((force >> i) & 1u) continue;
                bool copy = false;
                for (int k = 0; k < keptCount && ! copy; ++k) copy = same(inputs[i][0], inputs[i][1], kept[k][0], kept[k][1]);
                if (copy) { inputs[i][0] = inputs[i][1] = nullptr; continue; }
                kept[keptCount][0] = inputs[i][0];
                kept[keptCount][1] = inputs[i][1];
                ++keptCount;
            }
        }

        for (int start = 0; start < samples; start += maxChunk)
        {
            const int length = juce::jmin(maxChunk, samples - start);
            const float* in[numSources][2] {};
            for (int i = 0; i < numSources; ++i)
                for (int c = 0; c < 2; ++c)
                    if (inputs[i][c] != nullptr) in[i][c] = inputs[i][c] + start;

            // l'audio normale della traccia passa senza essere toccato
            for (int c = 0; c < 2; ++c) direct.copyFrom(c, 0, buffer, c, start, length);
            mix.clear(0, length);
            engine.process(in, mix.getWritePointer(0), mix.getWritePointer(1), mix.getWritePointer(2), mix.getWritePointer(3),
                           length, settings, space->load() > 0.5f, depth->load(), beat + start * beatsPerSample, bpm);
            reverb.processStereo(mix.getWritePointer(2), mix.getWritePointer(3), length);

            for (int n = 0; n < length; ++n)
            {
                const float g = gain.getNextValue(), d = dry.getNextValue();
                float frame[2];
                for (int c = 0; c < 2; ++c)
                {
                    float plain = 0;
                    if (d > 0.0f)
                        for (int i = 0; i < numSources; ++i)
                            if (const float* p = in[i][c] != nullptr ? in[i][c] : in[i][0]) plain += p[n];
                    const float wet = (mix.getSample(c, n) + mix.getSample(c + 2, n)) * g;
                    frame[c] = direct.getSample(c, n) + wet * (1.0f - d) + plain * d;
                }
                // si scrive dopo aver letto entrambi i canali
                if (monoCheck) frame[0] = frame[1] = 0.5f * (frame[0] + frame[1]);
                for (int c = 0; c < 2; ++c)
                {
                    buffer.setSample(c, start + n, frame[c]);
                    outPeak = juce::jmax(outPeak, std::abs(frame[c]));
                }
            }
        }

        unsigned alive = 0;
        for (int i = 0; i < numSources; ++i)
        {
            const auto& s = engine.source(i);
            level[(size_t) i] = (float) s.level;
            shownPan[(size_t) i] = (float) s.pan;
            shownDist[(size_t) i] = (float) s.distance;
            clash[(size_t) i] = engine.clashes(i);
            if (s.level > 0.001) alive |= 1u << i;
            for (int b = 0; b < aura::numBands; ++b)
            {
                average[(size_t) i][(size_t) b] = (float) s.average[(size_t) b];
                power[(size_t) i][(size_t) b] = (float) s.power[(size_t) b];
                reduction[(size_t) i][(size_t) b] = (float) s.reduction[(size_t) b];
            }
        }
        seen.fetch_or(alive & ~hidden.load());
        peakOut = juce::jmax(peakOut.load(), outPeak);
        mainLevel = direct.getMagnitude(0, juce::jmin(samples, maxChunk));
    }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "AURA"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    juce::ValueTree snapshot()
    {
        auto state = params.copyState();
        state.setProperty("seen", (int) seen.load(), nullptr);
        state.setProperty("hidden", (int) hidden.load(), nullptr);
        state.setProperty("forced", (int) forced.load(), nullptr);
        return state;
    }
    void restore(const juce::ValueTree& state)
    {
        params.replaceState(state);
        hidden = (unsigned) (int) state.getProperty("hidden", 0);
        forced = (unsigned) (int) state.getProperty("forced", 0);
        seen.fetch_or((unsigned) (int) state.getProperty("seen", 0) & ~hidden.load());
    }
    // aggiunta e rimozione a mano di un suono
    int addSource()
    {
        for (int i = 0; i < numSources; ++i)
            if (((seen.load() >> i) & 1u) == 0)
            {
                hidden &= ~(1u << i);
                forced |= 1u << i;
                seen |= 1u << i;
                return i;
            }
        return -1;
    }
    void removeSource(int i)
    {
        hidden |= 1u << i;
        forced &= ~(1u << i);
        seen &= ~(1u << i);
    }
    void getStateInformation(juce::MemoryBlock& data) override
    {
        if (auto xml = snapshot().createXml()) copyXmlToBinary(*xml, data);
    }
    void setStateInformation(const void* data, int size) override
    {
        if (auto xml = getXmlFromBinary(data, size))
            if (xml->hasTagName(params.state.getType())) restore(juce::ValueTree::fromXml(*xml));
    }
    // AUTO ARRANGE e il suo annulla (dal thread dell'interfaccia)
    bool autoArrange()
    {
        std::array<std::array<double, aura::numBands>, numSources> a {};
        std::array<std::string, numSources> names;
        for (int i = 0; i < numSources; ++i)
        {
            for (int b = 0; b < aura::numBands; ++b) a[(size_t) i][(size_t) b] = average[(size_t) i][(size_t) b].load();
            names[(size_t) i] = sourceName(i).toStdString();
        }
        const auto result = aura::arrange(a, names);
        bool any = false;
        for (const auto& r : result) any = any || r.present;
        if (! any) return false;
        before = snapshot();
        for (int i = 0; i < numSources; ++i)
        {
            const auto& r = result[(size_t) i];
            if (! r.present) continue;
            setParameter(pid("pan", i), r.pan);
            setParameter(pid("height", i), r.height);
            setParameter(pid("cut", i), r.lowCut);
            setParameter(pid("prio", i), (float) r.priority);
        }
        setParameter("space", 1.0f);
        return true;
    }
    bool canUndo() const { return before.isValid(); }
    void undoArrange()
    {
        if (before.isValid()) restore(before.createCopy());
        before = {};
    }
    void setParameter(const juce::String& id, float v)
    {
        auto* p = params.getParameter(id);
        p->beginChangeGesture();
        p->setValueNotifyingHost(p->convertTo0to1(v));
        p->endChangeGesture();
    }
    void switchAB()
    {
        ab[(size_t) slot] = snapshot();
        slot = 1 - slot;
        if (ab[(size_t) slot].isValid()) restore(ab[(size_t) slot].createCopy());
    }

    juce::String sourceName(int i) const
    {
        return params.state.getProperty(pid("name", i), "INPUT " + juce::String(i + 1)).toString();
    }
    void setSourceName(int i, const juce::String& name)
    {
        const auto clean = name.trim().substring(0, 12).toUpperCase();
        if (clean.isEmpty()) params.state.removeProperty(pid("name", i), nullptr);
        else params.state.setProperty(pid("name", i), clean, nullptr);
    }

    APVTS params;
    std::array<std::atomic<float>, numSources> level, shownPan, shownDist;
    std::array<std::atomic<unsigned>, numSources> clash;
    std::atomic<unsigned> seen { 0 }, hidden { 0 }, forced { 0 };
    std::atomic<float> mainLevel { 0.0f }, peakOut { 0.0f };
    using Table = std::array<std::array<std::atomic<float>, aura::numBands>, numSources>;
    Table average, power, reduction;
    int slot = 0, selected = 0;

private:
    struct Raw { std::atomic<float>*pan, *height, *dist, *width, *amount, *fx, *prio, *vol, *cut, *mute, *solo; };
    void updateRoom()
    {
        const float size = room->load();
        if (std::abs(size - roomNow) < 0.001f) return;
        roomNow = size;
        juce::Reverb::Parameters p;
        p.roomSize = 0.2f + 0.7f * size;
        p.damping = 0.45f;
        p.wetLevel = 0.33f;
        p.dryLevel = 0.0f;
        p.width = 1.0f;
        reverb.setParameters(p);
    }
    std::atomic<float>*room = nullptr, *mono = nullptr;
    float roomNow = -1.0f;
    juce::ValueTree before;
    std::array<Raw, numSources> raw {};
    std::atomic<float>*space = nullptr, *depth = nullptr, *outGain = nullptr, *bypass = nullptr;
    aura::Engine engine;
    juce::Reverb reverb;
    juce::AudioBuffer<float> mix, direct;
    juce::SmoothedValue<float> gain, dry;
    std::array<juce::ValueTree, 2> ab;
    double rate = 44100, freeBeat = 0;
};

static juce::Colour sourceColour(int i)
{
    const juce::uint32 colours[numSources] = { 0xfff43f5e, 0xfffb923c, 0xfffacc15, 0xff34d399, 0xff22d3ee, 0xff8b5cf6,
                                               0xfff472b6, 0xff60a5fa, 0xffa3e635, 0xff2dd4bf, 0xffe879f9, 0xffcbd5e1 };
    return juce::Colour(colours[i]);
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
        g.fillEllipse(circle(radius * 0.62f));
        g.setColour(colour);
        g.drawLine({ point(angle, radius * 0.22f), point(angle, radius * 0.58f) }, 3.0f);
    }
};

static void drawText(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, float size, juce::Colour c,
                     juce::Justification j = juce::Justification::centredLeft, bool bold = false)
{
    g.setColour(c);
    g.setFont(juce::Font(juce::FontOptions(size, bold ? juce::Font::bold : juce::Font::plain)));
    g.drawText(s, r, j);
}

class Editor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit Editor(Processor& p) : AudioProcessorEditor(p), proc(p)
    {
        look.setColour(juce::Slider::textBoxTextColourId, juce::Colour(0xfff1eef8));
        look.setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
        look.setColour(juce::Slider::trackColourId, juce::Colour(0xffa78bfa));
        look.setColour(juce::Slider::backgroundColourId, juce::Colour(0xff08060c));
        look.setColour(juce::Slider::thumbColourId, juce::Colours::white);
        look.setColour(juce::TextButton::buttonColourId, juce::Colour(0xff221e2d));
        look.setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xff4c2f8f));
        look.setColour(juce::ComboBox::backgroundColourId, juce::Colour(0xff221e2d));
        look.setColour(juce::ComboBox::outlineColourId, juce::Colour(0x33ffffff));
        look.setColour(juce::PopupMenu::backgroundColourId, juce::Colour(0xff221e2d));
        look.setColour(juce::PopupMenu::highlightedBackgroundColourId, juce::Colour(0xff6d28d9));
        setLookAndFeel(&look);

        for (auto* s : { &pan, &height, &distance, &width })
        {
            s->setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
            s->setTextBoxStyle(juce::Slider::TextBoxBelow, false, 80, 18);
            addAndMakeVisible(s);
        }
        for (auto* s : { &amount, &depth, &output, &roomSize, &volume, &lowCut })
        {
            s->setSliderStyle(juce::Slider::LinearHorizontal);
            s->setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
            s->setPopupDisplayEnabled(true, false, this);
            addAndMakeVisible(s);
        }
        output.textFromValueFunction = depth.textFromValueFunction = [](double v) { return juce::String(v, 1) + " dB"; };
        depthLink = std::make_unique<APVTS::SliderAttachment>(proc.params, "depth", depth);
        outputLink = std::make_unique<APVTS::SliderAttachment>(proc.params, "out", output);
        output.setDoubleClickReturnValue(true, 0.0);
        volume.setDoubleClickReturnValue(true, 0.0);
        lowCut.setDoubleClickReturnValue(true, 20.0);
        roomLink = std::make_unique<APVTS::SliderAttachment>(proc.params, "room", roomSize);
        roomSize.textFromValueFunction = [](double v) { return juce::String(juce::roundToInt(v * 100.0)) + " %"; };
        monoButton.setClickingTogglesState(true);
        monoLink = std::make_unique<APVTS::ButtonAttachment>(proc.params, "mono", monoButton);
        muteButton.setClickingTogglesState(true);
        soloButton.setClickingTogglesState(true);
        autoButton.onClick = [this] {
            if (proc.canUndo()) proc.undoArrange();
            else proc.autoArrange();
            select(proc.selected);
            timerCallback();
        };
        for (auto* b : { &autoButton, &monoButton, &muteButton, &soloButton }) addAndMakeVisible(b);

        spaceButton.setClickingTogglesState(true);
        spaceLink = std::make_unique<APVTS::ButtonAttachment>(proc.params, "space", spaceButton);
        bypassButton.setClickingTogglesState(true);
        bypassLink = std::make_unique<APVTS::ButtonAttachment>(proc.params, "bypass", bypassButton);
        abButton.setButtonText(proc.slot == 0 ? "A" : "B");
        abButton.onClick = [this] {
            proc.switchAB();
            abButton.setButtonText(proc.slot == 0 ? "A" : "B");
            select(proc.selected);
        };
        for (auto* b : { &spaceButton, &abButton, &bypassButton }) addAndMakeVisible(b);

        for (int k = 0; k < 6; ++k)
        {
            fxButtons[(size_t) k].setButtonText(fxNames[k + 1].toUpperCase());
            fxButtons[(size_t) k].onClick = [this, k] {
                const int now = (int) value("fx", proc.selected);
                setValue("fx", proc.selected, now == k + 1 ? 0.0f : (float) (k + 1));
                timerCallback();
            };
            addAndMakeVisible(fxButtons[(size_t) k]);
        }
        priority.addItemList({ "High priority", "Normal priority", "Low priority" }, 1);
        addAndMakeVisible(priority);

        name.setEditable(false, true, false);
        name.setFont(juce::Font(juce::FontOptions(16.0f, juce::Font::bold)));
        name.setColour(juce::Label::textColourId, juce::Colours::white);
        name.setColour(juce::Label::textWhenEditingColourId, juce::Colours::white);
        name.onTextChange = [this] {
            proc.setSourceName(proc.selected, name.getText());
            name.setText(proc.sourceName(proc.selected), juce::dontSendNotification);
            repaint();
        };
        addAndMakeVisible(name);

        select(proc.selected);
        setSize(980, 710);
        timerCallback();
        startTimerHz(30);
    }

    ~Editor() override { setLookAndFeel(nullptr); }

    void paint(juce::Graphics& g) override
    {
        g.setGradientFill(juce::ColourGradient::vertical(juce::Colour(0xff17132a), 0.0f, juce::Colour(0xff09070f), 710.0f));
        g.fillAll();
        g.setColour(juce::Colour(0xff0b0910));
        g.fillRect(0, 0, 980, 48);
        g.setColour(juce::Colour(0x998b5cf6));
        g.fillRect(0, 47, 980, 1);
        drawText(g, "AURA", { 18, 0, 90, 48 }, 23.0f, juce::Colour(0xfff4f0ff), juce::Justification::centredLeft, true);
        drawText(g, "SPATIAL MIXER", { 98, 2, 120, 48 }, 11.0f, juce::Colour(0xff8b849c));
        const char* heads[] = { "OUTPUT", "ROOM", "DEPTH" };
        const int headX[] = { 206, 318, 434 };
        for (int k = 0; k < 3; ++k)
            drawText(g, heads[k], { headX[k], 0, 48, 48 }, 10.0f, juce::Colour(0xff8b849c), juce::Justification::centredRight, true);

        drawStage(g);
        drawPanel(g);
        drawBands(g);
        drawChips(g);
    }

    void resized() override
    {
        output.setBounds(256, 12, 64, 24);
        roomSize.setBounds(368, 12, 64, 24);
        depth.setBounds(484, 12, 64, 24);
        autoButton.setBounds(554, 11, 128, 26);
        spaceButton.setBounds(688, 11, 112, 26);
        monoButton.setBounds(806, 11, 56, 26);
        abButton.setBounds(868, 11, 28, 26);
        bypassButton.setBounds(902, 11, 70, 26);
        volume.setBounds(778, 516, 174, 22);
        lowCut.setBounds(778, 546, 174, 22);
        muteButton.setBounds(724, 580, 110, 28);
        soloButton.setBounds(842, 580, 106, 28);
        name.setBounds(742, 74, 160, 28);
        pan.setBounds(732, 122, 100, 76);
        height.setBounds(840, 122, 100, 76);
        distance.setBounds(732, 216, 100, 76);
        width.setBounds(840, 216, 100, 76);
        for (int k = 0; k < 6; ++k) fxButtons[(size_t) k].setBounds(724 + (k % 2) * 114, 320 + (k / 2) * 36, 110, 30);
        amount.setBounds(720, 444, 232, 24);
        priority.setBounds(724, 482, 224, 26);
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        if (addChip().contains(e.getPosition()))
        {
            const int added = proc.addSource();
            if (added >= 0) select(added);
            return;
        }
        const int chipHit = chipAt(e.getPosition());
        if (chipHit >= 0)
        {
            if (e.mods.isPopupMenu()) { proc.removeSource(chipHit); const auto l = shown(); if (! l.empty()) select(l.front()); }
            else select(chipHit);
            return;
        }
        const int hit = haloAt(e.position);
        if (hit < 0) return;
        select(hit);
        dragging = hit;
        startPan = value("pan", hit);
        startHeight = value("height", hit);
        for (auto* id : { "pan", "height" }) proc.params.getParameter(pid(id, hit))->beginChangeGesture();
    }
    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (dragging < 0) return;
        const float s = scaleAt(value("dist", dragging));
        drag("pan", dragging, juce::jlimit(-1.0f, 1.0f, startPan + (float) e.getDistanceFromDragStartX() / (300.0f * s)));
        drag("height", dragging, juce::jlimit(-1.0f, 1.0f, startHeight - (float) e.getDistanceFromDragStartY() / (430.0f * 0.36f * s)));
        repaint();
    }
    void mouseUp(const juce::MouseEvent&) override
    {
        if (dragging >= 0)
            for (auto* id : { "pan", "height" }) proc.params.getParameter(pid(id, dragging))->endChangeGesture();
        dragging = -1;
    }
    void mouseDoubleClick(const juce::MouseEvent& e) override
    {
        const int hit = haloAt(e.position);
        if (hit < 0) return;
        for (auto* id : { "pan", "height", "dist" }) setValue(id, hit, 0.0f); // torna al centro
    }
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override
    {
        int hit = haloAt(e.position);
        if (hit < 0 && stage().contains(e.position) && visible(proc.selected)) hit = proc.selected;
        if (hit >= 0)
            setValue("dist", hit, juce::jlimit(0.0f, 1.0f, value("dist", hit) + wheel.deltaY * 0.25f));
    }

private:
    static juce::Rectangle<float> stage() { return { 20.0f, 64.0f, 680.0f, 456.0f }; }
    static float scaleAt(float z) { return 1.0f - z * 0.48f; }
    static juce::Point<float> project(float x, float y, float z) // x -1..1, y 0..1, z 0..1
    {
        const float s = scaleAt(z);
        return { 360.0f + x * 330.0f * s, 282.0f + (0.5f - y) * 430.0f * s };
    }

    float value(const char* id, int i) const { return proc.params.getRawParameterValue(pid(id, i))->load(); }
    void drag(const char* id, int i, float v)
    {
        auto* p = proc.params.getParameter(pid(id, i));
        p->setValueNotifyingHost(p->convertTo0to1(v));
    }
    void setValue(const char* id, int i, float v)
    {
        auto* p = proc.params.getParameter(pid(id, i));
        p->beginChangeGesture();
        drag(id, i, v);
        p->endChangeGesture();
    }
    bool visible(int i) const { return ((proc.seen.load() >> i) & 1u) != 0; }
    std::vector<int> shown() const
    {
        std::vector<int> v;
        for (int i = 0; i < numSources; ++i)
            if (visible(i)) v.push_back(i);
        return v;
    }

    // posizione sullo schermo; con "live" segue anche i movimenti di Orbit e Breathe
    juce::Point<float> centre(int i, bool live = true) const
    {
        const bool moving = live && proc.level[(size_t) i].load() > 0.0005f;
        const float x = moving ? proc.shownPan[(size_t) i].load() : value("pan", i);
        const float z = moving ? proc.shownDist[(size_t) i].load() : value("dist", i);
        const float h = value("height", i);
        auto p = project(x * 0.91f, 0.5f + h * 0.36f, z);
        // aloni nello stesso identico punto: li sventaglio solo a video per poterli prendere
        int same = 0, before = 0;
        for (int j : shown())
            if (std::abs(value("pan", j) - value("pan", i)) < 0.03f && std::abs(value("height", j) - h) < 0.03f
                && std::abs(value("dist", j) - value("dist", i)) < 0.03f)
            {
                ++same;
                if (j < i) ++before;
            }
        if (same > 1)
        {
            const float a = juce::MathConstants<float>::twoPi * (float) before / (float) same;
            p += { std::cos(a) * 44.0f, std::sin(a) * 30.0f };
        }
        return p;
    }
    int haloAt(juce::Point<float> p) const
    {
        int best = -1;
        float distanceBest = 32.0f;
        for (int i : shown())
        {
            const float d = p.getDistanceFrom(centre(i));
            if (d < distanceBest) { best = i; distanceBest = d; }
        }
        return best;
    }
    juce::Rectangle<int> addChip() const
    {
        const int n = (int) shown().size();
        return n >= numSources ? juce::Rectangle<int>() : chipBounds(n, n + 1);
    }
    juce::Rectangle<int> chipBounds(int index, int count) const
    {
        const int w = juce::jmin(150, (940 - (count - 1) * 7) / juce::jmax(1, count));
        return { 20 + index * (w + 7), 628, w, 70 };
    }
    int chipAt(juce::Point<int> p) const
    {
        const auto list = shown();
        const int count = (int) list.size() + (list.size() < (size_t) numSources ? 1 : 0);
        for (int k = 0; k < (int) list.size(); ++k)
            if (chipBounds(k, count).contains(p)) return list[(size_t) k];
        return -1;
    }

    void select(int i)
    {
        proc.selected = i;
        panLink.reset();
        heightLink.reset();
        distanceLink.reset();
        widthLink.reset();
        amountLink.reset();
        priorityLink.reset();
        volumeLink.reset();
        cutLink.reset();
        muteLink.reset();
        soloLink.reset();
        volumeLink = std::make_unique<APVTS::SliderAttachment>(proc.params, pid("vol", i), volume);
        cutLink = std::make_unique<APVTS::SliderAttachment>(proc.params, pid("cut", i), lowCut);
        muteLink = std::make_unique<APVTS::ButtonAttachment>(proc.params, pid("mute", i), muteButton);
        soloLink = std::make_unique<APVTS::ButtonAttachment>(proc.params, pid("solo", i), soloButton);
        volume.textFromValueFunction = [](double v) { return juce::String(v, 1) + " dB"; };
        lowCut.textFromValueFunction = [](double v) { return v <= 21.0 ? juce::String("Off") : juce::String(juce::roundToInt(v)) + " Hz"; };
        for (auto* s : { &pan, &height, &distance, &width }) s->setColour(juce::Slider::rotarySliderFillColourId, sourceColour(i));
        panLink = std::make_unique<APVTS::SliderAttachment>(proc.params, pid("pan", i), pan);
        heightLink = std::make_unique<APVTS::SliderAttachment>(proc.params, pid("height", i), height);
        distanceLink = std::make_unique<APVTS::SliderAttachment>(proc.params, pid("dist", i), distance);
        widthLink = std::make_unique<APVTS::SliderAttachment>(proc.params, pid("width", i), width);
        amountLink = std::make_unique<APVTS::SliderAttachment>(proc.params, pid("amount", i), amount);
        priorityLink = std::make_unique<APVTS::ComboBoxAttachment>(proc.params, pid("prio", i), priority);
        pan.textFromValueFunction = [](double v) {
            const int n = juce::roundToInt(v * 100.0);
            return n == 0 ? juce::String("C") : juce::String(n < 0 ? "L " : "R ") + juce::String(std::abs(n));
        };
        height.textFromValueFunction = [](double v) { return (v > 0.004 ? "+" : "") + juce::String(v * 6.0, 1) + " dB"; };
        distance.textFromValueFunction = width.textFromValueFunction = [](double v) { return juce::String(juce::roundToInt(v * 100.0)) + " %"; };
        amount.textFromValueFunction = distance.textFromValueFunction;
        for (auto* s : { &pan, &height, &distance, &width }) s->updateText();
        if (! name.isBeingEdited()) name.setText(proc.sourceName(i), juce::dontSendNotification);
        repaint();
    }

    void drawStage(juce::Graphics& g)
    {
        const auto r = stage();
        g.setColour(juce::Colour(0xff07050d));
        g.fillRoundedRectangle(r, 12.0f);
        juce::Graphics::ScopedSaveState clip(g);
        g.reduceClipRegion(r.toNearestInt());

        auto line = [&g](juce::Point<float> a, juce::Point<float> b, juce::uint32 c) {
            g.setColour(juce::Colour(c));
            g.drawLine({ a, b }, 1.0f);
        };
        juce::Path floor;
        floor.startNewSubPath(project(-1, 0, 0));
        for (auto p : { project(1, 0, 0), project(1, 0, 1), project(-1, 0, 1) }) floor.lineTo(p);
        floor.closeSubPath();
        g.setColour(juce::Colour(0x148b5cf6));
        g.fillPath(floor);
        for (int i = -4; i <= 4; ++i)
        {
            line(project((float) i / 4, 0, 0), project((float) i / 4, 0, 1), 0x30a78bfa);
            line(project((float) i / 4, 0, 1), project((float) i / 4, 1, 1), 0x18a78bfa);
        }
        for (int i = 0; i <= 5; ++i)
        {
            const float z = (float) i / 5;
            line(project(-1, 0, z), project(1, 0, z), 0x30a78bfa);
            line(project(-1, 0, z), project(-1, 1, z), 0x18a78bfa);
            line(project(1, 0, z), project(1, 1, z), 0x18a78bfa);
        }
        for (int i = 0; i <= 4; ++i)
        {
            const float y = (float) i / 4;
            line(project(-1, y, 1), project(1, y, 1), 0x18a78bfa);
            line(project(-1, y, 0), project(-1, y, 1), 0x18a78bfa);
            line(project(1, y, 0), project(1, y, 1), 0x18a78bfa);
        }
        for (float x : { -1.0f, 1.0f })
            for (float y : { 0.0f, 1.0f }) line(project(x, y, 0), project(x, y, 1), 0x66a78bfa);

        const auto dim = juce::Colour(0xff8b849c);
        drawText(g, "BRIGHT", { 34, 72, 80, 16 }, 11.0f, dim, juce::Justification::centredLeft, true);
        drawText(g, "WARM", { 34, 480, 80, 16 }, 11.0f, dim, juce::Justification::centredLeft, true);
        drawText(g, "LEFT", { 34, 498, 60, 16 }, 11.0f, dim, juce::Justification::centredLeft, true);
        drawText(g, "RIGHT", { 626, 498, 60, 16 }, 11.0f, dim, juce::Justification::centredRight, true);
        drawText(g, "wheel = distance", { 560, 72, 126, 16 }, 11.0f, dim, juce::Justification::centredRight);

        auto list = shown();
        if (list.empty())
        {
            const auto box = juce::Rectangle<int>(120, 232, 480, 100);
            g.setColour(juce::Colour(0xee15121d));
            g.fillRoundedRectangle(box.toFloat(), 10.0f);
            drawText(g, "No sounds yet", box.withHeight(34).translated(0, 8), 15.0f, juce::Colours::white, juce::Justification::centred, true);
            drawText(g, "Sidechain your mixer tracks to this one", box.withHeight(18).translated(0, 44), 12.0f, dim, juce::Justification::centred);
            drawText(g, "Wrapper > Processing > Auto map inputs, then press Play", box.withHeight(18).translated(0, 64), 12.0f, dim, juce::Justification::centred);
            return;
        }
        // i lontani prima, cosi' i vicini stanno davanti
        std::sort(list.begin(), list.end(), [this](int a, int b) { return value("dist", a) > value("dist", b); });

        for (int i : list)
        {
            const auto colour = sourceColour(i);
            const auto c = centre(i);
            const float z = value("dist", i), s = scaleAt(z);
            const float level = juce::jlimit(0.0f, 1.0f, (juce::Decibels::gainToDecibels(smoothed[(size_t) i], -48.0f) + 48.0f) / 48.0f);
            const float radius = (30.0f + 34.0f * level) * s;
            const float wide = 0.55f + 0.45f * value("width", i);
            const float floorY = project(0, 0, z).y;
            g.setColour(colour.withAlpha(0.18f));
            g.fillEllipse(c.x - radius * wide, floorY - radius * 0.22f, radius * 2.0f * wide, radius * 0.44f);
            g.setColour(colour.withAlpha(0.3f));
            const float dashes[] = { 3.0f, 4.0f };
            g.drawDashedLine({ c.x, c.y, c.x, floorY }, dashes, 2);

            juce::Graphics::ScopedSaveState state(g);
            g.addTransform(juce::AffineTransform::scale(wide, 1.0f, c.x, c.y));
            const float outer = radius * 1.7f;
            juce::ColourGradient glow(colour.withAlpha(0.35f + 0.55f * level), c.x, c.y, colour.withAlpha(0.0f), c.x + outer, c.y, true);
            glow.addColour(0.35, colour.withAlpha(0.22f + 0.25f * level));
            g.setGradientFill(glow);
            g.fillEllipse(c.x - outer, c.y - outer, outer * 2.0f, outer * 2.0f);
            for (float k : { 0.66f, 1.0f })
            {
                g.setColour(colour.withAlpha(k < 0.8f ? 0.6f : 0.28f));
                g.drawEllipse(c.x - radius * k, c.y - radius * k, radius * 2.0f * k, radius * 2.0f * k, 1.2f);
            }
        }
        for (int i : list)
        {
            const auto c = centre(i);
            const float s = scaleAt(value("dist", i)), core = 4.0f + 4.0f * s;
            g.setColour(juce::Colours::white);
            g.fillEllipse(c.x - core, c.y - core, core * 2.0f, core * 2.0f);
            if (i == proc.selected) g.drawEllipse(c.x - 16.0f, c.y - 16.0f, 32.0f, 32.0f, 1.6f);
            drawText(g, proc.sourceName(i), { (int) c.x - 60, (int) c.y - 34, 120, 14 }, 12.0f, juce::Colours::white,
                     juce::Justification::centred, true);
        }
        for (int i : list)
            for (int j : list)
                if (j > i && ((proc.clash[(size_t) i].load() >> j) & 1u) != 0)
                {
                    const auto a = centre(i), b = centre(j);
                    const auto m = (a + b) * 0.5f;
                    g.setColour(juce::Colour(0xffff4d6d));
                    g.drawLine({ a, b }, 1.5f);
                    juce::Path ring, dashed;
                    ring.addEllipse(m.x - 18.0f, m.y - 14.0f, 36.0f, 28.0f);
                    const float dashes[] = { 4.0f, 3.0f };
                    juce::PathStrokeType(2.0f).createDashedStroke(dashed, ring, dashes, 2);
                    g.fillPath(dashed);
                    const auto tag = juce::Rectangle<float>(m.x - 28.0f, m.y + 18.0f, 56.0f, 17.0f);
                    g.setColour(juce::Colour(0xee3b0d18));
                    g.fillRoundedRectangle(tag, 8.0f);
                    drawText(g, "CLASH", tag.toNearestInt(), 10.0f, juce::Colour(0xffff9aac), juce::Justification::centred, true);
                }
    }

    void drawPanel(juce::Graphics& g)
    {
        g.setColour(juce::Colour(0xff181424));
        g.fillRoundedRectangle(712.0f, 64.0f, 248.0f, 552.0f, 12.0f);
        g.setColour(juce::Colour(0x14ffffff));
        g.drawRoundedRectangle(712.0f, 64.0f, 248.0f, 552.0f, 12.0f, 1.0f);
        const int i = proc.selected;
        g.setColour(sourceColour(i));
        g.fillEllipse(726.0f, 82.0f, 12.0f, 12.0f);
        const auto dim = juce::Colour(0xff8b849c);
        drawText(g, "IN " + juce::String(i + 1), { 900, 80, 48, 16 }, 10.0f, dim, juce::Justification::centredRight, true);
        drawText(g, "double-click the name to rename", { 724, 100, 224, 14 }, 9.0f, juce::Colour(0xff6f687f));
        const char* labels[] = { "PAN", "HEIGHT", "DISTANCE", "WIDTH" };
        for (int k = 0; k < 4; ++k)
            drawText(g, labels[k], { 732 + (k % 2) * 108, 114 + (k / 2) * 94, 100, 12 }, 10.0f, dim, juce::Justification::centred, true);
        drawText(g, "NICHE FX", { 724, 301, 120, 16 }, 11.0f, juce::Colour(0xffa78bfa), juce::Justification::centredLeft, true);
        drawText(g, "AMOUNT", { 724, 430, 120, 14 }, 10.0f, dim, juce::Justification::centredLeft, true);
        drawText(g, "VOLUME", { 724, 516, 54, 22 }, 10.0f, dim, juce::Justification::centredLeft, true);
        drawText(g, "LOW CUT", { 724, 546, 54, 22 }, 10.0f, dim, juce::Justification::centredLeft, true);
    }

    // chi occupa quali frequenze; in rosso quanto MAKE SPACE sta togliendo al suono scelto
    void drawBands(juce::Graphics& g)
    {
        g.setColour(juce::Colour(0xff15121d));
        g.fillRoundedRectangle(20.0f, 528.0f, 680.0f, 88.0f, 10.0f);
        const auto dim = juce::Colour(0xff8b849c);
        drawText(g, "FREQUENCIES", { 32, 534, 100, 14 }, 10.0f, juce::Colour(0xffa78bfa), juce::Justification::centredLeft, true);
        const char* names[] = { "SUB", "BASS", "LOW MID", "MID", "HIGH MID", "HIGH" };
        const auto list = shown();
        const int sel = proc.selected;
        for (int b = 0; b < aura::numBands; ++b)
        {
            const int x = 130 + b * 82;
            drawText(g, names[b], { x, 598, 72, 14 }, 9.0f, dim, juce::Justification::centred, true);
            const float w = 72.0f / (float) juce::jmax(1, (int) list.size());
            for (int k = 0; k < (int) list.size(); ++k)
            {
                const int i = list[(size_t) k];
                const float db = 10.0f * std::log10(proc.power[(size_t) i][(size_t) b].load() + 1.0e-9f);
                const float h = 54.0f * juce::jlimit(0.0f, 1.0f, (db + 48.0f) / 48.0f);
                g.setColour(sourceColour(i).withAlpha(i == sel ? 1.0f : 0.45f));
                g.fillRect((float) x + (float) k * w, 594.0f - h, juce::jmax(2.0f, w - 1.0f), h);
            }
            const float cut = visible(sel) ? proc.reduction[(size_t) sel][(size_t) b].load() : 0.0f;
            if (cut > 0.3f)
            {
                g.setColour(juce::Colour(0xffff4d6d));
                g.fillRect((float) x, 536.0f, 72.0f, 3.0f);
                drawText(g, "-" + juce::String(cut, 1), { x, 540, 72, 12 }, 9.0f, juce::Colour(0xffff9aac), juce::Justification::centred, true);
            }
        }
        const float db = juce::Decibels::gainToDecibels(outLevel, -60.0f);
        drawText(g, "OUT PEAK", { 626, 536, 66, 14 }, 9.0f, dim, juce::Justification::centred, true);
        drawText(g, db <= -59.0f ? juce::String("--") : juce::String(db, 1), { 626, 556, 66, 22 }, 16.0f,
                 db > 0.0f ? juce::Colour(0xffff4d6d) : juce::Colours::white, juce::Justification::centred, true);
        drawText(g, db > 0.0f ? "CLIPPING" : "dBFS", { 626, 580, 66, 14 }, 9.0f,
                 db > 0.0f ? juce::Colour(0xffff4d6d) : dim, juce::Justification::centred, true);
    }

    void drawChips(juce::Graphics& g)
    {
        const auto list = shown();
        const int count = (int) list.size() + (list.size() < (size_t) numSources ? 1 : 0);
        if (const auto add = addChip(); ! add.isEmpty())
        {
            g.setColour(juce::Colour(0x0cffffff));
            g.fillRoundedRectangle(add.toFloat(), 10.0f);
            g.setColour(juce::Colour(0x33a78bfa));
            g.drawRoundedRectangle(add.toFloat(), 10.0f, 1.0f);
            drawText(g, "+ ADD SOUND", add.withHeight(26), 11.0f, juce::Colour(0xffa78bfa), juce::Justification::centred, true);
            drawText(g, list.empty() ? "or route tracks here" : "right-click a sound to remove", add.withTrimmedTop(32).withHeight(26), 9.0f,
                     juce::Colour(0xff6f687f), juce::Justification::centred);
        }
        for (int k = 0; k < (int) list.size(); ++k)
        {
            const int i = list[(size_t) k];
            const auto r = chipBounds(k, count);
            const auto colour = sourceColour(i);
            const bool on = i == proc.selected;
            g.setColour(juce::Colour(on ? 0xff221d30 : 0xff15121d));
            g.fillRoundedRectangle(r.toFloat(), 10.0f);
            g.setColour(on ? colour : juce::Colour(0x14ffffff));
            g.drawRoundedRectangle(r.toFloat(), 10.0f, 1.0f);
            g.setColour(colour);
            g.fillEllipse((float) r.getX() + 8.0f, (float) r.getY() + 12.0f, 9.0f, 9.0f);
            drawText(g, proc.sourceName(i), r.withHeight(18).translated(0, 8).withTrimmedLeft(21), 11.0f, juce::Colour(0xffe8e2f6),
                     juce::Justification::centredLeft, true);
            const bool muted = value("mute", i) > 0.5f, solo = value("solo", i) > 0.5f;
            if (muted || solo)
                drawText(g, muted ? "M" : "S", { r.getRight() - 18, r.getY() + 8, 12, 18 }, 11.0f,
                         juce::Colour(muted ? 0xffff4d6d : 0xfffacc15), juce::Justification::centred, true);
            const int bars = juce::jmin(24, (r.getWidth() - 14) / 5);
            for (int b = 0; b < bars; ++b)
            {
                const float v = history[(size_t) i][(size_t) (24 - bars + b)];
                const float level = juce::jlimit(0.0f, 1.0f, (juce::Decibels::gainToDecibels(v, -48.0f) + 48.0f) / 48.0f);
                const float h = 2.0f + 24.0f * level;
                g.setColour(colour.withAlpha(on ? 0.9f : 0.55f));
                g.fillRect((float) (r.getX() + 8 + b * 5), (float) r.getY() + 48.0f - h * 0.5f, 3.0f, h);
            }
        }
    }

    void timerCallback() override
    {
        for (int i = 0; i < numSources; ++i)
        {
            const float now = proc.level[(size_t) i].load();
            smoothed[(size_t) i] = juce::jmax(now, smoothed[(size_t) i] * 0.85f);
            auto& h = history[(size_t) i];
            std::rotate(h.begin(), h.begin() + 1, h.end());
            h.back() = smoothed[(size_t) i];
        }
        outLevel = juce::jmax(proc.peakOut.exchange(0.0f), outLevel * 0.96f);
        autoButton.setButtonText(proc.canUndo() ? "UNDO AUTO" : "AUTO ARRANGE");
        const auto list = shown();
        autoButton.setEnabled(! list.empty());
        if (! list.empty() && ! visible(proc.selected)) select(list.front());
        const bool any = visible(proc.selected);
        for (auto* c : std::initializer_list<juce::Component*> { &pan, &height, &distance, &width, &amount, &priority, &name, &volume, &lowCut, &muteButton, &soloButton })
            c->setEnabled(any);
        const int fx = (int) value("fx", proc.selected);
        for (int k = 0; k < 6; ++k)
        {
            fxButtons[(size_t) k].setEnabled(any);
            fxButtons[(size_t) k].setToggleState(fx == k + 1, juce::dontSendNotification);
        }
        amount.setEnabled(any && fx != 0);
        if (! name.isBeingEdited()) name.setText(proc.sourceName(proc.selected), juce::dontSendNotification);
        repaint();
    }

    Look look; // dichiarato per primo: distrutto per ultimo
    Processor& proc;
    juce::Slider pan, height, distance, width, amount, depth, output, roomSize, volume, lowCut;
    juce::TextButton autoButton { "AUTO ARRANGE" }, monoButton { "MONO" }, muteButton { "MUTE" }, soloButton { "SOLO" };
    std::unique_ptr<APVTS::SliderAttachment> roomLink, volumeLink, cutLink;
    std::unique_ptr<APVTS::ButtonAttachment> monoLink, muteLink, soloLink;
    float outLevel = 0;
    juce::TextButton spaceButton { "MAKE SPACE" }, abButton { "A" }, bypassButton { "BYPASS" };
    std::array<juce::TextButton, 6> fxButtons;
    juce::ComboBox priority;
    juce::Label name;
    std::unique_ptr<APVTS::SliderAttachment> panLink, heightLink, distanceLink, widthLink, amountLink, depthLink, outputLink;
    std::unique_ptr<APVTS::ComboBoxAttachment> priorityLink;
    std::unique_ptr<APVTS::ButtonAttachment> spaceLink, bypassLink;
    std::array<float, numSources> smoothed {};
    std::array<std::array<float, 24>, numSources> history {};
    int dragging = -1;
    float startPan = 0, startHeight = 0;
};

juce::AudioProcessorEditor* Processor::createEditor() { return new Editor(*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Processor(); }
