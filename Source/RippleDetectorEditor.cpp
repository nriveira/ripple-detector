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
//
// The editor keeps the settings used in every session: the channels and TTL lines, the
// method and its threshold, the laser switch and the movement channels. Every other
// hyperparameter (timing, baseline, filter, noise veto, movement thresholds, stimulus
// and laser link) is in the Tuning panel of the viewer tab, opened with TUNING.
RippleDetectorEditor::RippleDetectorEditor (GenericProcessor* parentNode)
    : VisualizerEditor (parentNode, "Ripple Detector", 450)
{
    rippleDetector = (RippleDetector*) parentNode;

    /* Column 1: ripple channel, its output and calibration */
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

    /* Column 2: noise channel and the other TTL lines */
    int col2 = 98;

    // Onsets that also cross threshold here are vetoed (its settings are in the Tuning panel)
    addComboBoxParameterEditor (Parameter::ParameterScope::STREAM_SCOPE, "noise_channel", col2, 22);
    ParameterEditor* noiseInput = getParameterEditor ("noise_channel");
    noiseInput->setLayout (ParameterEditor::Layout::nameOnTop);
    noiseInput->setSize (80, 34);

    // The trigger as a TTL line, for a stimulus downstream such as Arduino Output
    addTtlLineParameterEditor (Parameter::ParameterScope::STREAM_SCOPE, "stim_out", col2, 57);
    ParameterEditor* stimOut = getParameterEditor ("stim_out");
    stimOut->setLayout (ParameterEditor::Layout::nameOnTop);
    stimOut->setSize (80, 34);

    // Shown while movement detection is on
    addTtlLineParameterEditor (Parameter::ParameterScope::STREAM_SCOPE, "Mov_Out", col2, 92);
    ParameterEditor* movOut = getParameterEditor ("Mov_Out");
    movOut->setLayout (ParameterEditor::Layout::nameOnTop);
    movOut->setSize (80, 34);

    /* Column 3: method, threshold, laser, and the way to the Tuning panel */
    int col3 = 186;

    addComboBoxParameterEditor (Parameter::ParameterScope::STREAM_SCOPE, "detect_method", col3, ROW_Y[0]);
    ParameterEditor* detectMode = getParameterEditor ("detect_method");
    detectMode->setLayout (ParameterEditor::Layout::nameOnLeft);
    detectMode->setSize (TEXT_WIDTH, ROW_HEIGHT);

    // The onset threshold, or in Pulse (test) mode its own threshold (updateMethodView shows one)
    addRow ("ripple_std", col3, ROW_Y[1]);
    addRow ("pulse_sds", col3, ROW_Y[1]);

    // Closed-loop laser trigger (applies to every stream); host and port are in the Tuning panel
    addToggleParameterEditor (Parameter::PROCESSOR_SCOPE, "laser_trigger", col3, ROW_Y[2]);
    ParameterEditor* laserTrigger = getParameterEditor ("laser_trigger");
    laserTrigger->setLayout (ParameterEditor::Layout::nameOnLeft);
    laserTrigger->setSize (TEXT_WIDTH, ROW_HEIGHT);

    laserTestButton = std::make_unique<UtilityButton> ("TEST");
    laserTestButton->addListener (this);
    laserTestButton->setRadius (3.0f);
    laserTestButton->setTooltip ("Fires the laser once, whether or not Laser Trigger is on, and shows the answer: the "
                                 "round trip in ms when it fired (UDP; with HTTP, the time to the Pi's reply, which it sends "
                                 "after firing), BUSY (the laser was mid-pulse and ignores the trigger), NO MCU (the Pi has "
                                 "not heard from the laser controller), REJECTED (the Pi answered but did not fire), NO LINK "
                                 "(no answer from Laser Host and Port) or SET HOST.");
    // Below the switch, in line with the boxes: beside it, the name "Laser Trigger" does not fit
    laserTestButton->setBounds (col3 + TEXT_WIDTH / 2 + 2, ROW_Y[3], TEXT_WIDTH / 2 - 2, ROW_HEIGHT);
    addAndMakeVisible (laserTestButton.get());

    tuningButton = std::make_unique<UtilityButton> ("TUNING");
    tuningButton->addListener (this);
    tuningButton->setRadius (3.0f);
    tuningButton->setTooltip ("Opens the viewer with the Tuning panel: timing, baseline, filter, noise veto, movement "
                              "thresholds, stimulus and laser link settings, next to the live detection feature.");
    tuningButton->setBounds (col3, ROW_Y[4] - 2, TEXT_WIDTH, ROW_HEIGHT + 2);
    addAndMakeVisible (tuningButton.get());

    /* Column 4: movement detection and its channels */
    int col4 = 343;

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
    else if (button == tuningButton.get())
    {
        openTuningPanel();
    }
    else if (button == featureToggle.get())
    {
        if (auto* stream = rippleDetector->getDataStream (getCurrentStream()))
            if (auto* p = stream->getParameter ("feature_out"))
                p->setNextValue (featureToggle->getToggleState());
    }
}

void RippleDetectorEditor::openTuningPanel()
{
    // Already open: bring it to the front; otherwise open it in a tab, as the tab button does
    if (isOpenInTab || (windowSelector != nullptr && windowSelector->getToggleState()))
        editorWasClicked();
    else if (tabSelector != nullptr)
        tabSelector->triggerClick();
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
    // The pulse test mode has its own threshold; the noise channel is bypassed
    const bool pulse = rippleDetector->getTestMode (getCurrentStream()) == RippleDetector::TEST_PULSE;

    for (auto* name : { "ripple_std", "noise_channel" })
        if (auto* ed = getParameterEditor (name))
            ed->setVisible (! pulse);

    if (auto* ed = getParameterEditor ("pulse_sds"))
        ed->setVisible (pulse);

    // The movement output only matters while movement detection is on. Mov. Input
    // stays visible: channels must be chosen before ACC / EMG can be selected.
    bool movement = false;
    if (auto* stream = rippleDetector->getDataStream (getCurrentStream()))
        if (auto* p = stream->getParameter ("mov_detect"))
            movement = ! p->getValueAsString().equalsIgnoreCase ("OFF");

    if (auto* ed = getParameterEditor ("Mov_Out"))
        ed->setVisible (movement);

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
