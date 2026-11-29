#include <juce_audio_utils/juce_audio_utils.h>
#include <array>
#include <atomic>
#include <cmath>
#include <vector>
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
        midSmooth.setTargetValue(midParam->load() / 100.0f);
        highSmooth.setTargetValue(highParam->load() / 100.0f);
        outSmooth.setTargetValue(juce::Decibels::decibelsToGain(outParam->load()));

        const int numChannels = juce::jmin(2, buffer.getNumChannels());
        float added = 0;
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            const double mid = midSmooth.getNextValue(), high = highSmooth.getNextValue();
            const float gain = outSmooth.getNextValue();
            for (int c = 0; c < numChannels; ++c)
            {
                float* data = buffer.getWritePointer(c);
                const float in = data[i];
                const float wet = (float) channels[(size_t) c].process(in, mid, high);
                added = juce::jmax(added, std::abs(wet - in));
                data[i] = wet * gain;
            }
        }
        sparkle = juce::jmax(sparkle.load(), added); // per la grafica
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

    APVTS params;
    std::atomic<float> sparkle { 0.0f };

private:
    std::atomic<float>* midParam = nullptr;
    std::atomic<float>* highParam = nullptr;
    std::atomic<float>* outParam = nullptr;
    std::array<air::Channel, 2> channels;
    juce::SmoothedValue<float> midSmooth, highSmooth, outSmooth;
};

// manopole con arco luminoso
struct Look : juce::LookAndFeel_V4
{
    void drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height, float pos,
                          float startAngle, float endAngle, juce::Slider& slider) override
    {
        const auto area = juce::Rectangle<int>(x, y, width, height).toFloat().reduced(10.0f);
        const float radius = juce::jmin(area.getWidth(), area.getHeight()) * 0.5f;
        const auto c = area.getCentre();
        const float angle = startAngle + pos * (endAngle - startAngle);
        const juce::Colour colour = slider.findColour(juce::Slider::rotarySliderFillColourId);

        g.setGradientFill(juce::ColourGradient(juce::Colour(0xff3b2a66), c.x - radius, c.y - radius,
                                               juce::Colour(0xff120c20), c.x + radius, c.y + radius, false));
        g.fillEllipse(c.x - radius * 0.78f, c.y - radius * 0.78f, radius * 1.56f, radius * 1.56f);

        juce::Path track, value;
        track.addCentredArc(c.x, c.y, radius, radius, 0.0f, startAngle, endAngle, true);
        value.addCentredArc(c.x, c.y, radius, radius, 0.0f, startAngle, angle, true);
        const juce::PathStrokeType::JointStyle joint = juce::PathStrokeType::curved;
        const juce::PathStrokeType::EndCapStyle cap = juce::PathStrokeType::rounded;
        g.setColour(juce::Colours::white.withAlpha(0.1f));
        g.strokePath(track, juce::PathStrokeType(5.0f, joint, cap));
        g.setColour(colour.withAlpha(0.25f));
        g.strokePath(value, juce::PathStrokeType(13.0f, joint, cap)); // alone
        g.setColour(colour);
        g.strokePath(value, juce::PathStrokeType(5.0f, joint, cap));

        const float s = std::sin(angle), k = std::cos(angle);
        g.setColour(juce::Colours::white);
        g.drawLine(c.x + s * radius * 0.35f, c.y - k * radius * 0.35f,
                   c.x + s * radius * 0.68f, c.y - k * radius * 0.68f, 3.0f);
    }
};

class Editor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit Editor(Processor& p) : AudioProcessorEditor(p), proc(p)
    {
        look.setColour(juce::Slider::textBoxTextColourId, juce::Colour(0xfff3efff));
        look.setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
        setLookAndFeel(&look);

        setup(mid, juce::Colour(0xff22d3ee), " %", 22);
        setup(high, juce::Colour(0xfff472b6), " %", 22);
        setup(out, juce::Colour(0xffa78bfa), " dB", 18);
        midLink = std::make_unique<APVTS::SliderAttachment>(proc.params, "mid", mid);
        highLink = std::make_unique<APVTS::SliderAttachment>(proc.params, "high", high);
        outLink = std::make_unique<APVTS::SliderAttachment>(proc.params, "out", out);

        juce::Random random(7);
        for (int i = 0; i < 70; ++i)
            dots.push_back({ random.nextFloat() * 520.0f, random.nextFloat() * 380.0f,
                             0.2f + random.nextFloat() * 0.8f, 1.0f + random.nextFloat() * 2.5f });

        setSize(520, 380);
        startTimerHz(30);
    }

    ~Editor() override { setLookAndFeel(nullptr); }

    void paint(juce::Graphics& g) override
    {
        g.setGradientFill(juce::ColourGradient::vertical(juce::Colour(0xff1c1233), 0.0f, juce::Colour(0xff07050c), 380.0f));
        g.fillAll();
        glow(g, 150.0f, 180.0f, 150.0f + 60.0f * shine, juce::Colour(0xff22d3ee).withAlpha(0.10f + 0.25f * shine));
        glow(g, 370.0f, 180.0f, 150.0f + 60.0f * shine, juce::Colour(0xffc026d3).withAlpha(0.12f + 0.28f * shine));

        // particelle d'aria: salgono piu' veloci quando il plugin aggiunge brillantezza
        for (auto& d : dots)
        {
            g.setColour(juce::Colours::white.withAlpha(juce::jmin(1.0f, d.depth * (0.12f + 0.7f * shine))));
            g.fillEllipse(d.x, d.y, d.size, d.size);
        }

        g.setColour(juce::Colour(0xfff3efff));
        g.setFont(juce::Font(juce::FontOptions(30.0f, juce::Font::bold)));
        g.drawText("LUMEN", 0, 18, 520, 34, juce::Justification::centred);

        g.setFont(juce::Font(juce::FontOptions(14.0f, juce::Font::bold)));
        g.setColour(juce::Colour(0xff22d3ee));
        g.drawText("MID AIR", 50, 82 + lift, 200, 20, juce::Justification::centred);
        g.setColour(juce::Colour(0xfff472b6));
        g.drawText("HIGH AIR", 270, 82 - lift, 200, 20, juce::Justification::centred);
        g.setColour(juce::Colour(0xffa78bfa));
        g.drawText("OUTPUT", 160, 266, 200, 18, juce::Justification::centred);
    }

    void resized() override
    {
        mid.setBounds(60, 104 + lift, 180, 160);
        high.setBounds(280, 104 - lift, 180, 160);
        out.setBounds(215, 284, 90, 86);
    }

private:
    struct Dot { float x, y, depth, size; };

    void setup(juce::Slider& s, juce::Colour colour, const char* suffix, int textHeight)
    {
        s.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        s.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 80, textHeight);
        s.setTextValueSuffix(suffix);
        s.setColour(juce::Slider::rotarySliderFillColourId, colour);
        s.setDoubleClickReturnValue(true, 0.0);
        addAndMakeVisible(s);
    }

    static void glow(juce::Graphics& g, float x, float y, float radius, juce::Colour c)
    {
        g.setGradientFill(juce::ColourGradient(c, x, y, c.withAlpha(0.0f), x + radius, y, true));
        g.fillEllipse(x - radius, y - radius, radius * 2.0f, radius * 2.0f);
    }

    void timerCallback() override
    {
        const float now = juce::jlimit(0.0f, 1.0f, proc.sparkle.exchange(0.0f) * 3.0f);
        shine = juce::jmax(now, shine * 0.9f);
        for (auto& d : dots)
        {
            d.y -= d.depth * (0.3f + 3.0f * shine);
            if (d.y < 0.0f) d.y += 380.0f;
        }
        // le manopole fluttuano, ma stanno ferme quando ci sei sopra
        if (! isMouseOver(true) && ! isMouseButtonDown(true)) phase += 0.05f;
        lift = juce::roundToInt(3.0f * std::sin(phase));
        resized();
        repaint();
    }

    Look look; // dichiarato per primo: distrutto per ultimo
    Processor& proc;
    juce::Slider mid, high, out;
    std::unique_ptr<APVTS::SliderAttachment> midLink, highLink, outLink;
    std::vector<Dot> dots;
    float shine = 0, phase = 0;
    int lift = 0;
};

juce::AudioProcessorEditor* Processor::createEditor() { return new Editor(*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Processor(); }
