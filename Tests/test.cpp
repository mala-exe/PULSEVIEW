#include "../Source/Eq.h"
#include <cstdio>

static double measured(const eq::Coeffs& c, double f, double sr)
{
    eq::State s;
    double re = 0, im = 0;
    const int n = (int) sr;
    for (int i = 0; i < n; ++i) {
        const double ph = 2 * eq::pi * f * i / sr, y = s.process(std::sin(ph), c);
        if (i >= n / 2) { re += y * std::sin(ph); im += y * std::cos(ph); }
    }
    return 2 * std::sqrt(re * re + im * im) / (n - n / 2);
}
static double db(double v) { return 20 * std::log10(v + 1e-12); }

int main()
{
    int fails = 0, count = 0;
    double worst = 0;
    for (double sr : { 44100.0, 48000.0, 96000.0 })
        for (int type = 0; type < 6; ++type)
            for (double f0 : { 100.0, 1000.0, 8000.0 })
                for (double gain : { -12.0, 9.0 })
                    for (double f : { 50.0, 100.0, 1000.0, 3000.0, 8000.0, 15000.0 }) {
                        const auto c = eq::make(type, f0, gain, 1.2, sr);
                        const double a = std::abs(eq::response(c, f, sr)), m = measured(c, f, sr);
                        if (a > 0.01) { worst = std::max(worst, std::abs(db(a) - db(m))); ++count; }
                    }
    std::printf("curva disegnata contro filtro misurato: %d punti, scarto massimo %.4f dB\n", count, worst);
    fails += worst > 0.1;

    const double sr = 48000;
    auto at = [&](int type, double f0, double g, double q, double f) { return db(std::abs(eq::response(eq::make(type, f0, g, q, sr), f, sr))); };
    fails += std::abs(at(eq::bell, 1000, 6, 1, 1000) - 6) > 0.01;
    fails += std::abs(at(eq::lowShelf, 200, 6, 0.707, 20) - 6) > 0.1 || std::abs(at(eq::highShelf, 5000, -6, 0.707, 22000) + 6) > 0.1;
    fails += std::abs(at(eq::lowCut, 100, 0, 0.7071, 100) + 3.01) > 0.05 || at(eq::lowCut, 100, 0, 0.7071, 25) > -23;
    fails += at(eq::notch, 1000, 0, 4, 1000) > -60;

    // gain 0: segnale identico
    eq::State s;
    const auto flat = eq::make(eq::bell, 1000, 0, 1, sr);
    for (int i = 0; i < 1000; ++i) { const double x = std::sin(i * 0.37); fails += std::abs(s.process(x, flat) - x) > 1e-12; }

    // modulazione veloce: non deve esplodere
    eq::State m;
    double peak = 0;
    for (int i = 0; i < 200000; ++i) {
        const double f = 20 * std::pow(1000.0, 0.5 + 0.5 * std::sin(i * 0.01));
        const double y = m.process(0.5 * std::sin(i * 0.05), eq::make(i / 5000 % 6, f, 18, 12, sr));
        if (!std::isfinite(y)) { ++fails; break; }
        peak = std::max(peak, std::abs(y));
    }
    std::printf("picco con modulazione estrema: %.1f\n", peak);
    fails += peak > 100;
    fails += eq::stepAt(0) != 0 || eq::stepAt(0.25) != 1 || eq::stepAt(3.99) != 15 || eq::stepAt(4) != 0 || eq::stepAt(-0.25) != 15;
    std::printf("fallimenti: %d\n", fails);
    return fails != 0;
}
