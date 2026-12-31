#include "RippleDetectorCanvas.h"
#include "RippleDetectorEditor.h"

#include <cfloat>
#include <cmath>

namespace
{
const int RANGE_OPTIONS[] = { 5, 10, 20, 50, 100, 200 }; // SD
const int WINDOW_OPTIONS[] = { 2, 5, 10, 30 }; // seconds
const int RAW_RANGE_OPTIONS[] = { 50, 100, 200, 500, 1000, 2000, 5000 }; // +/- uV
const float RAW_FRACTION = 0.3f; // share of the plot height given to the raw ripple trace
const float RAW_FRACTION_WITH_NOISE = 0.22f; // share each raw trace gets when the noise channel is shown too
const float Y_MIN = -3.0f; // SD; features are non-negative so they rarely go below this

const Colour TRACE_COLOUR (0x50, 0xa8, 0xff);
const Colour NOISE_COLOUR (0xc0, 0x78, 0xff);
const Colour VETO_COLOUR (0xff, 0x40, 0xa0);
const Colour RAW_COLOUR (0xd0, 0xd0, 0xd0);
const Colour ONSET_COLOUR (0xff, 0x50, 0x50);
const Colour EVENT_COLOUR (0x40, 0xd0, 0x70);
const Colour BLOCKED_COLOUR (0xff, 0x90, 0x20);
const Colour CALIBRATING_COLOUR (0x90, 0x90, 0x90);
const Colour PULSE_MODE_COLOUR (0xff, 0xc0, 0x30); // pulse test mode banner
const Colour MOVEMENT_COLOURS[] = { Colour (0xff, 0x70, 0x70), Colour (0x70, 0xe0, 0x70), Colour (0x70, 0xa0, 0xff),
                                    Colour (0xff, 0xc0, 0x40), Colour (0xd0, 0x80, 0xff), Colour (0x40, 0xd8, 0xd8) };
const float MOVEMENT_LANE_FRACTION = 0.05f; // share of the plot height per movement trace
const float MOVEMENT_MIN_FRACTION = 0.14f;
const float MOVEMENT_MAX_FRACTION = 0.36f;


/** Rounds a step to 1, 2 or 5 times a power of ten */
float niceStep (float rawStep)
{
    const float power = std::pow (10.0f, std::floor (std::log10 (rawStep)));
    const float m = rawStep / power;
    if (m < 1.5f)
        return power;
    if (m < 3.5f)
        return 2.0f * power;
    if (m < 7.5f)
        return 5.0f * power;
    return 10.0f * power;
}
} // namespace

// ---------------------------------------------------------------- StreamDisplay

void RippleDetectorCanvas::StreamDisplay::reset (float sampleRate)
{
    rate = sampleRate;
    binSamples = std::max (1.0, (double) sampleRate * BIN_MS / 1000.0);
    binFill = 0.0;
    bins.assign ((size_t) (HISTORY_SECONDS * 1000 / BIN_MS), Bin());
    head = 0;
    count = 0;
    clearCurrent();
}

void RippleDetectorCanvas::StreamDisplay::clearCurrent()
{
    current.mn.fill (FLT_MAX);
    current.mx.fill (-FLT_MAX);
    current.flags = 0;
    samplesInBin = 0;
}

void RippleDetectorCanvas::StreamDisplay::accumulate (const float* const* values, const uint8_t* flags, int numSamples)
{
    for (int i = 0; i < numSamples; i++)
    {
        for (int f = 0; f < NUM_FEATURES; f++)
        {
            const float v = values[f][i];
            current.mn[(size_t) f] = std::min (current.mn[(size_t) f], v);
            current.mx[(size_t) f] = std::max (current.mx[(size_t) f], v);
        }
        current.flags |= flags[i];

        samplesInBin++;
        if ((binFill += 1.0) >= binSamples)
        {
            binFill -= binSamples;
            push();
        }
    }
}

void RippleDetectorCanvas::StreamDisplay::push()
{
    if (bins.empty())
        return;

    bins[head] = current;
    head = (head + 1) % bins.size();
    count = std::min (count + 1, bins.size());
    clearCurrent();
}

const RippleDetectorCanvas::Bin* RippleDetectorCanvas::StreamDisplay::fromNewest (size_t age) const
{
    if (age >= count)
        return nullptr;

    const size_t index = (head + bins.size() - 1 - age) % bins.size();
    return &bins[index];
}

// ---------------------------------------------------------------- MovementDisplay

void RippleDetectorCanvas::MovementDisplay::reset (const RippleDetector::MovementView& view)
{
    names = view.names;
    rate = view.rate;
    version = view.version;
    sourceName = view.sourceName;
    gating = view.gating;

    const size_t capacity = (size_t) std::max (1.0f, rate * (float) HISTORY_SECONDS);
    traces.assign ((size_t) std::min (names.size(), MovementFifo::MAX_TRACES), std::vector<float> (capacity, 0.0f));
    head = 0;
    count = 0;
}

void RippleDetectorCanvas::MovementDisplay::push (const float* const* values, int numTraces, int numSamples)
{
    if (traces.empty())
        return;

    const size_t capacity = traces[0].size();
    for (int i = 0; i < numSamples; i++)
    {
        for (int t = 0; t < std::min (numTraces, (int) traces.size()); t++)
            traces[(size_t) t][head] = values[t][i];
        head = (head + 1) % capacity;
        count = std::min (count + 1, capacity);
    }
}

float RippleDetectorCanvas::MovementDisplay::fromNewest (int trace, size_t age) const
{
    const auto& ring = traces[(size_t) trace];
    return ring[(head + ring.size() - 1 - age) % ring.size()];
}

// ---------------------------------------------------------------- Canvas

RippleDetectorCanvas::RippleDetectorCanvas (RippleDetector* processor_) : Visualizer (processor_),
                                                                          processor (processor_)
{
    refreshRate = 30; // Hz

    FontOptions labelFont ("Inter", "Regular", 14.0f);

    streamLabel = std::make_unique<Label> ("Stream", "No stream");
    streamLabel->setFont (FontOptions ("Inter", "Medium", 15.0f));
    addAndMakeVisible (streamLabel.get());

    rangeLabel = std::make_unique<Label> ("RangeLabel", "Range:");
    rangeLabel->setFont (labelFont);
    addAndMakeVisible (rangeLabel.get());

    rangeCombo = std::make_unique<ComboBox> ("Range");
    for (int r : RANGE_OPTIONS)
        rangeCombo->addItem (String (r) + " SD", r);
    rangeCombo->setSelectedId (20, dontSendNotification);
    rangeCombo->addListener (this);
    addAndMakeVisible (rangeCombo.get());

    windowLabel = std::make_unique<Label> ("WindowLabel", "Window:");
    windowLabel->setFont (labelFont);
    addAndMakeVisible (windowLabel.get());

    windowCombo = std::make_unique<ComboBox> ("Window");
    for (int w : WINDOW_OPTIONS)
        windowCombo->addItem (String (w) + " s", w);
    windowCombo->setSelectedId (5, dontSendNotification);
    windowCombo->addListener (this);
    addAndMakeVisible (windowCombo.get());

    rawRangeLabel = std::make_unique<Label> ("RawRangeLabel", "Raw:");
    rawRangeLabel->setFont (labelFont);
    addAndMakeVisible (rawRangeLabel.get());

    rawRangeCombo = std::make_unique<ComboBox> ("RawRange");
    for (int r : RAW_RANGE_OPTIONS)
        rawRangeCombo->addItem (String::fromUTF8 ("\xc2\xb1") + String (r) + String::fromUTF8 (" \xc2\xb5V"), r);
    rawRangeCombo->setSelectedId (500, dontSendNotification);
    rawRangeCombo->addListener (this);
    addAndMakeVisible (rawRangeCombo.get());

    // Tuning panel: the hyperparameters that are not on the editor (plus the method and its
    // threshold, so that everything can be tuned here while watching the feature)
    panelViewport.setViewedComponent (&panelContent, false);
    panelViewport.setScrollBarsShown (true, false);
    panelViewport.setScrollBarThickness (8);
    addAndMakeVisible (panelViewport);

    panelTitle = std::make_unique<Label> ("PanelTitle", "Tuning");
    panelTitle->setFont (FontOptions ("Inter", "Medium", 16.0f));
    panelContent.addAndMakeVisible (panelTitle.get());

    addSection ("Detection");
    addTuningRow ("detect_method", RowKind::ComboBox);
    addTuningRow ("pulse_sds", RowKind::TextBox);
    addTuningRow ("pulse_thresh", RowKind::TextBox);
    addTuningRow ("pulse_width", RowKind::TextBox);
    addTuningRow ("pulse_lockout", RowKind::TextBox);
    addTuningRow ("ripple_std", RowKind::TextBox);
    addTuningRow ("ripple_std_off", RowKind::TextBox);
    addTuningRow ("time_thresh", RowKind::TextBox);
    addTuningRow ("refr_time", RowKind::TextBox);
    addTuningRow ("smooth_ms", RowKind::TextBox);
    addTuningRow ("hilbert_ms", RowKind::TextBox);
    addTuningRow ("max_dur", RowKind::TextBox);
    addTuningRow ("rms_samples", RowKind::TextBox);

    addSection ("Baseline");
    addTuningRow ("baseline", RowKind::ComboBox);
    addTuningRow ("adapt_tau", RowKind::TextBox);

    addSection ("Filter");
    addTuningRow ("filter", RowKind::ComboBox);
    addTuningRow ("filt_lo", RowKind::TextBox);
    addTuningRow ("filt_hi", RowKind::TextBox);
    addTuningRow ("filt_order", RowKind::TextBox);
    addTuningRow ("notch_hz", RowKind::TextBox);

    addSection ("Noise veto");
    addTuningRow ("noise_mode", RowKind::ComboBox);
    addTuningRow ("noise_std", RowKind::TextBox);

    addSection ("Movement");
    addTuningRow ("mov_std", RowKind::TextBox);
    addTuningRow ("min_time_st", RowKind::TextBox);
    addTuningRow ("min_time_mov", RowKind::TextBox);
    addTuningRow ("acc_thresh", RowKind::TextBox);
    addTuningRow ("acc_window", RowKind::TextBox);
    addTuningRow ("acc_scale", RowKind::TextBox);

    addSection ("Stimulus");
    addTuningRow ("stim_lockout", RowKind::TextBox, false);
    addTuningRow ("stim_width", RowKind::TextBox, false);
    addTuningRow ("stim_in", RowKind::TtlLine);

    addSection ("Laser link");
    addTuningRow ("laser_host", RowKind::TextBox, false);
    addTuningRow ("laser_transport", RowKind::ComboBox, false);
    addTuningRow ("laser_udp_port", RowKind::TextBox, false);
    addTuningRow ("laser_port", RowKind::TextBox, false);

    calibrateButton = std::make_unique<UtilityButton> ("CALIBRATE");
    calibrateButton->setRadius (3.0f);
    calibrateButton->setTooltip ("Re-estimate the baseline mean and SD of the detection method's feature over 20 s. No ripples are reported while calibrating.");
    calibrateButton->addListener (this);
    panelContent.addAndMakeVisible (calibrateButton.get());

    statsLabel = std::make_unique<Label> ("Stats", "");
    statsLabel->setFont (FontOptions ("Inter", "Regular", 13.0f));
    statsLabel->setJustificationType (Justification::topLeft);
    statsLabel->setMinimumHorizontalScale (1.0f);
    panelContent.addAndMakeVisible (statsLabel.get());
}

void RippleDetectorCanvas::addSection (const String& title)
{
    auto* label = sectionLabels.add (new Label ("Section", title.toUpperCase()));
    label->setFont (FontOptions ("Inter", "Semi Bold", 12.0f));
    // No colour of its own, so it follows the theme like the other labels (grey vanished on the grey panel)
    panelContent.addAndMakeVisible (label);

    TuningRow row;
    row.header = label;
    tuningRows.push_back (row);
}

void RippleDetectorCanvas::addTuningRow (const String& name, RowKind kind, bool streamScope)
{
    Parameter* param = streamScope ? processor->getStreamParameter (name) : processor->getParameter (name);
    if (param == nullptr)
        return;

    const int rowWidth = PANEL_WIDTH - 40;
    ParameterEditor* editor;
    switch (kind)
    {
        case RowKind::ComboBox:
            editor = new ComboBoxParameterEditor (param, 20, rowWidth);
            break;
        case RowKind::TtlLine:
            editor = new TtlLineParameterEditor (param, nullptr, 20, rowWidth);
            break;
        default:
            editor = new TextBoxParameterEditor (param, 20, rowWidth);
            break;
    }

    if (kind != RowKind::TtlLine)
        editor->setLayout (ParameterEditor::Layout::nameOnLeft);
    tuningEditors.add (editor);
    panelContent.addAndMakeVisible (editor);

    TuningRow row;
    row.editor = editor;
    row.name = name;
    row.streamScope = streamScope;
    tuningRows.push_back (row);
}

ParameterEditor* RippleDetectorCanvas::getTuningEditor (const String& name) const
{
    for (const auto& row : tuningRows)
        if (row.editor != nullptr && row.name == name)
            return row.editor;
    return nullptr;
}

void RippleDetectorCanvas::setTuningRowVisible (const String& name, bool visible)
{
    if (auto* ed = getTuningEditor (name))
        ed->setVisible (visible);
}

void RippleDetectorCanvas::updateTuningEditors()
{
    // Stream-scoped settings follow the stream selected in the editor; the processor's are shared
    DataStream* stream = processor->getDataStream (currentStreamId());

    for (auto& row : tuningRows)
    {
        if (row.editor == nullptr)
            continue;

        if (row.streamScope)
            row.editor->setParameter (stream != nullptr && stream->hasParameter (row.name) ? stream->getParameter (row.name) : nullptr);

        row.editor->updateView();
    }
}

uint16 RippleDetectorCanvas::currentStreamId() const
{
    if (processor->getEditor() == nullptr)
        return 0;

    return processor->getEditor()->getCurrentStream();
}

void RippleDetectorCanvas::updateSettings()
{
    const uint16 streamId = currentStreamId();

    // The viewer shows the stream detection runs on (another stream's when Ripple Input is one of its channels)
    if (auto* stream = processor->getDataStream (streamId))
    {
        const String detected = processor->getDetectionStreamName (streamId);
        streamLabel->setText (stream->getName() + (detected != stream->getName() ? String::fromUTF8 ("  \xe2\x86\x90 ") + detected : String())
                                  + "  (" + String (processor->getDetectionRate (streamId), 0) + " Hz)",
                              dontSendNotification);
    }
    else
        streamLabel->setText ("No stream", dontSendNotification);

    // Keep display rings only for streams that still exist
    std::map<uint16, StreamDisplay> kept;
    for (auto s : processor->getDataStreams())
    {
        auto it = displays.find (s->getStreamId());
        const float rate = processor->getDetectionRate (s->getStreamId());
        if (it != displays.end() && ! it->second.bins.empty() && it->second.rate == rate)
            kept[s->getStreamId()] = std::move (it->second);
        else
            kept[s->getStreamId()].reset (rate);
    }
    displays = std::move (kept);

    updateTuningEditors();
    updateParameterVisibility();
    updateCalibrationInfo();
    repaint();
}

void RippleDetectorCanvas::updateCalibrationInfo()
{
    const uint16 streamId = currentStreamId();
    const bool acquiring = processor->getEditor() != nullptr && processor->getEditor()->acquisitionIsActive;
    const bool calibrating = acquiring && processor->isCalibrating (streamId);

    RippleDetectorEditor::updateCalibrateButton (*calibrateButton, processor, streamId, acquiring);
    const int testMode = processor->getTestMode (streamId);

    // Stimulation latency and laser lines, shown in every mode
    auto latencyAndLaserText = [this, streamId]()
    {
        String t;

        // This stream's Stim. Input, then any other stream's: a stimulus triggered from this stream
        // (e.g. a File Reader's) can return on the acquisition board's stream
        for (auto stream : processor->getDataStreams())
        {
            const uint16 id = stream->getStreamId();
            const int line = processor->getStimInputLine (id);
            if (line < 0)
                continue;

            const auto lat = processor->getLatencyStats (id);
            const bool here = id == streamId;
            if (! here && lat.matched == 0)
                continue; // other streams only once they have paired something

            const String where = here ? String() : " (" + stream->getName() + ", from sending)";
            if (lat.matched > 0)
                t += "\nStim latency" + where + ": " + String (lat.meanMs, 1) + " ms mean (" + String (lat.minMs, 1) + "-"
                     + String (lat.maxMs, 1) + "), n = " + String ((int) lat.matched)
                     + "\n  " + String (lat.meanDecisionMs, 1) + " ms after the decision; last " + String (lat.lastMs, 1)
                     + "\n  no stimulus: " + String ((int) lat.missed) + ", no onset: " + String ((int) lat.unmatched);
            else if (lat.missed > 0 || lat.unmatched > 0)
                t += "\nStim latency: no pairs yet (no stimulus: " + String ((int) lat.missed)
                     + ", no onset: " + String ((int) lat.unmatched) + ")";
            else
                t += "\nStim latency: waiting for input line " + String (line + 1);
        }

        const LaserTrigger& laser = processor->getLaserTrigger();
        const auto ls = laser.getStats();
        if (ls.requested > 0)
        {
            const bool udp = laser.getTransport() == LaserTrigger::Transport::Udp;
            t += "\nLaser (" + String (udp ? "UDP" : "HTTP") + "): sent " + String ((int) ls.requested) + ", fired "
                 + String ((int) ls.fired) + ", busy " + String ((int) ls.busy) + ", no answer " + String ((int) ls.failed)
                 + "\n  suppressed by Stim. Lockout: " + String ((int) ls.suppressed)
                 + "\n  " + String (udp ? "round trip " : "to Pi reply ") + String (ls.meanMs, 2) + " ms (max "
                 + String (ls.maxMs, 2) + ")";
            if (udp && ls.fired > 0)
                t += "\n  in Pi " + String (ls.meanPiUs, 0) + String::fromUTF8 (" \xc2\xb5s (max ") + String (ls.maxPiUs, 0) + ")";
        }

        if (processor->getStimOutputSent() > 0)
            t += "\nStim. Output: sent " + String ((int) processor->getStimOutputSent())
                 + "\n  suppressed by Stim. Lockout: " + String ((int) processor->getStimOutputSuppressed());

        return t;
    };

    String text;
    if (streamId == 0)
    {
        text = "";
    }
    else if (testMode == RippleDetector::TEST_OFF && ! processor->hasRippleInput (streamId))
    {
        text = "Ripple Input is None: nothing is detected on this stream.";
    }
    else if (testMode == RippleDetector::TEST_PULSE)
    {
        const auto ts = processor->getTestStats (streamId);
        const String uv = String::fromUTF8 (" \xc2\xb5V");
        text = "Pulse test mode: rising edges above\nmax(" + String (ts.thresholdSds, 1) + " x noise SD, " + String (ts.minStepUv, 0) + uv
               + ") for " + String (ts.minWidthMs, 1) + " ms.\n";
        text += ts.thresholdNowUv > 0.0f ? "Noise SD " + String (ts.noiseSdUv, 1) + uv + ", threshold " + String (ts.thresholdNowUv, 0) + uv + ".\n"
                                         : String ("Estimating the noise...\n");
        text += "Pulses detected: " + String ((int) ts.triggered) + ", too short: " + String ((int) ts.rejected);
        text += latencyAndLaserText();
    }
    else if (calibrating)
    {
        const int percent = (int) std::round (100.0f * std::max (0.0f, processor->getCalibrationProgress (streamId)));
        text = "Calibrating " + processor->getMethodName (streamId) + " (" + String (percent)
               + "% of 20 s).\nNo ripples are reported until this finishes.";
    }
    else if (const DetectionParams* params = processor->getStreamParams (streamId))
    {
        const double mean = processor->getBaselineMean (streamId);
        const double sd = processor->getBaselineStd (streamId);
        if (sd > 0.0)
        {
            const String name = processor->getMethodName (streamId);
            text = "Baseline " + name + ": mean " + String (mean, name == "TKEO" ? 6 : 2) + ", SD " + String (sd, name == "TKEO" ? 6 : 2)
                   + "\nOnset: mean + " + String (params->onsetSds, 1) + " SD";
            if (name != "RMS")
                text += ", offset: mean + " + String (std::min (params->offsetSds, params->onsetSds), 1) + " SD";

            const double noiseSd = processor->getNoiseBaselineStd (streamId);
            if (processor->hasNoiseChannel (streamId) && noiseSd > 0.0)
            {
                const double noiseMean = processor->getNoiseBaselineMean (streamId);
                text += "\nNoise " + name + ": mean " + String (noiseMean, name == "TKEO" ? 6 : 2) + ", SD " + String (noiseSd, name == "TKEO" ? 6 : 2)
                        + "\nVetoed by noise: " + String ((int) processor->getVetoedOnsets (streamId));
            }

            if (processor->getFilterDescription (streamId) != "Off")
                text += "\nFilter: " + processor->getFilterDescription (streamId);

            if (processor->isAccAbsolute (streamId))
                text += "\nMovement: " + String (processor->getAccScore (streamId), 2) + " m/s2 (block at "
                        + String (processor->getAccThreshold (streamId), 2) + ")";

            text += "\nOnsets fired: " + String ((int) processor->getFiredOnsets (streamId))
                    + ", blocked by movement: " + String ((int) processor->getMovementBlockedOnsets (streamId));

            text += latencyAndLaserText();
        }
        else
        {
            text = "Not calibrated yet. Calibration starts\nautomatically with acquisition.";
        }
    }

    statsLabel->setText (text, dontSendNotification);
}

void RippleDetectorCanvas::updateParameterVisibility()
{
    const uint16 streamId = currentStreamId();
    DataStream* stream = processor->getDataStream (streamId);

    // Pulse test mode shows its own settings in place of the ripple settings
    const bool pulse = processor->getTestMode (streamId) == RippleDetector::TEST_PULSE;
    const String method = processor->getMethodName (streamId);

    for (auto* name : { "ripple_std", "time_thresh", "refr_time", "rms_samples", "baseline" })
        setTuningRowVisible (name, ! pulse);

    for (auto* name : { "pulse_sds", "pulse_thresh", "pulse_width", "pulse_lockout" })
        setTuningRowVisible (name, pulse);

    // Envelope, TKEO and Hilbert have an offset threshold, smoothing and a maximum duration
    const bool hysteresis = ! pulse && ! method.equalsIgnoreCase ("RMS");
    for (auto* name : { "ripple_std_off", "smooth_ms", "max_dur" })
        setTuningRowVisible (name, hysteresis);

    setTuningRowVisible ("hilbert_ms", ! pulse && method.equalsIgnoreCase ("Hilbert"));

    bool adaptive = false;
    int filterMode = 0;
    bool hasNoise = false;
    bool movement = false;
    bool accAbsolute = false;
    if (stream != nullptr)
    {
        if (auto* p = stream->getParameter ("baseline"))
            adaptive = p->getValueAsString().equalsIgnoreCase ("Adaptive");
        if (auto* p = stream->getParameter ("filter"))
            filterMode = ((CategoricalParameter*) p)->getSelectedIndex();
        if (auto* p = stream->getParameter ("noise_channel"))
            hasNoise = ((CategoricalParameter*) p)->getSelectedIndex() > 0;
        if (auto* p = stream->getParameter ("mov_detect"))
        {
            movement = ! p->getValueAsString().equalsIgnoreCase ("OFF");
            accAbsolute = p->getValueAsString().equalsIgnoreCase ("ACC m/s2");
        }
    }

    setTuningRowVisible ("adapt_tau", adaptive && ! pulse);

    // The in-plugin filter's settings while it is on (band edges and order only for Band+Notch)
    setTuningRowVisible ("filter", ! pulse);
    for (auto* name : { "filt_lo", "filt_hi", "filt_order" })
        setTuningRowVisible (name, ! pulse && filterMode == 2);
    setTuningRowVisible ("notch_hz", ! pulse && filterMode > 0);

    // The noise channel's settings once one is chosen (it is picked in the editor)
    for (auto* name : { "noise_mode", "noise_std" })
        setTuningRowVisible (name, ! pulse && hasNoise);

    // Movement thresholds while Mov. Detect is on: SD and minimum times, or the absolute ACC threshold
    for (auto* name : { "mov_std", "min_time_st", "min_time_mov" })
        setTuningRowVisible (name, movement && ! accAbsolute);
    for (auto* name : { "acc_thresh", "acc_window", "acc_scale" })
        setTuningRowVisible (name, accAbsolute);

    // Only the port of the chosen laser transport
    const bool http = processor->getParameter ("laser_transport")->getValueAsString().equalsIgnoreCase ("HTTP");
    setTuningRowVisible ("laser_udp_port", ! http);
    setTuningRowVisible ("laser_port", http);

    // A section title is shown while any of its settings is
    Label* header = nullptr;
    bool any = false;
    for (const auto& row : tuningRows)
    {
        if (row.header != nullptr)
        {
            if (header != nullptr)
                header->setVisible (any);
            header = row.header;
            any = false;
        }
        else if (row.editor != nullptr && row.editor->isVisible())
            any = true;
    }
    if (header != nullptr)
        header->setVisible (any);

    resized();
}

void RippleDetectorCanvas::beginAnimation()
{
    // Discard whatever queued up while the viewer was not running
    pullData (true);
    startCallbacks();
}

void RippleDetectorCanvas::endAnimation()
{
    stopCallbacks();
}

void RippleDetectorCanvas::refresh()
{
    pullData (false);
    updateCalibrationInfo();
    repaint (plotArea);
}

void RippleDetectorCanvas::refreshState()
{
    repaint();
}

void RippleDetectorCanvas::pullData (bool discard)
{
    for (auto stream : processor->getDataStreams())
    {
        const uint16 streamId = stream->getStreamId();
        FeatureFifo* fifo = processor->getFeatureFifo (streamId);
        if (fifo == nullptr)
            continue;

        auto it = displays.find (streamId);
        if (it == displays.end())
        {
            displays[streamId].reset (processor->getDetectionRate (streamId));
            it = displays.find (streamId);
        }
        StreamDisplay& display = it->second;

        fifo->read ([&] (int start, int size)
                    {
                        if (discard)
                            return;

                        const float* values[NUM_FEATURES];
                        for (int f = 0; f < NUM_FEATURES; f++)
                            values[f] = fifo->getValues (f, start);

                        display.accumulate (values, fifo->getFlags (start), size);
                    });

        // Movement channels: start afresh whenever they change
        if (MovementFifo* movFifo = processor->getMovementFifo (streamId))
        {
            MovementDisplay& md = movDisplays[streamId];
            const auto view = processor->getMovementView (streamId);
            if (md.version != view.version || md.traces.empty() != view.names.isEmpty())
                md.reset (view);
            md.gating = view.gating;

            const int numTraces = (int) md.traces.size();
            movFifo->read ([&] (int start, int size)
                           {
                               if (discard || numTraces == 0)
                                   return;

                               const float* values[MovementFifo::MAX_TRACES];
                               for (int t = 0; t < numTraces; t++)
                                   values[t] = movFifo->getValues (t, start);
                               md.push (values, numTraces, size);
                           });
        }
    }
}

void RippleDetectorCanvas::resized()
{
    const int width = getWidth();
    const int height = getHeight();

    // Toolbar
    int x = 10;
    streamLabel->setBounds (x, 8, 260, 20);
    x += 270;
    rangeLabel->setBounds (x, 8, 55, 20);
    rangeCombo->setBounds (x + 55, 8, 80, 20);
    x += 145;
    windowLabel->setBounds (x, 8, 60, 20);
    windowCombo->setBounds (x + 60, 8, 70, 20);
    x += 140;
    rawRangeLabel->setBounds (x, 8, 40, 20);
    rawRangeCombo->setBounds (x + 40, 8, 95, 20);

    // Tuning panel, scrolling when the tab is short
    panelViewport.setBounds (width - PANEL_WIDTH, TOOLBAR_HEIGHT, PANEL_WIDTH, height - TOOLBAR_HEIGHT);
    const int contentWidth = PANEL_WIDTH - panelViewport.getScrollBarThickness();
    const int rowX = 15;
    const int rowWidth = PANEL_WIDTH - 40;
    int y = 10;
    panelTitle->setBounds (rowX, y, rowWidth, 20);
    y += 26;

    for (const auto& row : tuningRows)
    {
        if (row.header != nullptr && row.header->isVisible())
        {
            row.header->setBounds (rowX - 4, y + 4, rowWidth, 16);
            y += 22;
        }
        else if (row.editor != nullptr && row.editor->isVisible())
        {
            row.editor->setBounds (rowX, y, rowWidth, 20);
            y += 26;
        }
    }

    calibrateButton->setBounds (rowX, y + 10, 100, 22);
    statsLabel->setBounds (rowX, y + 38, contentWidth - 25, 200);
    panelContent.setSize (contentWidth, y + 38 + 200);

    plotArea = Rectangle<int> (10, TOOLBAR_HEIGHT + 10, width - PANEL_WIDTH - 20, height - TOOLBAR_HEIGHT - 20);
}

void RippleDetectorCanvas::paint (Graphics& g)
{
    g.fillAll (findColour (ThemeColours::componentParentBackground));

    // Toolbar and panel backgrounds
    g.setColour (findColour (ThemeColours::componentBackground));
    g.fillRect (0, 0, getWidth(), TOOLBAR_HEIGHT);
    g.fillRect (getWidth() - PANEL_WIDTH, TOOLBAR_HEIGHT, PANEL_WIDTH, getHeight() - TOOLBAR_HEIGHT);

    drawPlot (g);
}

bool RippleDetectorCanvas::columnStats (const StreamDisplay* display, size_t numBins, int width, int px, int feature,
                                        float& mn, float& mx, uint8_t& flags)
{
    // Bins covered by this pixel column, oldest on the left
    const size_t b0 = (size_t) ((double) px * (double) numBins / (double) width);
    size_t b1 = (size_t) ((double) (px + 1) * (double) numBins / (double) width);
    if (b1 <= b0)
        b1 = b0 + 1;

    mn = FLT_MAX;
    mx = -FLT_MAX;
    flags = 0;
    bool any = false;

    for (size_t b = b0; b < b1; b++)
    {
        const Bin* bin = display->fromNewest (numBins - 1 - b);
        if (bin == nullptr || bin->mn[(size_t) feature] > bin->mx[(size_t) feature])
            continue;

        mn = std::min (mn, bin->mn[(size_t) feature]);
        mx = std::max (mx, bin->mx[(size_t) feature]);
        flags |= bin->flags;
        any = true;
    }

    return any;
}

void RippleDetectorCanvas::drawRaw (Graphics& g, Rectangle<int> area, const StreamDisplay* display, size_t numBins,
                                    int feature, const String& title, Colour colour, uint8_t shadeFlags)
{
    const int axisLeft = 44;
    Rectangle<int> plot = area.withTrimmedLeft (axisLeft);
    if (plot.getWidth() <= 0 || plot.getHeight() <= 0)
        return;

    g.setColour (findColour (ThemeColours::windowBackground));
    g.fillRect (plot);

    const float range = (float) rawRangeCombo->getSelectedId();
    auto yFor = [&] (float uv)
    {
        const float t = (uv + range) / (2.0f * range);
        return (float) plot.getBottom() - t * (float) plot.getHeight();
    };

    if (display != nullptr && display->count > 0)
    {
        const int w = plot.getWidth();
        for (int px = 0; px < w; px++)
        {
            float mn, mx;
            uint8_t flags;
            if (! columnStats (display, numBins, w, px, feature, mn, mx, flags))
                continue;

            const int x = plot.getX() + px;
            flags &= shadeFlags;
            if (flags & FeatureFifo::TTL_HIGH)
            {
                g.setColour (EVENT_COLOUR.withAlpha (0.35f));
                g.drawVerticalLine (x, (float) plot.getY(), (float) plot.getBottom());
            }
            if (flags & FeatureFifo::NOISE)
            {
                g.setColour (NOISE_COLOUR.withAlpha (0.25f));
                g.drawVerticalLine (x, (float) plot.getY(), (float) plot.getBottom());
            }
            if (flags & FeatureFifo::VETOED)
            {
                g.setColour (VETO_COLOUR.withAlpha (0.35f));
                g.drawVerticalLine (x, (float) plot.getY(), (float) plot.getBottom());
            }
            if (flags & FeatureFifo::TTL_ONSET)
            {
                g.setColour (EVENT_COLOUR); // the output TTL's onset, solid so a 10 ms pulse stays visible
                g.drawVerticalLine (x, (float) plot.getY(), (float) plot.getBottom());
            }

            const float yTop = jlimit ((float) plot.getY(), (float) plot.getBottom(), yFor (mx));
            const float yBottom = jlimit ((float) plot.getY(), (float) plot.getBottom(), yFor (mn));
            g.setColour (colour);
            g.drawVerticalLine (x, yTop, std::max (yBottom, yTop + 1.0f));
        }
    }

    g.setColour (findColour (ThemeColours::outline).withAlpha (0.6f));
    g.drawHorizontalLine ((int) yFor (0.0f), (float) plot.getX(), (float) plot.getRight());
    g.setColour (findColour (ThemeColours::outline));
    g.drawRect (plot);

    g.setColour (findColour (ThemeColours::defaultText));
    g.setFont (FontOptions ("Inter", "Regular", 12.0f));
    for (float uv : { -range, 0.0f, range })
        g.drawText (String (uv, 0), area.getX(), (int) yFor (uv) - 8, axisLeft - 6, 16, Justification::centredRight);

    g.setFont (FontOptions ("Inter", "Medium", 13.0f));
    g.setColour (colour);
    g.drawText (title, plot.getX() + 8, plot.getY() + 4, 320, 18, Justification::centredLeft);
}

void RippleDetectorCanvas::drawMovement (Graphics& g, Rectangle<int> area, const MovementDisplay& display, int windowSeconds)
{
    const int axisLeft = 44;
    Rectangle<int> plot = area.withTrimmedLeft (axisLeft);
    if (plot.getWidth() <= 0 || plot.getHeight() <= 0)
        return;

    g.setColour (findColour (ThemeColours::windowBackground));
    g.fillRect (plot);

    const int numTraces = (int) display.traces.size();
    const size_t windowSamples = (size_t) std::max (1.0f, display.rate * (float) windowSeconds);
    const size_t shown = std::min (windowSamples, display.count);
    const int w = plot.getWidth();
    const float laneHeight = (float) plot.getHeight() / (float) numTraces;

    g.setFont (FontOptions ("Inter", "Regular", 11.0f));

    for (int t = 0; t < numTraces; t++)
    {
        const Colour colour = MOVEMENT_COLOURS[t % (int) (sizeof (MOVEMENT_COLOURS) / sizeof (MOVEMENT_COLOURS[0]))];
        const float laneTop = (float) plot.getY() + laneHeight * (float) t;

        if (t > 0)
        {
            g.setColour (findColour (ThemeColours::outline).withAlpha (0.3f));
            g.drawHorizontalLine ((int) laneTop, (float) plot.getX(), (float) plot.getRight());
        }

        // Each trace in its own lane, scaled to its range over the window (the units differ: g, deg/s, ...)
        float lo = FLT_MAX, hi = -FLT_MAX;
        for (size_t age = 0; age < shown; age++)
        {
            const float v = display.fromNewest (t, age);
            lo = std::min (lo, v);
            hi = std::max (hi, v);
        }

        if (shown > 0)
        {
            const float span = hi - lo > 1e-9f ? hi - lo : 1.0f;
            const float mid = 0.5f * (hi + lo);
            auto yFor = [&] (float v)
            {
                const float u = hi - lo > 1e-9f ? (v - lo) / span : 0.5f + (v - mid);
                return laneTop + laneHeight - 2.0f - u * (laneHeight - 4.0f);
            };

            // The newest sample at the right edge; one min/max span per pixel column, joined to the previous column
            g.setColour (colour);
            float previous = 0.0f;
            bool havePrevious = false;
            for (int px = 0; px < w; px++)
            {
                // Ages covered by this column (oldest on the left)
                const double a0 = (double) (w - px) * (double) windowSamples / (double) w;
                const double a1 = (double) (w - px - 1) * (double) windowSamples / (double) w;
                size_t ageHi = (size_t) a0;
                const size_t ageLo = (size_t) a1;
                if (ageLo >= shown)
                    continue;
                ageHi = std::min (std::max (ageHi, ageLo + 1), shown);

                float mn = FLT_MAX, mx = -FLT_MAX;
                for (size_t age = ageLo; age < ageHi; age++)
                {
                    const float v = display.fromNewest (t, age);
                    mn = std::min (mn, v);
                    mx = std::max (mx, v);
                }
                if (havePrevious)
                {
                    mn = std::min (mn, previous);
                    mx = std::max (mx, previous);
                }
                previous = display.fromNewest (t, ageLo);
                havePrevious = true;

                const float yTop = yFor (mx);
                g.drawVerticalLine (plot.getX() + px, yTop, std::max (yFor (mn), yTop + 1.0f));
            }
        }

        // Name on the left, range on the right, each on the plot background so the trace does not hide it
        const int textHeight = (int) std::min (laneHeight, 14.0f);
        auto label = [&] (const String& text, int x, Justification justification)
        {
            // Measured text would create JUCE objects in this plugin that the GUI's JUCE frees, which
            // trips its leak detector; ~6 px per character of 11 px Inter is close enough for a box
            const int width = 6 * text.length() + 8;
            Rectangle<int> box (justification == Justification::centredLeft ? x : x - width, (int) laneTop + 1, width, textHeight);
            g.setColour (findColour (ThemeColours::windowBackground).withAlpha (0.85f));
            g.fillRect (box);
            g.setColour (colour);
            g.drawText (text, box, Justification::centred);
        };
        label (display.names[t], plot.getX() + 2, Justification::centredLeft);
        if (shown > 0)
            label (String (lo, 2) + " .. " + String (hi, 2), plot.getRight() - 2, Justification::centredRight);
    }

    g.setColour (findColour (ThemeColours::outline));
    g.drawRect (plot);

    // Title, at the left of the axis column
    g.setColour (findColour (ThemeColours::defaultText));
    g.setFont (FontOptions ("Inter", "Regular", 11.0f));
    g.drawFittedText ("Mov.", area.getX(), plot.getY(), axisLeft - 6, 16, Justification::centredRight, 1);
    g.setFont (FontOptions ("Inter", "Regular", 10.0f));
    g.drawFittedText (display.gating ? "gating" : "view", area.getX(), plot.getY() + 14, axisLeft - 6, 14,
                      Justification::centredRight, 1);

    if (display.count == 0)
    {
        g.setFont (FontOptions ("Inter", "Regular", 12.0f));
        g.drawText ("Movement (" + display.sourceName + "): no data yet", plot, Justification::centred);
    }
}

void RippleDetectorCanvas::drawPlot (Graphics& g)
{
    const int windowSeconds = windowCombo->getSelectedId();
    const size_t numBins = (size_t) (windowSeconds * 1000 / BIN_MS);

    const uint16 streamId = currentStreamId();
    auto it = displays.find (streamId);
    const StreamDisplay* display = it != displays.end() ? &it->second : nullptr;
    const int testMode = processor->getTestMode (streamId);
    const bool pulseMode = testMode == RippleDetector::TEST_PULSE;
    const bool hasNoise = ! pulseMode && processor->hasNoiseChannel (streamId); // bypassed in pulse test mode

    // Raw ripple trace on top, the raw noise trace under it (same uV scale), RMS features below
    const String uv = String::fromUTF8 ("\xc2\xb5V");
    Rectangle<int> area = plotArea;

    const int rawHeight = (int) ((float) plotArea.getHeight() * (hasNoise ? RAW_FRACTION_WITH_NOISE : RAW_FRACTION));
    drawRaw (g, area.removeFromTop (rawHeight), display, numBins, FeatureFifo::RAW,
             processor->hasRippleInput (streamId) ? (pulseMode ? "Test pulse channel (" : "Ripple channel (") + uv + ")"
                                                  : String ("Ripple Input: None"),
             RAW_COLOUR,
             FeatureFifo::TTL_HIGH | FeatureFifo::TTL_ONSET | FeatureFifo::VETOED);
    area.removeFromTop (8);

    if (hasNoise)
    {
        drawRaw (g, area.removeFromTop (rawHeight), display, numBins, FeatureFifo::NOISE_RAW,
                 "Noise channel (" + uv + ")", NOISE_COLOUR, FeatureFifo::NOISE | FeatureFifo::VETOED);
        area.removeFromTop (8);
    }

    auto mit = movDisplays.find (streamId);
    if (mit != movDisplays.end() && ! mit->second.traces.empty())
    {
        const float fraction = jlimit (MOVEMENT_MIN_FRACTION, MOVEMENT_MAX_FRACTION,
                                       MOVEMENT_LANE_FRACTION * (float) mit->second.traces.size());
        drawMovement (g, area.removeFromTop ((int) ((float) plotArea.getHeight() * fraction)), mit->second, windowSeconds);
        area.removeFromTop (8);
    }

    const int axisLeft = 44;
    const int axisBottom = 22;
    Rectangle<int> plot = area.withTrimmedLeft (axisLeft).withTrimmedBottom (axisBottom);

    if (plot.getWidth() <= 0 || plot.getHeight() <= 0)
        return;

    g.setColour (findColour (ThemeColours::windowBackground));
    g.fillRect (plot);

    const float yMax = (float) rangeCombo->getSelectedId();
    const float yMin = Y_MIN;

    auto yFor = [&] (float z)
    {
        const float t = (z - yMin) / (yMax - yMin);
        return (float) plot.getBottom() - t * (float) plot.getHeight();
    };

    bool calibrating = false;
    bool blocked = false;

    if (display != nullptr && display->count > 0)
    {
        const int w = plot.getWidth();

        for (int px = 0; px < w; px++)
        {
            float mn, mx;
            uint8_t flags;
            if (! columnStats (display, numBins, w, px, FeatureFifo::SIGNAL_Z, mn, mx, flags))
                continue;

            const int x = plot.getX() + px;

            if (flags & FeatureFifo::CALIBRATING)
            {
                g.setColour (CALIBRATING_COLOUR.withAlpha (0.18f));
                g.drawVerticalLine (x, (float) plot.getY(), (float) plot.getBottom());
            }
            if (flags & FeatureFifo::BLOCKED)
            {
                g.setColour (BLOCKED_COLOUR.withAlpha (0.22f));
                g.drawVerticalLine (x, (float) plot.getY(), (float) plot.getBottom());
            }
            if (flags & FeatureFifo::TTL_HIGH)
            {
                g.setColour (EVENT_COLOUR.withAlpha (0.35f));
                g.drawVerticalLine (x, (float) plot.getY(), (float) plot.getBottom());
            }
            if (flags & FeatureFifo::VETOED)
            {
                g.setColour (VETO_COLOUR.withAlpha (0.35f));
                g.drawVerticalLine (x, (float) plot.getY(), (float) plot.getBottom());
            }
            if (flags & FeatureFifo::TTL_ONSET)
            {
                g.setColour (EVENT_COLOUR); // the output TTL's onset, solid so a 10 ms pulse stays visible
                g.drawVerticalLine (x, (float) plot.getY(), (float) plot.getBottom());
            }

            // Noise channel: its trace under the signal's, and a strip along the
            // bottom wherever it was above threshold
            if (hasNoise)
            {
                float nmn, nmx;
                uint8_t nflags;
                if (columnStats (display, numBins, w, px, FeatureFifo::NOISE_Z, nmn, nmx, nflags))
                {
                    const float nTop = jlimit ((float) plot.getY(), (float) plot.getBottom(), yFor (nmx));
                    const float nBottom = jlimit ((float) plot.getY(), (float) plot.getBottom(), yFor (nmn));
                    g.setColour (NOISE_COLOUR.withAlpha (0.8f));
                    g.drawVerticalLine (x, nTop, std::max (nBottom, nTop + 1.0f));
                }

                if (flags & FeatureFifo::NOISE)
                {
                    g.setColour (NOISE_COLOUR);
                    g.drawVerticalLine (x, (float) plot.getBottom() - 5.0f, (float) plot.getBottom());
                }
            }

            const float yTop = jlimit ((float) plot.getY(), (float) plot.getBottom(), yFor (mx));
            const float yBottom = jlimit ((float) plot.getY(), (float) plot.getBottom(), yFor (mn));

            g.setColour (TRACE_COLOUR);
            g.drawVerticalLine (x, yTop, std::max (yBottom, yTop + 1.0f));

            if (px == w - 1)
            {
                calibrating = (flags & FeatureFifo::CALIBRATING) != 0;
                blocked = (flags & FeatureFifo::BLOCKED) != 0;
            }
        }
    }

    // Threshold line. Pulse test mode plots the level in multiples of its threshold, so the line sits at 1
    if (testMode == RippleDetector::TEST_PULSE)
    {
        const auto ts = processor->getTestStats (streamId);
        g.setColour (ONSET_COLOUR);
        g.drawHorizontalLine ((int) yFor (1.0f), (float) plot.getX(), (float) plot.getRight());
        g.setFont (FontOptions ("Inter", "Regular", 12.0f));
        g.drawText ("threshold: " + String (ts.thresholdNowUv, 0) + String::fromUTF8 (" \xc2\xb5V"),
                    plot.getRight() - 150, (int) yFor (1.0f) - 16, 146, 14, Justification::centredRight);
    }
    // Ripple detection: mean + x SD, i.e. x in these units; the same for the noise trace
    else if (const DetectionParams* params = ! pulseMode ? processor->getStreamParams (streamId) : nullptr)
    {
        const float onset = (float) params->onsetSds;

        g.setColour (ONSET_COLOUR);
        g.drawHorizontalLine ((int) yFor (onset), (float) plot.getX(), (float) plot.getRight());
        g.setFont (FontOptions ("Inter", "Regular", 12.0f));
        g.drawText ("threshold: " + String (onset, 1) + " SD", plot.getRight() - 130, (int) yFor (onset) - 16, 126, 14, Justification::centredRight);
    }

    // Zero line
    g.setColour (findColour (ThemeColours::outline).withAlpha (0.6f));
    g.drawHorizontalLine ((int) yFor (0.0f), (float) plot.getX(), (float) plot.getRight());

    // Axes
    g.setColour (findColour (ThemeColours::outline));
    g.drawRect (plot);

    g.setColour (findColour (ThemeColours::defaultText));
    g.setFont (FontOptions ("Inter", "Regular", 12.0f));

    const float step = niceStep ((yMax - yMin) / 5.0f);
    for (float z = std::ceil (yMin / step) * step; z <= yMax; z += step)
    {
        const int y = (int) yFor (z);
        g.drawText (String (z, 0), area.getX(), y - 8, axisLeft - 6, 16, Justification::centredRight);
        g.drawHorizontalLine (y, (float) plot.getX(), (float) plot.getX() + 4);
    }

    const int timeTicks = 5;
    for (int i = 0; i <= timeTicks; i++)
    {
        const int x = plot.getX() + (int) ((float) plot.getWidth() * (float) i / (float) timeTicks);
        const float seconds = -(float) windowSeconds * (float) (timeTicks - i) / (float) timeTicks;
        g.drawText (String (seconds, 1) + " s", x - 30, plot.getBottom() + 4, 60, 16, Justification::centred);
        g.drawVerticalLine (x, (float) plot.getBottom() - 4, (float) plot.getBottom());
    }

    // Legend and status
    g.setFont (FontOptions ("Inter", "Medium", 13.0f));
    g.setColour (TRACE_COLOUR);
    if (testMode == RippleDetector::TEST_PULSE)
    {
        g.drawText ("signal - baseline (x threshold)", plot.getX() + 8, plot.getY() + 4, 230, 18, Justification::centredLeft);
        g.setColour (EVENT_COLOUR);
        g.drawText ("output TTL", plot.getX() + 240, plot.getY() + 4, 90, 18, Justification::centredLeft);
    }
    else
    {
        g.drawText (processor->getMethodName (streamId) + " (baseline SD)", plot.getX() + 8, plot.getY() + 4, 150, 18, Justification::centredLeft);
    }

    if (hasNoise)
    {
        g.setColour (NOISE_COLOUR);
        g.drawText ("noise " + processor->getMethodName (streamId) + " (its baseline SD)", plot.getX() + 150, plot.getY() + 4, 200, 18, Justification::centredLeft);
        g.setColour (VETO_COLOUR);
        g.drawText ("vetoed", plot.getX() + 350, plot.getY() + 4, 60, 18, Justification::centredLeft);
    }

    if (pulseMode)
    {
        g.setColour (PULSE_MODE_COLOUR);
        g.drawText ("PULSE TEST MODE", plot, Justification::centredTop);
    }
    else if (calibrating)
    {
        g.setColour (CALIBRATING_COLOUR);
        g.drawText ("CALIBRATING", plot, Justification::centredTop);
    }
    else if (blocked)
    {
        g.setColour (BLOCKED_COLOUR);
        g.drawText ("BLOCKED BY MOVEMENT", plot, Justification::centredTop);
    }
}

void RippleDetectorCanvas::comboBoxChanged (ComboBox*)
{
    repaint (plotArea);
}

void RippleDetectorCanvas::buttonClicked (Button* button)
{
    if (button == calibrateButton.get())
        RippleDetectorEditor::calibrateButtonPressed (processor, currentStreamId());
}

void RippleDetectorCanvas::saveCustomParametersToXml (XmlElement* xml)
{
    xml->setAttribute ("range", rangeCombo->getSelectedId());
    xml->setAttribute ("window", windowCombo->getSelectedId());
    xml->setAttribute ("raw_range", rawRangeCombo->getSelectedId());
}

void RippleDetectorCanvas::loadCustomParametersFromXml (XmlElement* xml)
{
    rangeCombo->setSelectedId (xml->getIntAttribute ("range", 20), dontSendNotification);
    windowCombo->setSelectedId (xml->getIntAttribute ("window", 5), dontSendNotification);
    rawRangeCombo->setSelectedId (xml->getIntAttribute ("raw_range", 500), dontSendNotification);
}
