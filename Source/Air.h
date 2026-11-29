#pragma once
#include <algorithm>
#include <cmath>

namespace air {

// Una banda di "aria": passa-alto dolce, guadagno che aiuta di piu' i suoni deboli,
// e un po' di armoniche. Con amount = 0 non aggiunge nulla.
struct Band
{
    double a = 0, lpState = 0, env = 0, prev = 0, attack = 0, release = 0;

    void prepare(double sr, double cutoff)
    {
        const double fc = std::min(cutoff, sr * 0.45);
        const double k = std::tan(3.141592653589793 * fc / sr);
        a = k / (1.0 + k); // passa-basso a un polo (TPT)
        attack = 1.0 - std::exp(-1.0 / (0.002 * sr));
        release = 1.0 - std::exp(-1.0 / (0.080 * sr));
        reset();
    }
    void reset() { lpState = env = prev = 0; }

    // antialiasing del primo ordine per la saturazione tanh
    static double logCosh(double x)
    {
        const double v = std::abs(x);
        return v + std::log1p(std::exp(-2.0 * v)) - 0.6931471805599453;
    }

    double process(double x, double amount, double maxGain)
    {
        // passa-alto a un polo: sommato al segnale originale non crea mai buchi
        const double v = (x - lpState) * a;
        const double low = v + lpState;
        lpState = low + v;
        const double high = x - low;

        const double level = std::abs(high);
        env += (level - env) * (level > env ? attack : release);
        const double lift = std::clamp(std::pow(0.1 / (env + 1.0e-6), 0.3), 0.6, 1.6);

        const double drive = 2.5, now = high * drive, before = prev * drive;
        const double diff = now - before;
        const double sat = std::abs(diff) > 1.0e-5 ? (logCosh(now) - logCosh(before)) / diff
                                                   : std::tanh(0.5 * (now + before));
        const double harmonics = sat / drive - 0.5 * (high + prev); // solo la parte aggiunta
        prev = high;

        // curva morbida: la prima meta' della manopola e' delicata
        const double g = amount * amount * maxGain;
        return g * (lift * high - 0.5 * harmonics);
    }
};

struct Channel
{
    Band mid, high;
    void prepare(double sr) { mid.prepare(sr, 3500.0); high.prepare(sr, 10000.0); }
    void reset() { mid.reset(); high.reset(); }
    // midAmount, highAmount: 0..1
    double process(double x, double midAmount, double highAmount)
    {
        return x + mid.process(x, midAmount, 1.4) + high.process(x, highAmount, 2.2);
    }
};
} // namespace air
