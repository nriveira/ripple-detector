#ifndef __HILBERT_METHOD_H
#define __HILBERT_METHOD_H

#include "SampleFeatureMethod.h"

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
    Hilbert power, I^2 + Q^2 of the band-passed signal, smoothed by a trailing moving
    average of 'Smoothing' ms, with the same dual-threshold detection as Envelope and TKEO.

    This is the online form of ephys_core.causal_swr (which uses an FIR Hilbert transformer
    and 8 ms smoothing; the hand-labelled 1210 ripples were scored with it). Thresholds are
    SDs of the power, a skewed signal, so 4-5 SD here is not 4-5 SD of Envelope.
    Keep Smoothing short (under 8 ms): half the window adds to the detection latency.
*/
class HilbertMethod : public SampleFeatureMethod
{
public:
    std::string getName() const override { return "Hilbert"; }

protected:
    double computeFeature (float sample) override
    {
        double i, q;
        hilbert.process ((double) sample, i, q);
        return i * i + q * q;
    }

    void resetFeature() override { hilbert.reset(); }

private:
    AllPassHilbert hilbert;
};

#endif
