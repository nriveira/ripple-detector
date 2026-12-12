// v060422
#include "RippleDetector.h"
#include "RippleDetectorEditor.h"

#define CALIBRATION_DURATION_SECONDS 20
#define HILBERT_TTL_PULSE_MS 4 //TTL pulse width in Hilbert mode (RMS mode keeps one RMS window)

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
    ed = (RippleDetectorEditor*) getEditor();
}

void RippleDetector::registerParameters()
{
    /* Ripple Detection Settings */
    addSelectedChannelsParameter (
        Parameter::STREAM_SCOPE,
        "Ripple_Input",
        "Ripple Input",
        "Continuous input channel on which ripples will be detected.",
        1);

    addTtlLineParameter (
        Parameter::STREAM_SCOPE,
        "Ripple_Out",
        "Ripple Output",
        "TTL line on which output events will be triggered",
        16);

    addCategoricalParameter (
        Parameter::STREAM_SCOPE,
        "det_method",
        "Method",
        "Signal used for ripple detection. Hilbert: per-sample amplitude envelope (magnitude of the analytic signal), lowest latency. \
		RMS: RMS over non-overlapping windows of 'RMS Samples' samples (original method). Changing it triggers a recalibration.",
        { "RMS", "Hilbert" },
        1);

    addFloatParameter (
        Parameter::STREAM_SCOPE,
        "ripple_std",
        "Ripple Std Dev",
        "Number of standard deviations (of the RMS or Hilbert envelope) above the mean to calculate the amplitude threshold",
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
        "Minimum period (in ms) during which the RMS or envelope values must be above the amplitude threshold for ripples to be detected.",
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
        "Number of samples used to calculate the RMS value (RMS method only)",
        "",
        128,
        1,
        2048,
        1);

    /* EMG / ACC Movement Detection Settings */
    addCategoricalParameter (
        Parameter::STREAM_SCOPE,
        "mov_detect",
        "Mov. Detect",
        "If OFF is selected, the mechanism of event blockage based on movement detection is disabled and ripples are not silenced. \
		If ACC is selected, the RMS of all auxiliary channels are used to calculate the magnitude of the acceleration vector. \
		If EMG is selected, an input channel is designated",
        { "OFF", "ACC", "EMG" },
        0);

    addSelectedChannelsParameter (
        Parameter::STREAM_SCOPE,
        "mov_input",
        "Mov. Input",
        "the channel to use for movement detection (only affects EMG mode)",
        1);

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
    settings.update (getDataStreams());

    for (auto stream : getDataStreams())
    {
        settings[stream->getStreamId()]->rmsEndIdx = 0;
        settings[stream->getStreamId()]->rmsMean = 0;
        settings[stream->getStreamId()]->rmsStdDev = 0;
        settings[stream->getStreamId()]->movRmsMean = 0;
        settings[stream->getStreamId()]->movRmsStdDev = 0;
        settings[stream->getStreamId()]->threshold = 0;
        settings[stream->getStreamId()]->movThreshold = 0;

        settings[stream->getStreamId()]->rippleSds = 0.0;
        settings[stream->getStreamId()]->timeThreshold = 0;
        settings[stream->getStreamId()]->refractoryTime = 0;
        settings[stream->getStreamId()]->rmsSamples = 0;
        settings[stream->getStreamId()]->movSds = 0.0;
        settings[stream->getStreamId()]->minTimeWoMov = 0;
        settings[stream->getStreamId()]->minTimeWMov = 0;

        settings[stream->getStreamId()]->counterAboveThresh = 0;
        settings[stream->getStreamId()]->counterMovUpThresh = 0;
        settings[stream->getStreamId()]->counterMovDownThresh = 0;

        settings[stream->getStreamId()]->pointsProcessed = 0;
        settings[stream->getStreamId()]->refractorySamplesRemaining = 0;
        settings[stream->getStreamId()]->ttlSamplesRemaining = 0;
        settings[stream->getStreamId()]->onRefractoryTime = false;
        settings[stream->getStreamId()]->rippleDetected = false;
        settings[stream->getStreamId()]->sampleRate = stream->getSampleRate();

        settings[stream->getStreamId()]->hilbert.reset();
        settings[stream->getStreamId()]->rippleCalibStats.reset();
        settings[stream->getStreamId()]->movCalibStats.reset();

        settings[stream->getStreamId()]->calibrationPoints = stream->getSampleRate() * CALIBRATION_DURATION_SECONDS;

        parameterValueChanged (stream->getParameter ("Ripple_Input"));
        parameterValueChanged (stream->getParameter ("Ripple_Out"));
        parameterValueChanged (stream->getParameter ("det_method"));
        parameterValueChanged (stream->getParameter ("ripple_std"));
        parameterValueChanged (stream->getParameter ("time_thresh"));
        parameterValueChanged (stream->getParameter ("refr_time"));
        parameterValueChanged (stream->getParameter ("rms_samples"));
        parameterValueChanged (stream->getParameter ("mov_detect"));
        parameterValueChanged (stream->getParameter ("mov_input"));
        parameterValueChanged (stream->getParameter ("mov_out"));
        parameterValueChanged (stream->getParameter ("mov_std"));
        parameterValueChanged (stream->getParameter ("min_time_st"));
        parameterValueChanged (stream->getParameter ("min_time_mov"));

        //Add AUX channels to use for accelerometer data
        //settings[stream->getStreamId()]->auxChannelIndices.clear();
        settings[stream->getStreamId()]->movementChannels = { 1 };
        /*
		for (auto& channel : stream->getContinuousChannels())
		{
			if (channel->getChannelType() == ContinuousChannel::Type::AUX)
				settings[stream->getStreamId()]->auxChannelIndices.push_back(channel->getLocalIndex());
		}
		*/

        //Add event channels to use for detection data
        EventChannel::Settings s {
            EventChannel::Type::TTL,
            "Ripple detector output",
            "Triggers when a ripple or movement is detected on the input channel",
            "dataderived.ripple",
            getDataStream (stream->getStreamId())
        };
        eventChannels.add (new EventChannel (s));
        eventChannels.getLast()->addProcessor (this);
        settings[stream->getStreamId()]->eventChannel = eventChannels.getLast();
    }
}

// Create and return editor
AudioProcessorEditor* RippleDetector::createEditor()
{
    editor = std::make_unique<RippleDetectorEditor> (this);
    return editor.get();
}

void RippleDetector::parameterValueChanged (Parameter* param)
{
    String paramName = param->getName();
    int streamId = param->getStreamId();

    if (paramName.equalsIgnoreCase ("Ripple_Input"))
    {
        Array<var>* array = param->getValue().getArray();

        if (array->size() > 0)
        {
            int localIndex = int (array->getFirst());
            int globalIndex = getDataStream (param->getStreamId())->getContinuousChannels()[localIndex]->getGlobalIndex();
            settings[streamId]->rippleInputChannel = globalIndex;
        }
        else
        {
            settings[streamId]->rippleInputChannel = -1;
        }
    }
    else if (paramName.equalsIgnoreCase ("Ripple_Out"))
    {
        settings[streamId]->rippleOutputChannel = (int) param->getValue();
    }
    else if (paramName.equalsIgnoreCase ("det_method"))
    {
        DetectionMethod newMethod = ((CategoricalParameter*) param)->getSelectedIndex() == 0
                                        ? DetectionMethod::RMS
                                        : DetectionMethod::HILBERT;

        // RMS and envelope statistics differ, so the baseline must be recomputed
        if (newMethod != settings[streamId]->detectionMethod)
            shouldCalibrate = true;

        settings[streamId]->detectionMethod = newMethod;
    }
    else if (paramName.equalsIgnoreCase ("ripple_std"))
    {
        settings[streamId]->rippleSds = (float) param->getValue();
    }
    else if (paramName.equalsIgnoreCase ("Time_Thresh"))
    {
        settings[streamId]->timeThreshold = (int) param->getValue();
        settings[streamId]->numSamplesTimeThreshold =
            ceil (getDataStream (streamId)->getSampleRate() * settings[streamId]->timeThreshold / 1000);
    }
    else if (paramName.equalsIgnoreCase ("Refr_Time"))
    {
        settings[streamId]->refractoryTime = (int) param->getValue();
    }
    else if (paramName.equalsIgnoreCase ("RMS_Samples"))
    {
        settings[streamId]->rmsSamples = (int) param->getValue();
    }
    else if (paramName.equalsIgnoreCase ("mov_detect"))
    {
        settings[streamId]->movSwitch = ((CategoricalParameter*) param)->getValueAsString();

        //Check if ACC was chosen and how many AUX channels are available
        int movementChannelCount = settings[streamId]->movementChannels.size();

        if (settings[streamId]->movSwitch.equalsIgnoreCase ("ACC"))
        {
            //int auxChannelCount = settings[streamId]->auxChannelIndices.size();
            //if (!auxChannelCount)
            String msg;
            if (! movementChannelCount)
            {
                settings[streamId]->movSwitch = "OFF";
                ((CategoricalParameter*) param)->setNextValue ("OFF");
                msg += "Movement detection via acceleration magnitude requires at least one input channel.";
                msg += "Add up to 3 channels using the mov_input button.";
                msg += "Switching to OFF until then.";
                AlertWindow::showMessageBoxAsync (AlertWindow::WarningIcon, "WARNING", msg);
            }
            else
            {
                //String msg = String(auxChannelCount) + " aux channels were detected in this stream. ";
                //msg += "All available channels will be used to compute the acceleration magnitude.";
                msg += String (movementChannelCount);
                msg += movementChannelCount > 1 ? " channels " : " channel ";
                msg += " currently selected for movement detection via acceleration magnitude (ACC)";
                msg += "\n\n";
                msg += "You may use up to 3 channels to compute the acceleration magnitude \n\n";
                msg += "Use the 'mov_input' button to update selected channels.";
                AlertWindow::showMessageBoxAsync (AlertWindow::WarningIcon, "INFO", msg);
            }
        }
        else if (settings[streamId]->movSwitch.equalsIgnoreCase ("EMG"))
        {
            String msg;
            if (settings[streamId]->movementChannels.size() == 0)
            {
                settings[streamId]->movSwitch = "OFF";
                ((CategoricalParameter*) param)->setNextValue ("OFF");
                msg += "Movement detection via EMG requires exactly one input channel.";
                msg += "Add one channelusing the mov_input button.";
                msg += "Switching to OFF until then.";
                AlertWindow::showMessageBoxAsync (AlertWindow::WarningIcon, "WARNING", msg);
            }
            else if (settings[streamId]->movementChannels.size() > 1)
            {
                settings[streamId]->movSwitch = "OFF";
                ((CategoricalParameter*) param)->setNextValue ("OFF");
                msg += "Movement detection via EMG requires exactly one input channel.";
                msg += "Add one channelusing the mov_input button.";
                msg += "Switching to OFF until then.";
                AlertWindow::showMessageBoxAsync (AlertWindow::WarningIcon, "WARNING", msg);
            }
            else
            {
                msg += "EMG movement detection is enabled.";
                AlertWindow::showMessageBoxAsync (AlertWindow::InfoIcon, "INFO", msg);
            }
        }
        settings[streamId]->movSwitchEnabled = ! (settings[streamId]->movSwitch).equalsIgnoreCase ("OFF");
        settings[streamId]->movChannChanged = true;
    }
    else if (paramName.equalsIgnoreCase ("mov_input"))
    {
        settings[streamId]->movementChannels.clear();
        Array<var>* array = param->getValue().getArray();

        if (array->size() > 0)
        {
            for (int i = 0; i < array->size(); i++)
            {
                int localIndex = int (array->getReference (i));
                int globalIndex = getDataStream (param->getStreamId())->getContinuousChannels()[localIndex]->getGlobalIndex();
                settings[streamId]->movementChannels.push_back (globalIndex);
            }
        }
        settings[streamId]->movChannChanged = true;
    }
    else if (paramName.equalsIgnoreCase ("mov_out"))
    {
        settings[streamId]->movementOutputChannel = (int) param->getValue();
    }
    else if (paramName.equalsIgnoreCase ("mov_std"))
    {
        settings[streamId]->movSds = (float) param->getValue();
    }
    else if (paramName.equalsIgnoreCase ("min_time_st"))
    {
        settings[streamId]->minTimeWoMov = (int) param->getValue();
        settings[streamId]->minMovSamplesBelowThresh =
            ceil (getDataStream (streamId)->getSampleRate() * settings[streamId]->minTimeWoMov / 1000);
    }
    else if (paramName.equalsIgnoreCase ("min_time_mov"))
    {
        settings[streamId]->minTimeWMov = (int) param->getValue();
        settings[streamId]->minMovSamplesAboveThresh =
            ceil (getDataStream (streamId)->getSampleRate() * settings[streamId]->minTimeWMov / 1000);
    }
}

// Data acquisition and manipulation loop
void RippleDetector::process (AudioBuffer<float>& buffer)
{
    // Read the calibration request once so that every stream recalibrates, not only the first one
    const bool calibrateRequested = shouldCalibrate.exchange (false);

    for (auto stream : getDataStreams())
    {
        if ((*stream)["enable_stream"])
        {
            const uint16 streamId = stream->getStreamId();
            const int64 firstSampleInBlock = getFirstSampleNumberForBlock (streamId);
            const int numSamplesInBlock = (int) getNumSamplesInBlock (streamId);
            RippleDetectorSettings* s = settings[streamId];

            if (s->rippleInputChannel < 0)
                continue;

            if (numSamplesInBlock <= 0)
                continue;

            float sampleRate = stream->getSampleRate();
            s->sampleRate = sampleRate;

            // Enable detection again if the mov. detector channel is "-" or if calibration button was clicked
            if (! s->pluginEnabled && (! s->movSwitchEnabled || calibrateRequested))
            {
                s->pluginEnabled = true;
                TTLEventPtr event = s->createEvent (s->movementOutputChannel, firstSampleInBlock, false);
                addEvent (event, 0);
            }

            s->numSamplesTimeThreshold = ceil (sampleRate * s->timeThreshold / 1000);
            s->minMovSamplesBelowThresh = ceil (sampleRate * s->minTimeWoMov / 1000);
            s->minMovSamplesAboveThresh = ceil (sampleRate * s->minTimeWMov / 1000);

            s->threshold = s->rmsMean + s->rippleSds * s->rmsStdDev;
            s->movThreshold = s->movRmsMean + s->movSds * s->movRmsStdDev;

            // The RMS window cannot be larger than the number of samples provided in this cycle
            const int windowSize = jlimit (1, numSamplesInBlock, s->rmsSamples);

            // Check if need to calibrate
            if (calibrateRequested || (s->movChannChanged && s->movementInputChannel > 0))
            {
                // Don't leave the ripple TTL high while detection is paused for calibration
                if (s->rippleDetected)
                {
                    addEvent (s->createEvent (s->rippleOutputChannel, firstSampleInBlock, 0), 0);
                    s->rippleDetected = false;
                }
                startCalibration (streamId);
            }

            const float* rippleData = buffer.getReadPointer (s->rippleInputChannel, 0);
            const float* emgData { NULL };
            const float* accelData[3] { NULL, NULL, NULL };
            std::vector<float> accMagnit;

            if (s->movSwitchEnabled)
            {
                if (s->movSwitch.equalsIgnoreCase ("ACC"))
                {
                    for (int i = 0; i < s->movementChannels.size(); i++)
                    {
                        accelData[i] = buffer.getReadPointer (s->movementChannels[i], 0);
                    }
                    accMagnit = calculateAccelMod (accelData, numSamplesInBlock);
                }
                else //EMG
                {
                    emgData = buffer.getReadPointer (s->movementInputChannel, 0);
                }
            }

            std::vector<DetectionStep>& ripple = rippleSteps[streamId];
            std::vector<DetectionStep>& movement = movSteps[streamId];
            ripple.clear();
            movement.clear();

            // Movement (EMG/ACC) RMS windows. A window's value becomes available at its last sample.
            if (s->movSwitchEnabled)
            {
                for (int start = 0; start < numSamplesInBlock; start += windowSize)
                {
                    const int end = jmin (start + windowSize, numSamplesInBlock);
                    double movRms;
                    if (s->movSwitch.equalsIgnoreCase ("ACC"))
                        movRms = calculateRms (accMagnit, start, end);
                    else //EMG
                        movRms = calculateRms (emgData, start, end);
                    movement.push_back ({ movRms, end - 1, end - start });
                }
            }

            // Ripple detection signal
            if (s->detectionMethod == DetectionMethod::RMS)
            {
                for (int start = 0; start < numSamplesInBlock; start += windowSize)
                {
                    const int end = jmin (start + windowSize, numSamplesInBlock);
                    ripple.push_back ({ calculateRms (rippleData, start, end), end - 1, end - start });
                }
            }
            else //HILBERT: one envelope value per sample
            {
                ripple.reserve (numSamplesInBlock);
                for (int i = 0; i < numSamplesInBlock; i++)
                    ripple.push_back ({ s->hilbert.process (rippleData[i]), i, 1 });
            }

            if (s->isCalibrating)
            {
                for (const auto& step : ripple)
                    s->rippleCalibStats.add (step.value);

                for (const auto& step : movement)
                    s->movCalibStats.add (step.value);

                s->pointsProcessed += numSamplesInBlock;
                if (s->pointsProcessed >= s->calibrationPoints)
                    finishCalibration (streamId);
            }
            else
            {
                detectRipples (streamId);
                if (s->movSwitchEnabled)
                    evalMovement (streamId);
            }
        }
    }
}

// Calculate the RMS of inputData data from position initIndex (included) to endIndex (not included)
double RippleDetector::calculateRms (const float* data, int initIndex, int endIndex)
{
    double sum = 0.0;
    for (int idx = initIndex; idx < endIndex; idx++)
    {
        sum += pow (data[idx], 2.0);
    }

    return sqrt (sum / (endIndex - initIndex));
}
double RippleDetector::calculateRms (const std::vector<float>& data, int initIndex, int endIndex)
{
    double sum = 0.0;
    for (int idx = initIndex; idx < endIndex; idx++)
    {
        sum += pow (data[idx], 2.0);
    }

    return sqrt (sum / (endIndex - initIndex));
}

// Calculate the modulus of the accelerometer vector
std::vector<float> RippleDetector::calculateAccelMod (const float* axis[3], int numberOfSamples)
{
    std::vector<float> modArr;
    for (int p = 0; p < numberOfSamples; p++)
    {
        modArr.push_back (sqrt (pow (axis[0][p], 2.0) + pow (axis[1][p], 2.0) + pow (axis[2][p], 2.0)));
    }
    return modArr;
}


// Reset all baseline statistics and detection state, and start a new calibration period
void RippleDetector::startCalibration (uint64 streamId)
{
    LOGC ("Calibrating...");
    RippleDetectorSettings* s = settings[streamId];

    s->isCalibrating = true;
    s->movChannChanged = false;
    s->pointsProcessed = 0;

    s->rmsMean = 0;
    s->rmsStdDev = 0;
    s->movRmsMean = 0;
    s->movRmsStdDev = 0;
    s->threshold = 0;
    s->movThreshold = 0;
    s->rippleCalibStats.reset();
    s->movCalibStats.reset();

    s->counterAboveThresh = 0;
    s->flagTimeThreshold = false;
    s->onRefractoryTime = false;
    s->refractorySamplesRemaining = 0;
    s->ttlSamplesRemaining = 0;

    s->counterMovUpThresh = 0;
    s->counterMovDownThresh = 0;
    s->flagMovMinTimeUp = false;
    s->flagMovMinTimeDown = false;
}

// Called when calibration step is over
void RippleDetector::finishCalibration (uint64 streamId)
{
    LOGC ("Calibration finished!");
    RippleDetectorSettings* s = settings[streamId];

    // Set flag to false to end the calibration period
    s->isCalibrating = false;

    const String signalName = s->detectionMethod == DetectionMethod::RMS ? "RMS" : "Hilbert envelope";

    // Mean and standard deviation of the detection signal and the final amplitude threshold
    LOGC ("Got ", s->rippleCalibStats.count(), " calibration points (", signalName, ")");
    s->rmsMean = s->rippleCalibStats.getMean();
    s->rmsStdDev = s->rippleCalibStats.getStdDev();
    s->threshold = s->rmsMean + s->rippleSds * s->rmsStdDev;

    // EMG/ACC RMS mean and standard deviation if the switching mechanism is enabled
    if (s->movSwitchEnabled)
    {
        s->movRmsMean = s->movCalibStats.getMean();
        s->movRmsStdDev = s->movCalibStats.getStdDev();
        s->movThreshold = s->movRmsMean + s->movSds * s->movRmsStdDev;
    }

    // Print calculated statistics
    LOGC ("Ripple channel -> ", signalName, " mean: ", s->rmsMean);
    LOGC ("Ripple channel -> ", signalName, " std: ", s->rmsStdDev);
    LOGC ("Ripple channel -> threshold amplifier: ", s->rippleSds);
    LOGC ("Ripple channel -> final ", signalName, " threshold: ", s->threshold);

    // Print EMG/ACC statistics if the switching mechanism is enabled
    if (s->movSwitchEnabled)
    {
        String movSwitchStr = s->movSwitch.equalsIgnoreCase ("EMG") ? "EMG" : "Accel. Magnit.";

        LOGC (movSwitchStr, " RMS mean: ", s->movRmsMean);
        LOGC (movSwitchStr, " RMS std: ", s->movRmsStdDev);
        LOGC (movSwitchStr, " threshold amplifier: ", s->movSds);
        LOGC (movSwitchStr, " final RMS threshold: ", s->movThreshold);
    }
}

// Evaluate the detection signal (RMS windows or per-sample envelope) in the detection algorithm.
// All durations (time threshold, refractory period, TTL pulse) are counted in samples, so a
// step of an RMS window advances them by the window length and an envelope step by one sample.
void RippleDetector::detectRipples (uint64 streamId)
{
    RippleDetectorSettings* s = settings[streamId];
    const int64 firstSampleInBlock = getFirstSampleNumberForBlock (streamId);

    const int64 ttlPulseSamples = s->detectionMethod == DetectionMethod::RMS
                                      ? (int64) jmax (1, s->rmsSamples)
                                      : (int64) jmax (1.0, ceil (s->sampleRate * HILBERT_TTL_PULSE_MS / 1000.0));
    const int64 refractorySamples = (int64) ceil (s->sampleRate * s->refractoryTime / 1000.0);

    for (const auto& step : rippleSteps[streamId])
    {
        // Turn the TTL off once the pulse width has elapsed
        if (s->rippleDetected)
        {
            s->ttlSamplesRemaining -= step.numSamples;
            if (s->ttlSamplesRemaining <= 0)
            {
                TTLEventPtr event = s->createEvent (
                    s->rippleOutputChannel,
                    firstSampleInBlock + step.sampleOffset,
                    0);
                addEvent (event, step.sampleOffset);
                s->rippleDetected = false;
            }
        }

        // Check and reset refractory period
        if (s->onRefractoryTime)
        {
            s->refractorySamplesRemaining -= step.numSamples;
            if (s->refractorySamplesRemaining <= 0)
                s->onRefractoryTime = false;
        }

        // Counter: accumulate time above threshold
        if (step.value > s->threshold)
        {
            s->counterAboveThresh += step.numSamples;
        }
        else
        {
            s->counterAboveThresh = 0;
            s->flagTimeThreshold = false;
        }

        // Set flag to indicate that time threshold was achieved
        if (s->counterAboveThresh > s->numSamplesTimeThreshold)
        {
            s->flagTimeThreshold = true;
        }

        // Send TTL if ripple is detected and it is not on refractory period
        if (s->flagTimeThreshold && ! s->onRefractoryTime)
        {
            if (s->pluginEnabled && ! s->rippleDetected)
            {
                TTLEventPtr event = s->createEvent (
                    s->rippleOutputChannel,
                    firstSampleInBlock + step.sampleOffset,
                    1);
                addEvent (event, step.sampleOffset);

                // rippleDetected means "TTL is high", so the off event is always sent
                s->rippleDetected = true;
                s->ttlSamplesRemaining = ttlPulseSamples;
            }

            // Start refractory period
            if (refractorySamples > 0)
            {
                s->onRefractoryTime = true;
                s->refractorySamplesRemaining = refractorySamples;
            }
        }
    }
}

// Evaluate EMG/ACC signal to enable or disable ripple detection
void RippleDetector::evalMovement (uint64 streamId)
{
    RippleDetectorSettings* s = settings[streamId];
    const int64 firstSampleInBlock = getFirstSampleNumberForBlock (streamId);

    // Iterate over RMS blocks inside buffer
    for (const auto& step : movSteps[streamId])
    {
        // Counter: accumulate time above or below threshold
        if (step.value > s->movThreshold)
        {
            s->counterMovUpThresh += step.numSamples;
            s->flagMovMinTimeDown = false;
        }
        else
        {
            s->counterMovDownThresh += step.numSamples;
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

        // Disable plugin...
        if (s->pluginEnabled && s->flagMovMinTimeUp)
        {
            s->pluginEnabled = false;
            TTLEventPtr event = s->createEvent (
                s->movementOutputChannel,
                firstSampleInBlock + step.sampleOffset,
                1);
            addEvent (event, step.sampleOffset);
        }
        // ... or enable plugin
        if (! s->pluginEnabled && s->flagMovMinTimeDown)
        {
            s->pluginEnabled = true;
            TTLEventPtr event = s->createEvent (
                s->movementOutputChannel,
                firstSampleInBlock + step.sampleOffset,
                0);
            addEvent (event, step.sampleOffset);
        }
    }
}
