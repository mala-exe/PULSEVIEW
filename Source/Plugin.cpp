#include <juce_audio_utils/juce_audio_utils.h>
#include <array>
#include <atomic>
#include <cmath>

class Processor : public juce::AudioProcessor
{
public:
    Processor() : AudioProcessor(BusesProperties()
        .withInput("Input", juce::AudioChannelSet::stereo(), true)
        .withOutput("Output", juce::AudioChannelSet::stereo(), true)) {}

    void prepareToPlay(double sr, int) override
    {
        coeff = (float) (1.0 - std::exp(-2.0 * 3.141592653589793 * 120.0 / sr));
        low = 0;
    }
    void releaseResources() override {}

    // l'audio passa invariato: misuriamo solo volume totale e bassi
    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        if (buffer.getNumChannels() == 0) return;
        float peak = 0, bassPeak = 0;
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            const float v = buffer.getSample(0, i);
            low += coeff * (v - low);
            peak = std::max(peak, std::abs(v));
            bassPeak = std::max(bassPeak, std::abs(low));
        }
        level = std::max(level.load(), peak);
        bass = std::max(bass.load(), bassPeak);
    }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "PulseView"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock&) override {}
    void setStateInformation(const void*, int) override {}

    std::atomic<float> level { 0.0f }, bass { 0.0f };

private:
    float coeff = 0, low = 0;
};

class Editor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit Editor(Processor& p) : AudioProcessorEditor(p), proc(p)
    {
        setResizable(true, true);
        setResizeLimits(300, 300, 1200, 1200);
        setSize(500, 500);
        startTimerHz(60);
    }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(juce::Colour(0xff0b0712));
        const auto c = getLocalBounds().toFloat().getCentre();
        const float size = (float) juce::jmin(getWidth(), getHeight());
        const float base = size * 0.22f;

        // cuore che pulsa sui bassi
        const float r = base * (0.55f + 0.4f * smoothBass);
        juce::ColourGradient glow(juce::Colour(0xffc026d3).withAlpha(0.3f + 0.6f * smoothBass), c.x, c.y,
                                  juce::Colour(0x007c3aed), c.x + r * 2.0f, c.y, true);
        g.setGradientFill(glow);
        g.fillEllipse(c.x - r * 2.0f, c.y - r * 2.0f, r * 4.0f, r * 4.0f);

        // anello con la storia del volume
        const int n = (int) history.size();
        for (int i = 0; i < n; ++i)
        {
            const float v = history[(size_t) ((head + i) % n)];
            const float age = (float) i / (float) n;
            const float angle = juce::MathConstants<float>::twoPi * age + spin;
            const float len = 3.0f + v * size * 0.22f;
            const float s = std::sin(angle), k = std::cos(angle);
            g.setColour(juce::Colour(0xff22d3ee).interpolatedWith(juce::Colour(0xfff472b6), age).withAlpha(0.25f + 0.75f * age));
            g.drawLine(c.x + k * base, c.y + s * base, c.x + k * (base + len), c.y + s * (base + len), 2.5f);
        }

        g.setColour(juce::Colours::white.withAlpha(0.85f));
        g.setFont(juce::Font(juce::FontOptions(16.0f, juce::Font::bold)));
        g.drawText("PULSEVIEW", getLocalBounds().removeFromBottom(34), juce::Justification::centred);
    }

private:
    void timerCallback() override
    {
        const float l = juce::jlimit(0.0f, 1.0f, proc.level.exchange(0.0f));
        const float b = juce::jlimit(0.0f, 1.0f, proc.bass.exchange(0.0f));
        smoothLevel = std::max(l, smoothLevel * 0.85f);
        smoothBass = std::max(b, smoothBass * 0.9f);
        history[(size_t) head] = smoothLevel;
        head = (head + 1) % (int) history.size();
        spin += 0.004f;
        repaint();
    }

    Processor& proc;
    std::array<float, 160> history {};
    int head = 0;
    float smoothLevel = 0, smoothBass = 0, spin = 0;
};

juce::AudioProcessorEditor* Processor::createEditor() { return new Editor(*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Processor(); }
