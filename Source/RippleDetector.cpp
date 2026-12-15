#include "RippleDetector.h"
#include "RippleDetectorEditor.h"

#define CALIBRATION_DURATION_SECONDS 20
#define VIEWER_FIFO_SECONDS 4.0f
#define LATENCY_TIMEOUT_SECONDS 0.5 // an onset's stimulus must arrive within this long
#define CALIBRATION_GUARD_SECONDS 0.1 // Calibrate On Immobility: left out after each moving block
#define DECISION_LOG_CAPACITY 200000 // candidate onsets logged per stream and run (about 5 MB)
#define MAX_NOISE_CHOICES 1024 // channels a saved noise-channel choice can refer to (see registerParameters)

RippleDetectorSettings::RippleDetectorSettings()
{
}

TTLEventPtr RippleDetectorSettings::createEvent (int64 outputLine, int64 sample_number, bool state)
{
    return TTLEvent::createTTLEvent (
        eventChannel,
        sample_number,
        outputLine,
        state);
}

RippleDetector::RippleDetector() : GenericProcessor ("Ripple Detector")
{
}

void RippleDetector::registerParameters()
{
    /* Ripple Detection Settings */

    // The ripple and noise channels are drop-downs of the stream's channel names, so the choice
    // is made by name even when a Channel Map upstream has reordered the channels (a channel
    // selector shows positions). The placeholder lists are replaced by the channel names in
    // updateSettings(); they only need to be long enough for a saved choice to survive loading
    // a configuration. setChannelChoices() keeps each choice on the same channel name.
    // Ripple Input's first entry is "None": nothing is detected on the stream (e.g. a headstage IMU
    // stream). It is saved as "ripple_input"; the earlier
    // "ripple_channel" had no "None", so its saved positions would now point one channel too early.
    {
        Array<String> choices { "None" };
        for (int i = 1; i <= MAX_NOISE_CHOICES; i++)
            choices.add (String (i));

        addCategoricalParameter (
            Parameter::STREAM_SCOPE,
            "ripple_input",
            "Ripple Input",
            "Continuous input channel on which ripples are detected, by channel name (in Pulse (test), the channel carrying \
the test pulses). Defaults to the stream's first channel. The list also offers the other streams' electrode channels, \
e.g. the LFP stream's (\"LFPStream: LFP_A_CH1\"): detection then runs on that stream at its rate, and the output TTL, \
the latency and the feature channels stay on this stream. None: nothing is detected on this stream (no TTL, no laser \
trigger). Locked during acquisition.",
            choices,
            1,
            true);
    }

    // The noise channel's first entry is "None" (the default): a channel selector would pre-select
    // the stream's first channel and turn the veto on by default.
    {
        Array<String> choices { "None" };
        for (int i = 1; i <= MAX_NOISE_CHOICES; i++)
            choices.add (String (i));

        addCategoricalParameter (
            Parameter::STREAM_SCOPE,
            "noise_channel",
            "Noise Input",
            "Optional channel that should not carry ripples. None (default): detection uses the ripple channel alone. \
Otherwise the noise channel is judged with the same method and settings against its own baseline, and a ripple onset is \
suppressed (no TTL, no laser trigger) when the noise channel is in an event at the same time (with RMS, in the same window).",
            choices,
            0);
    }

    addFloatParameter (
        Parameter::STREAM_SCOPE,
        "noise_std",
        "Noise Std Dev",
        "Onset threshold of the noise channel, in its own baseline SDs: an onset is vetoed when the noise channel's feature is \
above its mean + this many SDs at the onset's sample. Lower than the ripple threshold on purpose (default 2, as in \
ephys_core.causal_swr): a channel that should not see ripples vetoes on common-mode bursts well below a ripple's size.",
        "SD",
        2,
        0.1,
        100,
        0.1);

    addCategoricalParameter (
        Parameter::STREAM_SCOPE,
        "noise_mode",
        "Noise Use",
        "What the noise channel does. Veto: an onset is suppressed when the noise channel is above Noise Std Dev at the same \
sample. Subtract: the noise channel is subtracted from the ripple channel before filtering and detection (re-referencing \
to a cortical contact), with no veto. Both: subtract, and veto on the noise channel too. Changing it recalibrates.",
        { "Veto", "Subtract", "Both" },
        0);

    /* In-plugin causal filter, applied to the ripple and noise channels before the method */
    addCategoricalParameter (
        Parameter::STREAM_SCOPE,
        "filter",
        "Filter",
        "Causal filter applied inside the plugin to the ripple and noise channels before detection. Off: the input is used as \
it arrives (band-pass it upstream). Notch: only the notches (Notch Hz), for an input already band-passed upstream by a \
filter without them. Band+Notch: the notches, then a Butterworth band-pass Filt. Low to Filt. High of order Filt. Order. \
Every filter adds delay: order 2 with notches at 180 and 240 Hz delays a 200 Hz ripple by about 6 ms, order 4 by about \
10 ms (16 ms at 160 Hz). Changing it recalibrates.",
        { "Off", "Notch", "Band+Notch" },
        0);

    addFloatParameter (Parameter::STREAM_SCOPE, "filt_lo", "Filt. Low", "Low edge of the in-plugin band-pass (Filter: Band+Notch)", "Hz", 150, 1, 10000, 1);
    addFloatParameter (Parameter::STREAM_SCOPE, "filt_hi", "Filt. High", "High edge of the in-plugin band-pass (Filter: Band+Notch)", "Hz", 250, 2, 10000, 1);
    addIntParameter (Parameter::STREAM_SCOPE, "filt_order", "Filt. Order", "Butterworth order of the in-plugin band-pass (each band edge rolls off at 6 dB/octave per order). Higher is \
sharper and slower: see Filter.",
                     2,
                     1,
                     6);
    addStringParameter (Parameter::STREAM_SCOPE, "notch_hz", "Notch Hz", "Notch frequencies of the in-plugin filter, comma-separated (Q 30, about 6 Hz wide at 180 Hz). Default: the \
3rd and 4th mains harmonics inside the ripple band, 180 and 240 Hz (use 150, 200, 250 on 50 Hz mains). Empty: no notches.",
                        "180, 240");

    addTtlLineParameter (
        Parameter::STREAM_SCOPE,
        "Ripple_Out",
        "Ripple Output",
        "TTL line on which output events will be triggered",
        16);

    addTtlLineParameter (
        Parameter::STREAM_SCOPE,
        "stim_in",
        "Stim. Input",
        "Digital input line on which the acquisition board records the stimulus controller's trigger. Each ripple onset is \
paired with the next rising edge on this line within 500 ms, and the difference is reported as the stimulation latency: \
everything from the samples reaching the computer to the controller's trigger (detection, GUI buffering, network, \
controller), excluding the headstage-to-board and stimulator latencies.",
        16,
        false,
        true);

    // The laser trigger as a TTL, for a stimulus downstream in the chain such as Arduino Output
    addTtlLineParameter (
        Parameter::STREAM_SCOPE,
        "stim_out",
        "Stim. Output",
        "TTL line that goes high once per stimulus, for a plugin after this one that drives a stimulus, such as Arduino Output \
(set its Input line to this line). It rises where a laser trigger is sent, whether or not Laser Trigger is on, so it needs no \
LaserHAT, is limited by Stim. Lockout and stays high for Stim. Width. Use a line that nothing else in the stream uses. None: off.",
        16,
        false,
        true,
        true);
    getStreamParameter ("stim_out")->currentValue = -1; // None; a TTL line parameter starts on line 1

    /* Detection method, or the pulse test mode. Saved as "detect_method": the earlier "detect_mode"
       (Ripple / Pulse (test) / Periodic (test)) had other entries at the same positions. */
    {
        Array<String> choices = getDetectionMethodNames();
        choices.add ("Pulse (test)");

        addCategoricalParameter (
            Parameter::STREAM_SCOPE,
            "detect_method",
            "Detect",
            "How ripples are detected. RMS: the RMS of each window of RMS Samples above threshold for Time Thresh., a TTL \
one window long (the original algorithm). Envelope: the rectified signal smoothed over Smoothing, with an onset (Onset Std \
Dev) and an offset (Offset Std Dev) threshold, a TTL for the ripple's duration (at most Max Duration). TKEO: as Envelope, \
on the Teager-Kaiser energy x[n]^2 - x[n-1] x[n+1], which favours higher frequencies. Hilbert: as Envelope, on the \
Hilbert power I^2 + Q^2 from a low-latency all-pass Hilbert transformer (about 1.5 ms), the online form of the detector \
the 1210 labels were scored with; keep Smoothing under 8 ms. Each method has its own baseline, so \
switching recalibrates the stream. Pulse (test): detect the leading edge of square test pulses on the Ripple Input channel \
(from a File Reader recording, or played into saline) and respond exactly as to a ripple (Ripple Output TTL, laser trigger, \
stimulation latency); it bypasses the noise veto and movement gating.",
            choices,
            0);
    }

    addFloatParameter (
        Parameter::STREAM_SCOPE,
        "pulse_sds",
        "Pulse SDs",
        "Pulse (test) mode: a rising edge must climb this many noise SDs above the channel's running baseline. The noise SD \
is estimated continuously from the channel (pulses excluded), so the threshold follows the signal's noise level. The \
threshold used is the larger of this and Min Step.",
        "SD",
        8,
        0,
        1000,
        0.5);

    // Saved as "pulse_thresh", the earlier fixed threshold, which this floor replaces
    addFloatParameter (
        Parameter::STREAM_SCOPE,
        "pulse_thresh",
        "Min Step",
        "Pulse (test) mode: a rising edge must also climb at least this far above the baseline, in the channel's units (uV for \
headstage channels), so a very quiet signal does not respond to tiny steps. 0: the noise threshold alone.",
        "uV",
        100,
        0,
        1000000,
        10);

    addFloatParameter (
        Parameter::STREAM_SCOPE,
        "pulse_width",
        "Min Width",
        "Pulse (test) mode: the signal must stay above the threshold this long (75% of the samples) to count as a pulse, so \
spikes and short bursts of noise are ignored. Keep it shorter than the test pulses (1 ms in the test recording); the \
response is decided this long after the edge, while the latency is still measured from the edge.",
        "ms",
        0.3,
        0,
        100,
        0.1);

    addFloatParameter (
        Parameter::STREAM_SCOPE,
        "pulse_lockout",
        "Lockout",
        "Pulse (test) mode: no new pulse is detected for this long after one, so the pulse's falling edge, the undershoot of \
an AC-coupled source and the stimulation's own artefact are not detected as pulses. Keep it longer than the test pulses and \
shorter than the gap between them.",
        "ms",
        1000,
        0,
        60000,
        10);

    addFloatParameter (
        Parameter::STREAM_SCOPE,
        "ripple_std",
        "Onset Std Dev",
        "Number of baseline standard deviations above the mean that defines the detection (onset) threshold",
        "",
        5, //default
        0, //min
        9999, //max
        1 //step
    );

    addFloatParameter (
        Parameter::STREAM_SCOPE,
        "time_thresh",
        "Time Thresh.",
        "Minimum period (in ms) during which the signal must be above the onset threshold for a ripple to be detected.",
        "ms",
        10,
        0,
        9999,
        1);

    addFloatParameter (
        Parameter::STREAM_SCOPE,
        "refr_time",
        "Refrac. Time",
        "The period (in ms) after each detection event in which new ripples cannot be detected.",
        "ms",
        140,
        0,
        999999,
        1);

    addFloatParameter (
        Parameter::STREAM_SCOPE,
        "rms_samples",
        "RMS Samples",
        "Number of samples in each RMS window (used by the RMS method and by movement detection)",
        "",
        128,
        1,
        2048,
        1);

    /* Envelope / TKEO settings (the names are those of the earlier method drop-down's) */
    addFloatParameter (
        Parameter::STREAM_SCOPE,
        "smooth_ms",
        "Smoothing",
        "Envelope, TKEO and Hilbert: length of the moving average applied to the rectified signal, the energy or the \
Hilbert power. Longer is steadier but responds later (by half its length).",
        "ms",
        5,
        0,
        1000,
        0.5);

    addFloatParameter (
        Parameter::STREAM_SCOPE,
        "hilbert_ms",
        "Hilbert Win.",
        "Hilbert: length of the Hilbert transformer. 0 (default): the low-latency all-pass IIR transformer, about 1.5 ms of \
delay across 150-250 Hz. A length in ms: an FIR Hilbert transformer of that length (Hamming-windowed; ephys_core.causal_swr \
uses 12 ms), which delays the onset by half its length. From 10 ms on its power is flat across 150-250 Hz; shorter \
windows ripple (at 6 ms the power of a 150 Hz ripple swings between 63 and 100 %), so for low latency use 0. Changing it \
recalibrates.",
        "ms",
        0,
        0,
        100,
        0.5);

    addFloatParameter (
        Parameter::STREAM_SCOPE,
        "ripple_std_off",
        "Offset Std Dev",
        "Envelope and TKEO: an event ends when the feature falls below the baseline mean + this many SDs. Never above Onset \
Std Dev.",
        "",
        2,
        0,
        9999,
        0.5);

    addIntParameter (
        Parameter::STREAM_SCOPE,
        "max_dur",
        "Max Duration",
        "Envelope and TKEO: the TTL is forced low after this many ms, however long the event lasts. 0: no limit.",
        0,
        0,
        999999);

    /* Feature output */
    addBooleanParameter (
        Parameter::STREAM_SCOPE,
        "feature_out",
        "Feature Output",
        "Adds three continuous channels to the stream: the detection method's feature (RIP_FEAT), the detection threshold \
(RIP_THR = baseline mean + Onset Std Dev x SD) and a pulse at threshold height while a ripple is detected (RIP_EVENT). \
Useful for the LFP Viewer and for recording; the built-in viewer does not need this.",
        false,
        true); // changing this rebuilds the signal chain, so lock it during acquisition

    /* Baseline settings */
    addCategoricalParameter (
        Parameter::STREAM_SCOPE,
        "baseline",
        "Baseline",
        "Fixed: baseline mean and SD are computed once during calibration. \
Adaptive: after calibration, the baseline keeps tracking the signal outside of detected events with the time constant below.",
        { "Fixed", "Adaptive" },
        0);

    addFloatParameter (
        Parameter::STREAM_SCOPE,
        "adapt_tau",
        "Adapt Tau",
        "Time constant (in s) of the adaptive baseline",
        "s",
        60,
        1,
        99999,
        1);

    /* Closed-loop laser trigger (LaserDriver Pi: UDP trigger port, or the web API) */
    addBooleanParameter (
        Parameter::PROCESSOR_SCOPE,
        "laser_trigger",
        "Laser Trigger",
        "Fires the laser on every ripple onset through the LaserDriver Pi, from the same block as the TTL event.",
        false);

    addCategoricalParameter (
        Parameter::PROCESSOR_SCOPE,
        "laser_transport",
        "Laser Via",
        "UDP: a datagram to laserhat-brokerd's trigger port, sent directly from the processing thread and acknowledged \
with the Pi's own receive-to-edge time. HTTP: POST /api/trigger_gpio to the Pi's web GUI, for a Pi without the UDP listener.",
        { "UDP", "HTTP" },
        0,
        true);

    addStringParameter (
        Parameter::PROCESSOR_SCOPE,
        "laser_host",
        "Laser Host",
        "Numeric IPv4 address of the LaserDriver Pi",
        "192.168.17.10",
        true);

    addIntParameter (
        Parameter::PROCESSOR_SCOPE,
        "laser_udp_port",
        "Port",
        "UDP trigger port of laserhat-brokerd on the LaserDriver Pi (--udp)",
        LaserTriggerUdp::DEFAULT_PORT,
        1,
        65535,
        true);

    addIntParameter (
        Parameter::PROCESSOR_SCOPE,
        "laser_port",
        "Port",
        "Port of the LaserDriver Pi's web GUI (HTTP transport)",
        LaserTriggerHttp::DEFAULT_PORT,
        1,
        65535,
        true);

    // One stimulus per event. The stimulus's own artefact on the electrode can be detected again and
    // fire the laser again, a loop that runs as a pulse train; streams that see the same event each
    // fire too. Applies to the laser trigger and Stim. Output: the Ripple Output TTL still marks every detection.
    addFloatParameter (
        Parameter::PROCESSOR_SCOPE,
        "stim_lockout",
        "Stim. Lockout",
        "After the laser is triggered, no further trigger is sent for this long, whichever stream or mode asks for it, \
so each event sends exactly one UDP trigger. Stim. Output is limited the same way. Detections in the lockout still get \
their Ripple Output TTL and are counted as suppressed. Keep it longer than the laser pulse and its artefact. 0: off.",
        "ms",
        500,
        0,
        60000,
        10);

    // Plugins act on events once per block, so a pulse shorter than a block would reach Arduino Output
    // as its rising and falling edge together, and the pin would only go high for the serial write
    addFloatParameter (
        Parameter::PROCESSOR_SCOPE,
        "stim_width",
        "Stim. Width",
        "How long Stim. Output stays high. Plugins act on TTL events once per processing block, so a pin driven by Arduino Output \
stays high for this long rounded to whole blocks, and for at least one block.",
        "ms",
        50,
        1,
        10000,
        1);

    /* EMG / ACC Movement Detection Settings */
    addCategoricalParameter (
        Parameter::STREAM_SCOPE,
        "mov_detect",
        "Mov. Detect",
        "If OFF is selected, the mechanism of event blockage based on movement detection is disabled and ripples are not silenced. \
		If ACC is selected, the RMS of all selected channels is used to calculate the magnitude of the acceleration vector. \
		If EMG is selected, an input channel is designated. \
		ACC m/s2: the accelerometer in physical units (e.g. the IMU stream's ACC_X/Y/Z): gravity is removed with a causal 1 Hz \
		low-pass, and ripples are blocked while the mean dynamic acceleration over Acc. Window is at or above Acc. Thresh. \
		(no calibration, no SDs).",
        { "OFF", "ACC", "EMG", "ACC m/s2" },
        0);

    addCategoricalParameter (
        Parameter::STREAM_SCOPE,
        "calib_on",
        "Calibrate On",
        "Which samples the baseline is estimated from. Fixed interval (default): the first 20 s after calibration starts, \
moving and immobile alike (the original behaviour). Immobility (the adaptive setting): with Mov. Detect ACC m/s2, only \
processing blocks in which the accelerometer veto is not blocking (the mean dynamic acceleration over Acc. Window is below \
Acc. Thresh.) are added, and the immobile stretches are added up until they total 20 s, however long that takes; while the \
animal moves the calibration waits. With Baseline Adaptive, the baseline then also keeps adapting on immobile stretches only. \
With any other Mov. Detect mode the calibration uses the fixed interval.",
        { "Fixed interval", "Immobility" },
        0);

    addFloatParameter (
        Parameter::STREAM_SCOPE,
        "acc_thresh",
        "Acc. Thresh.",
        "ACC m/s2: ripples are blocked while the mean dynamic acceleration (gravity removed) over Acc. Window is at or above \
this. 1.2 m/s2 over 0.5 s raised the share of real ripples among the detections from 13 % to 46 % on the 1210 labels.",
        "m/s2",
        1.2,
        0.01,
        100,
        0.1);

    addFloatParameter (
        Parameter::STREAM_SCOPE,
        "acc_window",
        "Acc. Window",
        "ACC m/s2: the dynamic acceleration is averaged over this long before each sample (a trailing window, so causal).",
        "ms",
        500,
        10,
        10000,
        10);

    addFloatParameter (
        Parameter::STREAM_SCOPE,
        "acc_scale",
        "Acc. Scale",
        "ACC m/s2: multiplies the movement channels to give m/s2. 1 for the GLANCE IMU stream's ACC_X/Y/Z (already m/s2); \
9.81 / (volts per g) for an analog accelerometer recorded in volts (Intan aux: about 9.81 / 0.34 = 28.9 for channels in V, \
0.0289 for channels in mV).",
        "",
        1.0,
        0.000001,
        1000000,
        0.001);

    addSelectedChannelsParameter (
        Parameter::STREAM_SCOPE,
        "mov_input",
        "Mov. Input",
        "the channel(s) to use for movement detection (one channel for EMG, up to three for ACC)",
        3);

    // Movement data can come from another stream, e.g. the headstage IMU's. The list is filled in
    // updateSettings(); the placeholders only need to be long enough for a saved choice to load.
    {
        Array<String> streams { "This stream" };
        for (int i = 1; i <= 64; i++)
            streams.add (String (i));

        addCategoricalParameter (
            Parameter::STREAM_SCOPE,
            "mov_source",
            "Mov. Source",
            "Stream the movement channels come from: this stream (choose them with Mov. Input) or another stream, such as \
the headstage IMU's when it is present (choose them with Mov. Axes). Another stream's data is read at its own rate.",
            streams,
            0);

        // Chosen in the editor's Mov. Axes pop-up, saved by channel name
        addStringParameter (
            Parameter::STREAM_SCOPE,
            "mov_channels",
            "Mov. Axes",
            "Movement channels from the Mov. Source stream, by name, separated by commas: for ACC, the magnitude of their \
vector; for EMG, a single channel. They are shown in the viewer's movement panel whether or not Mov. Detect is on.",
            "");
    }

    addTtlLineParameter (
        Parameter::STREAM_SCOPE,
        "mov_out",
        "Mov. Output",
        "output TTL channel that indicates the period when ripple detection is silenced by movement (OFF if events are not blocked, 1 if events are blocked).",
        16);

    addFloatParameter (
        Parameter::STREAM_SCOPE,
        "mov_std",
        "Mov. Std Dev",
        "Number of standard deviations above the average to be the amplitude threshold for the EMG/ACC",
        "",
        5,
        0,
        9999,
        1);

    addFloatParameter (
        Parameter::STREAM_SCOPE,
        "min_time_st",
        "Min Time Steady",
        "Minimum period (in ms) of immobility (RMS below the amplitude threshold) required to enable ripple detection again after movement is detected.",
        "ms",
        5000,
        0,
        999999,
        1);

    addFloatParameter (
        Parameter::STREAM_SCOPE,
        "min_time_mov",
        "Min Move Time",
        "Minimum period (in ms) during which the RMS values of EMG/accelerometer must be above the corresponding amplitude threshold for movement detection (and ripple silencing).",
        "ms",
        10,
        0,
        999999,
        1);
}

// Update settings
void RippleDetector::updateSettings()
{
    const ScopedValueSetter<bool> updating (updatingSettings, true);
    firedStreams.reserve (256);

    settings.update (getDataStreams());
    configureLaserTrigger (true);
    setStimLockoutMs ((float) getParameter ("stim_lockout")->getValue());
    stimOutputWidthMs = (float) getParameter ("stim_width")->getValue();

    for (auto stream : getDataStreams())
    {
        const uint16 streamId = stream->getStreamId();
        RippleDetectorSettings* s = settings[streamId];

        s->params = DetectionParams();
        s->params.sampleRate = stream->getSampleRate();

        for (int m = 0; m < NUM_DETECTION_METHODS; m++)
        {
            const String name = getDetectionMethodNames()[m];
            s->methods[(size_t) m] = createDetectionMethod (name);
            s->methods[(size_t) m]->setParams (s->params);
            s->methods[(size_t) m]->reset();

            s->noiseVetoes[(size_t) m] = std::make_unique<NoiseVeto> (createDetectionMethod (name));
            s->noiseVetoes[(size_t) m]->setParams (s->params, s->noiseSds);
            s->noiseVetoes[(size_t) m]->reset();
        }
        s->viewerFifo.setCapacity (stream->getSampleRate(), VIEWER_FIFO_SECONDS);

        s->rippleTtlHigh = false;
        s->stimOutputHigh = false;
        s->pluginEnabled = true;
        s->isCalibrating = true;
        s->calibrate = true;
        s->pointsProcessed = 0;
        s->calibrationPoints = (int) (stream->getSampleRate() * CALIBRATION_DURATION_SECONDS);
        s->calibrationProgress = 0.0f;

        s->movBaseline.clear();
        s->counterMovUpThresh = 0;
        s->counterMovDownThresh = 0;
        s->flagMovMinTimeUp = false;
        s->flagMovMinTimeDown = false;
        s->movementChannels.clear();

        // Derived channels can only be created here, so read the parameter directly
        s->featureChannel = nullptr;
        s->thresholdChannel = nullptr;
        s->eventChannelOut = nullptr;
        s->featureOutputActive = (bool) stream->getParameter ("feature_out")->getValue();

        if (s->featureOutputActive)
            addFeatureChannels (getDataStream (streamId));

        // Ripple Input lists this stream's channels and the other streams'; Noise Input lists the
        // channels of the stream Ripple Input's channel belongs to
        setRippleChoices (stream);
        parameterValueChanged (stream->getParameter ("ripple_input"));
        setChannelChoices (stream, "noise_channel", true, getDataStream (s->rippleSourceStreamId));
        parameterValueChanged (stream->getParameter ("noise_channel"));
        parameterValueChanged (stream->getParameter ("noise_std"));
        parameterValueChanged (stream->getParameter ("noise_mode"));
        parameterValueChanged (stream->getParameter ("stim_in"));
        parameterValueChanged (stream->getParameter ("stim_out"));

        s->pulseParams = PulseEdgeDetector::Params();
        s->pulseParams.sampleRate = stream->getSampleRate();
        parameterValueChanged (stream->getParameter ("pulse_sds"));
        parameterValueChanged (stream->getParameter ("pulse_thresh"));
        parameterValueChanged (stream->getParameter ("pulse_width"));
        parameterValueChanged (stream->getParameter ("pulse_lockout"));
        s->testParamsDirty = true; // applied at the first block
        s->testRestart = true;
        parameterValueChanged (stream->getParameter ("detect_method"));
        s->testModeActive = s->testModeRequested;
        s->methodActive = s->methodRequested.load();
        parameterValueChanged (stream->getParameter ("Ripple_Out"));
        parameterValueChanged (stream->getParameter ("ripple_std"));
        parameterValueChanged (stream->getParameter ("time_thresh"));
        parameterValueChanged (stream->getParameter ("refr_time"));
        parameterValueChanged (stream->getParameter ("rms_samples"));
        parameterValueChanged (stream->getParameter ("smooth_ms"));
        parameterValueChanged (stream->getParameter ("hilbert_ms"));
        parameterValueChanged (stream->getParameter ("ripple_std_off"));
        parameterValueChanged (stream->getParameter ("max_dur"));
        parameterValueChanged (stream->getParameter ("feature_out"));
        parameterValueChanged (stream->getParameter ("baseline"));
        parameterValueChanged (stream->getParameter ("adapt_tau"));
        parameterValueChanged (stream->getParameter ("mov_input"));
        setMovementSourceChoices (stream);
        updateMovementChannels (streamId);
        parameterValueChanged (stream->getParameter ("mov_detect"));
        parameterValueChanged (stream->getParameter ("mov_out"));
        parameterValueChanged (stream->getParameter ("mov_std"));
        parameterValueChanged (stream->getParameter ("min_time_st"));
        parameterValueChanged (stream->getParameter ("min_time_mov"));
        parameterValueChanged (stream->getParameter ("acc_thresh"));
        parameterValueChanged (stream->getParameter ("acc_window"));
        parameterValueChanged (stream->getParameter ("acc_scale"));
        parameterValueChanged (stream->getParameter ("calib_on"));
        for (auto* name : { "filter", "filt_lo", "filt_hi", "filt_order", "notch_hz" })
            parameterValueChanged (stream->getParameter (name));

        // The detection stream's rate, now that Ripple Input and RMS Samples are known
        updateDetectionRate (streamId);

        //Add event channels to use for detection data
        EventChannel::Settings evSettings {
            EventChannel::Type::TTL,
            "Ripple detector output",
            "Triggers when a ripple or movement is detected on the input channel",
            "dataderived.ripple",
            getDataStream (streamId)
        };
        eventChannels.add (new EventChannel (evSettings));
        eventChannels.getLast()->addProcessor (this);
        s->eventChannel = eventChannels.getLast();
    }
}

namespace
{
/**
    Detection on another stream's channel writes this stream's feature channels at the detection
    stream's rate into scratch buffers; when the block's processing ends (whichever way), this maps
    them onto this stream's samples, holding each value until the next.
*/
struct FeatureOutputMapper
{
    std::array<float*, 3> targets { nullptr, nullptr, nullptr }; // this stream's RIP_FEAT, RIP_THR, RIP_EVENT
    std::array<std::vector<float>, 3>* scratch { nullptr };
    int streamSamples { 0 };
    int detectSamples { 0 };

    ~FeatureOutputMapper()
    {
        if (scratch == nullptr || detectSamples <= 0)
            return;
        for (size_t k = 0; k < targets.size(); k++)
            if (targets[k] != nullptr)
                for (int i = 0; i < streamSamples; i++)
                    targets[k][i] = (*scratch)[k][(size_t) std::min (detectSamples - 1, (int) ((int64) i * detectSamples / streamSamples))];
    }
};

/** Shows a message box once the current message (e.g. a parameter change) has been handled. Showing it
    from inside a parameter handler could suspend the handler until the box was dismissed, leaving the
    setting half-applied (and an HTTP API request waiting). */
void showAlertLater (MessageBoxIconType icon, const String& title, const String& message)
{
    MessageManager::callAsync ([icon, title, message]
                               { AlertWindow::showMessageBoxAsync (icon, title, message); });
}
} // namespace

void RippleDetector::setChoicesKeepingName (CategoricalParameter* param, const Array<String>& choices, bool firstIsFixed)
{
    if (param == nullptr)
        return;

    // The entry chosen before, by name (the categories are still the previous ones)
    const Array<String> previous = param->getCategories();
    const int previousIndex = param->getSelectedIndex();
    const String previousName = isPositiveAndBelow (previousIndex, previous.size()) ? previous[previousIndex] : String();

    param->setCategories (choices);

    // Keep the choice on the same name if its position moved. A fixed first entry ("None", "This
    // stream") stays put, and a name that is no longer there (e.g. a placeholder from a loaded
    // configuration) keeps the position.
    if (previousName.isNotEmpty() && ! (firstIsFixed && previousIndex == 0))
    {
        const int moved = choices.indexOf (previousName);
        if (moved >= 0 && moved != param->getSelectedIndex())
            param->currentValue = moved; // set directly: this can run inside updateSettings()
    }
}

void RippleDetector::setChannelChoices (const DataStream* stream, const String& paramName, bool withNone, const DataStream* source)
{
    Array<String> choices;
    if (withNone)
        choices.add ("None");
    for (auto* channel : (source != nullptr ? source : stream)->getContinuousChannels())
        choices.add (channel->getName());

    setChoicesKeepingName ((CategoricalParameter*) stream->getParameter (paramName), choices, withNone);
}

void RippleDetector::setRippleChoices (const DataStream* stream)
{
    RippleDetectorSettings* s = settings[stream->getStreamId()];

    // This stream's channels first, so their positions do not depend on which other streams are present
    Array<String> choices { "None" };
    s->rippleChoices = { { 0, -1 } };
    for (auto* channel : stream->getContinuousChannels())
    {
        choices.add (channel->getName());
        s->rippleChoices.push_back ({ 0, channel->getGlobalIndex() });
    }

    // Then the other streams' electrode channels, e.g. the GLANCE board's LFP stream next to its broadband one
    for (auto other : getDataStreams())
    {
        if (other->getStreamId() == stream->getStreamId())
            continue;
        for (auto* channel : other->getContinuousChannels())
            if (channel->getChannelType() == ContinuousChannel::Type::ELECTRODE)
            {
                choices.add (other->getName() + ": " + channel->getName());
                s->rippleChoices.push_back ({ other->getStreamId(), channel->getGlobalIndex() });
            }
    }

    setChoicesKeepingName ((CategoricalParameter*) stream->getParameter ("ripple_input"), choices, true);
}

void RippleDetector::updateDetectionRate (uint16 streamId)
{
    RippleDetectorSettings* s = settings[streamId];
    const DataStream* stream = getDataStream (streamId);
    const DataStream* source = s->rippleSourceStreamId != 0 ? getDataStream (s->rippleSourceStreamId) : stream;
    if (stream == nullptr || source == nullptr)
        return;

    const float rate = source->getSampleRate();
    s->detectionRate = rate;
    s->toStreamRate = rate > 0.0f ? (double) stream->getSampleRate() / (double) rate : 1.0;

    // Everything that counts samples runs at the detection stream's rate. RMS Samples is set in this
    // stream's samples, so the window keeps its duration on a slower stream.
    s->params.sampleRate = rate;
    s->params.rmsSamples = std::max (1, (int) std::lround (s->rmsSamplesSetting / s->toStreamRate));
    applyParams (streamId);
    s->filterDirty = true; // the filter is designed for the detection rate

    s->pulseParams.sampleRate = rate;
    s->testParamsDirty = true;

    s->calibrationPoints = (int) (rate * CALIBRATION_DURATION_SECONDS);
    s->viewerFifo.setCapacity (rate, VIEWER_FIFO_SECONDS);
    for (auto& v : s->outputScratch)
        v.assign ((size_t) std::max (1024.0f, rate), 0.0f);
}

float RippleDetector::getDetectionRate (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return 0.0f;

    return settings[streamId]->detectionRate;
}

String RippleDetector::getDetectionStreamName (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return {};

    const DataStream* source = getDataStream (settings[streamId]->rippleSourceStreamId);
    return source != nullptr ? source->getName() : getDataStream (streamId)->getName();
}

void RippleDetector::setMovementSourceChoices (const DataStream* stream)
{
    RippleDetectorSettings* s = settings[stream->getStreamId()];

    // Mov. Source: this stream, then the others by name
    Array<String> sources { "This stream" };
    Array<uint16> sourceIds { 0 };
    for (auto other : getDataStreams())
    {
        if (other->getStreamId() == stream->getStreamId())
            continue;
        sources.add (other->getName());
        sourceIds.add (other->getStreamId());
    }

    auto* sourceParam = (CategoricalParameter*) stream->getParameter ("mov_source");
    setChoicesKeepingName (sourceParam, sources, true);
    const int chosen = sourceParam->getSelectedIndex();
    s->movSourceStreamId = isPositiveAndBelow (chosen, sourceIds.size()) ? sourceIds[chosen] : 0;
}

void RippleDetector::updateMovementChannels (uint16 streamId)
{
    RippleDetectorSettings* s = settings[streamId];
    const DataStream* stream = getDataStream (streamId);
    if (stream == nullptr)
        return;

    std::vector<int> channels;
    StringArray names;
    const DataStream* source = s->movSourceStreamId != 0 ? getDataStream (s->movSourceStreamId) : nullptr;

    if (source == nullptr)
    {
        channels = s->movInputChannels;
        for (auto* c : stream->getContinuousChannels())
            if (std::find (channels.begin(), channels.end(), c->getGlobalIndex()) != channels.end())
                names.add (c->getName());
    }
    else
    {
        // Mov. Axes, by name, in the source stream's channel order. A saved name the stream does not
        // have (e.g. the IMU is absent today) is kept in the parameter but not used.
        const StringArray wanted = getMovementAxes (streamId);
        for (auto* c : source->getContinuousChannels())
            if (wanted.contains (c->getName()))
            {
                channels.push_back (c->getGlobalIndex());
                names.add (c->getName());
            }
    }

    const float rate = source != nullptr ? source->getSampleRate() : stream->getSampleRate();
    const int decimation = std::max (1, (int) std::ceil (rate / MovementFifo::MAX_RATE));

    {
        // The audio thread reads these under the same lock (process())
        const SpinLock::ScopedLockType lock (s->movLock);
        s->movementChannels = std::move (channels);
        s->movDecimation = decimation;
        s->movDecimCount = 0;
        s->movDecimSum.fill (0.0);
        s->movFifo.setCapacity ((int) (rate / (float) decimation * VIEWER_FIFO_SECONDS));
    }

    s->movViewNames = names;
    s->movViewRate = rate / (float) decimation;
    s->movViewVersion++;
    s->movChannChanged = true;
}

void RippleDetector::addFeatureChannels (DataStream* stream)
{
    RippleDetectorSettings* s = settings[stream->getStreamId()];

    // Use the resolution of the stream's own channels so recordings keep the same scale
    const float bitVolts = stream->getChannelCount() > 0 ? stream->getContinuousChannels()[0]->getBitVolts() : 0.05f;

    auto addChannel = [&] (const String& name, const String& description, const String& identifier) -> ContinuousChannel*
    {
        ContinuousChannel::Settings chSettings {
            ContinuousChannel::Type::ELECTRODE,
            name,
            description,
            identifier,
            bitVolts,
            stream
        };

        continuousChannels.add (new ContinuousChannel (chSettings));
        continuousChannels.getLast()->addProcessor (this);
        return continuousChannels.getLast();
    };

    s->featureChannel = addChannel ("RIP_FEAT",
                                    "The detection method's feature of the ripple input channel (windowed RMS, envelope or TKEO energy)",
                                    "dataderived.ripple.feature");
    s->thresholdChannel = addChannel ("RIP_THR",
                                      "Ripple detection threshold: baseline mean + Onset Std Dev x SD (0 during calibration)",
                                      "dataderived.ripple.threshold");
    s->eventChannelOut = addChannel ("RIP_EVENT",
                                     "Equal to the threshold while a ripple is detected (TTL high), 0 otherwise",
                                     "dataderived.ripple.event");
}

// Create and return editor
AudioProcessorEditor* RippleDetector::createEditor()
{
    editor = std::make_unique<RippleDetectorEditor> (this);
    return editor.get();
}

float RippleDetector::getCalibrationProgress (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return -1.0f;

    return settings[streamId]->calibrationProgress.load();
}

bool RippleDetector::isCalibrating (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return false;

    return settings[streamId]->isCalibrating;
}

double RippleDetector::getBaselineMean (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr || settings[streamId]->method() == nullptr || settings[streamId]->isCalibrating)
        return 0.0;

    return settings[streamId]->method()->getBaselineMean();
}

double RippleDetector::getBaselineStd (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr || settings[streamId]->method() == nullptr || settings[streamId]->isCalibrating)
        return 0.0;

    return settings[streamId]->method()->getBaselineStd();
}

bool RippleDetector::hasRippleInput (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return false;

    return settings[streamId]->rippleInputChannel >= 0;
}

bool RippleDetector::hasNoiseChannel (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return false;

    return settings[streamId]->noiseInputChannel >= 0;
}

double RippleDetector::getNoiseBaselineMean (uint16 streamId)
{
    if (! hasNoiseChannel (streamId) || settings[streamId]->isCalibrating)
        return 0.0;

    return settings[streamId]->noiseVeto()->getMethod().getBaselineMean();
}

double RippleDetector::getNoiseBaselineStd (uint16 streamId)
{
    if (! hasNoiseChannel (streamId) || settings[streamId]->isCalibrating)
        return 0.0;

    return settings[streamId]->noiseVeto()->getMethod().getBaselineStd();
}

uint32_t RippleDetector::getMovementBlockedOnsets (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return 0;
    return settings[streamId]->movementBlockedOnsets.load();
}

uint32_t RippleDetector::getFiredOnsets (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return 0;
    return settings[streamId]->firedOnsets.load();
}

bool RippleDetector::isCalibrationGated (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return false;
    return settings[streamId]->calibGated();
}

float RippleDetector::getCalibrationUsedSeconds (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return 0.0f;
    return settings[streamId]->calibUsedSeconds.load();
}

float RippleDetector::getCalibrationElapsedSeconds (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return 0.0f;
    return settings[streamId]->calibElapsedSeconds.load();
}

bool RippleDetector::isAccAbsolute (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return false;
    return settings[streamId]->accAbsolute && settings[streamId]->movSwitchEnabled;
}

float RippleDetector::getAccScore (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return 0.0f;
    return settings[streamId]->accScore.load();
}

double RippleDetector::getAccThreshold (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return 0.0;
    return settings[streamId]->accSettings.threshold;
}

String RippleDetector::getFilterDescription (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return "Off";

    const auto& f = settings[streamId]->filterSettings;
    String text;
    if (f.bandpass)
        text << "band-pass " << f.lowHz << "-" << f.highHz << " Hz, order " << f.order;
    if (! f.notchHz.empty())
    {
        text << (text.isEmpty() ? "" : ", ") << "notch";
        for (double hz : f.notchHz)
            text << " " << hz;
        text << " Hz";
    }
    return text.isEmpty() ? String ("Off") : text;
}

uint32_t RippleDetector::getVetoedOnsets (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return 0;

    return settings[streamId]->vetoedOnsets.load();
}

int RippleDetector::getTestMode (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return 0;

    return settings[streamId]->testModeRequested;
}

String RippleDetector::getMethodName (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return getDetectionMethodNames()[0];

    return getDetectionMethodNames()[settings[streamId]->methodRequested.load()];
}

RippleDetector::TestStats RippleDetector::getTestStats (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return {};

    const RippleDetectorSettings* s = settings[streamId];
    return { s->testTriggered.load(), s->pulseParams.minStepUv, s->pulseParams.thresholdSds, s->pulseParams.minWidthMs,
             s->pulseParams.lockoutMs, s->pulseNoiseSd.load(), s->pulseThreshold.load(), s->pulseRejected.load() };
}

RippleDetector::MovementView RippleDetector::getMovementView (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return {};

    const RippleDetectorSettings* s = settings[streamId];
    const DataStream* source = s->movSourceStreamId != 0 ? getDataStream (s->movSourceStreamId) : getDataStream (streamId);
    return { s->movViewNames, s->movViewRate, s->movViewVersion.load(), source != nullptr ? source->getName() : String(),
             s->movSwitchEnabled };
}

MovementFifo* RippleDetector::getMovementFifo (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return nullptr;

    return &settings[streamId]->movFifo;
}

StringArray RippleDetector::getMovementSourceChannelNames (uint16 streamId)
{
    StringArray names;
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return names;

    if (const DataStream* source = getDataStream (settings[streamId]->movSourceStreamId))
        for (auto* c : source->getContinuousChannels())
            names.add (c->getName());

    return names;
}

StringArray RippleDetector::getMovementAxes (uint16 streamId)
{
    StringArray names;
    if (const DataStream* stream = getDataStream (streamId))
        if (auto* p = stream->getParameter ("mov_channels"))
        {
            names.addTokens (p->getValueAsString(), AXES_SEPARATOR, "");
            names.trim();
            names.removeEmptyStrings();
        }

    return names;
}

void RippleDetector::setMovementAxes (uint16 streamId, const StringArray& names)
{
    if (const DataStream* stream = getDataStream (streamId))
        if (auto* p = stream->getParameter ("mov_channels"))
            p->setNextValue (names.joinIntoString (AXES_SEPARATOR));
}

FeatureFifo* RippleDetector::getFeatureFifo (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return nullptr;

    return &settings[streamId]->viewerFifo;
}

const DetectionParams* RippleDetector::getStreamParams (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return nullptr;

    return &settings[streamId]->params;
}

void RippleDetector::refreshEditor()
{
    // During updateSettings() the GUI refreshes the editor afterwards; doing it now would
    // reach streams that are being replaced (and crashed the GUI when a File Reader switched files)
    if (updatingSettings)
        return;

    // Show only the parameters relevant for the selected method / baseline mode
    if (auto* ed = dynamic_cast<RippleDetectorEditor*> (getEditor()))
    {
        if (MessageManager::getInstance()->isThisTheMessageThread())
            ed->updateMethodView();
        else
            MessageManager::callAsync ([ed]
                                       { ed->updateMethodView(); });
    }
}

void RippleDetector::applyParams (uint16 streamId)
{
    // Parameters are handed to the methods from the audio thread (see process()),
    // because setParams() may resize internal buffers.
    settings[streamId]->paramsDirty = true;
}

void RippleDetector::setStimLockoutMs (float ms)
{
    laserTrigger.setLockoutMs (ms);
    stimOutputLockout.setLockout ((int64) (ms / 1000.0 * (double) Time::getHighResolutionTicksPerSecond()));
}

void RippleDetector::configureLaserTrigger (bool destinationChanged)
{
    // The destination is only rewritten from the host, transport and port
    // parameters, which are locked during acquisition, so fire() on the audio
    // thread never sees it change. The on/off switch can flip at any time and
    // only touches an atomic.
    if (destinationChanged)
    {
        const bool http = getParameter ("laser_transport")->getValueAsString().equalsIgnoreCase ("HTTP");
        laserTrigger.configure (getParameter ("laser_host")->getValueAsString(),
                                (int) getParameter (http ? "laser_port" : "laser_udp_port")->getValue(),
                                http ? LaserTrigger::Transport::Http : LaserTrigger::Transport::Udp);
    }

    const bool enabled = (bool) getParameter ("laser_trigger")->getValue();
    laserTrigger.setEnabled (enabled);

    if (enabled && ! laserTrigger.isActive())
    {
        LOGE ("Laser Trigger: \"", getParameter ("laser_host")->getValueAsString(),
              "\" is not a numeric IPv4 address; no triggers will be sent");
        CoreServices::sendStatusMessage ("Laser Trigger: set Laser Host to the Pi's IPv4 address");
    }
}

int RippleDetector::getStimInputLine (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return -1;

    return settings[streamId]->stimInputLine;
}

StimLatencyMeter::Stats RippleDetector::getLatencyStats (uint16 streamId)
{
    if (streamId == 0 || getDataStream (streamId) == nullptr)
        return {};

    return settings[streamId]->latency.getStats();
}

void RippleDetector::handleTTLEvent (TTLEventPtr event)
{
    RippleDetectorSettings* s = settings[event->getStreamId()];

    if (s == nullptr || ! event->getState())
        return;

    if (s->stimInputLine >= 0 && event->getLine() == s->stimInputLine)
        s->latency.hardwareEdge (event->getSampleNumber());
}

bool RippleDetector::startAcquisition()
{
    for (auto stream : getDataStreams())
    {
        RippleDetectorSettings* s = settings[stream->getStreamId()];
        s->vetoedOnsets = 0;
        s->movementBlockedOnsets = 0;
        s->firedOnsets = 0;
        s->decisions.prepare (DECISION_LOG_CAPACITY);
        s->accDirty = true; // the accelerometer veto starts afresh (at rest on its first sample)
        s->stimOutputHigh = false;
        // Each run starts the pulse test afresh (the detector, the counts)
        s->testRestart = true;
        s->testTriggered = 0;
        s->latency.reset (stream->getSampleRate(), (int64) (stream->getSampleRate() * LATENCY_TIMEOUT_SECONDS));
    }

    return true;
}

bool RippleDetector::stopAcquisition()
{
    for (auto stream : getDataStreams())
    {
        RippleDetectorSettings* s = settings[stream->getStreamId()];
        // (LOGC expands with its own semicolon, so if / else need braces)
        if (s->testModeActive == TEST_PULSE)
        {
            LOGC ("Pulse test mode (", stream->getName(), "): ", (int) s->testTriggered.load(), " pulses detected");
        }
        else if (s->noiseInputChannel >= 0)
        {
            LOGC ("Noise veto (", stream->getName(), "): ", (int) s->vetoedOnsets.load(), " ripple onsets suppressed");
        }

        const auto lat = s->latency.getStats();
        if (s->stimInputLine >= 0 && (lat.matched > 0 || lat.missed > 0))
            LOGC ("Stimulation latency (", stream->getName(), ", line ", s->stimInputLine + 1, "): ", (int) lat.matched,
                  " paired, mean ", lat.meanMs, " ms (min ", lat.minMs, ", max ", lat.maxMs, ") from the ripple TTL, ",
                  lat.meanDecisionMs, " ms from the detection decision; ", (int) lat.missed, " onsets without a stimulus, ",
                  (int) lat.unmatched, " triggers without an onset");
    }

    const auto st = laserTrigger.getStats();

    if (st.requested > 0)
    {
        const bool udp = laserTrigger.getTransport() == LaserTrigger::Transport::Udp;
        LOGC ("Laser Trigger (", udp ? "UDP" : "HTTP", "): ", (int) st.requested, " sent, ", (int) st.suppressed,
              " suppressed by the ", (float) getParameter ("stim_lockout")->getValue(), " ms stimulation lockout (detections ",
              "of the same event or of its artefact), ", (int) st.fired, " fired (",
              (int) st.busy, " while the MCU was mid-pulse, so ignored), ", (int) st.rejected, " rejected by the Pi, ",
              (int) st.failed, " unanswered; ", udp ? "round trip" : "request to Pi reply", " mean ", st.meanMs,
              " ms, max ", st.maxMs, " ms");
        if (udp && st.fired > 0)
            LOGC ("Laser Trigger: Pi receive to GPIO edge mean ", st.meanPiUs, " us, max ", st.maxPiUs, " us");
    }

    if (getStimOutputSent() > 0)
        LOGC ("Stim. Output: ", (int) getStimOutputSent(), " sent, ", (int) getStimOutputSuppressed(), " suppressed by the ",
              (float) getParameter ("stim_lockout")->getValue(), " ms stimulation lockout");

    writeDecisionLogs();

    return true;
}

void RippleDetector::parameterValueChanged (Parameter* param)
{
    String paramName = param->getName();

    if (param->getScope() == Parameter::PROCESSOR_SCOPE)
    {
        if (paramName.equalsIgnoreCase ("stim_lockout"))
            setStimLockoutMs ((float) param->getValue());
        else if (paramName.equalsIgnoreCase ("stim_width"))
            stimOutputWidthMs = (float) param->getValue();
        else if (paramName.equalsIgnoreCase ("laser_trigger"))
            configureLaserTrigger (false);
        else if (paramName.startsWithIgnoreCase ("laser_"))
            configureLaserTrigger (true);

        if (paramName.equalsIgnoreCase ("laser_transport"))
            refreshEditor(); // shows the port for the chosen transport
        return;
    }

    uint16 streamId = param->getStreamId();
    RippleDetectorSettings* s = settings[streamId];

    if (paramName.equalsIgnoreCase ("ripple_input"))
    {
        // Entry 0 is "None", then this stream's channels, then the other streams' (setRippleChoices)
        const int choice = ((CategoricalParameter*) param)->getSelectedIndex();
        const auto chosen = isPositiveAndBelow (choice, (int) s->rippleChoices.size()) ? s->rippleChoices[(size_t) choice]
                                                                                        : RippleDetectorSettings::ChannelChoice { 0, -1 };
        const uint16 source = chosen.globalIndex >= 0 && getDataStream (chosen.streamId) != nullptr ? chosen.streamId : 0;
        const int channel = chosen.streamId == source ? chosen.globalIndex : -1;

        if (channel != s->rippleInputChannel || source != s->rippleSourceStreamId)
        {
            // A new channel needs its own baseline
            const bool streamChanged = source != s->rippleSourceStreamId;
            s->rippleInputChannel = channel;
            s->rippleSourceStreamId = source;
            s->calibrate = true;

            // The noise channel must stay a different channel from the ripple channel
            if (channel >= 0 && channel == s->noiseInputChannel)
            {
                LOGE ("Ripple Input is now the Noise Input channel; Noise Input is set to None");
                CoreServices::sendStatusMessage ("Ripple Detector: the noise channel must differ from the ripple channel; Noise Input set to None");
                s->noiseInputChannel = -1;
                if (! updatingSettings)
                    getDataStream (streamId)->getParameter ("noise_channel")->setNextValue (0);
            }

            // The noise channel must come from the same stream (in updateSettings() this is done afterwards)
            if (streamChanged && ! updatingSettings)
            {
                const DataStream* stream = getDataStream (streamId);
                setChannelChoices (stream, "noise_channel", true, getDataStream (source));
                parameterValueChanged (stream->getParameter ("noise_channel"));
                updateDetectionRate (streamId);
            }
        }
        refreshEditor();
    }
    else if (paramName.equalsIgnoreCase ("detect_method"))
    {
        // A method, or Pulse (test) after them; picked up by the audio thread at its next block (process()).
        // Pulse (test) keeps the method, which the stream returns to (recalibrating) when switched back.
        const int choice = ((CategoricalParameter*) param)->getSelectedIndex();
        if (isPositiveAndBelow (choice, NUM_DETECTION_METHODS))
        {
            s->methodRequested = choice;
            s->testModeRequested = TEST_OFF;
        }
        else
        {
            s->testModeRequested = TEST_PULSE;
        }
        refreshEditor();
    }
    else if (paramName.equalsIgnoreCase ("pulse_sds"))
    {
        s->pulseParams.thresholdSds = (float) param->getValue();
        s->testParamsDirty = true;
    }
    else if (paramName.equalsIgnoreCase ("pulse_width"))
    {
        s->pulseParams.minWidthMs = (float) param->getValue();
        s->testParamsDirty = true;
    }
    else if (paramName.equalsIgnoreCase ("pulse_thresh"))
    {
        s->pulseParams.minStepUv = (float) param->getValue();
        s->testParamsDirty = true;
    }
    else if (paramName.equalsIgnoreCase ("pulse_lockout"))
    {
        s->pulseParams.lockoutMs = (float) param->getValue();
        s->testParamsDirty = true;
    }
    else if (paramName.equalsIgnoreCase ("stim_in"))
    {
        s->stimInputLine = (int) param->getValue();
    }
    else if (paramName.equalsIgnoreCase ("stim_out"))
    {
        s->stimOutputLine = (int) param->getValue();
    }
    else if (paramName.equalsIgnoreCase ("noise_channel"))
    {
        // Entry 0 is "None"; entry i is channel i - 1 of the stream detection runs on
        const int choice = ((CategoricalParameter*) param)->getSelectedIndex();
        const DataStream* source = getDataStream (s->rippleSourceStreamId);
        const auto channels = (source != nullptr ? source : getDataStream (streamId))->getContinuousChannels();
        int channel = -1;

        if (choice > 0 && choice <= channels.size())
            channel = channels[choice - 1]->getGlobalIndex();

        if (channel >= 0 && channel == s->rippleInputChannel)
        {
            // A channel always crosses threshold with itself, which would veto every ripple
            LOGE ("Noise Input is the same channel as Ripple Input; ignoring it");
            CoreServices::sendStatusMessage ("Ripple Detector: the noise channel must differ from the ripple channel");
            channel = -1;
        }

        if (channel != s->noiseInputChannel)
        {
            // The noise channel needs its own baseline; recalibrate the stream
            s->noiseInputChannel = channel;
            s->calibrate = true;
        }
        refreshEditor(); // the viewer shows the noise settings once a channel is chosen
    }
    else if (paramName.equalsIgnoreCase ("noise_std"))
    {
        s->noiseSds = (float) param->getValue();
        applyParams (streamId);
    }
    else if (paramName.equalsIgnoreCase ("noise_mode"))
    {
        const int mode = jlimit (0, 2, ((CategoricalParameter*) param)->getSelectedIndex());
        if (mode != s->noiseMode.load())
        {
            s->noiseMode = mode;
            s->calibrate = true; // subtracting changes the ripple channel's baseline
        }
    }
    else if (paramName.equalsIgnoreCase ("filter") || paramName.equalsIgnoreCase ("filt_lo") || paramName.equalsIgnoreCase ("filt_hi")
             || paramName.equalsIgnoreCase ("filt_order") || paramName.equalsIgnoreCase ("notch_hz"))
    {
        const DataStream* stream = getDataStream (streamId);
        const int mode = ((CategoricalParameter*) stream->getParameter ("filter"))->getSelectedIndex();

        RippleBandFilter::Settings f;
        f.bandpass = mode == 2;
        f.lowHz = (float) stream->getParameter ("filt_lo")->getValue();
        f.highHz = (float) stream->getParameter ("filt_hi")->getValue();
        f.order = (int) stream->getParameter ("filt_order")->getValue();
        f.notchHz.clear();
        if (mode > 0)
        {
            StringArray tokens;
            tokens.addTokens (stream->getParameter ("notch_hz")->getValueAsString(), ", ;", "");
            for (const auto& t : tokens)
                if (t.trim().isNotEmpty() && t.getDoubleValue() > 0.0)
                    f.notchHz.push_back (t.getDoubleValue());
        }
        if (f.bandpass && f.highHz <= f.lowHz)
        {
            LOGE ("Filt. High must be above Filt. Low; the band-pass is off");
            CoreServices::sendStatusMessage ("Ripple Detector: Filt. High must be above Filt. Low");
            f.bandpass = false;
        }

        {
            const SpinLock::ScopedLockType lock (s->filterLock);
            s->filterPending = f;
        }
        s->filterSettings = f;
        s->filterDirty = true;
        if (! updatingSettings)
            s->calibrate = true; // the filtered signal has another baseline
        refreshEditor();
    }
    else if (paramName.equalsIgnoreCase ("acc_thresh"))
    {
        s->accSettings.threshold = (float) param->getValue();
        s->accDirty = true;
    }
    else if (paramName.equalsIgnoreCase ("acc_window"))
    {
        s->accSettings.windowMs = (float) param->getValue();
        s->accDirty = true;
    }
    else if (paramName.equalsIgnoreCase ("calib_on"))
    {
        const bool immobile = ((CategoricalParameter*) param)->getSelectedIndex() == 1;
        if (immobile != s->calibImmobile)
        {
            s->calibImmobile = immobile;
            if (! updatingSettings && s->accAbsolute)
                s->calibrate = true; // the baseline came from other samples
        }
    }
    else if (paramName.equalsIgnoreCase ("acc_scale"))
    {
        s->accSettings.scale = (float) param->getValue();
        s->accDirty = true;
    }
    else if (paramName.equalsIgnoreCase ("Ripple_Out"))
    {
        s->rippleOutputChannel = (int) param->getValue();
    }
    else if (paramName.equalsIgnoreCase ("ripple_std"))
    {
        s->params.onsetSds = (float) param->getValue();
        applyParams (streamId);
    }
    else if (paramName.equalsIgnoreCase ("time_thresh"))
    {
        s->params.minDurationMs = (int) param->getValue();
        applyParams (streamId);
    }
    else if (paramName.equalsIgnoreCase ("refr_time"))
    {
        s->params.refractoryMs = (int) param->getValue();
        applyParams (streamId);
    }
    else if (paramName.equalsIgnoreCase ("smooth_ms"))
    {
        s->params.smoothingMs = (float) param->getValue();
        applyParams (streamId);
    }
    else if (paramName.equalsIgnoreCase ("hilbert_ms"))
    {
        const double ms = (float) param->getValue();
        if (ms != s->params.hilbertMs)
        {
            s->params.hilbertMs = ms;
            applyParams (streamId);
            if (! updatingSettings)
                s->calibrate = true; // another transformer, another baseline
        }
    }
    else if (paramName.equalsIgnoreCase ("ripple_std_off"))
    {
        s->params.offsetSds = (float) param->getValue();
        applyParams (streamId);
    }
    else if (paramName.equalsIgnoreCase ("max_dur"))
    {
        s->params.maxDurationMs = (int) param->getValue();
        applyParams (streamId);
    }
    else if (paramName.equalsIgnoreCase ("rms_samples"))
    {
        s->rmsSamplesSetting = (int) param->getValue();
        if (! updatingSettings)
            updateDetectionRate (streamId); // also applies it
    }
    else if (paramName.equalsIgnoreCase ("feature_out"))
    {
        s->featureOutputRequested = (bool) param->getValue();

        // Channels are created in updateSettings(), so ask for a rebuild if the state differs.
        // This is asynchronous because parameterValueChanged() is also called from updateSettings().
        if (s->featureOutputRequested != s->featureOutputActive)
        {
            MessageManager::callAsync ([this]
                                       { CoreServices::updateSignalChain (this); });
        }

        refreshEditor();
    }
    else if (paramName.equalsIgnoreCase ("baseline"))
    {
        s->params.adaptiveBaseline = ((CategoricalParameter*) param)->getValueAsString().equalsIgnoreCase ("Adaptive");
        applyParams (streamId);
        refreshEditor();
    }
    else if (paramName.equalsIgnoreCase ("adapt_tau"))
    {
        s->params.adaptTauSeconds = (float) param->getValue();
        applyParams (streamId);
    }
    else if (paramName.equalsIgnoreCase ("mov_detect"))
    {
        s->movSwitch = ((CategoricalParameter*) param)->getValueAsString();

        int movementChannelCount = (int) s->movementChannels.size();

        s->accAbsolute = s->movSwitch.equalsIgnoreCase ("ACC m/s2");

        if (s->accAbsolute)
        {
            if (! movementChannelCount)
            {
                s->movSwitch = "OFF";
                s->accAbsolute = false;
                ((CategoricalParameter*) param)->setNextValue (0);
                showAlertLater (AlertWindow::WarningIcon, "WARNING", "ACC m/s2 needs the accelerometer axes: choose them with Mov. Axes (e.g. the IMU stream's ACC_X, "
                                                                     "ACC_Y and ACC_Z) or Mov. Input. Switching to OFF until then.");
            }
            s->accDirty = true;
        }
        else if (s->movSwitch.equalsIgnoreCase ("ACC"))
        {
            String msg;
            if (! movementChannelCount)
            {
                s->movSwitch = "OFF";
                ((CategoricalParameter*) param)->setNextValue (0); // OFF (a categorical takes the index)
                msg += "Movement detection via acceleration magnitude requires at least one input channel. ";
                msg += "Choose up to 3 channels with Mov. Input, or the axes with Mov. Axes for another stream. ";
                msg += "Switching to OFF until then.";
                showAlertLater (AlertWindow::WarningIcon, "WARNING", msg);
            }
            else
            {
                msg += String (movementChannelCount);
                msg += movementChannelCount > 1 ? " channels " : " channel ";
                msg += "currently selected for movement detection via acceleration magnitude (ACC)";
                msg += "\n\n";
                msg += "Mov. Input takes up to 3 channels; Mov. Axes (another stream) takes any number \n\n";
                msg += "Use Mov. Input (or Mov. Axes for another stream) to change them.";
                showAlertLater (AlertWindow::InfoIcon, "INFO", msg);
            }
        }
        else if (s->movSwitch.equalsIgnoreCase ("EMG"))
        {
            String msg;
            if (movementChannelCount != 1)
            {
                s->movSwitch = "OFF";
                ((CategoricalParameter*) param)->setNextValue (0); // OFF (a categorical takes the index)
                msg += "Movement detection via EMG requires exactly one input channel. ";
                msg += "Choose one channel with Mov. Input, or a single channel with Mov. Axes for another stream. ";
                msg += "Switching to OFF until then.";
                showAlertLater (AlertWindow::WarningIcon, "WARNING", msg);
            }
            else
            {
                msg += "EMG movement detection is enabled.";
                showAlertLater (AlertWindow::InfoIcon, "INFO", msg);
            }
        }
        s->movSwitchEnabled = ! (s->movSwitch).equalsIgnoreCase ("OFF");
        s->movChannChanged = true;
        refreshEditor();
    }
    else if (paramName.equalsIgnoreCase ("mov_input"))
    {
        s->movInputChannels.clear();
        Array<var>* array = param->getValue().getArray();

        const auto channels = getDataStream (streamId)->getContinuousChannels();
        for (int i = 0; i < array->size(); i++)
        {
            // Skip a saved selection past the end of a stream with fewer channels
            const int localIndex = int (array->getReference (i));
            if (localIndex >= 0 && localIndex < channels.size())
                s->movInputChannels.push_back (channels[localIndex]->getGlobalIndex());
        }

        if (! updatingSettings)
            updateMovementChannels (streamId);
    }
    else if (paramName.equalsIgnoreCase ("mov_source"))
    {
        // The axes are looked up in the chosen stream (in updateSettings() this is done afterwards)
        if (! updatingSettings)
        {
            setMovementSourceChoices (getDataStream (streamId));
            updateMovementChannels (streamId);
            refreshEditor();
        }
    }
    else if (paramName.equalsIgnoreCase ("mov_channels"))
    {
        if (! updatingSettings)
        {
            updateMovementChannels (streamId);
            refreshEditor();
        }
    }
    else if (paramName.equalsIgnoreCase ("mov_out"))
    {
        s->movementOutputChannel = (int) param->getValue();
    }
    else if (paramName.equalsIgnoreCase ("mov_std"))
    {
        s->movSds = (float) param->getValue();
    }
    else if (paramName.equalsIgnoreCase ("min_time_st"))
    {
        s->minTimeWoMov = (int) param->getValue();
        s->minMovSamplesBelowThresh =
            (int) std::ceil (getDataStream (streamId)->getSampleRate() * s->minTimeWoMov / 1000);
    }
    else if (paramName.equalsIgnoreCase ("min_time_mov"))
    {
        s->minTimeWMov = (int) param->getValue();
        s->minMovSamplesAboveThresh =
            (int) std::ceil (getDataStream (streamId)->getSampleRate() * s->minTimeWMov / 1000);
    }
}

// Data acquisition and manipulation loop
void RippleDetector::process (AudioBuffer<float>& buffer)
{
    // Upstream TTLs, for the stimulation latency (handleTTLEvent)
    checkForEvents();
    firedStreams.clear();

    // The calibrate button applies to every stream
    const bool calibrateAll = shouldCalibrate.exchange (false);

    for (auto stream : getDataStreams())
    {
        if (! (*stream)["enable_stream"])
            continue;

        const uint16 streamId = stream->getStreamId();
        const int64 firstSampleInBlock = getFirstSampleNumberForBlock (streamId);
        const int numSamplesInBlock = (int) getNumSamplesInBlock (streamId);
        RippleDetectorSettings* s = settings[streamId];

        // Before this block's detections, so a pulse always falls in a later block than it rose
        if (s->stimOutputHigh && firstSampleInBlock + numSamplesInBlock > s->stimOutputEnd)
        {
            const int at = (int) jlimit ((int64) 0, (int64) std::max (0, numSamplesInBlock - 1), s->stimOutputEnd - firstSampleInBlock);
            addEvent (s->createEvent (s->stimOutputLine, firstSampleInBlock + at, false), at);
            s->stimOutputHigh = false;
        }

        // Derived channels must always hold defined values, even when detection is idle
        float* featureOut = nullptr;
        float* thresholdOut = nullptr;
        float* eventOut = nullptr;

        if (s->featureOutputActive && s->featureChannel != nullptr && numSamplesInBlock > 0)
        {
            featureOut = buffer.getWritePointer (s->featureChannel->getGlobalIndex());
            thresholdOut = buffer.getWritePointer (s->thresholdChannel->getGlobalIndex());
            eventOut = buffer.getWritePointer (s->eventChannelOut->getGlobalIndex());

            FloatVectorOperations::clear (featureOut, numSamplesInBlock);
            FloatVectorOperations::clear (thresholdOut, numSamplesInBlock);
            FloatVectorOperations::clear (eventOut, numSamplesInBlock);
        }

        if (s->method() == nullptr || numSamplesInBlock == 0)
            continue;

        if (s->paramsDirty.exchange (false))
        {
            for (size_t m = 0; m < s->methods.size(); m++)
            {
                s->methods[m]->setParams (s->params);
                s->noiseVetoes[m]->setParams (s->params, s->noiseSds);
            }
        }

        // The in-plugin filter, designed for the detection stream's rate. Skip a block rather than wait
        // if the message thread is writing the settings right now.
        if (s->filterDirty.load())
        {
            const SpinLock::ScopedTryLockType lock (s->filterLock);
            if (lock.isLocked())
            {
                s->filterDirty = false;
                s->rippleFilter.configure (s->filterPending, s->params.sampleRate);
                s->noiseFilter.configure (s->filterPending, s->params.sampleRate);
            }
        }

        // Detection runs on Ripple Input's stream: this one, or another (e.g. the LFP stream) with its
        // own block length and rate. Its outputs are mapped onto this stream's samples (toStream()).
        const bool otherStream = s->rippleSourceStreamId != 0;
        const int detectSamples = otherStream ? (int) getNumSamplesInBlock (s->rippleSourceStreamId) : numSamplesInBlock;
        s->blockStream = numSamplesInBlock;
        s->blockDetect = detectSamples;

        FeatureOutputMapper mapper;
        if (otherStream && featureOut != nullptr && detectSamples > 0)
        {
            mapper.targets = { featureOut, thresholdOut, eventOut };
            mapper.scratch = &s->outputScratch;
            mapper.streamSamples = numSamplesInBlock;
            mapper.detectSamples = detectSamples;
            for (auto& v : s->outputScratch)
                if ((int) v.size() < detectSamples)
                    v.resize ((size_t) detectSamples);
            featureOut = s->outputScratch[0].data();
            thresholdOut = s->outputScratch[1].data();
            eventOut = s->outputScratch[2].data();
            for (auto* out : { featureOut, thresholdOut, eventOut })
                FloatVectorOperations::clear (out, detectSamples);
        }

        // Scratch buffers for this block
        const int scratchSamples = std::max (numSamplesInBlock, detectSamples);
        if ((int) s->featureScratch.size() < scratchSamples)
        {
            s->featureScratch.resize ((size_t) scratchSamples);
            s->zScratch.resize ((size_t) scratchSamples);
            s->flagScratch.resize ((size_t) scratchSamples);
            s->noiseFeatureScratch.resize ((size_t) scratchSamples);
            s->silentScratch.assign ((size_t) scratchSamples, 0.0f);
            s->rippleWork.resize ((size_t) scratchSamples);
            s->noiseWork.resize ((size_t) scratchSamples);
        }

        // Ripple Input None, or no samples of its stream in this block: nothing to detect on
        const float* rippleData = s->rippleInputChannel >= 0 && detectSamples > 0 ? buffer.getReadPointer (s->rippleInputChannel, 0) : nullptr;

        // The movement channels may be swapped by the message thread (updateMovementChannels); skip a
        // block rather than wait if that is happening right now
        const SpinLock::ScopedTryLockType movLock (s->movLock);
        if (movLock.isLocked())
            publishMovement (streamId, buffer);

        // Switching between ripple detection and the pulse test mode
        const int wantMode = s->testModeRequested.load();

        if (s->testParamsDirty.exchange (false))
            s->pulse.setParams (s->pulseParams);

        if (wantMode != s->testModeActive)
        {
            const bool wasTest = s->testModeActive != TEST_OFF;
            s->testModeActive = wantMode;

            if (s->rippleTtlHigh)
                setRippleTtl (streamId, false, 0, firstSampleInBlock);

            if (wantMode != TEST_OFF)
            {
                s->testRestart = true;

                // Movement gating is bypassed in the test modes: release a block that is in force
                if (! s->pluginEnabled)
                {
                    s->pluginEnabled = true;
                    addEvent (s->createEvent (s->movementOutputChannel, firstSampleInBlock, false), 0);
                }
                LOGC ("Stream ", streamId, ": pulse test mode");
            }
            else if (wasTest)
            {
                // The ripple baseline predates the test; estimate it again
                s->calibrate = true;
                LOGC ("Stream ", streamId, ": ripple detection");
            }
        }

        // Switching method: each has its own baseline, so the stream recalibrates
        const int wantMethod = s->methodRequested.load();
        if (wantMethod != s->methodActive.load())
        {
            if (s->rippleTtlHigh)
                setRippleTtl (streamId, false, 0, firstSampleInBlock);
            s->methodActive = wantMethod;
            s->calibrate = true;
            LOGC ("Stream ", streamId, ": ", s->method()->getName(), " method");
        }

        if (s->testModeActive != TEST_OFF)
        {
            const float* data = rippleData != nullptr ? rippleData : s->silentScratch.data();
            processTestTrigger (streamId, data, otherStream ? detectSamples : numSamplesInBlock, firstSampleInBlock, featureOut, thresholdOut, eventOut);
            s->latency.expire (firstSampleInBlock + numSamplesInBlock);
            continue;
        }

        // Another stream's channel with no samples in this block: nothing changes until they arrive
        if (rippleData == nullptr && s->rippleInputChannel >= 0)
        {
            s->latency.expire (firstSampleInBlock + numSamplesInBlock);
            continue;
        }

        if (rippleData == nullptr)
        {
            if (s->rippleTtlHigh)
                setRippleTtl (streamId, false, 0, firstSampleInBlock);
            publishSilence (streamId, numSamplesInBlock);
            s->latency.expire (firstSampleInBlock + numSamplesInBlock);
            continue;
        }

        // Enable detection again if movement detection was switched off or if calibration was requested
        if (! s->pluginEnabled && (! s->movSwitchEnabled || calibrateAll))
        {
            s->pluginEnabled = true;
            addEvent (s->createEvent (s->movementOutputChannel, firstSampleInBlock, false), 0);
        }

        // Check if need to calibrate
        const bool movementChanged = s->movChannChanged && s->movSwitchEnabled;
        s->movChannChanged = false;

        if (calibrateAll || s->calibrate || movementChanged)
        {
            LOGC ("Calibrating stream ", streamId, "...");

            s->isCalibrating = true;
            s->calibrate = false;
            s->pointsProcessed = 0;
            s->calibElapsed = 0;
            s->calibUsedSeconds = 0.0f;
            s->calibElapsedSeconds = 0.0f;
            s->calibrationProgress = 0.0f;

            s->method()->reset();
            s->noiseVeto()->reset();
            s->movBaseline.clear();
            s->rippleFilter.reset();
            s->noiseFilter.reset();

            if (s->rippleTtlHigh)
                setRippleTtl (streamId, false, 0, firstSampleInBlock);
        }

        // Movement gating is evaluated first so that it applies to this block's ripple events
        s->movedInBlock = ! s->pluginEnabled;
        if (s->movSwitchEnabled && movLock.isLocked())
            processMovement (streamId, buffer, numSamplesInBlock, firstSampleInBlock);

        // Calibrate On Immobility: only blocks in which the accelerometer veto never blocked add to the baseline,
        // in calibration and, with Baseline Adaptive, afterwards (the methods still run on the others, so filters
        // and smoothing stay continuous)
        // A short guard after movement leaves out the filters' and the smoothing's tail of the moving stretch
        // (the Hilbert power squares it, so even a few ms of it would raise the baseline)
        if (s->movedInBlock)
            s->calibGuardSamples = (int64) (CALIBRATION_GUARD_SECONDS * s->detectionRate);
        const bool calibInclude = ! s->calibGated() || (! s->movedInBlock && s->calibGuardSamples <= 0);
        if (! s->movedInBlock)
            s->calibGuardSamples -= detectSamples;
        s->method()->setCalibrationIncludes (calibInclude);
        s->noiseVeto()->setCalibrationIncludes (calibInclude);

        // The noise channel belongs to the same stream as the ripple channel
        const float* noiseInput = s->noiseInputChannel >= 0 ? buffer.getReadPointer (s->noiseInputChannel, 0) : nullptr;

        // What the method sees: the ripple channel, minus the noise channel (Noise Use: Subtract / Both),
        // through the in-plugin filter; the noise channel through the same filter
        const float* signal = rippleData;
        if (noiseInput != nullptr && s->noiseSubtracts())
        {
            FloatVectorOperations::subtract (s->rippleWork.data(), rippleData, noiseInput, detectSamples);
            signal = s->rippleWork.data();
        }
        if (s->rippleFilter.isActive())
        {
            s->rippleFilter.process (signal, s->rippleWork.data(), detectSamples);
            signal = s->rippleWork.data();
        }

        const float* noiseData = nullptr; // the noise channel, when it vetoes
        if (noiseInput != nullptr && s->noiseVetoesOnsets())
        {
            noiseData = noiseInput;
            if (s->noiseFilter.isActive())
            {
                s->noiseFilter.process (noiseInput, s->noiseWork.data(), detectSamples);
                noiseData = s->noiseWork.data();
            }
        }

        processRipples (streamId, signal, noiseData, detectSamples, firstSampleInBlock, featureOut, eventOut);
        s->latency.expire (firstSampleInBlock + numSamplesInBlock);

        // The threshold is only defined once calibration has finished
        if (thresholdOut != nullptr && ! s->isCalibrating)
            FloatVectorOperations::fill (thresholdOut, (float) s->method()->getOnsetThreshold(), detectSamples);

        publishFeatures (streamId, signal, noiseData, detectSamples);

        if (s->isCalibrating)
        {
            // The calibration counts the samples it used, so with Calibrate On Immobility the immobile stretches add up
            if (calibInclude)
                s->pointsProcessed += detectSamples;
            s->calibElapsed += detectSamples;
            s->calibUsedSeconds = (float) s->pointsProcessed / std::max (1.0f, s->detectionRate);
            s->calibElapsedSeconds = (float) s->calibElapsed / std::max (1.0f, s->detectionRate);
            s->calibrationProgress = std::min (1.0f, (float) s->pointsProcessed / (float) std::max (1, s->calibrationPoints));

            if (s->pointsProcessed >= s->calibrationPoints)
            {
                s->isCalibrating = false;
                s->calibrationProgress = 1.0f;
                s->method()->finishCalibration();
                s->noiseVeto()->finishCalibration();
                s->movBaseline.finish();
                logCalibration (streamId);
            }
        }
    }

    relayOnsets();
}

namespace
{
/** A method's feature at a block sample, in its baseline SDs */
double zAt (const DetectionMethod& m, const std::vector<float>& feature, int i)
{
    const double sd = m.getBaselineStd();
    return sd > 0.0 ? ((double) feature[(size_t) i] - m.getBaselineMean()) / sd : DecisionLog::missing();
}
} // namespace

void RippleDetector::processRipples (uint16 streamId, const float* rippleData, const float* noiseData, int numSamples, int64 firstSample, float* featureOut, float* eventOut)
{
    RippleDetectorSettings* s = settings[streamId];

    uint8_t baseFlags = 0;
    if (s->isCalibrating)
        baseFlags |= FeatureFifo::CALIBRATING;
    if (! s->pluginEnabled)
        baseFlags |= FeatureFifo::BLOCKED;
    std::fill (s->flagScratch.begin(), s->flagScratch.begin() + numSamples, baseFlags);

    DetectionMethod* method = s->method();
    NoiseVeto* noiseVeto = s->noiseVeto();

    if (s->isCalibrating)
    {
        method->calibrate (rippleData, numSamples, s->featureScratch.data());
        if (noiseData != nullptr)
            noiseVeto->calibrate (noiseData, numSamples, s->noiseFeatureScratch.data());
    }
    else
    {
        s->events.clear();
        method->process (rippleData, numSamples, s->events, s->featureScratch.data());

        if (noiseData != nullptr)
        {
            noiseVeto->process (noiseData, numSamples, s->noiseFeatureScratch.data());
            for (int k = 0; k < numSamples; k++)
                if (noiseVeto->isNoisy (k))
                    s->flagScratch[(size_t) k] |= FeatureFifo::NOISE;
        }

        // Apply the events to the TTL line and record the line state per sample
        const float eventLevel = (float) method->getOnsetThreshold();
        int cursor = 0;
        bool high = s->rippleTtlHigh;

        auto markHigh = [&] (int from, int to)
        {
            for (int k = from; k < to; k++)
                s->flagScratch[(size_t) k] |= FeatureFifo::TTL_HIGH;
            if (eventOut != nullptr && to > from)
                FloatVectorOperations::fill (eventOut + from, eventLevel, to - from);
        };

        for (const auto& ev : s->events)
        {
            bool newState = high;

            if (ev.state && ! high)
            {
                // Onsets are blocked while movement is detected, and vetoed when
                // the noise channel is in an event at the same time. Every one is logged.
                const bool noisy = noiseData != nullptr && noiseVeto->vetoes (ev.sampleIndex);

                DecisionLog::Record rec;
                rec.sampleNumber = firstSample + s->toStream (ev.sampleIndex);
                rec.rippleZ = zAt (*method, s->featureScratch, ev.sampleIndex);
                rec.noiseZ = noiseData != nullptr ? zAt (noiseVeto->getMethod(), s->noiseFeatureScratch, ev.sampleIndex) : DecisionLog::missing();
                rec.accMean = s->accAbsolute && s->movSwitchEnabled ? (double) s->accScore.load() : DecisionLog::missing();
                rec.vetoes = (uint8_t) ((noisy ? DecisionLog::NOISE : 0) | (! s->pluginEnabled ? DecisionLog::MOVEMENT : 0));
                rec.fired = false;
                rec.stimSent = false;

                if (! s->pluginEnabled)
                {
                    s->movementBlockedOnsets++;
                }
                else
                {
                    if (noisy)
                    {
                        s->vetoedOnsets++;
                        for (int k = ev.sampleIndex; k < numSamples && noiseVeto->isNoisy (k); k++)
                            s->flagScratch[(size_t) k] |= FeatureFifo::VETOED;
                    }
                    else
                    {
                        rec.stimSent = setRippleTtl (streamId, true, s->toStream (ev.sampleIndex), firstSample);
                        rec.fired = true;
                        s->firedOnsets++;
                        newState = true;

                        // RMS can only decide once the onset's window is complete; the others decide on the onset sample
                        const int decided = std::min (ev.sampleIndex + method->getDecisionLag (numSamples), numSamples);
                        s->latency.onsetEmitted (firstSample + s->toStream (ev.sampleIndex), firstSample + s->toStream (decided));
                    }
                }
                s->decisions.add (rec);
            }
            else if (! ev.state && high)
            {
                setRippleTtl (streamId, false, s->toStream (ev.sampleIndex), firstSample);
                newState = false;
            }

            if (newState != high)
            {
                if (high)
                    markHigh (cursor, ev.sampleIndex);
                cursor = ev.sampleIndex;
                high = newState;
            }
        }

        if (high)
            markHigh (cursor, numSamples);
    }

    if (featureOut != nullptr)
        std::copy (s->featureScratch.begin(), s->featureScratch.begin() + numSamples, featureOut);
}

void RippleDetector::processTestTrigger (uint16 streamId, const float* data, int numSamples, int64 firstSample,
                                        float* featureOut, float* thresholdOut, float* eventOut)
{
    RippleDetectorSettings* s = settings[streamId];

    if (s->testRestart)
    {
        s->testRestart = false;
        s->pulse.reset();
    }

    s->pulseEvents.clear();
    s->pulse.process (data, numSamples, s->pulseEvents, s->featureScratch.data());

    // The threshold follows the channel's noise (0 until its first estimate)
    const float threshold = (float) s->pulse.getThreshold();
    s->pulseNoiseSd = (float) s->pulse.getNoiseSd();
    s->pulseThreshold = threshold;
    s->pulseRejected = s->pulse.getRejected();
    const float eventLevel = threshold;

    // Drive the outputs, and mark the output TTL for the viewer
    std::fill (s->flagScratch.begin(), s->flagScratch.begin() + numSamples, (uint8_t) 0);
    bool high = s->rippleTtlHigh;
    int cursor = 0;

    auto markUntil = [&] (int to)
    {
        if (high && to > cursor)
        {
            for (int k = cursor; k < to; k++)
                s->flagScratch[(size_t) k] |= FeatureFifo::TTL_HIGH;
            if (eventOut != nullptr)
                FloatVectorOperations::fill (eventOut + cursor, eventLevel, to - cursor);
        }
        cursor = std::max (cursor, to);
    };

    for (const auto& ev : s->pulseEvents)
    {
        markUntil (ev.sampleIndex);

        if (ev.type == PulseEdgeDetector::Event::Onset)
        {
            const int at = s->toStream (ev.sampleIndex);
            setRippleTtl (streamId, true, at, firstSample);
            s->flagScratch[(size_t) ev.sampleIndex] |= FeatureFifo::TTL_ONSET;

            // Event time: the pulse's first sample above threshold; decision: the sample that confirmed it.
            // In this stream's samples.
            const int64 edgeOffset = (int64) std::llround (ev.edgeOffset * s->toStreamRate);
            s->latency.onsetEmitted (firstSample + at - edgeOffset, firstSample + at);
            high = true;
        }
        else if (high)
        {
            setRippleTtl (streamId, false, s->toStream (ev.sampleIndex), firstSample);
            high = false;
        }
    }
    markUntil (numSamples);

    s->testTriggered = s->pulse.getDetections();

    // Feature channels: the level and the threshold
    if (featureOut != nullptr)
        std::copy (s->featureScratch.begin(), s->featureScratch.begin() + numSamples, featureOut);
    if (thresholdOut != nullptr)
        FloatVectorOperations::fill (thresholdOut, threshold, numSamples);

    // Viewer: the level in multiples of the threshold (the threshold line sits at 1)
    const float scale = threshold > 0.0f ? 1.0f / threshold : 0.0f;
    for (int i = 0; i < numSamples; i++)
        s->zScratch[(size_t) i] = s->featureScratch[(size_t) i] * scale;
    std::fill (s->noiseFeatureScratch.begin(), s->noiseFeatureScratch.begin() + numSamples, 0.0f);

    std::array<const float*, FeatureFifo::NUM_FEATURES> src;
    src[FeatureFifo::SIGNAL_Z] = s->zScratch.data();
    src[FeatureFifo::NOISE_Z] = s->noiseFeatureScratch.data();
    src[FeatureFifo::RAW] = data;
    src[FeatureFifo::NOISE_RAW] = s->noiseFeatureScratch.data();
    s->viewerFifo.write (src, s->flagScratch.data(), numSamples);
}

void RippleDetector::relayOnsets()
{
    // An onset on one stream (e.g. a File Reader's) can trigger a stimulus whose TTL returns on
    // another stream (the acquisition board's digital input). Streams run on separate clocks, so
    // the onset is registered on each other stream with a Stim. Input line at the newest sample
    // that stream had when the trigger was sent: its latency then runs from the moment of sending.
    for (const uint16 source : firedStreams)
    {
        for (auto stream : getDataStreams())
        {
            const uint16 id = stream->getStreamId();
            RippleDetectorSettings* s = settings[id];
            if (id == source || s->stimInputLine < 0)
                continue;

            const int64 now = getFirstSampleNumberForBlock (id) + (int64) getNumSamplesInBlock (id);
            s->latency.onsetEmitted (now, now);
        }
    }

    // Streams that are not processed (e.g. disabled here) still age their pending onsets
    for (auto stream : getDataStreams())
    {
        const uint16 id = stream->getStreamId();
        settings[id]->latency.expire (getFirstSampleNumberForBlock (id) + (int64) getNumSamplesInBlock (id));
    }
}

void RippleDetector::publishFeatures (uint16 streamId, const float* rippleData, const float* noiseData, int numSamples)
{
    RippleDetectorSettings* s = settings[streamId];

    // Each feature in its own baseline's SDs, so both share the threshold line
    auto zScore = [&] (const DetectionMethod& m, float* values)
    {
        const double mean = m.getBaselineMean();
        const double std = s->isCalibrating ? m.getRunningBaselineStd() : m.getBaselineStd();
        const float scale = std > 0.0 ? (float) (1.0 / std) : 0.0f;
        const float offset = (float) mean;
        for (int i = 0; i < numSamples; i++)
            values[i] = (values[i] - offset) * scale;
    };

    std::copy (s->featureScratch.begin(), s->featureScratch.begin() + numSamples, s->zScratch.begin());
    zScore (*s->method(), s->zScratch.data());

    // The noise feature is only read here once the veto has run, so it is z-scored in place
    if (noiseData != nullptr)
        zScore (s->noiseVeto()->getMethod(), s->noiseFeatureScratch.data());
    else
        std::fill (s->noiseFeatureScratch.begin(), s->noiseFeatureScratch.begin() + numSamples, 0.0f);

    std::array<const float*, FeatureFifo::NUM_FEATURES> src;
    src[FeatureFifo::SIGNAL_Z] = s->zScratch.data();
    src[FeatureFifo::NOISE_Z] = s->noiseFeatureScratch.data();
    src[FeatureFifo::RAW] = rippleData;
    // Without a noise channel the scratch buffer is all zeros, which stands in for its raw trace
    src[FeatureFifo::NOISE_RAW] = noiseData != nullptr ? noiseData : s->noiseFeatureScratch.data();
    s->viewerFifo.write (src, s->flagScratch.data(), numSamples);
}

void RippleDetector::publishMovement (uint16 streamId, AudioBuffer<float>& buffer)
{
    RippleDetectorSettings* s = settings[streamId];

    const int numTraces = std::min ((int) s->movementChannels.size(), MovementFifo::MAX_TRACES);
    if (numTraces == 0)
        return;

    // The channels may belong to another stream (e.g. the headstage IMU's) with its own block length
    const uint16 sourceId = s->movSourceStreamId != 0 ? s->movSourceStreamId : streamId;
    const int sourceSamples = (int) getNumSamplesInBlock (sourceId);
    if (sourceSamples <= 0)
        return;

    // Block means of movDecimation samples, carried over between blocks
    int produced = 0;
    for (int t = 0; t < numTraces; t++)
        if ((int) s->movViewScratch[(size_t) t].size() < sourceSamples)
            s->movViewScratch[(size_t) t].resize ((size_t) sourceSamples);

    for (int i = 0; i < sourceSamples; i++)
    {
        for (int t = 0; t < numTraces; t++)
            s->movDecimSum[(size_t) t] += buffer.getSample (s->movementChannels[(size_t) t], i);

        if (++s->movDecimCount >= s->movDecimation)
        {
            for (int t = 0; t < numTraces; t++)
            {
                s->movViewScratch[(size_t) t][(size_t) produced] = (float) (s->movDecimSum[(size_t) t] / s->movDecimCount);
                s->movDecimSum[(size_t) t] = 0.0;
            }
            s->movDecimCount = 0;
            produced++;
        }
    }

    if (produced == 0)
        return;

    const float* src[MovementFifo::MAX_TRACES];
    for (int t = 0; t < numTraces; t++)
        src[t] = s->movViewScratch[(size_t) t].data();
    s->movFifo.write (src, numTraces, produced);
}

void RippleDetector::publishSilence (uint16 streamId, int numSamples)
{
    RippleDetectorSettings* s = settings[streamId];

    std::fill (s->flagScratch.begin(), s->flagScratch.begin() + numSamples, (uint8_t) 0);

    std::array<const float*, FeatureFifo::NUM_FEATURES> src;
    src.fill (s->silentScratch.data());
    s->viewerFifo.write (src, s->flagScratch.data(), numSamples);
}

bool RippleDetector::setRippleTtl (uint16 streamId, bool state, int sampleIndex, int64 firstSample)
{
    RippleDetectorSettings* s = settings[streamId];
    bool stimulated = false;

    if (state)
    {
        // Requested first: it is the latency path to the stimulus
        bool sent = laserTrigger.fire();

        if (s->stimOutputLine >= 0 && ! s->stimOutputHigh && stimOutputLockout.allow (Time::getHighResolutionTicks()))
        {
            addEvent (s->createEvent (s->stimOutputLine, firstSample + sampleIndex, true), sampleIndex);
            s->stimOutputHigh = true;
            s->stimOutputEnd = firstSample + sampleIndex + (int64) (stimOutputWidthMs.load() / 1000.0f * getDataStream (streamId)->getSampleRate());
            stimOutputSent++;
            sent = true;
        }

        // Only a trigger actually sent (not one dropped in the stimulation lockout) is relayed to other streams
        if (sent && firedStreams.size() < firedStreams.capacity())
            firedStreams.push_back (streamId);
        stimulated = sent;
    }

    addEvent (s->createEvent (s->rippleOutputChannel, firstSample + sampleIndex, state), sampleIndex);
    s->rippleTtlHigh = state;
    return stimulated;
}

void RippleDetector::processMovement (uint16 streamId, AudioBuffer<float>& buffer, int numSamples, int64 firstSample)
{
    RippleDetectorSettings* s = settings[streamId];

    if (s->movementChannels.empty())
        return;

    // The movement channels may belong to another stream (e.g. the headstage IMU's), which has its own
    // sample count in this block and its own rate. Window lengths are converted to this stream's samples,
    // so the movement times and the TTL placement stay in this stream's units (to within a block).
    const DataStream* source = s->movSourceStreamId != 0 ? getDataStream (s->movSourceStreamId) : nullptr;
    const int sourceSamples = source != nullptr ? (int) getNumSamplesInBlock (s->movSourceStreamId) : numSamples;
    if (sourceSamples <= 0)
        return;

    const double toThisStream = source != nullptr && source->getSampleRate() > 0.0f
                                    ? (double) getDataStream (streamId)->getSampleRate() / (double) source->getSampleRate()
                                    : 1.0;

    if (s->accAbsolute)
    {
        processAccelerometerVeto (streamId, buffer, sourceSamples, toThisStream, numSamples, firstSample);
        return;
    }

    const float* movData = nullptr;

    if (s->movSwitch.equalsIgnoreCase ("ACC"))
    {
        // Magnitude of the acceleration vector over all selected channels
        s->accMagnitude.assign ((size_t) sourceSamples, 0.0f);

        for (int chan : s->movementChannels)
        {
            const float* axis = buffer.getReadPointer (chan, 0);
            for (int i = 0; i < sourceSamples; i++)
                s->accMagnitude[(size_t) i] += axis[i] * axis[i];
        }

        for (int i = 0; i < sourceSamples; i++)
            s->accMagnitude[(size_t) i] = std::sqrt (s->accMagnitude[(size_t) i]);

        movData = s->accMagnitude.data();
    }
    else // EMG
    {
        movData = buffer.getReadPointer (s->movementChannels[0], 0);
    }

    const int window = std::max (1, std::min (s->rmsSamplesSetting, sourceSamples));

    s->movRmsValues.clear();
    s->movRmsNumSamples.clear();

    for (int start = 0; start < sourceSamples; start += window)
    {
        const int end = std::min (start + window, sourceSamples);
        const double rms = calculateRms (movData, start, end);

        if (s->isCalibrating)
        {
            s->movBaseline.accumulate (rms);
        }
        else
        {
            s->movRmsValues.push_back (rms);
            s->movRmsNumSamples.push_back (std::max (1, (int) std::lround ((end - start) * toThisStream)));
        }
    }

    if (! s->isCalibrating)
        evalMovement (streamId, firstSample, numSamples);
}

void RippleDetector::processAccelerometerVeto (uint16 streamId, AudioBuffer<float>& buffer, int sourceSamples, double toThisStream, int numSamples, int64 firstSample)
{
    RippleDetectorSettings* s = settings[streamId];

    const DataStream* source = s->movSourceStreamId != 0 ? getDataStream (s->movSourceStreamId) : getDataStream (streamId);
    if (source == nullptr)
        return;

    if (s->accDirty.exchange (false))
    {
        AccelerometerVeto::Settings a = s->accSettings;
        a.sampleRate = source->getSampleRate();
        s->accVeto.configure (a);
    }

    constexpr int MAX_AXES = 16;
    std::array<const float*, MAX_AXES> axes {};
    const int numAxes = std::min ((int) s->movementChannels.size(), MAX_AXES);
    for (int a = 0; a < numAxes; a++)
        axes[(size_t) a] = buffer.getReadPointer (s->movementChannels[(size_t) a], 0);

    // Sample by sample, so a change of state is placed at the movement sample that caused it
    // (converted to this stream's samples, to within one movement sample)
    std::array<const float*, MAX_AXES> at {};
    for (int i = 0; i < sourceSamples; i++)
    {
        for (int a = 0; a < numAxes; a++)
            at[(size_t) a] = axes[(size_t) a] + i;
        s->accVeto.process (at.data(), numAxes, 1);

        const bool moving = s->accVeto.isMoving();
        if (moving)
            s->movedInBlock = true;
        const int offset = jlimit (0, std::max (0, numSamples - 1), (int) std::lround ((i + 1) * toThisStream) - 1);

        if (moving && s->pluginEnabled)
        {
            s->pluginEnabled = false;
            addEvent (s->createEvent (s->movementOutputChannel, firstSample + offset, true), offset);

            // Do not leave the ripple line high while detection is blocked
            if (s->rippleTtlHigh)
                setRippleTtl (streamId, false, offset, firstSample);
        }
        else if (! moving && ! s->pluginEnabled)
        {
            s->pluginEnabled = true;
            addEvent (s->createEvent (s->movementOutputChannel, firstSample + offset, false), offset);
        }
    }

    s->accScore = (float) s->accVeto.getScore();
}

void RippleDetector::writeDecisionLogs()
{
    // Beside the recording when one was made this run, else in the recording parent directory
    File dir = CoreServices::getRecordingParentDirectory();
    const File recording = dir.getChildFile (CoreServices::getRecordingDirectoryName());
    if (recording.isDirectory())
        dir = recording;
    if (! dir.isDirectory())
        dir = File::getSpecialLocation (File::userDocumentsDirectory);

    const String stamp = Time::getCurrentTime().formatted ("%Y-%m-%d_%H-%M-%S");

    for (auto stream : getDataStreams())
    {
        RippleDetectorSettings* s = settings[stream->getStreamId()];
        const auto& records = s->decisions.getRecords();
        if (records.empty() && s->decisions.getDropped() == 0)
            continue;

        // The settings the decisions were made with, as comment lines
        String header;
        header << "# Ripple Detector " << String (getNodeId()) << ", stream " << stream->getName() << ", " << stamp << "\n";
        header << "# method " << s->method()->getName() << ", onset " << s->params.onsetSds << " SD, offset " << s->params.offsetSds
               << " SD, time thresh " << s->params.minDurationMs << " ms, smoothing " << s->params.smoothingMs
               << " ms, Hilbert window " << s->params.hilbertMs << " ms (0 = all-pass), refractory " << s->params.refractoryMs << " ms, detection rate " << s->detectionRate << " Hz\n";
        header << "# filter " << getFilterDescription (stream->getStreamId()) << "\n";
        header << "# noise channel " << (s->noiseInputChannel >= 0 ? String (s->noiseInputChannel) : String ("none"))
               << " (global index), use " << stream->getParameter ("noise_mode")->getValueAsString() << ", threshold " << s->noiseSds << " SD\n";
        header << "# calibration " << (s->calibGated() ? "on immobility" : "on all samples") << "\n";
        header << "# movement " << s->movSwitch;
        if (s->accAbsolute)
            header << ", threshold " << s->accSettings.threshold << " m/s2 over " << s->accSettings.windowMs
                   << " ms, gravity low-pass " << s->accSettings.gravityHz << " Hz, scale " << s->accSettings.scale;
        header << "\n";
        if (s->decisions.getDropped() > 0)
            header << "# " << (int) s->decisions.getDropped() << " later records were dropped (log full)\n";

        String name = stream->getName().retainCharacters ("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_");
        const File file = dir.getChildFile ("RippleDetector" + String (getNodeId()) + "_" + name + "_decisions_" + stamp + ".csv");

        if (s->decisions.writeCsv (file.getFullPathName().toStdString(), stream->getSampleRate(), header.toStdString()))
        {
            LOGC ("Ripple decisions (", stream->getName(), "): ", (int) s->firedOnsets.load(), " fired, ", (int) s->vetoedOnsets.load(), " vetoed by the noise channel, ", (int) s->movementBlockedOnsets.load(), " blocked by movement; written to ", file.getFullPathName());
        }
        else
        {
            LOGE ("Could not write the ripple decision log to ", file.getFullPathName());
        }
    }
}

// Calculate the RMS of data from position initIndex (included) to endIndex (not included)
double RippleDetector::calculateRms (const float* data, int initIndex, int endIndex)
{
    double sum = 0.0;
    for (int idx = initIndex; idx < endIndex; idx++)
        sum += (double) data[idx] * (double) data[idx];

    return std::sqrt (sum / (double) (endIndex - initIndex));
}

// Print calculated statistics
void RippleDetector::logCalibration (uint16 streamId)
{
    RippleDetectorSettings* s = settings[streamId];

    const String name = s->method()->getName();
    LOGC ("Calibration finished for stream ", streamId, " (", name, ")");
    LOGC ("Ripple channel -> ", name, " baseline mean: ", s->method()->getBaselineMean());
    LOGC ("Ripple channel -> ", name, " baseline std: ", s->method()->getBaselineStd());
    LOGC ("Ripple channel -> threshold (mean + ", s->params.onsetSds, " SD): ", s->method()->getOnsetThreshold());

    if (s->params.adaptiveBaseline)
        LOGC ("Ripple channel -> adaptive baseline, tau = ", s->params.adaptTauSeconds, " s");

    if (s->calibGated())
        LOGC ("Calibration -> ", s->calibUsedSeconds.load(), " s of immobility over ", s->calibElapsedSeconds.load(), " s");

    if (s->rippleFilter.isActive())
        LOGC ("Ripple channel -> in-plugin filter: ", getFilterDescription (streamId));

    if (s->noiseInputChannel >= 0)
        LOGC ("Noise channel -> ", s->noiseVetoesOnsets() ? "veto above " + String (s->noiseSds) + " SD" : String ("no veto"), s->noiseSubtracts() ? ", subtracted from the ripple channel" : "");

    if (s->movSwitchEnabled && s->accAbsolute)
    {
        LOGC ("Movement -> ACC m/s2: blocked while the mean dynamic acceleration over ", s->accSettings.windowMs, " ms is at or above ", s->accSettings.threshold, " m/s2 (scale ", s->accSettings.scale, ")");
    }
    else if (s->movSwitchEnabled)
    {
        String movSwitchStr = s->movSwitch.equalsIgnoreCase ("EMG") ? "EMG" : "Accel. Magnit.";

        LOGC (movSwitchStr, " RMS mean: ", s->movBaseline.getMean());
        LOGC (movSwitchStr, " RMS std: ", s->movBaseline.getStd());
        LOGC (movSwitchStr, " threshold amplifier: ", s->movSds);
        LOGC (movSwitchStr, " final RMS threshold: ", s->getMovThreshold());
    }
}

// Evaluate EMG/ACC signal to enable or disable ripple detection
void RippleDetector::evalMovement (uint16 streamId, int64 firstSample, int numSamples)
{
    RippleDetectorSettings* s = settings[streamId];
    const double movThreshold = s->getMovThreshold();

    int sampleOffset = 0;

    // Iterate over RMS blocks inside buffer
    for (size_t rmsIdx = 0; rmsIdx < s->movRmsValues.size(); rmsIdx++)
    {
        const double rms = s->movRmsValues[rmsIdx];
        const int samples = s->movRmsNumSamples[rmsIdx];

        // Counter: accumulate time above or below threshold
        if (rms > movThreshold)
        {
            s->counterMovUpThresh += samples;
            s->flagMovMinTimeDown = false;
        }
        else
        {
            s->counterMovDownThresh += samples;
            s->flagMovMinTimeUp = false;
            s->counterMovUpThresh = 0;
        }

        // Set flags when minimum time above or below threshold is achieved
        if (s->counterMovUpThresh > s->minMovSamplesAboveThresh)
        {
            s->flagMovMinTimeUp = true;
            s->counterMovDownThresh = 0; //Reset counterMovDownThresh only when there is movement for enough time
        }
        if (s->counterMovDownThresh > s->minMovSamplesBelowThresh)
        {
            s->flagMovMinTimeDown = true;
        }

        // Another stream's windows are converted to this stream's samples; keep the events in this block
        const int at = std::min (sampleOffset, std::max (0, numSamples - 1));

        // Disable plugin...
        if (s->pluginEnabled && s->flagMovMinTimeUp)
        {
            s->pluginEnabled = false;
            addEvent (s->createEvent (s->movementOutputChannel, firstSample + at, true), at);

            // Do not leave the ripple line high while detection is blocked
            if (s->rippleTtlHigh)
                setRippleTtl (streamId, false, at, firstSample);
        }
        // ... or enable plugin
        if (! s->pluginEnabled && s->flagMovMinTimeDown)
        {
            s->pluginEnabled = true;
            addEvent (s->createEvent (s->movementOutputChannel, firstSample + at, false), at);
        }

        sampleOffset += samples;
    }
}
