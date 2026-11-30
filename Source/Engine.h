#pragma once
// Motore audio di AURA, senza dipendenze da JUCE (si prova con un normale compilatore).
#include "Eq.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace aura {

constexpr int numSources = 12, numBands = 6, chunk = 32;
constexpr double bandCentre[numBands] = { 50, 115, 250, 700, 2200, 7000 };
enum Fx { none = 0, orbit, breathe, trail, underwater, radio, ghost };

struct Settings
{
    float pan = 0, height = 0, distance = 0, width = 1, amount = 0.5f;
    int fx = none, priority = 1; // 0 alta, 1 normale, 2 bassa
    float volume = 0, lowCut = 20; // dB e Hz (20 = spento)
    bool mute = false, solo = false;
};

// AUTO ARRANGE: propone una posizione a ogni suono partendo dalle sue frequenze medie e dal nome
struct Arrangement { bool present = false; float pan = 0, height = 0, lowCut = 20; int priority = 1; };

inline std::array<Arrangement, numSources> arrange(const std::array<std::array<double, numBands>, numSources>& average,
                                                   const std::array<std::string, numSources>& names)
{
    std::array<Arrangement, numSources> out {};
    std::vector<std::pair<double, int>> sides; // (baricentro, ingresso) dei suoni da mettere ai lati
    for (int i = 0; i < numSources; ++i)
    {
        const auto& a = average[(size_t) i];
        double total = 0, weighted = 0, strongest = 0;
        int main = 0;
        for (int b = 0; b < numBands; ++b)
        {
            const double v = a[(size_t) b];
            total += v;
            weighted += v * b;
            if (v > strongest) { strongest = v; main = b; }
        }
        if (strongest < 1.0e-6) continue;
        const double centroid = weighted / total;
        auto has = [&](const char* word) { return names[(size_t) i].find(word) != std::string::npos; };
        const bool voice = has("VOC") || has("VOX") || has("VOICE") || has("VOCE");
        const bool drum = has("KICK") || has("SNARE") || has("CLAP");
        const bool bass = main <= 1 || has("808") || has("BASS") || has("SUB");

        auto& o = out[(size_t) i];
        o.present = true;
        o.height = (float) std::min(std::max((centroid - 2.5) * 0.25, -0.7), 0.7);
        o.priority = voice || has("KICK") ? 0 : 1;
        // il low cut solo dove sotto c'e' quasi niente, per non svuotare i suoni
        if (! bass && ! drum && a[0] + a[1] < 0.1 * strongest)
            o.lowCut = main >= 3 ? 160.0f : 90.0f;
        if (! bass && ! drum && ! voice)
            sides.push_back({ centroid, i });
    }
    std::sort(sides.begin(), sides.end());
    const float places[] = { -0.55f, 0.55f, -0.3f, 0.3f, -0.8f, 0.8f };
    for (size_t k = 0; k < sides.size(); ++k) // suoni simili finiscono su lati opposti
        out[(size_t) sides[k].second].pan = places[k % 6];
    return out;
}

struct Line // linea di ritardo con lettura interpolata
{
    std::vector<float> data;
    int pos = 0;
    void prepare(int size) { data.assign((size_t) size, 0.0f); pos = 0; }
    void clear() { std::fill(data.begin(), data.end(), 0.0f); }
    void push(double x) { data[(size_t) pos] = (float) x; if (++pos == (int) data.size()) pos = 0; }
    double read(double delay) const // delay >= 1 campione
    {
        const int n = (int) data.size();
        double r = pos - std::min(std::max(delay, 1.0), n - 2.0);
        if (r < 0) r += n;
        const int i = (int) r;
        const double frac = r - i;
        return data[(size_t) (i % n)] * (1.0 - frac) + data[(size_t) ((i + 1) % n)] * frac;
    }
};

class Source
{
public:
    void prepare(double sampleRate)
    {
        sr = sampleRate;
        left.prepare((int) (sr * 2.0) + 4);
        right.prepare((int) (sr * 2.0) + 4);
        reset();
    }
    void reset()
    {
        for (auto* f : { &low, &high, &distanceLp, &cut, &fxA, &fxB })
            for (auto& s : *f) s.reset();
        for (auto& band : duck) for (auto& s : band) s.reset();
        for (auto& s : analysis) s.reset();
        for (auto& v : power) v = 0;
        for (auto& v : average) v = 0;
        for (auto& v : reduction) v = 0;
        for (auto& v : wanted) v = 0;
        clearFx();
        primed = false;
        fxNow = none;
        mix = 0;
        level = 0;
    }
    void clearFx()
    {
        left.clear();
        right.clear();
        trailLp = 0;
        phase = 0;
        for (auto* f : { &fxA, &fxB })
            for (auto& s : *f) s.reset();
    }

    double sr = 44100;
    std::array<eq::State, 2> low, high, distanceLp, cut, fxA, fxB;
    std::array<std::array<eq::State, 2>, numBands> duck;
    std::array<eq::State, numBands> analysis;
    std::array<double, numBands> power {}, average {}, reduction {}, wanted {};
    eq::Coeffs lowC {}, highC {}, lpC {}, cutC {}, aC {}, bC {};
    double cutMix = 0, cutMixTo = 0, cutFreq = 20, heard = 1, heardTo = 1;
    std::array<eq::Coeffs, numBands> duckC {};
    Line left, right;
    // valori livellati
    double pan = 0, height = 0, distance = 0, width = 1;
    double gl = 1, gr = 1, send = 0, mix = 0, trailLp = 0, phase = 0, level = 0;
    double glTo = 1, grTo = 1, sendTo = 0, mixTo = 0, lpMix = 0;
    int fxNow = none;
    bool primed = false;
};

class Engine
{
public:
    void prepare(double sampleRate)
    {
        sr = sampleRate;
        for (auto& s : sources) s.prepare(sr);
        for (int b = 0; b < numBands; ++b)
        {
            auto c = eq::make(eq::notch, bandCentre[b], 0, 1.2, sr);
            c.m0 = 0;
            c.m1 = c.k;
            c.m2 = 0; // passa-banda a guadagno unitario
            bandPass[(size_t) b] = c;
        }
        attack = 1.0 - std::exp(-1.0 / (0.005 * sr));
        release = 1.0 - std::exp(-1.0 / (0.08 * sr));
        gainSmooth = 1.0 - std::exp(-1.0 / (0.004 * sr));
        clock = 0;
        for (auto& m : clashMask) m = 0;
    }

    // in[i][c] puo' essere nullptr. Le uscite e le mandate al riverbero vengono SOMMATE.
    void process(const float* const (&in)[numSources][2], float* outL, float* outR, float* sendL, float* sendR, int samples,
                 const Settings (&set)[numSources], bool makeSpace, double depthDb, double beat, double bpm)
    {
        bpm = std::min(std::max(bpm, 40.0), 300.0);
        const double beatsPerSample = bpm / (60.0 * sr);
        for (int start = 0; start < samples; )
        {
            if (clock == 0) control(set, makeSpace, depthDb, beat + start * beatsPerSample, bpm);
            const int length = std::min(chunk - clock, samples - start);
            for (int i = 0; i < numSources; ++i)
                run(sources[(size_t) i], in[i], start, length, outL, outR, sendL, sendR, bpm);
            clock = (clock + length) % chunk;
            start += length;
        }
    }

    const Source& source(int i) const { return sources[(size_t) i]; }
    unsigned clashes(int i) const { return clashMask[(size_t) i]; }

private:
    static double clamp01(double v) { return std::min(std::max(v, 0.0), 1.0); }

    void control(const Settings (&set)[numSources], bool makeSpace, double depthDb, double beat, double bpm)
    {
        (void) bpm;
        const double smooth = 1.0 - std::exp(-chunk / (0.02 * sr));
        bool anySolo = false;
        for (const auto& p : set) anySolo = anySolo || p.solo;
        for (int i = 0; i < numSources; ++i)
        {
            auto& s = sources[(size_t) i];
            const auto& p = set[i];

            // cambio effetto: prima sfuma, poi pulisce, poi risale
            if (p.fx != s.fxNow)
            {
                s.mixTo = 0;
                if (s.mix < 0.002 || ! s.primed) { s.clearFx(); s.fxNow = p.fx; s.mix = 0; }
            }
            if (p.fx == s.fxNow) s.mixTo = s.fxNow == none ? 0.0 : (double) p.amount;

            double pan = p.pan, distance = p.distance;
            if (s.fxNow == orbit)
            {
                const double a = 2.0 * eq::pi * beat / 4.0; // un giro a battuta
                pan += s.mix * std::sin(a);
                distance += s.mix * 0.2 * (1.0 - std::cos(a));
            }
            if (s.fxNow == breathe)
                distance += s.mix * 0.35 * (1.0 - std::cos(2.0 * eq::pi * beat / 2.0));
            pan = std::min(std::max(pan, -1.0), 1.0);
            distance = clamp01(distance);

            const double k = s.primed ? smooth : 1.0;
            s.pan += k * (pan - s.pan);
            s.distance += k * (distance - s.distance);
            s.height += k * (p.height - s.height);
            s.width += k * (p.width - s.width);

            s.lowC = eq::make(eq::lowShelf, 300, -6.0 * s.height, 0.71, sr);
            s.highC = eq::make(eq::highShelf, 3000, 6.0 * s.height, 0.71, sr);
            s.lpC = eq::make(eq::highCut, 20000.0 * std::pow(0.125, s.distance), 0, 0.71, sr);
            s.lpMix = clamp01(s.distance * 8.0);
            const double gain = std::pow(10.0, (p.volume - 12.0 * s.distance) / 20.0);
            s.heardTo = p.mute || (anySolo && ! p.solo) ? 0.0 : 1.0;
            s.cutFreq += k * (std::max((double) p.lowCut, 20.0) - s.cutFreq);
            s.cutC = eq::make(eq::lowCut, s.cutFreq, 0, 0.71, sr);
            s.cutMixTo = p.lowCut > 21.0f ? 1.0 : 0.0;
            s.glTo = gain * (s.pan > 0 ? std::cos(s.pan * eq::pi / 2) : 1.0);
            s.grTo = gain * (s.pan < 0 ? std::cos(s.pan * eq::pi / 2) : 1.0);
            s.sendTo = 0.45 * s.distance;

            if (s.fxNow == underwater)
            {
                const double wobble = std::sin(2.0 * eq::pi * 0.6 * s.phase);
                s.aC = eq::make(eq::highCut, 750.0 + 300.0 * wobble, 0, 1.4, sr);
            }
            else if (s.fxNow == radio)
            {
                s.aC = eq::make(eq::lowCut, 450, 0, 0.9, sr);
                s.bC = eq::make(eq::highCut, 3200, 0, 1.2, sr);
            }
            else if (s.fxNow == ghost)
                s.aC = eq::make(eq::lowCut, 600, 0, 0.71, sr);

            if (! s.primed) { s.gl = s.glTo; s.gr = s.grTo; s.send = s.sendTo; s.heard = s.heardTo; s.cutMix = s.cutMixTo; s.primed = true; }
            for (auto& w : s.wanted) w = 0;
        }

        findClashes(set, makeSpace, depthDb);

        for (auto& s : sources)
            for (int b = 0; b < numBands; ++b)
            {
                // media lenta, solo mentre il suono c'e': serve ad AUTO ARRANGE
                if (s.level > 0.003)
                    s.average[(size_t) b] += (1.0 - std::exp(-chunk / (1.5 * sr))) * (s.power[(size_t) b] - s.average[(size_t) b]);
                auto& r = s.reduction[(size_t) b];
                const double target = s.wanted[(size_t) b];
                const double time = target > r ? 0.01 : 0.15;
                r += (1.0 - std::exp(-chunk / (time * sr))) * (target - r);
                if (r < 0.001) r = 0;
                s.duckC[(size_t) b] = eq::make(eq::bell, bandCentre[b], -r, 1.2, sr);
            }
    }

    // due suoni si pestano se riempiono la stessa banda, a volume simile e nello stesso punto della stanza
    void findClashes(const Settings (&set)[numSources], bool makeSpace, double depthDb)
    {
        std::array<double, numSources> strongest {};
        std::array<std::array<double, numBands>, numSources> heardPower {};
        for (int i = 0; i < numSources; ++i)
            for (int b = 0; b < numBands; ++b)
            {
                const auto& s = sources[(size_t) i];
                const bool cutAway = set[i].lowCut > 21.0f && bandCentre[b] < set[i].lowCut;
                heardPower[(size_t) i][(size_t) b] = s.heardTo > 0 && ! cutAway
                    ? s.power[(size_t) b] * std::pow(10.0, set[i].volume / 10.0) : 0.0;
                strongest[(size_t) i] = std::max(strongest[(size_t) i], heardPower[(size_t) i][(size_t) b]);
            }

        for (auto& m : clashMask) m = 0;
        constexpr double audible = 3.0e-5; // circa -45 dB
        for (int i = 0; i < numSources; ++i)
        {
            if (strongest[(size_t) i] < audible) continue;
            for (int j = i + 1; j < numSources; ++j)
            {
                if (strongest[(size_t) j] < audible) continue;
                auto& a = sources[(size_t) i];
                auto& b = sources[(size_t) j];
                const double near = clamp01(1.0 - std::abs(a.pan - b.pan)) * clamp01(1.0 - 0.7 * std::abs(a.distance - b.distance));
                if (near < 0.15) continue;
                auto& loser = set[i].priority > set[j].priority ? a : b;
                for (int n = 0; n < numBands; ++n)
                {
                    const double pa = heardPower[(size_t) i][(size_t) n], pb = heardPower[(size_t) j][(size_t) n];
                    if (pa < audible || pb < audible) continue;
                    if (pa < 0.25 * strongest[(size_t) i] || pb < 0.25 * strongest[(size_t) j]) continue;
                    if (std::max(pa, pb) > 63.0 * std::min(pa, pb)) continue; // oltre 18 dB di differenza
                    if (near > 0.35)
                    {
                        clashMask[(size_t) i] |= 1u << j;
                        clashMask[(size_t) j] |= 1u << i;
                    }
                    if (makeSpace)
                        loser.wanted[(size_t) n] = std::max(loser.wanted[(size_t) n], depthDb * near);
                }
            }
        }
    }

    void run(Source& s, const float* const (&in)[2], int start, int length, float* outL, float* outR,
             float* sendL, float* sendR, double bpm)
    {
        const double delay = std::min(0.75 * 60.0 / bpm * sr, 1.9 * sr); // tre sedicesimi
        const double window = 0.05 * sr;
        for (int n = start; n < start + length; ++n)
        {
            const double inL = in[0] != nullptr ? in[0][n] : 0.0;
            const double inR = in[1] != nullptr ? in[1][n] : inL;

            // analisi sul segnale originale, cosi' MAKE SPACE non si insegue da solo
            const double mono = 0.5 * (inL + inR);
            for (int b = 0; b < numBands; ++b)
            {
                const double v = s.analysis[(size_t) b].process(mono, bandPass[(size_t) b]);
                const double p = 2.0 * v * v;
                auto& e = s.power[(size_t) b];
                e += (p > e ? attack : release) * (p - e);
            }
            const double peak = std::max(std::abs(inL), std::abs(inR));
            s.level = peak > s.level ? peak : s.level * (1.0 - release);

            s.gl += gainSmooth * (s.glTo - s.gl);
            s.gr += gainSmooth * (s.grTo - s.gr);
            s.send += gainSmooth * (s.sendTo - s.send);
            s.mix += 0.1 * gainSmooth * (s.mixTo - s.mix);
            s.heard += gainSmooth * (s.heardTo - s.heard);
            s.cutMix += gainSmooth * (s.cutMixTo - s.cutMix);

            const double mid = 0.5 * (inL + inR), side = 0.5 * (inL - inR) * s.width;
            double v[2] { mid + side, mid - side };
            for (int c = 0; c < 2; ++c)
            {
                v[c] += s.cutMix * (s.cut[(size_t) c].process(v[c], s.cutC) - v[c]);
                v[c] = s.high[(size_t) c].process(s.low[(size_t) c].process(v[c], s.lowC), s.highC);
                for (int b = 0; b < numBands; ++b)
                    v[c] = s.duck[(size_t) b][(size_t) c].process(v[c], s.duckC[(size_t) b]);
            }

            if (s.fxNow == underwater)
            {
                s.phase += 1.0 / sr;
                const double d = sr * (0.004 + 0.0015 * std::sin(2.0 * eq::pi * 0.9 * s.phase));
                s.left.push(v[0]);
                s.right.push(v[1]);
                const double w[2] { s.left.read(d), s.right.read(d) };
                for (int c = 0; c < 2; ++c)
                    v[c] += s.mix * (s.fxA[(size_t) c].process(w[c], s.aC) - v[c]);
            }
            else if (s.fxNow == radio)
            {
                const double m = 0.5 * (v[0] + v[1]);
                const double band = s.fxB[0].process(s.fxA[0].process(m, s.aC), s.bC);
                const double dirty = std::tanh(6.0 * band) / 3.0;
                for (int c = 0; c < 2; ++c) v[c] += s.mix * (dirty - v[c]);
            }

            for (int c = 0; c < 2; ++c)
                v[c] += s.lpMix * (s.distanceLp[(size_t) c].process(v[c], s.lpC) - v[c]);

            v[0] *= s.gl;
            v[1] *= s.gr;
            double extraSend = 0;

            if (s.fxNow == trail) // eco ping-pong che sfuma
            {
                const double a = s.left.read(delay), b = s.right.read(delay);
                s.trailLp += 0.35 * (b - s.trailLp);
                s.left.push(0.5 * (v[0] + v[1]) + 0.55 * s.trailLp);
                s.right.push(0.75 * a);
                v[0] += s.mix * a;
                v[1] += s.mix * b;
            }
            else if (s.fxNow == ghost) // un'ottava sopra, dentro il riverbero
            {
                s.left.push(0.5 * (v[0] + v[1]));
                s.phase += 1.0 / window;
                if (s.phase >= 1.0) s.phase -= 1.0;
                double up = 0;
                for (const double offset : { 0.0, 0.5 })
                {
                    const double p = std::fmod(s.phase + offset, 1.0);
                    const double g = std::sin(eq::pi * p);
                    up += g * g * s.left.read(2.0 + window * (1.0 - p));
                }
                up = s.fxA[0].process(up, s.aC);
                extraSend = 1.4 * s.mix * up;
                v[0] += 0.3 * s.mix * up;
                v[1] += 0.3 * s.mix * up;
            }

            outL[n] += (float) (s.heard * v[0]);
            outR[n] += (float) (s.heard * v[1]);
            sendL[n] += (float) (s.heard * (s.send * v[0] + extraSend));
            sendR[n] += (float) (s.heard * (s.send * v[1] + extraSend));
        }
    }

    std::array<Source, numSources> sources;
    std::array<eq::Coeffs, numBands> bandPass {};
    std::array<unsigned, numSources> clashMask {};
    double sr = 44100, attack = 0, release = 0, gainSmooth = 0;
    int clock = 0;
};

} // namespace aura
