#ifndef __HILBERT_METHOD_H
#define __HILBERT_METHOD_H

#include "SampleFeatureMethod.h"

#include <vector>

/**
    Causal, low-latency Hilbert transformer built from two parallel chains of
    second-order all-pass sections (Olli Niemitalo's 90-degree phase difference
    network). The two outputs stay within about +/-0.7 degrees of quadrature from
    roughly 0.0003*fs to 0.45*fs, so I^2 + Q^2 is the instantaneous power of the
    band-passed signal.

    Why IIR and not FIR: an FIR Hilbert transformer has a fixed delay of
    (N-1)/2 samples, and covering the ripple band (down to ~100 Hz) with
    2% amplitude accuracy takes about 5 ms of delay at any sampling rate
    (ephys_core.causal_swr's default, 12 ms of taps, is 6 ms). The all-pass pair has
    a group delay of roughly 1.3-1.9 ms across 150-250 Hz, at the cost of a
    slightly frequency-dependent delay, which does not matter for an envelope.
*/
class AllPassHilbert
{
public:
    void reset()
    {
        for (int p = 0; p < 2; p++)
            for (int s = 0; s < numSections; s++)
                x1[p][s] = x2[p][s] = y1[p][s] = y2[p][s] = 0.0;
        delayedI = 0.0;
    }

    /** Processes one sample; returns the in-phase and quadrature parts */
    void process (double x, double& inPhase, double& quadrature)
    {
        // Path 0 (in-phase), delayed by one extra sample
        double i = x;
        for (int s = 0; s < numSections; s++)
            i = section (0, s, i);
        inPhase = delayedI;
        delayedI = i;

        // Path 1 (quadrature)
        double q = x;
        for (int s = 0; s < numSections; s++)
            q = section (1, s, q);
        quadrature = q;
    }

private:
    static constexpr int numSections = 4;

    // a^2 of each all-pass section: out(t) = a^2 * (in(t) + out(t-2)) - in(t-2)
    static constexpr double coeffs[2][numSections] = {
        { 0.6923878 * 0.6923878, 0.9360654322959 * 0.9360654322959, 0.9882295226860 * 0.9882295226860, 0.9987488452737 * 0.9987488452737 },
        { 0.4021921162426 * 0.4021921162426, 0.8561710882420 * 0.8561710882420, 0.9722909545651 * 0.9722909545651, 0.9952884791278 * 0.9952884791278 }
    };

    double section (int path, int s, double in)
    {
        const double out = coeffs[path][s] * (in + y2[path][s]) - x2[path][s];
        x2[path][s] = x1[path][s];
        x1[path][s] = in;
        y2[path][s] = y1[path][s];
        y1[path][s] = out;
        return out;
    }

    double x1[2][numSections] {};
    double x2[2][numSections] {};
    double y1[2][numSections] {};
    double y2[2][numSections] {};
    double delayedI { 0.0 };
};

/**
    FIR Hilbert transformer of odd length N: a Hamming-windowed ideal transformer (2 / (pi k) at odd
    offsets k, 0 at even ones), with the input delayed by (N - 1) / 2 samples as the in-phase part, as in
    ephys_core.causal_swr (which designs its taps with remez; the window design is close and needs no
    optimiser). Its delay is half its length at every frequency. From 10 ms on, the power is flat across
    150-250 Hz at any rate; shorter windows ripple (6 ms: a 150 Hz ripple's power swings between 0.63 and
    1 of its value, 4 ms: 0.35 to 1), so the all-pass IIR is the low-latency choice.
*/
class FirHilbert
{
public:
    /** Designs a transformer covering lengthMs at sampleRate (at least 3 taps) */
    void configure (double lengthMs, double sampleRate)
    {
        const int half = std::max (1, (int) std::lround (lengthMs / 1000.0 * sampleRate / 2.0));
        const int n = 2 * half + 1;
        taps.clear();
        offsets.clear();
        for (int j = 0; j < n; j++)
        {
            const int k = j - half;
            if (k % 2 == 0)
                continue; // the ideal transformer is zero at even offsets
            const double w = 0.54 - 0.46 * std::cos (2.0 * PI * j / (n - 1));
            taps.push_back (2.0 / (PI * k) * w);
            offsets.push_back (j);
        }
        delay = half;
        history.assign ((size_t) n, 0.0);
        pos = 0;
    }

    void reset()
    {
        std::fill (history.begin(), history.end(), 0.0);
        pos = 0;
    }

    void process (double x, double& inPhase, double& quadrature)
    {
        const int n = (int) history.size();
        history[(size_t) pos] = x; // history[pos] is x[t], history[pos - j] is x[t - j]
        double q = 0.0;
        for (size_t i = 0; i < taps.size(); i++)
        {
            int idx = pos - offsets[i];
            if (idx < 0)
                idx += n;
            q += taps[i] * history[(size_t) idx];
        }
        int d = pos - delay;
        if (d < 0)
            d += n;
        inPhase = history[(size_t) d];
        quadrature = q;
        pos = (pos + 1) % n;
    }

    int getDelaySamples() const { return delay; }

private:
    static constexpr double PI = 3.14159265358979323846;
    std::vector<double> taps;
    std::vector<int> offsets;
    std::vector<double> history { 0.0 };
    int delay { 0 };
    int pos { 0 };
};

/**
    Hilbert power, I^2 + Q^2 of the band-passed signal, smoothed by a trailing moving
    average of 'Smoothing' ms, with the same dual-threshold detection as Envelope and TKEO.

    This is the online form of ephys_core.causal_swr (which uses an FIR Hilbert transformer
    and 8 ms smoothing; the hand-labelled 1210 ripples were scored with it). Thresholds are
    SDs of the power, a skewed signal, so 4-5 SD here is not 4-5 SD of Envelope.
    Keep Smoothing short (under 8 ms): half the window adds to the detection latency.

    'Hilbert Win.' (hilbertMs) chooses the transformer: 0 (the default) is the all-pass IIR above, about
    1.5 ms of delay; a length in ms selects an FIR transformer of that length instead (causal_swr's
    default is 12 ms), which delays the onset by half its length.
*/
class HilbertMethod : public SampleFeatureMethod
{
public:
    std::string getName() const override { return "Hilbert"; }

protected:
    double computeFeature (float sample) override
    {
        double i, q;
        if (useFir)
            fir.process ((double) sample, i, q);
        else
            hilbert.process ((double) sample, i, q);
        return i * i + q * q;
    }

    void resetFeature() override
    {
        hilbert.reset();
        fir.reset();
    }

    void paramsChanged() override
    {
        SampleFeatureMethod::paramsChanged();

        // Redesign only when the length or rate changes (setParams is called for every parameter)
        const bool wantFir = params.hilbertMs > 0.0;
        if (wantFir != useFir || (wantFir && (params.hilbertMs != firMs || params.sampleRate != firRate)))
        {
            useFir = wantFir;
            firMs = params.hilbertMs;
            firRate = params.sampleRate;
            if (useFir)
                fir.configure (firMs, firRate);
            hilbert.reset();
        }
    }

private:
    AllPassHilbert hilbert;
    FirHilbert fir;
    bool useFir { false };
    double firMs { 0.0 };
    double firRate { 0.0 };
};

#endif
