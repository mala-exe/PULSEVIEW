#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <array>
#include <atomic>
#include "Engine.h"

using APVTS = juce::AudioProcessorValueTreeState;
using leadin::Stereo;

static APVTS::ParameterLayout makeLayout()
{
    APVTS::ParameterLayout layout;
    auto choice = [&layout](const char* id, const char* name, juce::StringArray items, int def) {
        layout.add(std::make_unique<juce::AudioParameterChoice>(juce::ParameterID { id, 1 }, name, items, def));
    };
    auto number = [&layout](const char* id, const char* name, float lo, float hi, float def) {
        layout.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID { id, 1 }, name,
                                                               juce::NormalisableRange<float>(lo, hi), def));
    };
    auto toggle = [&layout](const char* id, const char* name) {
        layout.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID { id, 1 }, name, false));
    };
    choice("mode", "Mode", { "Riser", "Stutter", "Both" }, 0);
    choice("rlength", "Riser Length", { "1/2 BAR", "1 BAR", "2 BARS", "4 BARS" }, 2);
    number("size", "Size", 0.0f, 1.0f, 0.7f);
    number("tone", "Tone", 0.0f, 1.0f, 0.65f);
    choice("rate", "Rate", { "1/4", "1/8", "1/16", "ACCELERATE", "BOUNCE" }, 3);
    choice("slength", "Stutter Length", { "1/2 BAR", "1 BAR", "2 BARS" }, 1);
    number("pitch", "Pitch Rise", 0.0f, 12.0f, 7.0f);
    number("word", "Word", 0.02f, 1.0f, 0.35f);
    number("fade", "Fade In", 0.0f, 1.0f, 0.6f);
    number("phone", "Phone", 0.0f, 1.0f, 0.0f);
    number("echo", "Echo", 0.0f, 1.0f, 0.0f);
    number("width", "Width", 0.0f, 1.0f, 0.65f);
    toggle("pingpong", "Ping Pong");
    toggle("tremolo", "Tremolo");
    return layout;
}

class Processor : public juce::AudioProcessor
{
public:
    enum Capture { idle = 0, armed, recording, finished };
    static constexpr double maxSeconds = 8.0;

    Processor() : AudioProcessor(BusesProperties()
                      .withInput("Input", juce::AudioChannelSet::stereo(), true)
                      .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
                  params(*this, nullptr, "LEADIN", makeLayout()) {}

    bool isBusesLayoutSupported(const BusesLayout& layouts) const override
    {
        const auto out = layouts.getMainOutputChannelSet();
        return out == layouts.getMainInputChannelSet()
            && (out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo());
    }

    void prepareToPlay(double sr, int) override
    {
        collectCapture(); // non perdere una registrazione appena finita
        rate = sr;
        state = idle;
        recorded.resize((int) (maxSeconds * sr));
        written = 0;
        stopPreview();
    }
    void releaseResources() override {}

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;
        const int channels = juce::jmin(2, buffer.getNumChannels()), samples = buffer.getNumSamples();
        if (channels == 0) return;
        if (auto* head = getPlayHead())
            if (auto position = head->getPosition())
                if (auto v = position->getBpm()) bpm = *v;

        // CAPTURE: parte quando entra la voce, si ferma dopo un secondo di silenzio
        int now = state.load();
        if (now == armed || now == recording)
        {
            const float* l = buffer.getReadPointer(0);
            const float* r = buffer.getReadPointer(channels - 1);
            for (int i = 0; i < samples; ++i)
            {
                const float level = juce::jmax(std::abs(l[i]), std::abs(r[i]));
                if (now == armed)
                {
                    if (level < 0.02f) continue;
                    now = recording;
                    written = 0;
                    quiet = 0;
                }
                recorded.l[(size_t) written] = l[i];
                recorded.r[(size_t) written] = r[i];
                quiet = level < 0.01f ? quiet + 1 : 0;
                if (++written >= recorded.size() || quiet >= (int) rate) { now = finished; break; }
            }
            int expected = state.load();
            if (expected == armed || expected == recording) state.compare_exchange_strong(expected, now);
            progress = (int) written;
        }

        // PREVIEW: effetto seguito dalla voce, sommato all'audio della traccia
        const juce::SpinLock::ScopedTryLockType lock(previewLock);
        if (lock.isLocked() && playing.load())
        {
            int pos = playPosition.load();
            for (int i = 0; i < samples && pos < preview.size(); ++i, ++pos)
            {
                if (channels > 1)
                {
                    buffer.addSample(0, i, preview.l[(size_t) pos]);
                    buffer.addSample(1, i, preview.r[(size_t) pos]);
                }
                else
                    buffer.addSample(0, i, 0.5f * (preview.l[(size_t) pos] + preview.r[(size_t) pos]));
            }
            playPosition = pos;
            if (pos >= preview.size()) playing = false;
        }
    }

    // ---- tutto quello che segue gira fuori dal thread audio ----
    leadin::Settings settings() const
    {
        auto v = [this](const char* id) { return params.getRawParameterValue(id)->load(); };
        leadin::Settings s;
        s.mode = (int) v("mode");
        s.riserLength = (int) v("rlength");
        s.size = v("size");
        s.tone = v("tone");
        s.rate = (int) v("rate");
        s.stutterLength = (int) v("slength");
        s.pitch = v("pitch");
        s.word = v("word");
        s.fade = v("fade");
        s.phone = v("phone");
        s.echo = v("echo");
        s.width = v("width");
        s.pingPong = v("pingpong") > 0.5f;
        s.tremolo = v("tremolo") > 0.5f;
        return s;
    }

    void startCapture()
    {
        stopPreview();
        progress = 0;
        state = armed;
    }
    void stopCapture()
    {
        int expected = recording;
        if (! state.compare_exchange_strong(expected, finished)) state = idle;
    }
    // sposta la registrazione appena finita in "voice"
    bool collectCapture()
    {
        if (state.load() != finished) return false;
        const juce::ScopedLock lock(dataLock);
        int length = juce::jmin(written, recorded.size());
        while (length > 0 && std::abs(recorded.l[(size_t) (length - 1)]) < 0.005f
                          && std::abs(recorded.r[(size_t) (length - 1)]) < 0.005f) --length;
        length = juce::jmin(recorded.size(), length + (int) (0.05 * rate));
        voice.l.assign(recorded.l.begin(), recorded.l.begin() + length);
        voice.r.assign(recorded.r.begin(), recorded.r.begin() + length);
        voiceRate = rate;
        ++version;
        state = idle;
        setValue("word", leadin::firstWord(voice, voiceRate));
        return true;
    }

    Stereo voiceCopy() const
    {
        const juce::ScopedLock lock(dataLock);
        return voice;
    }
    // l'effetto alla frequenza di campionamento attuale
    Stereo renderEffect() const
    {
        const juce::ScopedLock lock(dataLock);
        return leadin::render(matched(), settings(), rate, bpm.load());
    }

    void startPreview()
    {
        Stereo effect = renderEffect(), full;
        {
            const juce::ScopedLock lock(dataLock);
            const Stereo source = matched();
            full = effect;
            full.l.insert(full.l.end(), source.l.begin(), source.l.end());
            full.r.insert(full.r.end(), source.r.begin(), source.r.end());
        }
        if (effect.size() == 0) return;
        const juce::SpinLock::ScopedLockType lock(previewLock);
        std::swap(preview, full);
        playPosition = 0;
        playing = true;
    }
    void stopPreview() { playing = false; }

    // scrive l'effetto in Documenti/LeadIn (la DAW continuera' a leggere quel file)
    juce::File exportWav(juce::File folder = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("LeadIn"))
    {
        const Stereo effect = renderEffect();
        if (effect.size() == 0 || ! folder.createDirectory()) return {};
        const char* names[] = { "riser", "stutter", "both" };
        const auto file = folder.getNonexistentChildFile("leadin_" + juce::String(names[settings().mode]) + "_"
                              + juce::Time::getCurrentTime().formatted("%Y%m%d_%H%M%S"), ".wav", false);
        std::unique_ptr<juce::FileOutputStream> stream(file.createOutputStream());
        if (stream == nullptr) return {};
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(stream.get(), rate, 2, 24, {}, 0));
        if (writer == nullptr) return {};
        stream.release(); // ora lo chiude il writer
        const float* channels[] = { effect.l.data(), effect.r.data() };
        return writer->writeFromFloatArrays(channels, 2, effect.size()) ? file : juce::File();
    }

    void setValue(const char* id, float v)
    {
        auto* p = params.getParameter(id);
        p->beginChangeGesture();
        p->setValueNotifyingHost(p->convertTo0to1(v));
        p->endChangeGesture();
    }

    void getStateInformation(juce::MemoryBlock& data) override
    {
        collectCapture();
        auto tree = params.copyState();
        {
            const juce::ScopedLock lock(dataLock);
            juce::MemoryOutputStream audio;
            for (int i = 0; i < voice.size(); ++i)
                for (const float x : { voice.l[(size_t) i], voice.r[(size_t) i] })
                    audio.writeShort((short) juce::roundToInt(juce::jlimit(-1.0f, 1.0f, x) * 32767.0f));
            tree.setProperty("voice", audio.getMemoryBlock().toBase64Encoding(), nullptr);
            tree.setProperty("voicerate", voiceRate, nullptr);
        }
        if (auto xml = tree.createXml()) copyXmlToBinary(*xml, data);
    }
    void setStateInformation(const void* data, int size) override
    {
        auto xml = getXmlFromBinary(data, size);
        if (xml == nullptr || ! xml->hasTagName(params.state.getType())) return;
        auto tree = juce::ValueTree::fromXml(*xml);
        {
            const juce::ScopedLock lock(dataLock);
            juce::MemoryBlock audio;
            audio.fromBase64Encoding(tree.getProperty("voice").toString());
            juce::MemoryInputStream stream(audio, false);
            voice.resize((int) (audio.getSize() / 4));
            for (int i = 0; i < voice.size(); ++i)
            {
                voice.l[(size_t) i] = (float) stream.readShort() / 32767.0f;
                voice.r[(size_t) i] = (float) stream.readShort() / 32767.0f;
            }
            voiceRate = tree.getProperty("voicerate", 44100.0);
            ++version;
        }
        tree.removeProperty("voice", nullptr);
        params.replaceState(tree);
    }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "LeadIn"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    APVTS params;
    std::atomic<int> state { idle }, progress { 0 }, version { 0 }, playPosition { 0 };
    std::atomic<bool> playing { false };
    std::atomic<double> bpm { 120.0 };
    double sampleRate() const { return rate; }

private:
    // la voce riportata alla frequenza della scheda audio, se il progetto e' cambiato
    Stereo matched() const
    {
        if (voice.size() < 2 || std::abs(voiceRate - rate) < 1.0) return voice;
        Stereo out;
        out.resize((int) (voice.size() * rate / voiceRate));
        for (int i = 0; i < out.size(); ++i)
        {
            const double pos = i * voiceRate / rate;
            const int a = juce::jmin((int) pos, voice.size() - 1), b = juce::jmin(a + 1, voice.size() - 1);
            const float f = (float) (pos - a);
            out.l[(size_t) i] = voice.l[(size_t) a] * (1 - f) + voice.l[(size_t) b] * f;
            out.r[(size_t) i] = voice.r[(size_t) a] * (1 - f) + voice.r[(size_t) b] * f;
        }
        return out;
    }

    juce::CriticalSection dataLock;
    juce::SpinLock previewLock;
    Stereo recorded, voice, preview;
    double rate = 44100.0, voiceRate = 44100.0;
    int written = 0, quiet = 0;
};

// ---------------------------------------------------------------- interfaccia
struct Accent { juce::Colour main, light, dark; };
static Accent accentFor(int mode)
{
    if (mode == leadin::stutterOnly) return { juce::Colour(0xfff97316), juce::Colour(0xffffc38a), juce::Colour(0xff7c2d12) };
    return { juce::Colour(0xff8b5cf6), juce::Colour(0xffc4a8ff), juce::Colour(0xff4c1d95) };
}
static const juce::Colour pink(0xffec4899);

static void text(juce::Graphics& g, const juce::String& s, juce::Rectangle<float> r, float size, juce::Colour c,
                 juce::Justification j = juce::Justification::centred, float spacing = 0.12f)
{
    g.setColour(c);
    g.setFont(juce::Font(juce::FontOptions(size, juce::Font::bold)).withExtraKerningFactor(spacing));
    g.drawText(s, r, j, false);
}

struct MetalKnob : juce::LookAndFeel_V4
{
    void drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height, float pos,
                          float start, float end, juce::Slider& slider) override
    {
        const auto area = juce::Rectangle<int>(x, y, width, height).toFloat();
        const auto c = area.getCentre();
        const float R = juce::jmin(area.getWidth(), area.getHeight()) * 0.5f - 2.0f, angle = start + pos * (end - start);
        const auto main = slider.findColour(juce::Slider::rotarySliderFillColourId);
        const auto light = slider.findColour(juce::Slider::thumbColourId);
        auto at = [c](float a, float r) { return juce::Point<float>(c.x + std::sin(a) * r, c.y - std::cos(a) * r); };
        auto circle = [c](float r) { return juce::Rectangle<float>(c.x - r, c.y - r, 2 * r, 2 * r); };

        for (int i = 0; i <= 30; ++i)
        {
            const float a = start + (end - start) * (float) i / 30.0f;
            g.setColour((float) i / 30.0f <= pos + 0.001f ? light.withAlpha(0.8f) : juce::Colour(0x1cffffff));
            g.drawLine({ at(a, R * 0.9f), at(a, R * (i % 5 == 0 ? 1.0f : 0.95f)) }, 1.4f);
        }
        juce::Path track, value;
        track.addCentredArc(c.x, c.y, R * 0.8f, R * 0.8f, 0, start, end, true);
        value.addCentredArc(c.x, c.y, R * 0.8f, R * 0.8f, 0, start, angle, true);
        const juce::PathStrokeType round(R * 0.075f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded);
        g.setColour(juce::Colour(0x99000000));
        g.strokePath(track, round);
        g.setColour(main.withAlpha(0.28f));
        g.strokePath(value, juce::PathStrokeType(R * 0.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.setGradientFill(juce::ColourGradient(main, c.x - R, c.y, light, c.x + R, c.y, false));
        g.strokePath(value, round);

        juce::Path body;
        body.addEllipse(circle(R * 0.66f));
        juce::DropShadow(juce::Colour(0xdd000000), juce::roundToInt(R * 0.3f), { 0, juce::roundToInt(R * 0.16f) }).drawForPath(g, body);
        juce::ColourGradient rim(juce::Colour(0xffbdb6cc), c.x - R * 0.4f, c.y - R * 0.66f,
                                 juce::Colour(0xff14101d), c.x + R * 0.4f, c.y + R * 0.66f, false);
        rim.addColour(0.45, juce::Colour(0xff4a4459));
        g.setGradientFill(rim);
        g.fillPath(body);
        // metallo spazzolato: spicchi di luce alternati
        const float cap = R * 0.55f;
        const float shades[] = { 0.43f, 0.84f, 0.35f, 0.17f, 0.53f, 0.24f };
        for (int i = 0; i < 90; ++i)
        {
            const float t = (float) i / 90.0f * 6.0f;
            const int k = (int) t;
            const float v = shades[k % 6] + (t - (float) k) * (shades[(k + 1) % 6] - shades[k % 6]);
            juce::Path wedge;
            const float a = (float) i / 90.0f * juce::MathConstants<float>::twoPi - 0.4f;
            wedge.addPieSegment(circle(cap), a, a + 0.08f, 0.0f);
            g.setColour(juce::Colour::fromHSV(0.73f, 0.14f, v, 1.0f));
            g.fillPath(wedge);
        }
        g.setColour(juce::Colour(0x1e000000));
        for (float r = cap * 0.3f; r < cap; r += 3.0f) g.drawEllipse(circle(r), 0.7f);
        g.setColour(juce::Colour(0x55ffffff));
        g.drawEllipse(circle(cap), 0.9f);
        juce::Path needle;
        needle.startNewSubPath(at(angle, cap * 0.42f));
        needle.lineTo(at(angle, cap * 0.88f));
        g.setColour(main.withAlpha(0.45f));
        g.strokePath(needle, juce::PathStrokeType(R * 0.14f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.setColour(juce::Colours::white);
        g.strokePath(needle, juce::PathStrokeType(R * 0.055f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }
};

struct Preset
{
    const char* name;
    float rlength, size, tone, rate, slength, pitch, fade, phone, echo, width, pingpong, tremolo;
};
static const Preset presets[] = {
    { "SOFT",       1, 0.45f, 0.35f, 1, 0, 0,  0.8f, 0.0f, 0.0f,  0.5f, 0, 0 },
    { "DROP",       2, 0.70f, 0.70f, 3, 1, 7,  0.5f, 0.0f, 0.0f,  0.65f, 0, 0 },
    { "PHONE CALL", 1, 0.55f, 0.60f, 0, 1, 0,  0.3f, 1.0f, 0.15f, 0.2f, 0, 0 },
    { "GLITCH",     1, 0.40f, 0.85f, 4, 1, 12, 0.2f, 0.0f, 0.25f, 0.8f, 1, 1 },
    { "DREAM",      3, 1.00f, 0.50f, 1, 2, 0,  0.7f, 0.0f, 0.5f,  1.0f, 1, 0 },
};

class Editor : public juce::AudioProcessorEditor, private juce::Timer
{
    static constexpr const char* knobIds[6] = { "rlength", "size", "tone", "rate", "slength", "pitch" };
    static constexpr const char* knobNames[6] = { "LENGTH", "SIZE", "TONE", "RATE", "LENGTH", "PITCH RISE" };

public:
    explicit Editor(Processor& p) : AudioProcessorEditor(p), proc(p)
    {
        for (int i = 0; i < 6; ++i)
        {
            auto& k = knobs[(size_t) i];
            k.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
            k.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
            k.setRotaryParameters(juce::MathConstants<float>::pi * 1.25f, juce::MathConstants<float>::pi * 2.75f, true);
            k.setLookAndFeel(&metal);
            const auto a = accentFor(i < 3 ? leadin::riserOnly : leadin::stutterOnly);
            k.setColour(juce::Slider::rotarySliderFillColourId, a.main);
            k.setColour(juce::Slider::thumbColourId, a.light);
            k.onDragStart = [this] { proc.params.state.setProperty("preset", -1, nullptr); };
            addAndMakeVisible(k);
            links[(size_t) i] = std::make_unique<APVTS::SliderAttachment>(proc.params, knobIds[i], k);
        }
        setSize(920, 620);
        layoutKnobs();
        refresh();
        startTimerHz(30);
    }
    ~Editor() override
    {
        for (auto& k : knobs) k.setLookAndFeel(nullptr);
    }

    void paint(juce::Graphics& g) override
    {
        const int mode = this->mode();
        const auto a = accentFor(mode);
        juce::ColourGradient back(juce::Colour(0xff1b1230), 0, 0, juce::Colour(0xff07050c), 0, 620, false);
        back.addColour(0.5, juce::Colour(0xff0d0918));
        g.setGradientFill(back);
        g.fillAll();
        auto glow = [&g](float x, float y, float r, juce::Colour c) {
            g.setGradientFill(juce::ColourGradient(c, x, y, c.withAlpha(0.0f), x + r, y, true));
            g.fillEllipse(x - r, y - r, 2 * r, 2 * r);
        };
        glow(130, 0, 420, a.main.withAlpha(0.33f));
        glow(820, 40, 360, pink.withAlpha(0.22f));
        glow(460, 640, 420, a.main.withAlpha(0.3f));

        text(g, "LEAD IN", { 34, 20, 220, 32 }, 29.0f, juce::Colours::white, juce::Justification::centredLeft, 0.16f);
        text(g, "VOCAL TRANSITIONS", { 35, 50, 220, 14 }, 10.0f, juce::Colour(0xff9c8fc0), juce::Justification::centredLeft, 0.3f);

        pill(g, { 318, 20, 284, 40 }, juce::Colour(0x88000000), juce::Colour(0x1cffffff));
        const char* modes[] = { "RISER", "STUTTER", "BOTH" };
        for (int i = 0; i < 3; ++i)
        {
            const auto r = modeBounds(i);
            if (i == mode)
            {
                glossy(g, r, r.getHeight() / 2, juce::ColourGradient(a.light, 0, r.getY(), a.dark, 0, r.getBottom(), false), a.main);
            }
            text(g, modes[i], r, 12.0f, i == mode ? juce::Colours::white : juce::Colour(0xff8f84ad));
        }
        pill(g, { 780, 24, 106, 32 }, juce::Colour(0x66000000), juce::Colour(0x1cffffff));
        text(g, juce::String(juce::roundToInt(proc.bpm.load())) + " BPM", { 780, 24, 106, 32 }, 12.0f, juce::Colour(0xffd9d0f0));

        drawDisplay(g, a);

        for (int i = 0; i < 6; ++i)
        {
            if (! knobs[(size_t) i].isVisible()) continue;
            const auto k = knobs[(size_t) i].getBounds().toFloat();
            const bool small = mode == leadin::both;
            const auto accent = accentFor(i < 3 ? leadin::riserOnly : leadin::stutterOnly);
            text(g, knobNames[i], { k.getCentreX() - 80, k.getY() - 14, 160, 14 }, small ? 10.0f : 11.0f,
                 small ? accent.light : juce::Colour(0xff9c8fc0), juce::Justification::centred, 0.25f);
            text(g, valueText(i), { k.getCentreX() - 80, k.getBottom() - 3, 160, 20 }, small ? 12.0f : 17.0f, juce::Colours::white);
        }

        const int chosen = proc.params.state.getProperty("preset", -1);
        for (int i = 0; i < 5; ++i)
        {
            const auto r = presetBounds(i);
            pill(g, r, i == chosen ? a.main.withAlpha(0.28f) : juce::Colour(0x0affffff), i == chosen ? a.light : juce::Colour(0x1affffff));
            text(g, presets[i].name, r, 11.0f, i == chosen ? juce::Colours::white : juce::Colour(0xffa99fc4));
        }

        const int capture = proc.state.load();
        auto r = captureBounds();
        glossy(g, r, 14.0f, juce::ColourGradient(juce::Colour(capture == Processor::idle ? 0xff5a1327 : 0xffb51d43), 0, r.getY(),
                                                 juce::Colour(0xff30081a), 0, r.getBottom(), false), juce::Colour(0xffff4d6d));
        g.setColour(juce::Colour(0xffff5d7a).withAlpha(capture != Processor::idle && (ticks / 8) % 2 ? 0.25f : 1.0f));
        g.fillEllipse(r.getX() + 38, r.getCentreY() - 7, 14, 14);
        text(g, capture == Processor::armed ? "WAITING..." : (capture == Processor::recording ? "STOP" : "CAPTURE"),
             r.withTrimmedLeft(46), 14.0f, juce::Colours::white);

        r = previewBounds();
        glossy(g, r, 14.0f, juce::ColourGradient(juce::Colour(0xff2a2340), 0, r.getY(), juce::Colour(0xff15101f), 0, r.getBottom(), false),
               juce::Colour(0xff000000));
        juce::Path icon;
        if (proc.playing.load()) icon.addRectangle(r.getX() + 36, r.getCentreY() - 8, 15.0f, 16.0f);
        else icon.addTriangle(r.getX() + 36, r.getCentreY() - 9, r.getX() + 52, r.getCentreY(), r.getX() + 36, r.getCentreY() + 9);
        g.setColour(juce::Colours::white.withAlpha(hasVoice() ? 1.0f : 0.3f));
        g.fillPath(icon);
        text(g, proc.playing.load() ? "STOP" : "PREVIEW", r.withTrimmedLeft(44), 14.0f,
             juce::Colours::white.withAlpha(hasVoice() ? 1.0f : 0.3f));

        r = dragBounds();
        const float alpha = hasVoice() ? 1.0f : 0.35f;
        glossy(g, r, 14.0f, juce::ColourGradient(a.main.withAlpha(alpha), r.getX(), 0, pink.withAlpha(alpha), r.getRight(), 0, false), a.main);
        g.setColour(juce::Colours::white.withAlpha(alpha));
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 2; ++j) g.fillEllipse(526.0f + (float) j * 7, r.getCentreY() - 9 + (float) i * 7, 4, 4);
        text(g, message.isNotEmpty() ? message : "DRAG TO PLAYLIST", r.withTrimmedLeft(40), 16.0f, juce::Colours::white.withAlpha(alpha));
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        const auto p = e.position;
        dragStarted = false;
        for (int i = 0; i < 3; ++i)
            if (modeBounds(i).contains(p))
            {
                proc.setValue("mode", (float) i);
                proc.stopPreview();
                layoutKnobs();
                refresh();
                return;
            }
        for (int i = 0; i < 5; ++i)
            if (presetBounds(i).contains(p)) { apply(i); return; }
        if (captureBounds().contains(p))
        {
            if (proc.state.load() == Processor::idle) proc.startCapture();
            else proc.stopCapture();
            repaint();
            return;
        }
        if (previewBounds().contains(p))
        {
            if (proc.playing.load()) proc.stopPreview();
            else proc.startPreview();
            repaint();
            return;
        }
        if (hasVoice() && wordArea().expanded(6, 0).contains(p))
        {
            choosing = true;
            proc.params.getParameter("word")->beginChangeGesture();
            chooseWord(p.x);
        }
    }
    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (choosing) { chooseWord(e.position.x); return; }
        if (! dragStarted && hasVoice() && dragBounds().contains(e.mouseDownPosition) && e.getDistanceFromDragStart() > 8)
        {
            dragStarted = true;
            const auto file = proc.exportWav();
            if (file.existsAsFile())
                juce::DragAndDropContainer::performExternalDragDropOfFiles({ file.getFullPathName() }, false, this);
            else
                say("COULD NOT WRITE THE FILE");
        }
    }
    void mouseUp(const juce::MouseEvent& e) override
    {
        if (choosing)
        {
            proc.params.getParameter("word")->endChangeGesture();
            choosing = false;
            return;
        }
        // un semplice clic salva il file e lo mostra nella cartella
        if (! dragStarted && hasVoice() && dragBounds().contains(e.position) && dragBounds().contains(e.mouseDownPosition))
        {
            const auto file = proc.exportWav();
            say(file.existsAsFile() ? "SAVED IN DOCUMENTS/LEADIN" : "COULD NOT WRITE THE FILE");
            if (file.existsAsFile()) file.revealToUser();
        }
    }

private:
    int mode() const { return (int) proc.params.getRawParameterValue("mode")->load(); }
    bool hasVoice() const { return voice.size() > 0; }

    static juce::Rectangle<float> modeBounds(int i) { return { 322.0f + (float) i * 92.4f, 24, 91, 32 }; }
    static juce::Rectangle<float> presetBounds(int i) { return { 122.0f + (float) i * 137.0f, 500, 128, 30 }; }
    static juce::Rectangle<float> captureBounds() { return { 28, 546, 200, 52 }; }
    static juce::Rectangle<float> previewBounds() { return { 240, 546, 180, 52 }; }
    static juce::Rectangle<float> dragBounds() { return { 432, 546, 460, 52 }; }
    static juce::Rectangle<float> wordArea() { return { 606, 112, 266, 156 }; }

    void layoutKnobs()
    {
        const int m = mode();
        for (int i = 0; i < 6; ++i)
        {
            auto& k = knobs[(size_t) i];
            const bool riser = i < 3;
            k.setVisible(m == leadin::both || (m == leadin::riserOnly) == riser);
            if (m == leadin::both) k.setBounds(juce::Rectangle<int>(112, 112).withCentre({ 90 + i * 148, 390 }));
            else k.setBounds(juce::Rectangle<int>(152, 152).withCentre({ 240 + (i % 3) * 220, 398 }));
        }
    }

    juce::String valueText(int i) const
    {
        auto v = [this](const char* id) { return proc.params.getRawParameterValue(id)->load(); };
        if (i == 1) return juce::String(juce::roundToInt(v("size") * 100)) + " %";
        if (i == 2) return v("tone") < 0.34f ? "DARK" : (v("tone") < 0.67f ? "WARM" : "BRIGHT");
        if (i == 5) return "+" + juce::String(v("pitch"), 1) + " st";
        return proc.params.getParameter(knobIds[i])->getCurrentValueAsText();
    }

    void apply(int index)
    {
        const auto& p = presets[index];
        const std::pair<const char*, float> values[] = {
            { "rlength", p.rlength }, { "size", p.size }, { "tone", p.tone }, { "rate", p.rate }, { "slength", p.slength },
            { "pitch", p.pitch }, { "fade", p.fade }, { "phone", p.phone }, { "echo", p.echo }, { "width", p.width },
            { "pingpong", p.pingpong }, { "tremolo", p.tremolo } };
        for (const auto& value : values) proc.setValue(value.first, value.second);
        proc.params.state.setProperty("preset", index, nullptr);
        refresh();
    }

    void chooseWord(float x)
    {
        const float f = juce::jlimit(0.02f, 1.0f, (x - wordArea().getX()) / wordArea().getWidth());
        auto* p = proc.params.getParameter("word");
        p->setValueNotifyingHost(p->convertTo0to1(f));
        repaint();
    }

    void say(const juce::String& s)
    {
        message = s;
        messageTicks = 90;
        repaint();
    }

    static void pill(juce::Graphics& g, juce::Rectangle<float> r, juce::Colour fill, juce::Colour line)
    {
        g.setColour(fill);
        g.fillRoundedRectangle(r, r.getHeight() / 2);
        g.setColour(line);
        g.drawRoundedRectangle(r, r.getHeight() / 2, 1.0f);
    }
    static void glossy(juce::Graphics& g, juce::Rectangle<float> r, float corner, const juce::ColourGradient& fill, juce::Colour shadow)
    {
        juce::Path path;
        path.addRoundedRectangle(r, corner);
        juce::DropShadow(shadow.withAlpha(0.45f), 18, { 0, 3 }).drawForPath(g, path);
        g.setGradientFill(fill);
        g.fillPath(path);
        g.setGradientFill(juce::ColourGradient(juce::Colour(0x2cffffff), 0, r.getY(), juce::Colour(0x00ffffff), 0, r.getCentreY(), false));
        g.fillRoundedRectangle(r.withHeight(r.getHeight() / 2), corner);
        g.setColour(juce::Colour(0x44ffffff));
        g.strokePath(path, juce::PathStrokeType(1.0f));
    }

    // barre della forma d'onda fra due x, con un alone
    static void bars(juce::Graphics& g, const Stereo& audio, float x0, float x1, float height, juce::Colour main, juce::Colour top)
    {
        if (audio.size() == 0 || x1 - x0 < 4) return;
        const int count = (int) ((x1 - x0) / 4.0f);
        const float peak = juce::jmax(0.05f, leadin::peakOf(audio));
        for (int b = 0; b < count; ++b)
        {
            const int a = (int) ((juce::int64) audio.size() * b / count), z = (int) ((juce::int64) audio.size() * (b + 1) / count);
            float m = 0;
            for (int i = a; i < z; ++i) m = juce::jmax(m, std::abs(audio.l[(size_t) i]), std::abs(audio.r[(size_t) i]));
            const float h = juce::jmax(1.2f, height * m / peak), x = x0 + (float) b * 4.0f;
            g.setColour(main.withAlpha(0.2f));
            g.fillRoundedRectangle(x - 1.5f, 183 - h - 2, 5.4f, 2 * h + 4, 2.7f);
            juce::ColourGradient bar(main, 0, 183 - h, main, 0, 183 + h, false);
            bar.addColour(0.5, top);
            g.setGradientFill(bar);
            g.fillRoundedRectangle(x, 183 - h, 2.4f, 2 * h, 1.2f);
        }
    }

    void drawDisplay(juce::Graphics& g, const Accent& a)
    {
        const juce::Rectangle<float> r { 28, 80, 864, 206 };
        juce::Path glass;
        glass.addRoundedRectangle(r, 18);
        juce::DropShadow(juce::Colour(0xcc000000), 22, { 0, 10 }).drawForPath(g, glass);
        g.setColour(juce::Colour(0xff050308));
        g.fillPath(glass);
        {
            juce::Graphics::ScopedSaveState save(g);
            g.reduceClipRegion(glass);
            g.setGradientFill(juce::ColourGradient(a.main.withAlpha(0.25f), 590, 183, a.main.withAlpha(0.0f), 920, 183, true));
            g.fillRect(r);
            g.setColour(juce::Colour(0x09ffffff));
            for (int x = 56; x < 892; x += 34) g.fillRect(x, 80, 1, 206);
            g.setColour(juce::Colour(0x14ffffff));
            g.fillRect(28, 183, 864, 1);

            if (hasVoice())
            {
                // l'effetto finisce sul DROP; in proporzione alla sua durata (4 battute = tutto lo spazio)
                const double bar = 4.0 * 60.0 / proc.bpm.load() * proc.sampleRate();
                const double longest = juce::jmax((double) effect.size(), 2.0 * bar);
                const float x0 = 590.0f - (float) (542.0 * effect.size() / longest);
                bars(g, effect, x0, 592.0f, 78.0f, a.main, juce::Colours::white);
                bars(g, voice, wordArea().getX(), wordArea().getRight(), 62.0f, juce::Colour(0xffb9b0d4), juce::Colours::white);

                const float cut = wordArea().getX() + wordArea().getWidth() * proc.params.getRawParameterValue("word")->load();
                g.setColour(juce::Colour(0x88050308));
                g.fillRect(juce::Rectangle<float>(cut, 112, wordArea().getRight() - cut, 156));
                g.setColour(a.light);
                g.fillRect(cut - 1.0f, 114.0f, 2.0f, 146.0f);
                g.fillRoundedRectangle(cut - 6.0f, 254.0f, 12.0f, 18.0f, 4.0f);

                if (proc.playing.load())
                {
                    const int pos = proc.playPosition.load();
                    const float x = pos < effect.size() ? x0 + (590.0f - x0) * (float) pos / (float) juce::jmax(1, effect.size())
                        : wordArea().getX() + wordArea().getWidth() * (float) (pos - effect.size())
                              / (float) juce::jmax(1.0, voice.size() * proc.sampleRate() / juce::jmax(1.0, voiceDisplayRate));
                    g.setColour(juce::Colours::white);
                    g.fillRect(juce::jmin(x, wordArea().getRight()), 112.0f, 1.5f, 156.0f);
                }
            }
            g.setGradientFill(juce::ColourGradient(juce::Colour(0x16ffffff), 0, 80, juce::Colour(0x00ffffff), 0, 150, false));
            g.fillRect(28, 80, 864, 70);
        }
        g.setGradientFill(juce::ColourGradient(juce::Colour(0x45ffffff), 0, 80, juce::Colour(0x0affffff), 0, 286, false));
        g.strokePath(glass, juce::PathStrokeType(1.2f));

        g.setColour(juce::Colour(0x33ffffff));
        g.fillRect(594, 96, 8, 174);
        g.setColour(juce::Colours::white);
        g.fillRect(597, 96, 2, 174);
        g.fillRoundedRectangle(572, 88, 52, 19, 9.5f);
        text(g, "DROP", { 572, 88, 52, 19 }, 10.0f, juce::Colour(0xff160d28));

        const char* titles[] = { "REVERSE RISER", "STUTTER", "RISER + STUTTER" };
        text(g, titles[mode()], { 48, 94, 300, 16 }, 10.0f, a.light, juce::Justification::centredLeft, 0.22f);
        text(g, "YOUR WORD", { 672, 94, 200, 16 }, 10.0f, juce::Colours::white, juce::Justification::centredRight, 0.22f);

        if (! hasVoice())
        {
            const int capture = proc.state.load();
            text(g, capture == Processor::armed ? "NOW PRESS PLAY: WAITING FOR THE VOICE"
                  : capture == Processor::recording ? "RECORDING  " + juce::String(proc.progress.load() / proc.sampleRate(), 1) + " s"
                  : juce::String("PRESS CAPTURE, THEN PLAY YOUR VOCAL"),
                 { 48, 168, 520, 30 }, 13.0f, juce::Colours::white);
        }
        else if (proc.state.load() != Processor::idle)
            text(g, proc.state.load() == Processor::armed ? "PRESS PLAY..." : "RECORDING...", { 48, 252, 200, 20 }, 11.0f,
                 juce::Colour(0xffff8aa0), juce::Justification::centredLeft);
    }

    // ricalcola forme d'onda solo quando qualcosa e' cambiato
    void refresh()
    {
        const auto s = proc.settings();
        const juce::String signature = juce::String(proc.version.load()) + "/" + juce::String(proc.bpm.load(), 2) + "/"
            + juce::String(proc.sampleRate()) + "/" + juce::String(s.mode * 1000 + s.riserLength * 100 + s.rate * 10 + s.stutterLength)
            + "/" + juce::String(s.size, 3) + juce::String(s.tone, 3) + juce::String(s.pitch, 2) + juce::String(s.word, 3)
            + juce::String(s.fade, 2) + juce::String(s.phone, 2) + juce::String(s.echo, 2) + juce::String(s.width, 2)
            + (s.pingPong ? "p" : "") + (s.tremolo ? "t" : "");
        if (signature != lastSignature)
        {
            lastSignature = signature;
            voice = proc.voiceCopy();
            voiceDisplayRate = proc.sampleRate();
            effect = proc.renderEffect();
        }
        repaint();
    }

    void timerCallback() override
    {
        ++ticks;
        if (messageTicks > 0 && --messageTicks == 0) message.clear();
        proc.collectCapture();
        if (mode() != shownMode) { shownMode = mode(); layoutKnobs(); }
        refresh();
    }

    MetalKnob metal; // prima dei knob: distrutto dopo
    Processor& proc;
    std::array<juce::Slider, 6> knobs;
    std::array<std::unique_ptr<APVTS::SliderAttachment>, 6> links;
    Stereo voice, effect;
    juce::String lastSignature, message;
    double voiceDisplayRate = 44100;
    int ticks = 0, messageTicks = 0, shownMode = -1;
    bool choosing = false, dragStarted = false;
};

juce::AudioProcessorEditor* Processor::createEditor() { return new Editor(*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Processor(); }
