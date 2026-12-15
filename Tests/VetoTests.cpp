/*
    Standalone tests for the in-plugin causal filter, the Hilbert method, the noise channel's own
    threshold, the accelerometer veto (ACC m/s2) and the decision log. Reference values come from
    scipy.signal and from ephys_core.motion / ephys_core.causal_swr (swr-ground-truth branch of
    nriveira/ephys-core), so the online code is checked against the offline analysis it implements.

        cmake -S Tests -B Tests/build && cmake --build Tests/build && ./Tests/build/veto_tests
*/

#include "DetectionMethods/AccelerometerVeto.h"
#include "DetectionMethods/CausalFilter.h"
#include "DetectionMethods/DecisionLog.h"
#include "DetectionMethods/EnvelopeMethod.h"
#include "DetectionMethods/HilbertMethod.h"
#include "DetectionMethods/NoiseVeto.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace
{
constexpr double PI = 3.14159265358979323846;

int failures = 0;
int checks = 0;

void check (bool condition, const std::string& message)
{
    checks++;
    if (! condition)
    {
        failures++;
        std::printf ("  FAIL: %s\n", message.c_str());
    }
}

bool near (double a, double b, double tolerance) { return std::fabs (a - b) <= tolerance; }

std::string fmt (const char* f, double a, double b = 0.0)
{
    char buf[256];
    std::snprintf (buf, sizeof (buf), f, a, b);
    return buf;
}

void testFilterMatchesScipy()
{
    std::printf ("filter: notches 180, 240 + Butterworth 150-250 order 2 against scipy.signal\n");

    RippleBandFilter f;
    RippleBandFilter::Settings s; // the defaults: band-pass on, 150-250 Hz, order 2, notches 180 and 240
    f.configure (s, 30000.0);

    std::vector<float> x (3000, 0.0f), y (3000, 0.0f);
    x[0] = 1.0f;
    f.process (x.data(), y.data(), (int) x.size());

    // sosfilt(vstack([tf2sos(*iirnotch(180, 30, fs)), tf2sos(*iirnotch(240, 30, fs)),
    //                 butter(2, (150, 250), "bandpass", fs=fs, output="sos")]), impulse)
    const std::pair<int, double> reference[] = {
        { 1, 0.00042773553034399495 }, { 10, 0.0034982917182335535 }, { 100, -0.003989794874115124 }, { 500, -0.0008634604597570522 }, { 1000, -0.0008932379487298828 }, { 2999, -0.0002241340580349099 }
    };
    for (auto [i, v] : reference)
        check (near (y[(size_t) i], v, 1e-6 + 1e-4 * std::fabs (v)), fmt ("impulse response sample %.0f is %.9g", i, y[(size_t) i]));

    check (near (f.gainAt (180.0, 30000.0), 0.0, 1e-6), "notch at 180 Hz");
    check (near (f.gainAt (240.0, 30000.0), 0.0, 1e-6), "notch at 240 Hz");

    RippleBandFilter band;
    s.notchHz.clear();
    band.configure (s, 30000.0);
    check (near (band.gainAt (150.0, 30000.0), std::sqrt (0.5), 1e-3), "-3 dB at 150 Hz");
    check (near (band.gainAt (250.0, 30000.0), std::sqrt (0.5), 1e-3), "-3 dB at 250 Hz");
    check (near (band.gainAt (193.6, 30000.0), 1.0, 1e-3), "unit gain at the centre");
    check (band.gainAt (60.0, 30000.0) < 0.05, "60 Hz rejected");

    // The delays quoted in the parameter help
    RippleBandFilter order4;
    RippleBandFilter::Settings s4;
    s4.order = 4;
    order4.configure (s4, 30000.0);
    std::printf ("  group delay at 200 Hz: order 2 + notches %.1f ms, order 4 + notches %.1f ms (160 Hz: %.1f)\n",
                 f.groupDelayMs (200.0, 30000.0),
                 order4.groupDelayMs (200.0, 30000.0),
                 order4.groupDelayMs (160.0, 30000.0));
    check (near (f.groupDelayMs (200.0, 30000.0), 6.0, 0.5), "order 2 delay at 200 Hz about 6 ms");
    check (near (order4.groupDelayMs (200.0, 30000.0), 9.7, 0.5), "order 4 delay at 200 Hz about 10 ms");

    // Same design at the GLANCE LFP stream's rate
    RippleBandFilter lfp;
    lfp.configure (RippleBandFilter::Settings(), 2500.0);
    check (near (lfp.gainAt (180.0, 2500.0), 0.0, 1e-6), "notch at 180 Hz at 2.5 kHz");
    check (near (lfp.groupDelayMs (200.0, 2500.0), 6.0, 0.5), "order 2 delay at 2.5 kHz about 6 ms");

    // Off: nothing to do
    RippleBandFilter off;
    RippleBandFilter::Settings none;
    none.bandpass = false;
    none.notchHz.clear();
    off.configure (none, 30000.0);
    check (! off.isActive(), "no band-pass and no notch: inactive");

    // Gravity low-pass: scipy butter(2, 1, "low", fs=100)
    const Biquad lp = CausalFilterDesign::butterworthLowpass2 (1.0, 100.0);
    check (near (lp.b0, 0.0009446918438401619, 1e-12) && near (lp.a1, -1.911197067426073, 1e-12) && near (lp.a2, 0.9149758348014341, 1e-12),
           "gravity low-pass coefficients");
}

void testHilbertPower()
{
    std::printf ("Hilbert: power of a band-limited sinusoid, latency of a burst\n");

    for (double hz : { 150.0, 200.0, 250.0 })
    {
        for (float fs : { 30000.0f, 2500.0f })
        {
            AllPassHilbert h;
            double mn = 1e9, mx = 0.0;
            const int n = (int) fs; // 1 s
            for (int i = 0; i < n; i++)
            {
                double in, q;
                h.process (50.0 * std::sin (2.0 * PI * hz * i / fs), in, q);
                if (i > n / 2)
                {
                    mn = std::min (mn, in * in + q * q);
                    mx = std::max (mx, in * in + q * q);
                }
            }
            check (mn > 2500.0 * 0.98 && mx < 2500.0 * 1.02, fmt ("power of a 50 uV sinusoid at %.0f Hz flat to 2%% (fs %.0f)", hz, fs));
        }
    }

    // FIR transformers (Hilbert Win.): from 10 ms on, the power is flat across 150-250 Hz; shorter windows ripple (at 6 ms the
    // power swings between 0.63 and 1 of its value at 150 Hz, 0.85 at 200 Hz), which the help text says. Delay: half the length.
    for (double ms : { 10.0, 12.0 })
    {
        for (float fs : { 30000.0f, 2500.0f })
        {
            for (double hz : { 150.0, 200.0, 250.0 })
            {
                FirHilbert h;
                h.configure (ms, fs);
                double mn = 1e9, mx = 0.0;
                const int n = (int) fs;
                for (int i = 0; i < n; i++)
                {
                    double in, q;
                    h.process (50.0 * std::sin (2.0 * PI * hz * i / fs), in, q);
                    if (i > n / 2)
                    {
                        mn = std::min (mn, in * in + q * q);
                        mx = std::max (mx, in * in + q * q);
                    }
                }
                const double tol = ms >= 12.0 ? 0.02 : 0.05;
                check (mn > 2500.0 * (1.0 - tol) && mx < 2500.0 * (1.0 + tol),
                       fmt ("FIR %.0f ms: power flat at %.0f Hz", ms, hz) + fmt (" (fs %.0f, min/max %.3f)", fs, mn / 2500.0) + fmt ("/%.3f", mx / 2500.0));
                check (std::abs (h.getDelaySamples() - ms / 2000.0 * fs) <= 1.0, "FIR delay is half its length");
            }
        }
    }

    // The method switches transformer with hilbertMs
    {
        HilbertMethod iir, fir;
        DetectionParams p;
        p.sampleRate = 30000.0f;
        p.smoothingMs = 0.0;
        iir.setParams (p);
        iir.reset();
        p.hilbertMs = 12.0;
        fir.setParams (p);
        fir.reset();
        std::vector<float> x (30000), fi (30000), ff (30000);
        for (int i = 0; i < 30000; i++)
            x[(size_t) i] = (float) (10.0 * std::sin (2.0 * PI * 200.0 * i / 30000.0));
        iir.calibrate (x.data(), 30000, fi.data());
        fir.calibrate (x.data(), 30000, ff.data());
        // The first non-zero power comes at once from the IIR, half a window (180 samples) later from the FIR
        int firstIir = -1, firstFir = -1;
        for (int i = 0; i < 30000; i++)
        {
            if (firstIir < 0 && fi[(size_t) i] > 50.0f)
                firstIir = i;
            if (firstFir < 0 && ff[(size_t) i] > 50.0f)
                firstFir = i;
        }
        check (near (ff[20000], 100.0, 2.0) && near (fi[20000], 100.0, 2.0), "both transformers give the power");
        check (firstFir - firstIir > 120, fmt ("the 12 ms FIR responds later (%.0f vs %.0f samples)", firstFir, firstIir));
    }

    // A 200 Hz burst in noise: detected, and within a few ms of where its power crosses threshold
    const float fs = 30000.0f;
    std::mt19937 rng (3);
    std::normal_distribution<double> noise (0.0, 10.0);
    const int n = (int) (fs * 25.0);
    std::vector<float> x ((size_t) n);
    for (int i = 0; i < n; i++)
        x[(size_t) i] = (float) noise (rng);
    const int burstStart = (int) (fs * 23.0);
    for (int i = burstStart; i < burstStart + (int) (0.05 * fs); i++)
        x[(size_t) i] += (float) (60.0 * std::sin (2.0 * PI * 200.0 * (i - burstStart) / fs));

    RippleBandFilter filter;
    filter.configure (RippleBandFilter::Settings(), fs);
    filter.process (x.data(), x.data(), n);

    HilbertMethod m;
    DetectionParams p;
    p.sampleRate = fs;
    p.onsetSds = 5.0;
    p.minDurationMs = 0;
    p.smoothingMs = 4.0;
    m.setParams (p);
    m.reset();

    const int calib = (int) (fs * 20.0);
    m.calibrate (x.data(), calib, nullptr);
    m.finishCalibration();

    std::vector<DetectionEvent> events;
    m.process (x.data() + calib, n - calib, events, nullptr);

    // Power of white noise is skewed, so 5 SD of it is crossed now and then; take the onset on the burst
    int first = -1;
    for (const auto& e : events)
        if (e.state && first < 0 && calib + e.sampleIndex >= burstStart - (int) (0.005 * fs))
            first = calib + e.sampleIndex;
    check (first >= 0, "the burst is detected");
    const double latencyMs = (first - burstStart) / fs * 1000.0;
    std::printf ("  onset %.1f ms after the burst starts (filter + Hilbert + 4 ms smoothing)\n", latencyMs);
    check (first >= burstStart && latencyMs < 15.0, fmt ("onset within 15 ms of the burst start (%.1f ms)", latencyMs));
}

void testNoiseThreshold()
{
    std::printf ("noise veto: the noise channel's own threshold (Noise Std Dev)\n");

    const float fs = 30000.0f;
    std::mt19937 rng (7);
    std::normal_distribution<double> noise (0.0, 10.0);
    const int n = (int) (fs * 22.0);

    // A common-mode burst: a ripple-sized event on the signal, a smaller one (about 3 SD of the envelope) on the noise channel
    std::vector<float> sig ((size_t) n), nz ((size_t) n);
    for (int i = 0; i < n; i++)
    {
        sig[(size_t) i] = (float) noise (rng);
        nz[(size_t) i] = (float) noise (rng);
    }
    const int at = (int) (fs * 21.0);
    for (int i = at; i < at + (int) (0.04 * fs); i++)
    {
        const double ph = 2.0 * PI * 180.0 * (i - at) / fs;
        sig[(size_t) i] += (float) (80.0 * std::sin (ph));
        nz[(size_t) i] += (float) (15.0 * std::sin (ph));
    }

    for (double noiseSds : { 2.0, 8.0 })
    {
        DetectionParams p;
        p.sampleRate = fs;
        p.onsetSds = 5.0;
        p.minDurationMs = 2;

        EnvelopeMethod m;
        m.setParams (p);
        m.reset();
        NoiseVeto veto (std::make_unique<EnvelopeMethod>());
        veto.setParams (p, noiseSds);
        veto.reset();

        const int calib = (int) (fs * 20.0);
        m.calibrate (sig.data(), calib, nullptr);
        veto.calibrate (nz.data(), calib);
        m.finishCalibration();
        veto.finishCalibration();

        std::vector<DetectionEvent> events;
        m.process (sig.data() + calib, n - calib, events, nullptr);
        veto.process (nz.data() + calib, n - calib);

        int onsets = 0, vetoed = 0;
        for (const auto& e : events)
            if (e.state)
            {
                onsets++;
                vetoed += veto.vetoes (e.sampleIndex) ? 1 : 0;
            }
        check (onsets == 1, fmt ("one onset (noise SD %.0f): %.0f", noiseSds, onsets));
        if (noiseSds < 5.0)
            check (vetoed == 1, "a 3 SD common-mode burst on the noise channel vetoes at Noise Std Dev 2");
        else
            check (vetoed == 0, "but not at Noise Std Dev 8");
    }
}

void testAccelerometerVeto()
{
    std::printf ("accelerometer veto (ACC m/s2) against ephys_core.motion\n");

    // At rest, tilted on the head (gravity along (0.55, 0.81, 0.21)), shaken between 1 and 2 s, 100 Hz
    const int n = 400;
    std::vector<float> ax (n), ay (n), az (n);
    for (int i = 0; i < n; i++)
    {
        const double t = i / 100.0;
        ax[(size_t) i] = (float) (0.55 * 9.81);
        ay[(size_t) i] = (float) (0.81 * 9.81);
        az[(size_t) i] = (float) (0.21 * 9.81);
        if (i >= 100 && i < 200)
        {
            ax[(size_t) i] += (float) (3.0 * std::sin (2.0 * PI * 5.0 * t));
            az[(size_t) i] += (float) (2.0 * std::cos (2.0 * PI * 7.0 * t));
        }
    }

    AccelerometerVeto v;
    AccelerometerVeto::Settings s; // 1 Hz gravity, 500 ms, 1.2 m/s2, scale 1
    s.sampleRate = 100.0;
    v.configure (s);

    // ephys_core.motion.dynamic_acceleration (causal) + a trailing 0.5 s mean, from the same signal
    const std::pair<int, double> reference[] = {
        { 50, 0.0 }, { 99, 0.0 }, { 110, 0.5174445807459953 }, { 120, 1.0457801013163786 }, { 150, 2.510727021252639 }, { 199, 2.5102469418174165 }, { 220, 1.5774246084027055 }, { 249, 0.19844527100574852 }, { 260, 0.16982951275043262 }, { 300, 0.01659393854733594 }, { 399, 0.0003382105624916676 }
    };

    std::vector<double> score ((size_t) n);
    std::vector<bool> moving ((size_t) n);
    for (int i = 0; i < n; i++)
    {
        const float* axes[3] = { &ax[(size_t) i], &ay[(size_t) i], &az[(size_t) i] };
        score[(size_t) i] = v.process (axes, 3, 1);
        moving[(size_t) i] = v.isMoving();
    }
    for (auto [i, ref] : reference)
        check (near (score[(size_t) i], ref, 1e-4 + 1e-4 * ref), fmt ("score at sample %.0f: %.6f", i, score[(size_t) i]));

    // Not blocked at rest (gravity removed, whatever the tilt); blocked within ~0.2 s of shaking; released 0.5 s after
    check (! moving[99], "at rest: not blocked");
    int blockedAt = -1, releasedAt = -1;
    for (int i = 100; i < n; i++)
    {
        if (blockedAt < 0 && moving[(size_t) i])
            blockedAt = i;
        if (blockedAt >= 0 && releasedAt < 0 && ! moving[(size_t) i])
            releasedAt = i;
    }
    std::printf ("  blocked %d ms after shaking starts, released %d ms after it stops\n", (blockedAt - 100) * 10, (releasedAt - 200) * 10);
    check (blockedAt > 100 && blockedAt < 125, "blocked within 250 ms of shaking");
    check (releasedAt > 200 && releasedAt <= 250, "released within the 500 ms window after shaking stops");

    // A scale turns volts into m/s2: the same motion at 0.34 V/g with scale 9.81 / 0.34
    AccelerometerVeto volts;
    s.scale = 9.81 / 0.34;
    volts.configure (s);
    double last = 0.0;
    for (int i = 0; i < 160; i++)
    {
        const float x = ax[(size_t) i] * (float) (0.34 / 9.81), y = ay[(size_t) i] * (float) (0.34 / 9.81), z = az[(size_t) i] * (float) (0.34 / 9.81);
        const float* axes[3] = { &x, &y, &z };
        last = volts.process (axes, 3, 1);
    }
    check (near (last, score[159], 1e-3), "Acc. Scale converts volts to m/s2");
}

void testDecisionLog()
{
    std::printf ("decision log\n");

    DecisionLog log;
    log.prepare (2);
    log.add ({ 30000, 6.5, 1.2, 0.3, DecisionLog::NONE, true, true });
    log.add ({ 60000, 5.1, 3.4, DecisionLog::missing(), DecisionLog::NOISE, false, false });
    log.add ({ 90000, 5.0, DecisionLog::missing(), 2.0, DecisionLog::MOVEMENT, false, false }); // past the capacity
    check (log.getRecords().size() == 2 && log.getDropped() == 1, "records past the capacity are counted, not stored");

    const std::string path = "veto_tests_decisions.csv";
    check (log.writeCsv (path, 30000.0, "# test\n"), "CSV written");

    std::ifstream in (path);
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();
    check (text.find ("sample_number,time_s,decision,veto,ripple_z,noise_z,acc_mean_ms2,stim_sent") != std::string::npos, "CSV header");
    check (text.find ("30000,1.000000,fired,,6.500000,1.200000,0.300000,1") != std::string::npos, "fired row");
    check (text.find ("60000,2.000000,vetoed,noise,5.100000,3.400000,,0") != std::string::npos, "noise-vetoed row, missing acc left empty");
    check (DecisionLog::vetoName (DecisionLog::NOISE | DecisionLog::MOVEMENT) == "noise+movement", "both vetoes named");
    std::remove (path.c_str());
}

void testImmobileCalibration()
{
    std::printf ("calibration on immobility: stretches left out of the baseline add up\n");

    // Quiet (immobile) stretches at 10 uV RMS, moving ones at 100 uV, alternating about every second
    const float fs = 30000.0f;
    std::mt19937 rng (11);
    std::normal_distribution<double> noise (0.0, 1.0);
    const int block = 1024;

    for (const char* name : { "Envelope", "Hilbert" })
    {
        auto make = [&]() -> std::unique_ptr<DetectionMethod>
        {
            if (std::string (name) == "Hilbert")
                return std::make_unique<HilbertMethod>();
            return std::make_unique<EnvelopeMethod>();
        };
        auto gated = make(), quietOnly = make(), all = make();
        DetectionParams p;
        p.sampleRate = fs;
        for (auto* m : { gated.get(), quietOnly.get(), all.get() })
        {
            m->setParams (p);
            m->reset();
        }

        std::vector<float> x (block);
        for (int b = 0; b < 1200; b++)
        {
            const bool moving = (b / 30) % 2 == 1; // about 1 s stretches
            for (auto& v : x)
                v = (float) ((moving ? 100.0 : 10.0) * noise (rng));
            // As the plugin does: leave out about 100 ms after each moving stretch (the filters' tail)
            const bool guard = b >= 30 && (b / 30) % 2 == 0 && b % 30 < 3;
            gated->setCalibrationIncludes (! moving && ! guard);
            gated->calibrate (x.data(), block, nullptr);
            all->calibrate (x.data(), block, nullptr);
            if (! moving && ! guard)
                quietOnly->calibrate (x.data(), block, nullptr);
        }
        for (auto* m : { gated.get(), quietOnly.get(), all.get() })
            m->finishCalibration();

        // The gated baseline is the quiet one (quietOnly sees only the quiet blocks, from a fresh filter state), not the mixture
        const double ratio = gated->getBaselineMean() / quietOnly->getBaselineMean();
        std::printf ("  %-8s baseline mean: gated %.4g, quiet only %.4g, all samples %.4g\n", name, gated->getBaselineMean(), quietOnly->getBaselineMean(), all->getBaselineMean());
        check (ratio > 0.9 && ratio < 1.1, std::string (name) + ": the gated baseline matches the immobile one");
        check (all->getBaselineMean() > 3.0 * gated->getBaselineMean(), std::string (name) + ": and is far below the all-samples one");
    }
}
} // namespace

int main()
{
    testFilterMatchesScipy();
    testHilbertPower();
    testNoiseThreshold();
    testAccelerometerVeto();
    testDecisionLog();
    testImmobileCalibration();

    std::printf ("\n%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
