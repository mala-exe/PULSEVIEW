#include "../Source/Air.h"
#include <cstdio>
#include <cstdlib>
#include <vector>

// guadagno in dB di una sinusoide, misurato sulla sua frequenza
static double gainDb(double sr, double f, double amp, double mid, double high)
{
    air::Channel c;
    c.prepare(sr);
    const int n = (int) sr;
    double re = 0, im = 0;
    for (int i = 0; i < n; ++i) {
        const double ph = 2 * 3.141592653589793 * f * i / sr;
        const double y = c.process(amp * std::sin(ph), mid, high);
        if (!std::isfinite(y)) std::exit(2);
        if (i >= n / 2) { re += y * std::sin(ph); im += y * std::cos(ph); }
    }
    return 20 * std::log10(2 * std::sqrt(re * re + im * im) / (n - n / 2) / amp);
}

int main()
{
    int fails = 0;
    for (double sr : { 44100.0, 48000.0, 96000.0 }) {
        std::printf("sr %.0f\n  Hz    spento  mid50  high50  max\n", sr);
        for (double f : { 100.0, 500.0, 1000.0, 3000.0, 6000.0, 10000.0, 15000.0 }) {
            const double off = gainDb(sr, f, 0.1, 0, 0), m = gainDb(sr, f, 0.1, 0.5, 0),
                         h = gainDb(sr, f, 0.1, 0, 0.5), full = gainDb(sr, f, 0.1, 1, 1);
            std::printf("  %5.0f %6.2f %6.2f %6.2f %6.2f\n", f, off, m, h, full);
            fails += std::abs(off) > 1e-9;          // spento = identico
            fails += m < -0.1 || h < -0.1 || full < -0.1; // nessun buco
        }
        fails += gainDb(sr, 100, 0.1, 1, 1) > 1.0;  // i bassi restano quasi uguali
        fails += gainDb(sr, 12000, 0.1, 1, 1) < 6.0;
        fails += !(gainDb(sr, 12000, 0.01, 0.7, 0.7) > gainDb(sr, 12000, 0.8, 0.7, 0.7));
    }
    // silenzio e picchi forti
    air::Channel c;
    c.prepare(44100);
    for (int i = 0; i < 1000; ++i) fails += c.process(0.0, 1, 1) != 0.0;
    for (int i = 0; i < 1000; ++i) fails += !std::isfinite(c.process(i % 2 ? 4.0 : -4.0, 1, 1));
    std::printf("fallimenti: %d\n", fails);
    return fails != 0;
}
