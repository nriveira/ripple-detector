#ifndef __RIPPLE_CAUSAL_FILTER_H
#define __RIPPLE_CAUSAL_FILTER_H

#include <algorithm>
#include <cmath>
#include <complex>
#include <vector>

namespace CausalFilterDesign
{
constexpr double PI = 3.14159265358979323846;
}

// Causal IIR filters for the ripple and noise channels, and the accelerometer's gravity estimate.
// Free of JUCE so that Tests/ can check them against scipy.signal.

/** One second-order section, b0 + b1 z^-1 + b2 z^-2 over 1 + a1 z^-1 + a2 z^-2, transposed direct form II */
struct Biquad
{
    double b0 { 1.0 }, b1 { 0.0 }, b2 { 0.0 }, a1 { 0.0 }, a2 { 0.0 };
    double s1 { 0.0 }, s2 { 0.0 };

    double process (double x)
    {
        const double y = b0 * x + s1;
        s1 = b1 * x - a1 * y + s2;
        s2 = b2 * x - a2 * y;
        return y;
    }

    void clear() { s1 = s2 = 0.0; }

    /** Sets the state as if the input had been 'x' forever (needs unit DC gain), so a step at the start is not a transient */
    void settleAt (double x)
    {
        s2 = (b2 - a2) * x;
        s1 = (1.0 - b0) * x;
    }

    /** Magnitude of the response at f Hz */
    double gainAt (double f, double fs) const
    {
        const std::complex<double> z1 = std::polar (1.0, -2.0 * CausalFilterDesign::PI * f / fs);
        const std::complex<double> z2 = z1 * z1;
        return std::abs ((b0 + b1 * z1 + b2 * z2) / (1.0 + a1 * z1 + a2 * z2));
    }
};

namespace CausalFilterDesign
{
/** Butterworth band-pass, the same as scipy.signal.butter (order, [lo, hi], "bandpass", fs=fs, output="sos"):
    'order' sections (a band-pass of order N is 2N poles), unit gain at the geometric centre. */
inline std::vector<Biquad> butterworthBandpass (int order, double lo, double hi, double fs)
{
    std::vector<Biquad> sections;
    if (order < 1 || lo <= 0.0 || hi <= lo || hi >= fs / 2.0)
        return sections;

    // Pre-warped analog band edges (bilinear transform with 2 fs)
    const double w1 = 2.0 * fs * std::tan (CausalFilterDesign::PI * lo / fs);
    const double w2 = 2.0 * fs * std::tan (CausalFilterDesign::PI * hi / fs);
    const double bw = w2 - w1;
    const double w0sq = w1 * w2;

    for (int k = 0; k < order; k++)
    {
        // Analog low-pass prototype pole in the left half plane
        const std::complex<double> p = std::polar (1.0, CausalFilterDesign::PI * (2.0 * k + order + 1.0) / (2.0 * order));

        // Low-pass to band-pass: each prototype pole gives two band-pass poles
        const std::complex<double> half = p * bw / 2.0;
        const std::complex<double> root = std::sqrt (half * half - w0sq);

        for (const std::complex<double> s : { half + root, half - root })
        {
            // One pole of each conjugate pair makes a section; it gets one zero at z = 1 and one at z = -1
            if (s.imag() <= 0.0)
                continue;
            const std::complex<double> z = (2.0 * fs + s) / (2.0 * fs - s);
            Biquad q;
            q.b0 = 1.0;
            q.b1 = 0.0;
            q.b2 = -1.0;
            q.a1 = -2.0 * z.real();
            q.a2 = std::norm (z);
            sections.push_back (q);
        }
    }

    // Unit gain at the centre frequency, shared out section by section
    const double fc = std::atan (std::sqrt (w0sq) / (2.0 * fs)) * fs / CausalFilterDesign::PI;
    for (auto& q : sections)
    {
        const double g = q.gainAt (fc, fs);
        if (g > 0.0)
        {
            q.b0 /= g;
            q.b2 /= g;
        }
    }
    return sections;
}

/** Notch at f Hz with quality factor q, the same as scipy.signal.iirnotch (f, q, fs=fs) */
inline Biquad notch (double f, double q, double fs)
{
    const double w0 = 2.0 * CausalFilterDesign::PI * f / fs;
    const double beta = std::tan (w0 / q / 2.0);
    const double gain = 1.0 / (1.0 + beta);
    Biquad s;
    s.b0 = gain;
    s.b1 = -2.0 * gain * std::cos (w0);
    s.b2 = gain;
    s.a1 = -2.0 * gain * std::cos (w0);
    s.a2 = 2.0 * gain - 1.0;
    return s;
}

/** Second-order Butterworth low-pass, the same as scipy.signal.butter (2, fc, "low", fs=fs) */
inline Biquad butterworthLowpass2 (double fc, double fs)
{
    const double k = std::tan (CausalFilterDesign::PI * fc / fs);
    const double norm = 1.0 / (1.0 + std::sqrt (2.0) * k + k * k);
    Biquad s;
    s.b0 = k * k * norm;
    s.b1 = 2.0 * s.b0;
    s.b2 = s.b0;
    s.a1 = 2.0 * (k * k - 1.0) * norm;
    s.a2 = (1.0 - std::sqrt (2.0) * k + k * k) * norm;
    return s;
}
} // namespace CausalFilterDesign

/**
    The plugin's own causal ripple-band filter: notches at mains harmonics, then a Butterworth band-pass,
    one pass, sample by sample (the online equivalent of ephys_core.causal_swr.causal_bandpass).

    The notches come first, as in causal_swr. A notch at 180 Hz matters on these recordings: the third
    mains harmonic carried most of the 120-250 Hz power on path A.
*/
class RippleBandFilter
{
public:
    struct Settings
    {
        bool bandpass { true };
        double lowHz { 150.0 };
        double highHz { 250.0 };
        int order { 2 }; // Butterworth order (sections); delay grows with it
        std::vector<double> notchHz { 180.0, 240.0 };
        double notchQ { 30.0 };
    };

    void configure (const Settings& s, double sampleRate)
    {
        sections.clear();
        for (double f : s.notchHz)
            if (f > 0.0 && f < sampleRate / 2.0)
                sections.push_back (CausalFilterDesign::notch (f, s.notchQ, sampleRate));
        if (s.bandpass)
            for (const auto& q : CausalFilterDesign::butterworthBandpass (s.order, s.lowHz, s.highHz, sampleRate))
                sections.push_back (q);
    }

    void reset()
    {
        for (auto& q : sections)
            q.clear();
    }

    bool isActive() const { return ! sections.empty(); }

    /** Filters n samples from 'in' to 'out' (they may be the same buffer) */
    void process (const float* in, float* out, int n)
    {
        for (int i = 0; i < n; i++)
        {
            double y = (double) in[i];
            for (auto& q : sections)
                y = q.process (y);
            out[i] = (float) y;
        }
    }

    /** Magnitude response at f Hz */
    double gainAt (double f, double fs) const
    {
        double g = 1.0;
        for (const auto& q : sections)
            g *= q.gainAt (f, fs);
        return g;
    }

    /** Group delay at f Hz in ms, by a numerical derivative of the phase */
    double groupDelayMs (double f, double fs) const
    {
        auto phase = [&] (double freq)
        {
            double ph = 0.0;
            const std::complex<double> z1 = std::polar (1.0, -2.0 * CausalFilterDesign::PI * freq / fs);
            for (const auto& q : sections)
                ph += std::arg ((q.b0 + q.b1 * z1 + q.b2 * z1 * z1) / (1.0 + q.a1 * z1 + q.a2 * z1 * z1));
            return ph;
        };
        const double df = 0.01;
        double d = phase (f + df) - phase (f - df);
        while (d > CausalFilterDesign::PI)
            d -= 2.0 * CausalFilterDesign::PI;
        while (d < -CausalFilterDesign::PI)
            d += 2.0 * CausalFilterDesign::PI;
        return -d / (2.0 * CausalFilterDesign::PI * 2.0 * df) * 1000.0;
    }

private:
    std::vector<Biquad> sections;
};

#endif
