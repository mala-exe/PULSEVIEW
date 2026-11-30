#include "../Source/Engine.h"
#include <cstdio>
using namespace leadin;
static int fails = 0;
static const double sr = 48000;
static void check(bool ok, const char* name, double v) { printf("%s %s (%.4f)\n", ok ? "ok " : "NO ", name, v); if (! ok) ++fails; }
static double rms(const std::vector<float>& x, double a, double b) // frazioni della durata
{
    double e = 0;
    const int i0 = (int) (a * x.size()), i1 = (int) (b * x.size());
    for (int i = i0; i < i1; ++i) e += (double) x[(size_t) i] * x[(size_t) i];
    return std::sqrt(e / std::max(1, i1 - i0));
}
static double crossings(const std::vector<float>& x, int from, int len) // frequenza stimata
{
    int c = 0;
    for (int i = from + 1; i < from + len; ++i) c += (x[(size_t) i - 1] <= 0 && x[(size_t) i] > 0);
    return c / (len / sr);
}

int main()
{
    // "parola": 0.4 s a 440 Hz, silenzio 0.2 s, altra parola
    Stereo voice;
    voice.resize((int) (sr * 1.2));
    for (int i = 0; i < voice.size(); ++i)
    {
        const double t = i / sr;
        const bool on = t < 0.4 || (t > 0.6 && t < 1.1);
        voice.l[(size_t) i] = voice.r[(size_t) i] = on ? 0.5f * (float) std::sin(2 * eq::pi * 440 * t) : 0.0f;
    }
    const float word = firstWord(voice, sr);
    check(std::abs(word * 1.2 - 0.4) < 0.03, "trova la fine della prima parola (s)", word * 1.2);

    const double bpm = 140, bar = 4 * 60 / bpm * sr;
    Settings s;
    s.word = word;
    for (int length = 0; length < 4; ++length)
    {
        s.mode = riserOnly;
        s.riserLength = length;
        const auto r = render(voice, s, sr, bpm);
        check(std::abs(r.size() - riserBars[length] * bar) <= 1, "riser lungo esattamente le battute scelte", r.size() / bar);
        check(rms(r.l, 0.9, 0.99) > 2.5 * rms(r.l, 0.1, 0.35), "riser: cresce verso il DROP", rms(r.l, 0.9, 0.99) / rms(r.l, 0.1, 0.35));
        check(rms(r.l, 0.93, 0.995) > rms(r.l, 0.75, 0.82), "riser: il punto piu' forte e' sul DROP", rms(r.l, 0.93, 0.995) / rms(r.l, 0.75, 0.82));
        check(peakOf(r) < 0.99f && peakOf(r) > 0.2f && std::abs(r.l.back()) < 1e-4, "riser: volume giusto, nessun click", peakOf(r));
    }

    check(pattern(accelerate, 4).size() == 8 && pattern(quarter, 4).size() == 4 && pattern(sixteenth, 4).size() == 16
          && pattern(bounce, 4).size() == 6, "numero di ripetizioni", (double) pattern(accelerate, 4).size());
    s.mode = stutterOnly;
    s.rate = quarter;
    s.fade = 0;
    s.pitch = 12;
    auto t = render(voice, s, sr, bpm);
    check(std::abs(t.size() - bar) <= 1, "stutter lungo una battuta", t.size() / bar);
    const int beat = (int) (bar / 4);
    check(std::abs(crossings(t.l, 100, 4000) - 440) < 8, "prima ripetizione: nota originale", crossings(t.l, 100, 4000));
    check(std::abs(crossings(t.l, 3 * beat + 100, 4000) - 880) < 12, "ultima: un'ottava sopra", crossings(t.l, 3 * beat + 100, 4000));
    s.pitch = 0;
    s.fade = 1;
    s.pingPong = true;
    t = render(voice, s, sr, bpm);
    check(rms(t.l, 0.0, 0.2) < 1e-4, "fade in: la prima parte da zero", rms(t.l, 0.0, 0.2));
    check(rms(t.l, 0.51, 0.68) > 2 * rms(t.r, 0.51, 0.68) && rms(t.r, 0.76, 0.93) > 2 * rms(t.l, 0.76, 0.93), "ping-pong", rms(t.l, 0.51, 0.68));

    s.mode = both;
    s.riserLength = 2;
    s.phone = 1;
    s.echo = 1;
    s.tremolo = true;
    const auto b = render(voice, s, sr, bpm);
    check(std::abs(b.size() - 2 * bar) <= 1 && peakOf(b) <= 0.981f, "both: allineati e senza clipping", peakOf(b));

    for (double tempo : { 20.0, 90.0, 400.0 })
        for (int rate = 0; rate < 5; ++rate)
        {
            Settings w = s;
            w.rate = rate;
            w.pitch = 12;
            w.stutterLength = 2;
            w.word = rate % 2 ? 0.0f : 1.0f;
            const auto r = render(voice, w, 44100, tempo);
            bool finite = r.size() > 0;
            for (float v : r.l) finite = finite && std::isfinite(v);
            if (! finite) check(false, "caso limite", tempo);
        }
    check(render(Stereo {}, s, sr, bpm).size() == 0, "senza registrazione non genera nulla", 0);
    printf("fallimenti: %d\n", fails);
    return fails != 0;
}
