#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

// Windowed-sinc interpolation table for one pair of sample rates.
// Built on the worker thread, read-only afterwards.
struct ResampleKernel
{
    static constexpr int kTaps = 64;
    static constexpr int kHalf = kTaps / 2;
    static constexpr int kPhases = 512;

    const double hostRate;
    const double jackRate;
    const double ratio;     // host frames per JACK frame

    ResampleKernel(double host, double jack)
        : hostRate(host), jackRate(jack), ratio(host / jack),
          table(static_cast<size_t>((kPhases + 1) * kTaps))
    {
        // Equal rates: full bandwidth, so phase 0 is an exact copy and the
        // tiny drift corrections stay transparent. Otherwise cut just below
        // the lower of the two Nyquist frequencies.
        const double cutoff =
            unity() ? 1.0 : 0.93 * std::min(1.0, jack / host);
        const double beta = 8.0;
        const double pi = 3.14159265358979323846;

        for (int p = 0; p <= kPhases; ++p)
        {
            const double frac = static_cast<double>(p) / kPhases;
            double sum = 0.0;
            double row[kTaps];

            for (int t = 0; t < kTaps; ++t)
            {
                // Tap t reads the input frame (base - kHalf + 1 + t).
                const double x = (t - (kHalf - 1)) - frac;
                const double w = x / kHalf;
                const double window = std::abs(w) >= 1.0
                    ? 0.0
                    : bessel(beta * std::sqrt(1.0 - w * w)) / bessel(beta);
                const double a = pi * cutoff * x;
                const double sinc =
                    std::abs(x) < 1e-12 ? 1.0 : std::sin(a) / a;

                row[t] = sinc * window;
                sum += row[t];
            }

            for (int t = 0; t < kTaps; ++t)
                table[static_cast<size_t>(p * kTaps + t)] =
                    static_cast<float>(row[t] / sum);
        }
    }

    bool unity() const { return hostRate == jackRate; }

    void coefficients(double frac, float* out) const
    {
        const double position = frac * kPhases;
        const int p = std::min(kPhases - 1, static_cast<int>(position));
        const float mix = static_cast<float>(position - p);
        const float* a = table.data() + p * kTaps;
        const float* b = a + kTaps;

        for (int t = 0; t < kTaps; ++t)
            out[t] = a[t] + mix * (b[t] - a[t]);
    }

private:
    static double bessel(double x)
    {
        double sum = 1.0, term = 1.0;

        for (int k = 1; k < 40; ++k)
        {
            term *= (x / (2.0 * k)) * (x / (2.0 * k));
            sum += term;
        }

        return sum;
    }

    std::vector<float> table;
};
