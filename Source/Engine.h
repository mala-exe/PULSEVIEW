#pragma once
// Motore di LEAD IN: genera il riser al contrario e lo stutter. C++ puro, senza JUCE.
// Il risultato finisce esattamente dove deve attaccare la voce (il DROP).
#include "Eq.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace leadin {

struct Stereo
{
    std::vector<float> l, r;
    int size() const { return (int) l.size(); }
    void resize(int n) { l.assign((size_t) n, 0.0f); r.assign((size_t) n, 0.0f); }
};

enum Mode { riserOnly = 0, stutterOnly, both };
enum Rate { quarter = 0, eighth, sixteenth, accelerate, bounce };
constexpr double riserBars[] = { 0.5, 1, 2, 4 };
constexpr double stutterBars[] = { 0.5, 1, 2 };

struct Settings
{
    int mode = riserOnly, riserLength = 2, rate = accelerate, stutterLength = 1;
    float size = 0.7f, tone = 0.65f, pitch = 0, word = 0.35f;
    float fade = 0.5f, phone = 0, echo = 0, width = 0.7f;
    bool pingPong = false, tremolo = false;
};

struct Hit { double start, length; }; // in quarti

inline std::vector<Hit> pattern(int rate, double beats)
{
    std::vector<Hit> hits;
    double t = 0;
    auto fill = [&](double until, double step) {
        while (t < until - 1.0e-9) { hits.push_back({ t, std::min(step, until - t) }); t += step; }
    };
    if (rate == accelerate)
    {
        fill(beats * 0.5, beats / 4);
        fill(beats * 0.75, beats / 8);
        fill(beats, beats / 16);
    }
    else if (rate == bounce)
    {
        while (t < beats - 1.0e-9)
            for (const double step : { 1.0, 0.5, 0.5 })
                if (t < beats - 1.0e-9) { hits.push_back({ t, std::min(step, beats - t) }); t += step; }
    }
    else
        fill(beats, rate == quarter ? 1.0 : (rate == eighth ? 0.5 : 0.25));
    return hits;
}

inline float peakOf(const Stereo& s)
{
    float m = 0;
    for (int i = 0; i < s.size(); ++i) m = std::max({ m, std::abs(s.l[(size_t) i]), std::abs(s.r[(size_t) i]) });
    return m;
}

// dove finisce la prima parola (frazione 0..1): il primo "buco" dopo l'attacco
inline float firstWord(const Stereo& voice, double sr)
{
    const int n = voice.size(), step = std::max(1, (int) (0.01 * sr));
    if (n < step * 4) return 1.0f;
    std::vector<float> level;
    for (int a = 0; a + step <= n; a += step)
    {
        float m = 0;
        for (int i = a; i < a + step; ++i) m = std::max(m, std::abs(voice.l[(size_t) i]));
        level.push_back(m);
    }
    const float top = *std::max_element(level.begin(), level.end());
    for (size_t k = 10; k + 3 < level.size(); ++k)
        if (level[k] < 0.12f * top && level[k + 1] < 0.12f * top && level[k + 2] < 0.12f * top)
            return std::min(1.0f, std::max(0.05f, (float) ((int) k * step) / (float) n));
    return std::min(1.0f, (float) (0.6 * sr) / (float) n); // nessun buco: 0.6 s
}

inline int wordSamples(const Stereo& voice, float fraction, double sr)
{
    return std::min(voice.size(), std::max((int) (0.03 * sr), (int) (fraction * (float) voice.size())));
}

// riverbero (pettini + passa-tutto) del pezzo di voce, poi capovolto
inline Stereo makeRiser(const Stereo& voice, const Settings& s, double sr, double bpm)
{
    Stereo out;
    const int slice = wordSamples(voice, s.word, sr);
    if (slice <= 0) return out;
    const int length = (int) (riserBars[s.riserLength] * 4.0 * 60.0 / bpm * sr);
    out.resize(length);

    const double scale = sr / 44100.0;
    const int combs[] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 };
    const int passes[] = { 556, 441, 341, 225 };
    const double rt60 = length / sr * (0.5 + 1.6 * s.size);
    // si usa solo la coda, dopo la fine della parola: capovolta, sale fino al DROP
    const int skip = std::max(slice, (int) (combs[7] * scale));
    float dryPeak = 0;
    for (int c = 0; c < 2; ++c)
    {
        std::vector<float> wet((size_t) (length + skip), 0.0f);
        const int spread = c * 23;
        for (const int base : combs)
        {
            const int d = (int) ((base + spread) * scale);
            const double feedback = std::pow(10.0, -3.0 * d / (rt60 * sr));
            const double damp = 0.55 * (1.0 - s.tone);
            std::vector<float> line((size_t) d, 0.0f);
            double store = 0;
            int pos = 0;
            for (int n = 0; n < length + skip; ++n)
            {
                const float in = n < slice ? (c == 0 ? voice.l : voice.r)[(size_t) n] : 0.0f;
                const double y = line[(size_t) pos];
                store = y * (1.0 - damp) + store * damp;
                line[(size_t) pos] = (float) (in + store * feedback);
                if (++pos == d) pos = 0;
                wet[(size_t) n] += (float) y;
            }
        }
        for (const int base : passes)
        {
            const int d = (int) ((base + spread) * scale);
            std::vector<float> line((size_t) d, 0.0f);
            int pos = 0;
            for (auto& x : wet)
            {
                const float y = line[(size_t) pos];
                line[(size_t) pos] = x + 0.5f * y;
                x = y - x;
                if (++pos == d) pos = 0;
            }
        }
        auto& target = c == 0 ? out.l : out.r;
        for (int n = 0; n < length; ++n) target[(size_t) (length - 1 - n)] = wet[(size_t) (n + skip)];

        // tono: piu' basso = piu' scuro; i bassi si tolgono sempre
        const auto low = eq::make(eq::lowCut, 160, 0, 0.71, sr);
        const auto high = eq::make(eq::highCut, 1800.0 * std::pow(10.0, (double) s.tone), 0, 0.71, sr);
        eq::State a, b;
        a.reset();
        b.reset();
        for (auto& x : target) x = (float) b.process(a.process(x, low), high);
    }
    for (int i = 0; i < slice; ++i) dryPeak = std::max(dryPeak, std::abs(voice.l[(size_t) i]));

    const double beat = 60.0 / bpm * sr;
    const int fadeIn = std::max(1, length / 8);
    for (int n = 0; n < length; ++n)
    {
        const double mid = 0.5 * (out.l[(size_t) n] + out.r[(size_t) n]);
        const double side = 0.5 * (out.l[(size_t) n] - out.r[(size_t) n]) * (2.0 * s.width);
        double g = n < fadeIn ? (double) n / fadeIn : 1.0;
        if (s.tremolo) // in ottavi, contati all'indietro dal DROP
            g *= 0.55 + 0.45 * std::cos(2.0 * eq::pi * (length - n) / (beat * 0.5));
        out.l[(size_t) n] = (float) ((mid + side) * g);
        out.r[(size_t) n] = (float) ((mid - side) * g);
    }
    const float top = peakOf(out);
    if (top > 0)
        for (auto* ch : { &out.l, &out.r })
            for (auto& x : *ch) x *= 0.9f * dryPeak / top;
    return out;
}

inline Stereo makeStutter(const Stereo& voice, const Settings& s, double sr, double bpm)
{
    Stereo out;
    const int slice = wordSamples(voice, s.word, sr);
    if (slice <= 0) return out;
    const double beat = 60.0 / bpm * sr, beats = stutterBars[s.stutterLength] * 4.0;
    out.resize((int) (beats * beat));
    const auto hits = pattern(s.rate, beats);
    const int count = (int) hits.size(), ramp = std::max(1, (int) (0.003 * sr));
    for (int h = 0; h < count; ++h)
    {
        const double progress = count > 1 ? (double) h / (count - 1) : 1.0;
        const double ratio = std::pow(2.0, s.pitch * progress / 12.0);
        const int start = (int) std::llround(hits[(size_t) h].start * beat);
        const int length = std::min({ (int) (hits[(size_t) h].length * beat), (int) ((slice - 1) / ratio), out.size() - start });
        const double gain = 1.0 - s.fade * (1.0 - progress);
        const double gl = s.pingPong && h % 2 == 1 ? 0.3 : 1.0, gr = s.pingPong && h % 2 == 0 ? 0.3 : 1.0;
        for (int n = 0; n < length; ++n)
        {
            const double pos = n * ratio;
            const int i = (int) pos, j = std::min(i + 1, slice - 1);
            const double frac = pos - i;
            const double edge = std::min({ 1.0, (double) n / ramp, (double) (length - 1 - n) / ramp });
            out.l[(size_t) (start + n)] = (float) ((voice.l[(size_t) i] * (1 - frac) + voice.l[(size_t) j] * frac) * gain * edge * gl);
            out.r[(size_t) (start + n)] = (float) ((voice.r[(size_t) i] * (1 - frac) + voice.r[(size_t) j] * frac) * gain * edge * gr);
        }
    }
    return out;
}

// l'effetto completo (senza la voce)
inline Stereo render(const Stereo& voice, const Settings& s, double sr, double bpm)
{
    bpm = std::min(std::max(bpm, 40.0), 300.0);
    Stereo riser, stutter;
    if (s.mode != stutterOnly) riser = makeRiser(voice, s, sr, bpm);
    if (s.mode != riserOnly) stutter = makeStutter(voice, s, sr, bpm);

    Stereo out;
    out.resize(std::max(riser.size(), stutter.size()));
    auto addAtEnd = [&out](const Stereo& part, float gain) { // allineati sul DROP
        const int offset = out.size() - part.size();
        for (int i = 0; i < part.size(); ++i)
        {
            out.l[(size_t) (offset + i)] += gain * part.l[(size_t) i];
            out.r[(size_t) (offset + i)] += gain * part.r[(size_t) i];
        }
    };
    addAtEnd(riser, s.mode == both ? 0.7f : 1.0f);
    addAtEnd(stutter, 1.0f);

    for (int c = 0; c < 2; ++c)
    {
        auto& x = c == 0 ? out.l : out.r;
        if (s.phone > 0)
        {
            const auto low = eq::make(eq::lowCut, 450, 0, 0.9, sr), high = eq::make(eq::highCut, 3000, 0, 1.2, sr);
            eq::State a, b;
            a.reset();
            b.reset();
            for (auto& v : x)
            {
                const double band = b.process(a.process(v, low), high);
                v += (float) (s.phone * (std::tanh(4.0 * band) / 2.5 - v));
            }
        }
        if (s.echo > 0) // tre sedicesimi
        {
            const int delay = (int) (0.75 * 60.0 / bpm * sr);
            for (int i = delay; i < (int) x.size(); ++i) x[(size_t) i] += 0.6f * s.echo * x[(size_t) (i - delay)];
        }
        const int tail = std::min((int) x.size(), (int) (0.003 * sr)); // niente click sul DROP
        for (int i = 0; i < tail; ++i) x[x.size() - 1 - (size_t) i] *= (float) i / (float) tail;
    }
    const float top = peakOf(out);
    if (top > 0.98f)
        for (auto* ch : { &out.l, &out.r })
            for (auto& v : *ch) v *= 0.98f / top;
    return out;
}

} // namespace leadin
