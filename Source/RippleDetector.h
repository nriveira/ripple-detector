#ifndef __RIPPLE_DETECTOR_H
#define __RIPPLE_DETECTOR_H

#include <ProcessorHeaders.h>
#include <array>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "DetectionMethods/AccelerometerVeto.h"
#include "DetectionMethods/CausalFilter.h"
#include "DetectionMethods/DecisionLog.h"
#include "DetectionMethods/DetectionMethod.h"
#include "DetectionMethods/DetectionMethodFactory.h"
#include "DetectionMethods/NoiseVeto.h"
#include "DetectionMethods/PulseEdgeDetector.h"
#include "FeatureFifo.h"
#include "LaserTrigger.h"
#include "StimLatencyMeter.h"
#include "TriggerLockout.h"

class RippleDetectorEditor;

class RippleDetectorSettings
{
public:
    /** Constructor -- sets default values **/
    RippleDetectorSettings();

    /** Destructor **/
    ~RippleDetectorSettings() {}

    /** Creates an event associated with ripple detection */
    TTLEventPtr createEvent (int64 outputLine, int64 sample_number, bool state);

    // --- Ripple detection ---
    // One instance of each method (RMS, Envelope, TKEO), so switching allocates nothing on the audio thread
    std::array<std::unique_ptr<DetectionMethod>, NUM_DETECTION_METHODS> methods;
    std::array<std::unique_ptr<NoiseVeto>, NUM_DETECTION_METHODS> noiseVetoes; // the same method on the noise channel
    std::atomic<int> methodRequested { 0 }; // "detect_method" (message thread)
    std::atomic<int> methodActive { 0 }; // the method in use (audio thread)
    DetectionMethod* method() const { return methods[(size_t) methodActive.load()].get(); }
    NoiseVeto* noiseVeto() const { return noiseVetoes[(size_t) methodActive.load()].get(); }
    DetectionParams params; // Parameters handed to the methods
    std::atomic<bool> paramsDirty { false }; // params changed and must be pushed to the methods
    std::vector<DetectionEvent> events; // Scratch buffer for events produced in the current block
    std::vector<float> featureScratch; // Feature values for the block
    std::vector<float> zScratch; // Z-scored feature values for the block
    std::vector<uint8_t> flagScratch; // Per-sample status flags for the block
    FeatureFifo viewerFifo; // Hands features to the viewer

    int rippleInputChannel { -1 }; // Global index of the ripple input channel, -1 for None (nothing is detected)

    // --- Detection on another stream's channel (e.g. the LFP stream's) ---
    // Ripple Input may name a channel of another stream. Detection then runs on that stream's samples at
    // its rate, and its TTL edges, latency and feature channels are mapped onto this stream's samples.
    struct ChannelChoice
    {
        uint16 streamId; // 0: this stream
        int globalIndex;
    };
    std::vector<ChannelChoice> rippleChoices; // per "ripple_input" entry (entry 0: None)
    uint16 rippleSourceStreamId { 0 }; // the stream detection runs on, 0 = this stream
    float detectionRate { 30000.0f }; // that stream's sample rate
    double toStreamRate { 1.0 }; // this stream's rate / detectionRate
    int rmsSamplesSetting { 128 }; // "rms_samples", in this stream's samples (the window keeps its duration)
    int blockStream { 0 }; // this block's samples on this stream ...
    int blockDetect { 0 }; // ... and on the detection stream
    std::array<std::vector<float>, 3> outputScratch; // feature channels at the detection rate, before mapping

    /** A sample of the detection stream's block, as a sample of this stream's block */
    int toStream (int i) const
    {
        if (blockDetect == blockStream || blockDetect <= 0)
            return i;
        return std::min (std::max (0, blockStream - 1), (int) ((int64) i * blockStream / blockDetect));
    }
    std::vector<float> silentScratch; // zeros standing in for the ripple channel when it is None

    // --- Noise channel veto ---
    int noiseInputChannel { -1 }; // Global index of the noise channel, -1 if none
    std::vector<float> noiseFeatureScratch; // Noise channel feature values for the block
    std::atomic<uint32_t> vetoedOnsets { 0 }; // Onsets suppressed by the noise channel this run
    double noiseSds { 2.0 }; // "noise_std": the noise channel's own onset threshold, in its baseline SDs
    static constexpr int NOISE_VETO = 0, NOISE_SUBTRACT = 1, NOISE_BOTH = 2;
    std::atomic<int> noiseMode { NOISE_VETO }; // "noise_mode": veto on it, subtract it from the ripple channel, or both
    bool noiseVetoesOnsets() const { return noiseMode.load() != NOISE_SUBTRACT; }
    bool noiseSubtracts() const { return noiseMode.load() != NOISE_VETO; }

    // --- In-plugin causal filter (ripple and noise channels, before the method) ---
    RippleBandFilter::Settings filterSettings; // "filter", "filt_lo", "filt_hi", "filt_order", "notch_hz" (message thread)
    RippleBandFilter::Settings filterPending; // handed to the audio thread with filterDirty
    SpinLock filterLock; // guards filterPending (its notch list is a vector)
    std::atomic<bool> filterDirty { true };
    RippleBandFilter rippleFilter; // audio thread
    RippleBandFilter noiseFilter;
    std::vector<float> rippleWork; // the ripple channel after subtraction / filtering
    std::vector<float> noiseWork; // the noise channel after filtering

    // --- Decision log: every candidate onset with the values each veto looked at ---
    DecisionLog decisions;
    std::atomic<uint32_t> movementBlockedOnsets { 0 }; // Onsets blocked by movement detection this run
    std::atomic<uint32_t> firedOnsets { 0 }; // Onsets that raised the ripple TTL this run

    // --- Stimulation latency ---
    int stimInputLine { -1 }; // Digital input line carrying the stimulus controller's trigger, -1 if none
    StimLatencyMeter latency; // Pairs ripple onsets with that line's rising edges
    int rippleOutputChannel { 0 }; // Output TTL line for ripple events
    bool rippleTtlHigh { false }; // True while the ripple TTL line is high
    int stimOutputLine { -1 }; // Output TTL line for stimuli (e.g. to Arduino Output), -1 if none
    bool stimOutputHigh { false }; // True while the stimulus TTL line is high
    int64 stimOutputEnd { 0 }; // Sample at which it falls

    // --- Feature output (derived continuous channels) ---
    bool featureOutputRequested { false }; // Value of the "feature_out" parameter
    bool featureOutputActive { false }; // Derived channels exist for this stream
    ContinuousChannel* featureChannel { nullptr }; // RIP_FEAT: the method's feature
    ContinuousChannel* thresholdChannel { nullptr }; // RIP_THR: baseline mean + x SD
    ContinuousChannel* eventChannelOut { nullptr }; // RIP_EVENT: threshold-height pulse while a ripple is detected

    // --- Test mode ---
    // Pulse (test): detect square test pulses on the Ripple Input channel, and respond as to a ripple (TTL, laser, latency)
    std::atomic<int> testModeRequested { 0 }; // from "detect_method": TEST_OFF or TEST_PULSE (message thread)
    int testModeActive { 0 }; // audio thread
    PulseEdgeDetector pulse;
    PulseEdgeDetector::Params pulseParams; // written by parameterValueChanged, handed over with testParamsDirty
    std::atomic<bool> testParamsDirty { false };
    bool testRestart { true }; // restart the detector at the next block (acquisition start, mode switch)
    std::vector<PulseEdgeDetector::Event> pulseEvents;
    std::atomic<uint32_t> testTriggered { 0 }; // responses this run
    std::atomic<float> pulseNoiseSd { 0.0f }; // Pulse: the detector's noise estimate and threshold, for the viewer
    std::atomic<float> pulseThreshold { 0.0f };
    std::atomic<uint32_t> pulseRejected { 0 };

    // --- Calibration ---
    bool isCalibrating { true }; // Is in the calibration step
    bool calibrate { false }; // Per-stream request to recalibrate
    int pointsProcessed { 0 }; // Samples processed during the current calibration
    int calibrationPoints { 0 }; // Samples that define the calibration duration
    std::atomic<float> calibrationProgress { 0.0f }; // 0..1 while calibrating, 1 afterwards (read by the UI)

    // --- Movement detection (EMG / accelerometer) ---
    String movSwitch { "OFF" }; // Movement detection mode (OFF / ACC / EMG)
    bool movSwitchEnabled { false }; // Movement gating is enabled
    bool movChannChanged { false }; // User selected new EMG/ACC channels
    std::vector<int> movementChannels; // Global indices of the channels used for movement detection (guarded by movLock)
    SpinLock movLock; // the message thread swaps movementChannels while the audio thread may be reading them
    uint16 movSourceStreamId { 0 }; // "mov_source": the stream the movement channels come from (0 = this stream)
    std::vector<int> movInputChannels; // "mov_input" (this stream), global indices

    // --- Movement view (the viewer's movement panel; shown whether or not movement gating is on) ---
    MovementFifo movFifo;
    StringArray movViewNames; // names of the traces in movFifo (message thread)
    float movViewRate { 0.0f }; // their rate after decimation, Hz (message thread)
    std::atomic<uint32_t> movViewVersion { 0 }; // changes whenever the traces change, so the viewer starts afresh
    int movDecimation { 1 }; // source samples per viewer sample
    int movDecimCount { 0 }; // audio thread: samples summed so far for the next viewer sample
    std::array<double, MovementFifo::MAX_TRACES> movDecimSum {};
    std::array<std::vector<float>, MovementFifo::MAX_TRACES> movViewScratch;
    int movementOutputChannel { 0 }; // Output TTL line for the movement-blocked state
    double movSds { 5.0 }; // SDs above the mean for the EMG/ACC threshold
    int minTimeWoMov { 5000 }; // Minimum immobility (ms) before detection is enabled again
    int minTimeWMov { 10 }; // Minimum movement (ms) before detection is disabled
    int minMovSamplesBelowThresh { 0 }; // minTimeWoMov in samples
    int minMovSamplesAboveThresh { 0 }; // minTimeWMov in samples
    unsigned int counterMovUpThresh { 0 }; // Samples with movement RMS above threshold
    unsigned int counterMovDownThresh { 0 }; // Samples with movement RMS below threshold
    bool flagMovMinTimeUp { false }; // Minimum movement time reached
    bool flagMovMinTimeDown { false }; // Minimum immobility time reached
    bool pluginEnabled { true }; // Ripple TTLs are allowed (no movement)

    BaselineStats movBaseline; // Movement RMS statistics from calibration
    std::vector<double> movRmsValues; // Movement RMS per window in the current block
    std::vector<int> movRmsNumSamples; // Window lengths matching movRmsValues
    std::vector<float> accMagnitude; // Scratch buffer for the acceleration magnitude

    double getMovThreshold() const { return movBaseline.getMean() + movSds * movBaseline.getStd(); }

    // --- ACC m/s2: absolute accelerometer veto (gravity removed, mean over a trailing window) ---
    bool accAbsolute { false }; // Mov. Detect is "ACC m/s2"
    AccelerometerVeto accVeto; // audio thread
    AccelerometerVeto::Settings accSettings; // "acc_thresh", "acc_window", "acc_scale" (message thread)
    std::atomic<bool> accDirty { true };
    std::atomic<float> accScore { 0.0f }; // the last score, m/s^2 (for the log and the viewer)
    bool movedInBlock { false }; // the veto was blocking at some point of the current block (audio thread)
    int64 calibGuardSamples { 0 }; // samples still left out after the last moving block (Calibrate On Immobility)

    // --- Calibration on immobility ---
    bool calibImmobile { false }; // "calib_on": Immobility (only applies with Mov. Detect ACC m/s2); default Fixed interval
    bool calibGated() const { return calibImmobile && accAbsolute && movSwitchEnabled; }
    int64 calibElapsed { 0 }; // detection-stream samples since the calibration started, used or not
    std::atomic<float> calibUsedSeconds { 0.0f }; // immobile time added to the baseline so far
    std::atomic<float> calibElapsedSeconds { 0.0f }; // time since the calibration started

    // TTL event channel
    EventChannel* eventChannel { nullptr };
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

    /** Clears the per-run noise veto counts */
    bool startAcquisition() override;

    /** Logs the noise veto counts and the laser trigger counts and request-to-reply times */
    bool stopAcquisition() override;

    /** Calibration progress of a stream: 0..1 while calibrating, 1 when done, -1 if the stream is unknown */
    float getCalibrationProgress (uint16 streamId);

    /** True while the stream is estimating its baseline */
    bool isCalibrating (uint16 streamId);

    /** True if the stream calibrates on immobile stretches only; the immobile and the elapsed time so far (s) */
    bool isCalibrationGated (uint16 streamId);
    float getCalibrationUsedSeconds (uint16 streamId);
    float getCalibrationElapsedSeconds (uint16 streamId);

    /** Baseline statistics of a stream (0 if unknown or still calibrating) */
    double getBaselineMean (uint16 streamId);
    double getBaselineStd (uint16 streamId);

    /** False when the stream's Ripple Input is None */
    bool hasRippleInput (uint16 streamId);

    /** The rate detection runs at for a stream (its Ripple Input's stream's), and that stream's name */
    float getDetectionRate (uint16 streamId);
    String getDetectionStreamName (uint16 streamId);

    /** True if the stream has a noise channel selected */
    bool hasNoiseChannel (uint16 streamId);

    /** Baseline statistics of the stream's noise channel (0 if none or still calibrating) */
    double getNoiseBaselineMean (uint16 streamId);
    double getNoiseBaselineStd (uint16 streamId);

    /** Ripple onsets vetoed by the noise channel since acquisition started */
    uint32_t getVetoedOnsets (uint16 streamId);

    /** Ripple onsets blocked by movement detection, and onsets that fired, since acquisition started */
    uint32_t getMovementBlockedOnsets (uint16 streamId);
    uint32_t getFiredOnsets (uint16 streamId);

    /** True while Mov. Detect is ACC m/s2, and its current score (m/s^2) and threshold */
    bool isAccAbsolute (uint16 streamId);
    float getAccScore (uint16 streamId);
    double getAccThreshold (uint16 streamId);

    /** A description of the in-plugin filter ("Off", or the band and notches) */
    String getFilterDescription (uint16 streamId);

    /** Digital input line of the stimulus trigger (-1 if none), and the latency measured against it this run */
    int getStimInputLine (uint16 streamId);
    StimLatencyMeter::Stats getLatencyStats (uint16 streamId);

    /** Pairs the stimulus controller's hardware trigger with the ripple onsets */
    void handleTTLEvent (TTLEventPtr event) override;

    /** Test modes, from "detect_method" */
    static constexpr int TEST_OFF = 0; // ripple detection (RMS, Envelope or TKEO)
    static constexpr int TEST_PULSE = 1; // Pulse (test)

    /** The stream's test mode: TEST_OFF or TEST_PULSE */
    int getTestMode (uint16 streamId);

    /** The stream's ripple detection method ("RMS", "Envelope" or "TKEO"), as chosen in Detect */
    String getMethodName (uint16 streamId);

    struct TestStats
    {
        uint32_t triggered; // responses this run
        double minStepUv; // Pulse: Min Step
        double thresholdSds; // Pulse: Pulse SDs
        double minWidthMs; // Pulse: Min Width
        double lockoutMs; // Pulse: Lockout
        float noiseSdUv; // Pulse: the channel's noise SD estimate now
        float thresholdNowUv; // Pulse: the threshold it gives (0 before the first estimate)
        uint32_t rejected; // Pulse: crossings shorter than Min Width
    };

    /** The pulse test mode's settings and counts for a stream */
    TestStats getTestStats (uint16 streamId);

    /** The movement panel's traces for a stream: their names (empty if none), rate and version */
    struct MovementView
    {
        StringArray names;
        float rate { 0.0f };
        uint32_t version { 0 };
        String sourceName; // the stream they come from
        bool gating { false }; // Mov. Detect is on, so they also block ripple detection
    };
    MovementView getMovementView (uint16 streamId);
    MovementFifo* getMovementFifo (uint16 streamId);

    /** The movement channels the Mov. Axes pop-up offers (the Mov. Source stream's), and the chosen names */
    StringArray getMovementSourceChannelNames (uint16 streamId);
    StringArray getMovementAxes (uint16 streamId);
    void setMovementAxes (uint16 streamId, const StringArray& names);

    /** Separator of the names in "mov_channels" */
    static constexpr const char* AXES_SEPARATOR = ",";

    /** Returns the viewer queue for a stream, or nullptr if the stream is unknown */
    FeatureFifo* getFeatureFifo (uint16 streamId);

    /** Returns the parameters currently applied to a stream's methods, or nullptr */
    const DetectionParams* getStreamParams (uint16 streamId);

    std::atomic<bool> shouldCalibrate { true };

    /** The laser trigger, for the editor's TEST button and the viewer's statistics */
    LaserTrigger& getLaserTrigger() { return laserTrigger; }
    const LaserTrigger& getLaserTrigger() const { return laserTrigger; }

    /** Stim. Output: TTL pulses sent, and those dropped in the stimulation lockout */
    uint32_t getStimOutputSent() const { return stimOutputSent; }
    uint32_t getStimOutputSuppressed() const { return stimOutputLockout.getSuppressed(); }

private:
    StreamSettings<RippleDetectorSettings> settings;

    // True while updateSettings() runs. The editor must not be refreshed then: the
    // streams are being rebuilt, and the GUI refreshes the editor and viewer itself
    // once the update is complete (GenericEditor::update).
    bool updatingSettings { false };

    /** Fires the laser through the LaserDriver Pi's web API on every ripple onset (all streams) */
    LaserTrigger laserTrigger;

    /** One stimulus per event on Stim. Output, whichever stream asks; apart from the laser's, which runs only while it is on */
    TriggerLockout stimOutputLockout;
    std::atomic<uint32_t> stimOutputSent { 0 };
    std::atomic<float> stimOutputWidthMs { 50.0f };

    /** Applies Stim. Lockout to the laser trigger and Stim. Output */
    void setStimLockoutMs (float ms);

    /** Applies the laser_* parameters to laserTrigger; the destination only if it changed */
    void configureLaserTrigger (bool destinationChanged);

    /** Marks the current parameter values to be pushed to the stream's method */
    void applyParams (uint16 streamId);

    /** Streams that emitted an onset in the current process() call (for relayOnsets) */
    std::vector<uint16> firedStreams;

    /** Registers this call's onsets on every other stream with a Stim. Input line, on that stream's clock */
    void relayOnsets();

    /** Asks the editor to refresh its custom controls */
    void refreshEditor();

    /** Fills a channel drop-down ("noise_channel") with the channel names of 'source' (this
        stream's when null), optionally after "None", keeping the chosen channel by name */
    void setChannelChoices (const DataStream* stream, const String& paramName, bool withNone, const DataStream* source = nullptr);

    /** Fills "ripple_input": None, this stream's channels, then the other streams' electrode channels */
    void setRippleChoices (const DataStream* stream);

    /** Applies the detection stream's rate (after Ripple Input or RMS Samples changed) */
    void updateDetectionRate (uint16 streamId);

    /** Replaces a drop-down's entries, keeping the chosen entry by name (entry 0 stays put if it is a fixed choice) */
    static void setChoicesKeepingName (CategoricalParameter* param, const Array<String>& choices, bool firstIsFixed);

    /** Fills "mov_source" with the other streams' names */
    void setMovementSourceChoices (const DataStream* stream);

    /** Sets movementChannels from Mov. Input (this stream) or Mov. Axes (another stream), and the movement view */
    void updateMovementChannels (uint16 streamId);

    /** Hands the block's movement channels, decimated, to the viewer's movement panel */
    void publishMovement (uint16 streamId, AudioBuffer<float>& buffer);

    /** Fills the viewer queue with silence and no flags (Ripple Input None) */
    void publishSilence (uint16 streamId, int numSamples);

    /** Adds the derived feature / threshold channels to a stream */
    void addFeatureChannels (DataStream* stream);

    /** Runs the method on the ripple channel, applies the noise veto and emits the events */
    void processRipples (uint16 streamId, const float* rippleData, const float* noiseData, int numSamples, int64 firstSample, float* featureOut, float* eventOut);

    /** Pulse (test): responds to detected test pulses with the same outputs as a ripple */
    void processTestTrigger (uint16 streamId, const float* data, int numSamples, int64 firstSample,
                             float* featureOut, float* thresholdOut, float* eventOut);

    /** Z-scores the block's features and hands them, with the raw ripple channel, to the viewer queue */
    void publishFeatures (uint16 streamId, const float* rippleData, const float* noiseData, int numSamples);

    /** Computes movement RMS windows for one block and updates pluginEnabled */
    void processMovement (uint16 streamId, AudioBuffer<float>& buffer, int numSamples, int64 firstSample);

    /** Emits a ripple TTL edge, tracking the line state; for a rising edge, returns whether a stimulus
        (laser trigger or Stim. Output pulse) went out rather than being dropped in Stim. Lockout */
    bool setRippleTtl (uint16 streamId, bool state, int sampleIndex, int64 firstSample);

    /** ACC m/s2: runs the accelerometer veto over the block's movement samples and blocks / unblocks detection */
    void processAccelerometerVeto (uint16 streamId, AudioBuffer<float>& buffer, int sourceSamples, double toThisStream, int numSamples, int64 firstSample);

    /** Writes each stream's decision log as CSV beside the recording (stopAcquisition) */
    void writeDecisionLogs();

    /** Logs the baseline statistics after calibration */
    void logCalibration (uint16 streamId);

    void evalMovement (uint16 streamId, int64 firstSample, int numSamples);

    static double calculateRms (const float* data, int initIndex, int endIndex);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (RippleDetector);
};

#endif
