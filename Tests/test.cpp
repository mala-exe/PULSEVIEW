#include "../Source/Engine.h"
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>

using namespace aura;
static int fails = 0;
static const double sr = 48000;
static void check(bool ok, const char* name, double v) { printf("%s %s (%.4f)\n", ok ? "ok " : "NO ", name, v); if (! ok) ++fails; }
static double db(double v) { return 20 * std::log10(v + 1e-12); }

struct Result { std::vector<float> l, r, sl, sr_; std::unique_ptr<Engine> e; };

// fa girare il motore: tone[i] = frequenza del suono sull'ingresso i (0 = niente)
static Result play(const std::array<double, 2>& tone, const std::function<void(Settings (&)[numSources])>& edit,
                   bool space = false, double seconds = 2.0, int block = 480, double stopInput = 1e9)
{
    Result out;
    out.e = std::make_unique<Engine>();
    out.e->prepare(sr);
    Settings set[numSources];
    edit(set);
    const int total = (int) (sr * seconds);
    out.l.assign((size_t) total, 0.0f);
    out.r = out.sl = out.sr_ = out.l;
    std::vector<float> signal[2];
    for (int s = 0; s < 2; ++s)
        for (int n = 0; n < total; ++n)
            signal[s].push_back(tone[(size_t) s] > 0 && n < stopInput * sr ? 0.2f * (float) std::sin(2 * eq::pi * tone[(size_t) s] * n / sr) : 0.0f);
    for (int start = 0; start < total; start += block)
    {
        const int len = std::min(block, total - start);
        const float* in[numSources][2] {};
        for (int s = 0; s < 2; ++s)
            if (tone[(size_t) s] > 0) in[s][0] = in[s][1] = signal[s].data() + start;
        out.e->process(in, out.l.data() + start, out.r.data() + start, out.sl.data() + start, out.sr_.data() + start, len,
                       set, space, 9.0, start * 120.0 / (60 * sr), 120.0);
    }
    return out;
}
static double peak(const std::vector<float>& v, double from, double to)
{
    double m = 0;
    for (int i = (int) (from * sr); i < (int) (to * sr); ++i) m = std::max(m, (double) std::abs(v[(size_t) i]));
    return m;
}
static double toneAt(const std::vector<float>& v, double f, double from, double to) // ampiezza a una frequenza
{
    double re = 0, im = 0;
    const int a = (int) (from * sr), b = (int) (to * sr);
    for (int i = a; i < b; ++i) { re += v[(size_t) i] * std::cos(2 * eq::pi * f * i / sr); im += v[(size_t) i] * std::sin(2 * eq::pi * f * i / sr); }
    return 2 * std::sqrt(re * re + im * im) / (b - a);
}
static double rel(const std::vector<float>& v, double from = 1.0, double to = 2.0) { return db(peak(v, from, to) / 0.2); }

int main()
{
    auto nothing = [](Settings (&)[numSources]) {};
    {
        auto r = play({ 700, 0 }, nothing);
        double diff = 0;
        for (size_t n = 0; n < r.l.size(); ++n) diff = std::max(diff, std::abs(r.l[n] - 0.2 * std::sin(2 * eq::pi * 700 * (double) n / sr)));
        check(diff < 1e-5, "posizione neutra: uscita identica all'ingresso", diff);
        check(peak(r.sl, 0, 2) == 0, "posizione neutra: niente riverbero", peak(r.sl, 0, 2));
    }
    {
        auto r = play({ 700, 0 }, [](auto& s) { s[0].pan = 1; });
        check(peak(r.l, 1, 2) < 1e-4 && std::abs(rel(r.r)) < 0.01, "pan tutto a destra", db(peak(r.l, 1, 2)));
    }
    {
        auto lowUp = play({ 60, 0 }, [](auto& s) { s[0].height = 1; });
        auto highUp = play({ 10000, 0 }, [](auto& s) { s[0].height = 1; });
        check(rel(lowUp.l) < -5 && rel(highUp.l) > 5, "in alto: meno bassi, piu' acuti", rel(highUp.l) - rel(lowUp.l));
        auto far = play({ 200, 0 }, [](auto& s) { s[0].distance = 1; });
        auto farHigh = play({ 10000, 0 }, [](auto& s) { s[0].distance = 1; });
        check(std::abs(rel(far.l) + 12) < 0.3, "lontano: -12 dB", rel(far.l));
        check(rel(farHigh.l) < -30, "lontano: acuti attenuati", rel(farHigh.l));
        check(peak(far.sl, 1, 2) > 0.01, "lontano: va nel riverbero", peak(far.sl, 1, 2));
    }
    { // MAKE SPACE
        auto same = play({ 115, 118 }, nothing, true);
        check(toneAt(same.l, 115, 1, 2) > 0.19, "MAKE SPACE: il primo resta pieno", db(toneAt(same.l, 115, 1, 2) / 0.2));
        check(db(toneAt(same.l, 118, 1, 2) / 0.2) < -7, "MAKE SPACE: il secondo si fa da parte", db(toneAt(same.l, 118, 1, 2) / 0.2));
        check(same.e->clashes(0) == 2u && same.e->clashes(1) == 1u, "CLASH segnalato", same.e->clashes(0));
        auto swapped = play({ 115, 118 }, [](auto& s) { s[0].priority = 2; s[1].priority = 0; }, true);
        check(db(toneAt(swapped.l, 115, 1, 2) / 0.2) < -7 && toneAt(swapped.l, 118, 1, 2) > 0.19, "priorita' invertita", db(toneAt(swapped.l, 115, 1, 2) / 0.2));
        auto apart = play({ 115, 118 }, [](auto& s) { s[0].pan = -0.6f; s[1].pan = 0.6f; }, true);
        check(apart.e->clashes(0) == 0 && apart.e->source(1).reduction[1] == 0, "separati con il pan: niente clash", apart.e->source(1).reduction[1]);
        auto other = play({ 60, 2200 }, nothing, true);
        check(other.e->clashes(0) == 0 && std::abs(db(toneAt(other.l, 2200, 1, 2) / 0.2)) < 0.05, "frequenze diverse: non tocca niente", db(toneAt(other.l, 2200, 1, 2) / 0.2));
        auto off = play({ 115, 118 }, nothing, false);
        check(toneAt(off.l, 118, 1, 2) > 0.19 && off.e->clashes(0) != 0, "spento: segnala ma non modifica", toneAt(off.l, 118, 1, 2));
    }
    { // effetti
        auto o = play({ 700, 0 }, [](auto& s) { s[0].fx = orbit; s[0].amount = 1; }, false, 4.0);
        // 120 bpm, un giro in 2 s: a 2.5 s e' a destra, a 3.5 s a sinistra
        check(peak(o.r, 2.49, 2.51) > 5 * peak(o.l, 2.49, 2.51) && peak(o.l, 3.49, 3.51) > 5 * peak(o.r, 3.49, 3.51), "ORBIT gira a tempo", peak(o.l, 2.49, 2.51));
        auto b = play({ 700, 0 }, [](auto& s) { s[0].fx = breathe; s[0].amount = 1; }, false, 4.0);
        check(peak(b.l, 2.99, 3.01) > 2 * peak(b.l, 2.49, 2.51), "BREATHE si avvicina e si allontana", peak(b.l, 2.49, 2.51));
        auto t = play({ 700, 0 }, [](auto& s) { s[0].fx = trail; s[0].amount = 1; }, false, 3.0, 480, 1.0);
        // eco a 0.375 s dalla fine del suono
        check(peak(t.l, 1.05, 1.3) > 0.02 && peak(t.r, 2.5, 3.0) < peak(t.l, 1.05, 1.3), "TRAIL: eco che sfuma", peak(t.l, 1.05, 1.3));
        auto u = play({ 5000, 0 }, [](auto& s) { s[0].fx = underwater; s[0].amount = 1; });
        check(rel(u.l) < -25, "UNDERWATER ovattato", rel(u.l));
        auto rad = play({ 60, 0 }, [](auto& s) { s[0].fx = radio; s[0].amount = 1; });
        check(db(toneAt(rad.l, 60, 1, 2) / 0.2) < -20, "OLD RADIO toglie i bassi", db(toneAt(rad.l, 60, 1, 2) / 0.2));
        auto g = play({ 720, 0 }, [](auto& s) { s[0].fx = ghost; s[0].amount = 1; });
        check(toneAt(g.sl, 1440, 1, 2) > 4 * toneAt(g.sl, 720, 1, 2) && toneAt(g.sl, 1440, 1, 2) > 0.05, "GHOST un'ottava sopra", toneAt(g.sl, 1440, 1, 2));
        auto g2 = play({ 700, 0 }, [](auto& s) { s[0].fx = ghost; s[0].amount = 1; });
        double high = 0, low = 0;
        for (int f = -40; f <= 40; ++f) { high += std::pow(toneAt(g2.sl, 1400 + f, 1, 2), 2); low += std::pow(toneAt(g2.sl, 700 + f, 1, 2), 2); }
        check(high > 16 * low, "GHOST: ottava sopra anche con altre note", std::sqrt(high));
    }
    { // volume, mute, solo, low cut
        auto v = play({ 700, 0 }, [](auto& s) { s[0].volume = -6; });
        check(std::abs(rel(v.l) + 6) < 0.05, "volume -6 dB", rel(v.l));
        auto m = play({ 700, 900 }, [](auto& s) { s[0].mute = true; });
        check(toneAt(m.l, 700, 1, 2) < 1e-4 && toneAt(m.l, 900, 1, 2) > 0.19, "mute", toneAt(m.l, 700, 1, 2));
        auto so = play({ 700, 900 }, [](auto& s) { s[0].solo = true; });
        check(toneAt(so.l, 700, 1, 2) > 0.19 && toneAt(so.l, 900, 1, 2) < 1e-4, "solo", toneAt(so.l, 900, 1, 2));
        auto c = play({ 50, 2000 }, [](auto& s) { s[0].lowCut = s[1].lowCut = 200; });
        check(db(toneAt(c.l, 50, 1, 2) / 0.2) < -20 && std::abs(db(toneAt(c.l, 2000, 1, 2) / 0.2)) < 0.1, "low cut", db(toneAt(c.l, 50, 1, 2) / 0.2));
        auto mc = play({ 115, 118 }, [](auto& s) { s[0].mute = true; }, true);
        check(mc.e->clashes(1) == 0 && toneAt(mc.l, 118, 1, 2) > 0.19, "un suono muto non crea conflitti", toneAt(mc.l, 118, 1, 2));
    }
    { // AUTO ARRANGE
        std::array<std::array<double, numBands>, numSources> a {};
        std::array<std::string, numSources> names;
        a[0][0] = 0.1; names[0] = "808";
        a[1][3] = 0.05; names[1] = "VOCAL";
        a[2][3] = 0.05; names[2] = "PIANO";
        a[3][3] = 0.05; names[3] = "GUITAR";
        a[4][5] = 0.02; names[4] = "HATS";
        const auto r = arrange(a, names);
        check(r[0].pan == 0 && r[0].height < 0 && r[0].lowCut == 20, "808 al centro, in basso, intero", r[0].height);
        check(r[1].pan == 0 && r[1].priority == 0, "voce al centro con priorita'", r[1].pan);
        check(r[2].pan * r[3].pan < 0, "suoni simili su lati opposti", r[2].pan - r[3].pan);
        check(r[4].height > 0.5 && r[4].lowCut > 100 && ! r[5].present, "hats in alto e puliti, ingressi vuoti ignorati", r[4].height);
    }
    { // robustezza
        auto wild = [](Settings (&s)[numSources]) {
            for (int i = 0; i < numSources; ++i) { s[i].fx = 1 + i % 6; s[i].amount = 1; s[i].distance = 1; s[i].height = i % 2 ? 1.f : -1.f; s[i].width = 2; }
        };
        for (int block : { 1, 37, 2048 })
        {
            auto r = play({ 115, 118 }, wild, true, 1.0, block);
            bool finite = true;
            for (size_t n = 0; n < r.l.size(); ++n) finite = finite && std::isfinite(r.l[n]) && std::isfinite(r.r[n]) && std::isfinite(r.sl[n]);
            check(finite && peak(r.l, 0, 1) < 4, "tutto al massimo: stabile", peak(r.l, 0, 1));
        }
        auto a = play({ 115, 700 }, wild, true, 1.0, 64), b = play({ 115, 700 }, wild, true, 1.0, 1000);
        double diff = 0;
        for (size_t n = 0; n < a.l.size(); ++n) diff = std::max(diff, (double) std::abs(a.l[n] - b.l[n]));
        check(diff < 0.01, "stesso suono con blocchi diversi", diff);
    }
    printf("fallimenti: %d\n", fails);
    return fails != 0;
}
