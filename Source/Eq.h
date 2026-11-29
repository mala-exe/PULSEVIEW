#pragma once
#include <algorithm>
#include <cmath>
#include <complex>

// Equalizzatore: filtri SVF a integrazione trapezoidale (A. Simper / Cytomic),
// stabili anche quando frequenza e gain si muovono.
namespace eq {

enum Type { bell = 0, lowShelf, highShelf, lowCut, highCut, notch };
constexpr double pi = 3.141592653589793;

struct Coeffs
{
    double g = 0.1, k = 1, a1 = 0, a2 = 0, a3 = 0, m0 = 1, m1 = 0, m2 = 0;
};

inline Coeffs make(int type, double freq, double gainDb, double q, double sr)
{
    Coeffs c;
    freq = std::clamp(freq, 10.0, sr * 0.49);
    q = std::clamp(q, 0.1, 18.0);
    const double A = std::pow(10.0, gainDb / 40.0);
    c.g = std::tan(pi * freq / sr);
    c.k = 1.0 / q;
    switch (type) {
        case lowShelf:  c.g /= std::sqrt(A); c.m1 = c.k * (A - 1); c.m2 = A * A - 1; break;
        case highShelf: c.g *= std::sqrt(A); c.m0 = A * A; c.m1 = c.k * (1 - A) * A; c.m2 = 1 - A * A; break;
        case lowCut:    c.m1 = -c.k; c.m2 = -1; break;
        case highCut:   c.m0 = 0; c.m2 = 1; break;
        case notch:     c.m1 = -c.k; break;
        default:        c.k = 1.0 / (q * A); c.m1 = c.k * (A * A - 1); break;
    }
    c.a1 = 1.0 / (1.0 + c.g * (c.g + c.k));
    c.a2 = c.g * c.a1;
    c.a3 = c.g * c.a2;
    return c;
}

struct State
{
    double ic1 = 0, ic2 = 0;
    void reset() { ic1 = ic2 = 0; }
    double process(double x, const Coeffs& c)
    {
        const double v3 = x - ic2;
        const double v1 = c.a1 * ic1 + c.a2 * v3;
        const double v2 = ic2 + c.a2 * ic1 + c.a3 * v3;
        ic1 = 2 * v1 - ic1;
        ic2 = 2 * v2 - ic2;
        return c.m0 * x + c.m1 * v1 + c.m2 * v2;
    }
};

// risposta esatta del filtro digitale: e' la curva disegnata
inline std::complex<double> response(const Coeffs& c, double freq, double sr)
{
    const std::complex<double> s(0.0, std::tan(pi * std::min(freq, sr * 0.499) / sr) / c.g);
    const auto den = s * s + c.k * s + 1.0;
    return c.m0 + (c.m1 * s + c.m2) / den;
}

// passo attivo: 16 sedicesimi per battuta di 4/4
inline int stepAt(double ppq)
{
    const long long i = (long long) std::floor(ppq * 4.0 + 1.0e-9);
    return (int) (((i % 16) + 16) % 16);
}
} // namespace eq
