#ifndef __RIPPLE_ACCELEROMETER_VETO_H
#define __RIPPLE_ACCELEROMETER_VETO_H

#include "CausalFilter.h"

#include <algorithm>
#include <cmath>
#include <vector>

/**
    Movement veto from a head accelerometer in physical units, the online form of
    ephys_core.motion.movement_gate (causal):

      1. gravity = a causal 2nd-order Butterworth low-pass (1 Hz) of each axis, started at rest on the
         first sample so the first second is not a false transient;
      2. dynamic acceleration = |acc - gravity| over the axes, per sample (independent of how the sensor
         sits on the head);
      3. score = its mean over the last 'windowMs' (a trailing moving average);
      4. ripples are blocked while score >= threshold (m/s^2).

    On the 1210 hand-labelled ripples, 1.2 m/s^2 over 0.5 s raised the share of real ripples among the
    detections from 13 % to 46 %. 'scale' converts the input to m/s^2: 1 for the GLANCE IMU stream's
    ACC_X/Y/Z (already m/s^2), 9.81 / (V per g) for an analog accelerometer recorded in volts.

    No calibration: the threshold is absolute, so the veto works from the first sample.
*/
class AccelerometerVeto
{
public:
    struct Settings
    {
        double sampleRate { 100.0 };
        double gravityHz { 1.0 };
        double windowMs { 500.0 };
        double threshold { 1.2 }; // m/s^2
        double scale { 1.0 }; // input units to m/s^2
    };

    void configure (const Settings& s)
    {
        settings = s;
        const double fc = std::min (s.gravityHz, 0.45 * s.sampleRate);
        prototype = CausalFilterDesign::butterworthLowpass2 (fc, s.sampleRate);
        window = std::max (1, (int) std::lround (s.windowMs / 1000.0 * s.sampleRate));
        reset();
    }

    void reset()
    {
        ring.assign ((size_t) window, 0.0);
        ringIndex = 0;
        ringFill = 0;
        ringSum = 0.0;
        started = false;
        score = 0.0;
        gravity.clear();
    }

    /** Processes numSamples samples of numAxes axes; returns the score after the last one */
    double process (const float* const* axes, int numAxes, int numSamples)
    {
        if ((int) gravity.size() != numAxes)
        {
            gravity.assign ((size_t) numAxes, prototype);
            started = false;
        }

        for (int i = 0; i < numSamples; i++)
        {
            double sq = 0.0;
            for (int a = 0; a < numAxes; a++)
            {
                const double x = (double) axes[a][i] * settings.scale;
                if (! started)
                    gravity[(size_t) a].settleAt (x);
                const double d = x - gravity[(size_t) a].process (x);
                sq += d * d;
            }
            started = true;
            push (std::sqrt (sq));
        }
        return score;
    }

    /** Mean dynamic acceleration over the last window, m/s^2 (0 before any sample) */
    double getScore() const { return score; }

    bool isMoving() const { return score >= settings.threshold; }

    const Settings& getSettings() const { return settings; }

private:
    void push (double value)
    {
        ringSum -= ring[(size_t) ringIndex];
        ring[(size_t) ringIndex] = value;
        ringSum += value;
        ringIndex = (ringIndex + 1) % window;
        ringFill = std::min (ringFill + 1, window);
        score = ringSum / (double) ringFill;
    }

    Settings settings;
    Biquad prototype;
    std::vector<Biquad> gravity;
    std::vector<double> ring { 0.0 };
    int window { 1 };
    int ringIndex { 0 };
    int ringFill { 0 };
    double ringSum { 0.0 };
    bool started { false };
    double score { 0.0 };
};

#endif
