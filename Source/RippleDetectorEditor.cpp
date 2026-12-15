#include "RippleDetectorEditor.h"
#include "RippleDetectorCanvas.h"

// Row grid for the text-box style editors
static const int ROW_HEIGHT = 17;
static const int ROW_PITCH = 21;
static const int ROW_Y[5] = { 24, 24 + ROW_PITCH, 24 + 2 * ROW_PITCH, 24 + 3 * ROW_PITCH, 24 + 4 * ROW_PITCH };
static const int TEXT_WIDTH = 150;

static const String CALIBRATE_TOOLTIP =
    "Estimates the baseline of the ripple channel: for 20 s the detection method's feature (the RMS of every window, or "
    "the envelope or TKEO energy of every sample) is collected and its mean and standard deviation are computed. The "
    "detection threshold is mean + Onset Std Dev x SD. No ripples are reported while calibrating. Calibration runs "
    "automatically when acquisition starts, when the method or the movement channels change; press to run it again, "
    "e.g. after moving the electrode or changing the filter.";

namespace
{
/**
    Pop-up for Mov. Axes: a toggle per channel of the Mov. Source stream, and a button per x/y/z group
    (e.g. IMU_A_ACC) that selects or clears the group. Every change is handed back at once.
*/
class MovementAxesSelector : public Component
{
public:
    MovementAxesSelector (const StringArray& channels, const StringArray& chosen, std::function<void (const StringArray&)> onChange_)
        : onChange (std::move (onChange_))
    {
        // x/y/z groups
        for (const auto& name : channels)
        {
            if (! name.endsWith ("_X"))
                continue;
            const String prefix = name.dropLastCharacters (2);
            if (channels.contains (prefix + "_Y") && channels.contains (prefix + "_Z"))
            {
                auto* b = groupButtons.add (new TextButton (prefix));
                b->setTooltip ("Select or clear " + prefix + "_X, _Y and _Z");
                b->onClick = [this, prefix] { toggleGroup (prefix); };
                content.addAndMakeVisible (b);
            }
        }

        for (const auto& name : channels)
        {
            auto* t = toggles.add (new ToggleButton (name));
            t->setToggleState (chosen.contains (name), dontSendNotification);
            t->onClick = [this] { changed(); };
            content.addAndMakeVisible (t);
        }

        clearButton.onClick = [this]
        {
            for (auto* t : toggles)
                t->setToggleState (false, dontSendNotification);
            changed();
        };
        content.addAndMakeVisible (clearButton);

        // Lay out the content, then size the pop-up to it (scrolling if it is tall)
        const int groupRows = (groupButtons.size() + 2) / 3;
        const int rows = (toggles.size() + 1) / 2;
        const int width = 2 * COLUMN_WIDTH + 16;
        int y = 8;
        for (int i = 0; i < groupButtons.size(); i++)
            groupButtons[i]->setBounds (8 + (i % 3) * (width - 16) / 3, y + (i / 3) * 26, (width - 16) / 3 - 4, 22);
        y += groupRows * 26 + (groupRows > 0 ? 6 : 0);
        for (int i = 0; i < toggles.size(); i++)
            toggles[i]->setBounds (8 + (i % 2) * COLUMN_WIDTH, y + (i / 2) * 22, COLUMN_WIDTH - 4, 20);
        y += rows * 22 + 6;
        clearButton.setBounds (8, y, 70, 22);
        content.setSize (width, y + 30);

        viewport.setViewedComponent (&content, false);
        viewport.setScrollBarsShown (true, false);
        addAndMakeVisible (viewport);
        setSize (width + viewport.getScrollBarThickness(), std::min (content.getHeight(), 420));
    }

    void resized() override { viewport.setBounds (getLocalBounds()); }

private:
    static constexpr int COLUMN_WIDTH = 160;

    void toggleGroup (const String& prefix)
    {
        // All three on unless all three already are
        bool allOn = true;
        for (auto* t : toggles)
            if (isInGroup (t->getButtonText(), prefix))
                allOn = allOn && t->getToggleState();
        for (auto* t : toggles)
            if (isInGroup (t->getButtonText(), prefix))
                t->setToggleState (! allOn, dontSendNotification);
        changed();
    }

    static bool isInGroup (const String& name, const String& prefix)
    {
        return name == prefix + "_X" || name == prefix + "_Y" || name == prefix + "_Z";
    }

    void changed()
    {
        StringArray chosen;
        for (auto* t : toggles)
            if (t->getToggleState())
                chosen.add (t->getButtonText());
        onChange (chosen);
    }

    std::function<void (const StringArray&)> onChange;
    OwnedArray<TextButton> groupButtons;
    OwnedArray<ToggleButton> toggles;
    TextButton clearButton { "Clear" };
    Component content;
    Viewport viewport;
};
} // namespace

// Class constructor
RippleDetectorEditor::RippleDetectorEditor (GenericProcessor* parentNode)
    : VisualizerEditor (parentNode, "Ripple Detector", 888)
{
    rippleDetector = (RippleDetector*) parentNode;

    /* Column 1: channels and calibration */
    int col1 = 10;

    addComboBoxParameterEditor (Parameter::ParameterScope::STREAM_SCOPE, "ripple_input", col1, 22);
    ParameterEditor* rippleInput = getParameterEditor ("ripple_input");
    rippleInput->setLayout (ParameterEditor::Layout::nameOnTop);
    rippleInput->setSize (80, 34);

    addTtlLineParameterEditor (Parameter::ParameterScope::STREAM_SCOPE, "Ripple_Out", col1, 57);
    ParameterEditor* rippleOut = getParameterEditor ("Ripple_Out");
    rippleOut->setLayout (ParameterEditor::Layout::nameOnTop);
    rippleOut->setSize (80, 34);

    calibrateButton = std::make_unique<UtilityButton> ("CALIBRATE");
    calibrateButton->addListener (this);
    calibrateButton->setRadius (3.0f);
    calibrateButton->setTooltip (CALIBRATE_TOOLTIP);
    calibrateButton->setBounds (col1, 92, 80, 16);
    addAndMakeVisible (calibrateButton.get());

    // Custom toggle for the "feature_out" parameter: a ToggleParameterEditor does not fit in this column
    featureToggle = std::make_unique<ToggleButton> ("Features");
    featureToggle->setTooltip ("Add the RMS feature, the detection threshold and a detected-events pulse to the stream as continuous channels (RIP_FEAT, RIP_THR, RIP_EVENT), e.g. for the LFP Viewer or for recording. Rebuilds the signal chain.");
    featureToggle->addListener (this);
    featureToggle->setBounds (col1 - 2, 109, 86, 16);
    addAndMakeVisible (featureToggle.get());

    /* Noise channel: onsets that also cross threshold here are vetoed */
    int colNoise = 98;

    addComboBoxParameterEditor (Parameter::ParameterScope::STREAM_SCOPE, "noise_channel", colNoise, 22);
    ParameterEditor* noiseInput = getParameterEditor ("noise_channel");
    noiseInput->setLayout (ParameterEditor::Layout::nameOnTop);
    noiseInput->setSize (80, 34);

    // Hardware trigger of the stimulus controller, for the measured latency
    addTtlLineParameterEditor (Parameter::ParameterScope::STREAM_SCOPE, "stim_in", colNoise, 57);
    ParameterEditor* stimIn = getParameterEditor ("stim_in");
    stimIn->setLayout (ParameterEditor::Layout::nameOnTop);
    stimIn->setSize (80, 34);

    /* Column 2: detection settings */
    int col2 = 186;

    addRow ("ripple_std", col2, ROW_Y[0]);
    addRow ("time_thresh", col2, ROW_Y[1]);
    addRow ("refr_time", col2, ROW_Y[2]);
    addRow ("rms_samples", col2, ROW_Y[3]);

    // Pulse test mode: its settings take the place of the ripple settings (updateMethodView)
    addRow ("pulse_sds", col2, ROW_Y[0]);
    addRow ("pulse_thresh", col2, ROW_Y[1]);
    addRow ("pulse_width", col2, ROW_Y[2]);
    addRow ("pulse_lockout", col2, ROW_Y[3]);

    addComboBoxParameterEditor (Parameter::ParameterScope::STREAM_SCOPE, "detect_method", col2, ROW_Y[4]);
    ParameterEditor* detectMode = getParameterEditor ("detect_method");
    detectMode->setLayout (ParameterEditor::Layout::nameOnLeft);
    detectMode->setSize (TEXT_WIDTH, ROW_HEIGHT);

    /* Column 3: baseline mode */
    int col3 = 343;

    addComboBoxParameterEditor (Parameter::ParameterScope::STREAM_SCOPE, "baseline", col3, ROW_Y[0]);
    ParameterEditor* baseline = getParameterEditor ("baseline");
    baseline->setLayout (ParameterEditor::Layout::nameOnLeft);
    baseline->setSize (TEXT_WIDTH, ROW_HEIGHT);

    addRow ("adapt_tau", col3, ROW_Y[1]);

    // Closed-loop laser trigger (applies to every stream)
    addToggleParameterEditor (Parameter::PROCESSOR_SCOPE, "laser_trigger", col3, ROW_Y[2]);
    ParameterEditor* laserTrigger = getParameterEditor ("laser_trigger");
    laserTrigger->setLayout (ParameterEditor::Layout::nameOnLeft);
    laserTrigger->setSize (TEXT_WIDTH - 58, ROW_HEIGHT);

    laserTestButton = std::make_unique<UtilityButton> ("TEST");
    laserTestButton->addListener (this);
    laserTestButton->setRadius (3.0f);
    laserTestButton->setTooltip ("Fires the laser once, whether or not Laser Trigger is on, and shows the answer: the "
                                 "round trip in ms when it fired (UDP; with HTTP, the time to the Pi's reply, which it sends "
                                 "after firing), BUSY (the laser was mid-pulse and ignores the trigger), NO MCU (the Pi has "
                                 "not heard from the laser controller), REJECTED (the Pi answered but did not fire), NO LINK "
                                 "(no answer from Laser Host and Port) or SET HOST.");
    laserTestButton->setBounds (col3 + TEXT_WIDTH - 56, ROW_Y[2], 56, ROW_HEIGHT);
    addAndMakeVisible (laserTestButton.get());

    addTextBoxParameterEditor (Parameter::PROCESSOR_SCOPE, "laser_host", col3, ROW_Y[3]);
    ParameterEditor* laserHost = getParameterEditor ("laser_host");
    laserHost->setLayout (ParameterEditor::Layout::nameOnLeft);
    laserHost->setSize (TEXT_WIDTH, ROW_HEIGHT);

    // Transport, then the port for it (updateMethodView shows one of the two)
    addComboBoxParameterEditor (Parameter::PROCESSOR_SCOPE, "laser_transport", col3, ROW_Y[4]);
    ParameterEditor* laserVia = getParameterEditor ("laser_transport");
    laserVia->setLayout (ParameterEditor::Layout::nameHidden);
    laserVia->setSize (58, ROW_HEIGHT);

    for (auto* name : { "laser_udp_port", "laser_port" })
    {
        addTextBoxParameterEditor (Parameter::PROCESSOR_SCOPE, name, col3 + 62, ROW_Y[4]);
        ParameterEditor* ed = getParameterEditor (name);
        ed->setLayout (ParameterEditor::Layout::nameOnLeft);
        ed->setSize (TEXT_WIDTH - 62, ROW_HEIGHT);
    }

    /* Envelope / TKEO settings (updateMethodView shows them for those methods) */
    const int colMethod = 500;

    for (auto [name, y] : { std::pair<const char*, int> { "smooth_ms", 22 }, { "ripple_std_off", 57 }, { "max_dur", 92 } })
    {
        addTextBoxParameterEditor (Parameter::STREAM_SCOPE, name, colMethod, y);
        ParameterEditor* ed = getParameterEditor (name);
        ed->setLayout (ParameterEditor::Layout::nameOnTop);
        ed->setSize (90, 34);
    }

    // One stimulus per event (applies to every stream)
    const int colStim = 595;
    addTextBoxParameterEditor (Parameter::PROCESSOR_SCOPE, "stim_lockout", colStim, 22);
    ParameterEditor* stimLockout = getParameterEditor ("stim_lockout");
    stimLockout->setLayout (ParameterEditor::Layout::nameOnTop);
    stimLockout->setSize (90, 34);

    // The trigger as a TTL line, for a stimulus downstream such as Arduino Output
    addTtlLineParameterEditor (Parameter::ParameterScope::STREAM_SCOPE, "stim_out", colStim, 57);
    ParameterEditor* stimOut = getParameterEditor ("stim_out");
    stimOut->setLayout (ParameterEditor::Layout::nameOnTop);
    stimOut->setSize (90, 34);

    addTextBoxParameterEditor (Parameter::PROCESSOR_SCOPE, "stim_width", colStim, 92);
    ParameterEditor* stimWidth = getParameterEditor ("stim_width");
    stimWidth->setLayout (ParameterEditor::Layout::nameOnTop);
    stimWidth->setSize (90, 34);

    /* Columns 4 and 5: EMG / ACC movement detection, anchored to the right edge.
       Mode, input and output sit in the rightmost column so the block stays flush
       right when movement detection is off and only mode and input are shown. */
    int col4 = 790;

    addComboBoxParameterEditor (Parameter::ParameterScope::STREAM_SCOPE, "mov_detect", col4, 22);
    ParameterEditor* movDetect = getParameterEditor ("mov_detect");
    movDetect->setLayout (ParameterEditor::Layout::nameOnTop);
    movDetect->setSize (90, 34);

    // Where the movement channels come from: this stream, or another one such as the headstage IMU's
    addComboBoxParameterEditor (Parameter::ParameterScope::STREAM_SCOPE, "mov_source", col4, 57);
    ParameterEditor* movSource = getParameterEditor ("mov_source");
    movSource->setLayout (ParameterEditor::Layout::nameOnTop);
    movSource->setSize (90, 34);

    // Mov. Input (this stream) and Mov. Axes (another stream) share a place; updateMethodView shows one
    addSelectedChannelsParameterEditor (Parameter::ParameterScope::STREAM_SCOPE, "Mov_Input", col4, 92);
    ParameterEditor* movInput = getParameterEditor ("Mov_Input");
    movInput->setLayout (ParameterEditor::Layout::nameOnTop);
    movInput->setSize (90, 34);

    movAxesLabel = std::make_unique<Label> ("MovAxesLabel", "Mov. Axes");
    movAxesLabel->setFont (FontOptions ("Inter", "Regular", 13.0f));
    movAxesLabel->setBorderSize (BorderSize<int> (0));
    movAxesLabel->setBounds (col4, 92, 90, 15);
    addChildComponent (movAxesLabel.get());

    movAxesButton = std::make_unique<UtilityButton> ("None");
    movAxesButton->addListener (this);
    movAxesButton->setRadius (3.0f);
    movAxesButton->setTooltip ("Movement channels from the Mov. Source stream, e.g. the headstage IMU's axes: any number for ACC "
                               "(the magnitude of their vector), one for EMG. They are shown in the viewer's movement panel "
                               "whether or not Mov. Detect is on.");
    movAxesButton->setBounds (col4, 108, 90, 18);
    addChildComponent (movAxesButton.get());

    // The movement output TTL sits with the other TTL lines
    addTtlLineParameterEditor (Parameter::ParameterScope::STREAM_SCOPE, "Mov_Out", colNoise, 92);
    ParameterEditor* movOut = getParameterEditor ("Mov_Out");
    movOut->setLayout (ParameterEditor::Layout::nameOnTop);
    movOut->setSize (80, 34);

    int col5 = 695;

    addTextBoxParameterEditor (Parameter::STREAM_SCOPE, "mov_std", col5, 22);
    ParameterEditor* movStd = getParameterEditor ("mov_std");
    movStd->setLayout (ParameterEditor::Layout::nameOnTop);
    movStd->setSize (90, 34);

    addTextBoxParameterEditor (Parameter::STREAM_SCOPE, "min_time_st", col5, 57);
    ParameterEditor* minTimeSt = getParameterEditor ("min_time_st");
    minTimeSt->setLayout (ParameterEditor::Layout::nameOnTop);
    minTimeSt->setSize (90, 34);

    addTextBoxParameterEditor (Parameter::STREAM_SCOPE, "min_time_mov", col5, 92);
    ParameterEditor* minTimeMov = getParameterEditor ("min_time_mov");
    minTimeMov->setLayout (ParameterEditor::Layout::nameOnTop);
    minTimeMov->setSize (90, 34);

    // ACC m/s2 takes the place of the SD threshold and the minimum times (updateMethodView)
    for (auto [name, y] : { std::pair<const char*, int> { "acc_thresh", 22 }, { "acc_window", 57 }, { "acc_scale", 92 } })
    {
        addTextBoxParameterEditor (Parameter::STREAM_SCOPE, name, col5, y);
        ParameterEditor* ed = getParameterEditor (name);
        ed->setLayout (ParameterEditor::Layout::nameOnTop);
        ed->setSize (90, 34);
    }

    updateMethodView();
}

void RippleDetectorEditor::addRow (const String& name, int x, int y)
{
    addTextBoxParameterEditor (Parameter::STREAM_SCOPE, name, x, y);
    ParameterEditor* ed = getParameterEditor (name);
    ed->setLayout (ParameterEditor::Layout::nameOnLeft);
    ed->setSize (TEXT_WIDTH, ROW_HEIGHT);
}

Visualizer* RippleDetectorEditor::createNewCanvas()
{
    return new RippleDetectorCanvas (rippleDetector);
}

String RippleDetectorEditor::calibrateButtonText (RippleDetector* processor, uint16 streamId, bool acquiring)
{
    if (acquiring && processor->isCalibrating (streamId))
    {
        const int percent = (int) std::round (100.0f * std::max (0.0f, processor->getCalibrationProgress (streamId)));
        return "CALIB. " + String (percent) + "%";
    }

    return "CALIBRATE";
}

void RippleDetectorEditor::updateCalibrateButton (UtilityButton& button, RippleDetector* processor, uint16 streamId, bool acquiring)
{
    if (processor->getTestMode (streamId) == RippleDetector::TEST_PULSE)
    {
        button.setLabel ("CALIBRATE");
        button.setEnabledState (false); // nothing to calibrate
        button.setTooltip (CALIBRATE_TOOLTIP);
    }
    else
    {
        button.setLabel (calibrateButtonText (processor, streamId, acquiring));
        button.setEnabledState (! (acquiring && processor->isCalibrating (streamId)));
        button.setTooltip (CALIBRATE_TOOLTIP);
    }
}

void RippleDetectorEditor::calibrateButtonPressed (RippleDetector* processor, uint16 streamId)
{
    processor->shouldCalibrate = true;
}

void RippleDetectorEditor::showMovementAxesPopup()
{
    const uint16 streamId = getCurrentStream();
    const StringArray channels = rippleDetector->getMovementSourceChannelNames (streamId);
    if (channels.isEmpty())
        return;

    Component::SafePointer<RippleDetectorEditor> safeThis (this);
    auto selector = std::make_unique<MovementAxesSelector> (channels, rippleDetector->getMovementAxes (streamId),
                                                            [safeThis, streamId] (const StringArray& chosen)
                                                            {
                                                                if (safeThis != nullptr)
                                                                    safeThis->rippleDetector->setMovementAxes (streamId, chosen);
                                                            });

    CallOutBox::launchAsynchronously (std::move (selector), movAxesButton->getScreenBounds(), nullptr);
}

void RippleDetectorEditor::buttonClicked (Button* button)
{
    if (button == calibrateButton.get())
    {
        calibrateButtonPressed (rippleDetector, getCurrentStream());
        timerCallback();
    }
    else if (button == movAxesButton.get())
    {
        showMovementAxesPopup();
    }
    else if (button == laserTestButton.get())
    {
        startLaserTest();
    }
    else if (button == featureToggle.get())
    {
        if (auto* stream = rippleDetector->getDataStream (getCurrentStream()))
            if (auto* p = stream->getParameter ("feature_out"))
                p->setNextValue (featureToggle->getToggleState());
    }
}

void RippleDetectorEditor::startLaserTest()
{
    LaserTrigger& trigger = rippleDetector->getLaserTrigger();

    if (! trigger.test())
    {
        showLaserTestLabel ("SET HOST", 10);
        return;
    }

    laserTestTarget = trigger.getTestsRequested();
    laserTestResultTicks = 0;
    laserTestButton->setLabel ("...");
    laserTestButton->setEnabledState (false);
    laserTestPoller.startTimer (100);
}

void RippleDetectorEditor::pollLaserTest()
{
    // Counting down a shown result
    if (laserTestResultTicks > 0)
    {
        if (--laserTestResultTicks == 0)
        {
            laserTestPoller.stopTimer();
            laserTestButton->setLabel ("TEST");
        }
        return;
    }

    LaserTrigger& trigger = rippleDetector->getLaserTrigger();
    if ((int32_t) (trigger.getTestsCompleted() - laserTestTarget) < 0)
        return; // still waiting for the Pi

    laserTestButton->setEnabledState (true);

    switch (trigger.getTestOutcome())
    {
        case LaserTrigger::Outcome::Fired:
        {
            const double ms = trigger.getTestMs();
            showLaserTestLabel (String (ms, ms < 10.0 ? 1 : 0) + " ms", 30);
            break;
        }
        case LaserTrigger::Outcome::Busy:
            showLaserTestLabel ("BUSY", 30);
            break;
        case LaserTrigger::Outcome::McuDown:
            showLaserTestLabel ("NO MCU", 30);
            break;
        case LaserTrigger::Outcome::Rejected:
            showLaserTestLabel ("REJECTED", 30);
            break;
        case LaserTrigger::Outcome::NoLink:
            showLaserTestLabel ("NO LINK", 30);
            break;
    }
}

void RippleDetectorEditor::showLaserTestLabel (const String& text, int holdTicks)
{
    laserTestButton->setLabel (text);
    laserTestButton->setEnabledState (true);
    laserTestResultTicks = holdTicks;
    laserTestPoller.startTimer (100);
}

void RippleDetectorEditor::startAcquisition()
{
    featureToggle->setEnabled (false);
    startTimer (200);
    enable();
}

void RippleDetectorEditor::stopAcquisition()
{
    stopTimer();
    featureToggle->setEnabled (true);
    disable();
    // acquisitionIsActive only turns false after this returns
    updateCalibrateButton (*calibrateButton, rippleDetector, getCurrentStream(), false);
}

void RippleDetectorEditor::timerCallback()
{
    updateCalibrateButton (*calibrateButton, rippleDetector, getCurrentStream(), acquisitionIsActive);
}

// Called when settings are updated
void RippleDetectorEditor::updateSettings()
{
    updateMethodView();
}

void RippleDetectorEditor::selectedStreamHasChanged()
{
    updateMethodView();

    // The viewer follows the stream selected in the editor
    if (canvas != nullptr)
        canvas->update();
}

void RippleDetectorEditor::updateMethodView()
{
    // The pulse test mode replaces the ripple settings with its own; the noise channel is bypassed
    const bool pulse = rippleDetector->getTestMode (getCurrentStream()) == RippleDetector::TEST_PULSE;

    for (auto* name : { "ripple_std", "time_thresh", "refr_time", "rms_samples", "baseline", "noise_channel" })
        if (auto* ed = getParameterEditor (name))
            ed->setVisible (! pulse);

    for (auto* name : { "pulse_sds", "pulse_thresh", "pulse_width", "pulse_lockout" })
        if (auto* ed = getParameterEditor (name))
            ed->setVisible (pulse);

    // Envelope and TKEO have an offset threshold, smoothing and a maximum duration
    const bool hysteresis = ! pulse && ! rippleDetector->getMethodName (getCurrentStream()).equalsIgnoreCase ("RMS");
    for (auto* name : { "smooth_ms", "ripple_std_off", "max_dur" })
        if (auto* ed = getParameterEditor (name))
            ed->setVisible (hysteresis);

    // Adaptive baseline time constant
    bool adaptive = false;
    if (auto* stream = rippleDetector->getDataStream (getCurrentStream()))
        if (auto* p = stream->getParameter ("baseline"))
            adaptive = p->getValueAsString().equalsIgnoreCase ("Adaptive");

    if (auto* ed = getParameterEditor ("adapt_tau"))
        ed->setVisible (adaptive && ! pulse);

    // Only the port of the chosen laser transport
    const bool http = rippleDetector->getParameter ("laser_transport")->getValueAsString().equalsIgnoreCase ("HTTP");
    if (auto* ed = getParameterEditor ("laser_udp_port"))
        ed->setVisible (! http);
    if (auto* ed = getParameterEditor ("laser_port"))
        ed->setVisible (http);

    // Movement settings only matter while movement detection is on. Mov. Input
    // stays visible: channels must be chosen before ACC / EMG can be selected.
    bool movement = false;
    bool accAbsolute = false;
    if (auto* stream = rippleDetector->getDataStream (getCurrentStream()))
        if (auto* p = stream->getParameter ("mov_detect"))
        {
            movement = ! p->getValueAsString().equalsIgnoreCase ("OFF");
            accAbsolute = p->getValueAsString().equalsIgnoreCase ("ACC m/s2");
        }

    if (auto* ed = getParameterEditor ("Mov_Out"))
        ed->setVisible (movement);

    for (auto* name : { "mov_std", "min_time_st", "min_time_mov" })
        if (auto* ed = getParameterEditor (name))
            ed->setVisible (movement && ! accAbsolute);

    for (auto* name : { "acc_thresh", "acc_window", "acc_scale" })
        if (auto* ed = getParameterEditor (name))
            ed->setVisible (accAbsolute);

    // The channel drop-downs' entries are the stream's channel names, set in the processor's updateSettings()
    for (auto* name : { "ripple_input", "noise_channel", "mov_source" })
        if (auto* ed = getParameterEditor (name))
            ed->updateView();

    // Mov. Input for this stream's channels, Mov. Axes for another stream's
    bool otherSource = false;
    if (auto* stream = rippleDetector->getDataStream (getCurrentStream()))
        if (auto* p = stream->getParameter ("mov_source"))
            otherSource = ((CategoricalParameter*) p)->getSelectedIndex() > 0;

    if (auto* ed = getParameterEditor ("Mov_Input"))
        ed->setVisible (! otherSource);
    movAxesLabel->setVisible (otherSource);
    movAxesButton->setVisible (otherSource);

    const StringArray axes = rippleDetector->getMovementAxes (getCurrentStream());
    const StringArray available = rippleDetector->getMovementSourceChannelNames (getCurrentStream());
    int found = 0;
    for (const auto& a : axes)
        found += available.contains (a) ? 1 : 0;
    movAxesButton->setLabel (axes.isEmpty() ? String ("None")
                             : axes.size() == 1 ? axes[0]
                                                : String (axes.size()) + " axes");
    // Saved axes the stream does not have (e.g. another headstage today) are kept but unused
    movAxesButton->setEnabledState (! available.isEmpty());
    if (found < axes.size())
        movAxesButton->setLabel (String (found) + " of " + String (axes.size()));

    // Feature output toggle reflects the selected stream
    bool featureOut = false;
    bool hasStream = false;
    if (auto* stream = rippleDetector->getDataStream (getCurrentStream()))
        if (auto* p = stream->getParameter ("feature_out"))
        {
            featureOut = (bool) p->getValue();
            hasStream = true;
        }

    featureToggle->setToggleState (featureOut, dontSendNotification);
    featureToggle->setEnabled (hasStream && ! acquisitionIsActive);

    timerCallback();

    // The viewer's settings panel follows the detection mode too. Only while the editor's
    // stream exists: GenericEditor::update() refreshes the editor's settings before it
    // switches to the new streams, and Visualizer::update() assumes the stream is there.
    // After the switch, selectedStreamHasChanged() and updateVisualizer() update the viewer.
    if (canvas != nullptr && rippleDetector->getDataStream (getCurrentStream()) != nullptr)
        canvas->update();
}
