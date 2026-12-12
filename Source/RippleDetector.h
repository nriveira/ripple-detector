// v060422
#ifndef __RIPPLE_DETECTOR_H
#define __RIPPLE_DETECTOR_H

#include <ProcessorHeaders.h>
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdio.h>
#include <string>
#include <vector>

class RippleDetectorEditor;

/** Detection method used to build the ripple detection signal */
enum class DetectionMethod
{
    RMS = 0, //RMS over non-overlapping windows of rmsSamples samples
    HILBERT = 1 //Per-sample Hilbert envelope (magnitude of the analytic signal)
};

/**
    Running mean / standard deviation (Welford's algorithm).
    Used for calibration so that per-sample envelope statistics can be
    accumulated without storing every calibration sample.
*/
class RunningStats
{
public:
    void reset()
    {
        n = 0;
        mean = 0.0;
        m2 = 0.0;
    }

    void add (double x)
    {
        n++;
        double delta = x - mean;
        mean += delta / (double) n;
        m2 += delta * (x - mean);
    }

    int64 count() const { return n; }
    double getMean() const { return mean; }
    double getStdDev() const { return n > 1 ? std::sqrt (m2 / (double) (n - 1)) : 0.0; }

private:
    int64 n { 0 };
    double mean { 0.0 };
    double m2 { 0.0 };
};

/**
    Causal, low-latency Hilbert transformer built from two parallel chains of
    second-order all-pass sections (Olli Niemitalo's 90-degree phase difference
    network). The two outputs stay within about +/-0.7 degrees of quadrature from
    roughly 0.0003*fs to 0.45*fs, so the analytic-signal magnitude
    sqrt(I^2 + Q^2) is a per-sample amplitude envelope.

    Why IIR and not FIR: an FIR Hilbert transformer has a fixed delay of
    (N-1)/2 samples, and covering the ripple band (down to ~100 Hz) with
    2% amplitude accuracy takes about 5 ms of delay at any sampling rate
    (11 taps at 1 kHz, ~291 taps at 30 kHz). The all-pass pair has a group delay of
    roughly 1.3-1.9 ms across 150-250 Hz, at the cost of a slightly
    frequency-dependent (non-linear phase) delay, which does not matter for an
    amplitude envelope.
*/
class HilbertEnvelope
{
public:
    void reset()
    {
        for (int p = 0; p < 2; p++)
            for (int s = 0; s < numSections; s++)
                x1[p][s] = x2[p][s] = y1[p][s] = y2[p][s] = 0.0;
        delayedI = 0.0;
    }

    /** Process one sample and return the instantaneous envelope */
    double process (double x)
    {
        // Path 0 (in-phase), delayed by one extra sample
        double i = x;
        for (int s = 0; s < numSections; s++)
            i = section (0, s, i);
        double inPhase = delayedI;
        delayedI = i;

        // Path 1 (quadrature)
        double q = x;
        for (int s = 0; s < numSections; s++)
            q = section (1, s, q);

        return std::sqrt (inPhase * inPhase + q * q);
    }

private:
    static constexpr int numSections = 4;

    // a^2 coefficients of each all-pass section: out(t) = a^2 * (in(t) + out(t-2)) - in(t-2)
    static constexpr double coeffs[2][numSections] = {
        { 0.6923878 * 0.6923878, 0.9360654322959 * 0.9360654322959, 0.9882295226860 * 0.9882295226860, 0.9987488452737 * 0.9987488452737 },
        { 0.4021921162426 * 0.4021921162426, 0.8561710882420 * 0.8561710882420, 0.9722909545651 * 0.9722909545651, 0.9952884791278 * 0.9952884791278 }
    };

    double section (int path, int s, double in)
    {
        double out = coeffs[path][s] * (in + y2[path][s]) - x2[path][s];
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

class RippleDetectorSettings
{
public:
    /** Constructor -- sets default values **/
    RippleDetectorSettings();

    /** Destructor **/
    ~RippleDetectorSettings() {}

    /** Creates an event associated with ripple detection */
    TTLEventPtr createEvent (int64 outputLine, int64 sample_number, bool state);

    // Time-related variables
    int64 refractorySamplesRemaining { 0 }; //Samples left in the refractory period
    int64 ttlSamplesRemaining { 0 }; //Samples left before the ripple TTL is turned off

    // Interface corresponding parameters
    int rippleInputChannel; //Input channel
    int rippleOutputChannel; //Output TTL channel
    int movementInputChannel; //Movement detection channel
    int movementOutputChannel; //Movement detection output TTL channel
    DetectionMethod detectionMethod { DetectionMethod::HILBERT }; //RMS windows or per-sample Hilbert envelope
    double rippleSds; //Number of standard deviations above average to compose the amplitude threshold
    int timeThreshold; //Time threshold (milliseconds)
    unsigned int refractoryTime; //Refractory time in milliseconds
    int rmsSamples; //Number of samples in each buffer subdivision for calculating the RMS
    String movSwitch; //Movement detection switch (on/off)
    double movSds; //Number of standard deviations above average for EMG/ACC
    int minTimeWoMov; //Minimum time that EMG RMS must be below threshold to enable detection
    int minTimeWMov; //Minimum time that EMG RMS must be above threshold to disable detection

    // Internal auxiliary variables
    float sampleRate { 0.0f }; //Sample rate of this stream
    HilbertEnvelope hilbert; //Hilbert envelope filter state for the ripple channel
    RunningStats rippleCalibStats; //Calibration statistics of the ripple detection signal
    RunningStats movCalibStats; //Calibration statistics of the EMG/ACC RMS
    int numSamplesTimeThreshold; //Number of samples corresponding to time threshold according to the sample rate
    int minMovSamplesBelowThresh; //Number of samples corresponding to EMG/ACC minimum time below threshold to enable detection
    int minMovSamplesAboveThresh; //Number of samples corresponding to EMG minimum time above threshold to disable detection
    unsigned int counterAboveThresh; //Accumulate the number of samples when RMS values are above threshold
    int bufferSize; //Number of pre-allocated samples in each buffer
    int realNumberOfSamples; //Real number of samples in the buffer (usually lesser than buffer size, at least for File Reader tests)
    int pointsProcessed; //Total number of points processed during the calibration step
    int calibrationPoints; //Total number of points that defines the calibration duration
    unsigned int counterMovUpThresh; //Accumulate the number of samples when RMS values for EMG/ACC are above threshold
    unsigned int counterMovDownThresh; //Accumulate the number of samples when RMS values for EMG/ACC are below threshold
    //std::vector<int> auxChannelIndices;        			//Contains the indices of aux channels. Useful for movement detector when "ACCEL" is selected
    std::vector<int> movementChannels; //Holds the channels to be used for movement detection

    // RMS variables
    int rmsEndIdx; //The end index for RMS calculation windows
    double rmsMean; //Baseline mean of the detection signal (RMS or envelope)
    double rmsStdDev; //Baseline standard deviation of the detection signal (RMS or envelope)
    double movRmsMean; //Baseline RMS mean for EMG/ACC signal
    double movRmsStdDev; //Baseline RMS standard deviation for EMG signal
    double threshold; //Final threshold for ripple detection
    double movThreshold; //Final EMG/ACC threshold for movement detector

    // Event flags
    bool isCalibrating { true }; //Is in the calibration step
    bool pluginEnabled { true }; //Plugin is enabled to send TTL events
    bool onRefractoryTime { false }; //On refractory time (ripples cannot be detected during the refractory time)
    bool rippleDetected { false }; //Indicates that a ripple was detected
    bool flagTimeThreshold { false }; //Indicates that the time threshold was achieved
    bool movSwitchEnabled { false }; //EMG switching mechanism is enabled
    bool movChannChanged { false }; //User selected new EMG/ACC channel
    bool calibrate { false }; //Indicates the need to recalibrate
    bool flagMovMinTimeUp { false }; //Indicates that the minimum time of EMG/ACC above threshold was achieved
    bool flagMovMinTimeDown { false }; //Indicates that the minimum time of EMG/ACC below threshold was achieved
    bool accelerometerSelected { false }; //True when accelerometer is selected to movement detector

    // TTL event channel
    EventChannel* eventChannel;
};

class RippleDetector : public GenericProcessor
{
public:
    /** Constructor */
    RippleDetector();

    /** Destructor */
    ~RippleDetector() {}

    /** Creates the custom editor for this plugin */
    AudioProcessorEditor* createEditor() override;

    /** Creates and registers parameters */
    void registerParameters();

    /** Emits an event whenever a ripple is detected */
    void process (AudioBuffer<float>& buffer) override;

    /** Called when a processor needs to update its settings */
    void updateSettings() override;

    /** Called when a parameter is updated */
    void parameterValueChanged (Parameter* param) override;

    std::atomic<bool> shouldCalibrate { true };

private:
    RippleDetectorEditor* ed;

    StreamSettings<RippleDetectorSettings> settings;

    /** One value of a detection signal: the value, the sample offset in the block
        at which it becomes available, and how many samples it covers */
    struct DetectionStep
    {
        double value;
        int sampleOffset;
        int numSamples;
    };

    std::map<uint64, std::vector<DetectionStep>> rippleSteps;
    std::map<uint64, std::vector<DetectionStep>> movSteps;

    void startCalibration (uint64 streamId);

    // Ripple-specific functions
    void finishCalibration (uint64 streamId);
    void detectRipples (uint64 streamId);
    void evalMovement (uint64 streamId);

    double calculateRms (const float* data, int initIndex, int endIndexOpen);
    double calculateRms (const std::vector<float>& data, int initIndex, int endIndex);
    std::vector<float> calculateAccelMod (const float* axis[3], int numberOfSamples);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (RippleDetector);
};

#endif
