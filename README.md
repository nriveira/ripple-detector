# Ripple Detector

![ripple-detector-screenshot](https://open-ephys.github.io/gui-docs/_images/rippledetector-01.png)

Open Ephys GUI plugin for ripple detection. It contains an embedded mechanism based on EMG or accelerometer data that blocks ripple events when movement is detected.

This fork (branch `feature/detection-methods`) adds, for closed-loop stimulation:

- a **noise channel veto** that suppresses onsets seen on a reference channel too;
- detection on **another stream's channel**, such as the GLANCE board's LFP stream;
- movement data from **another stream**, such as the headstage IMU, with a movement panel in the viewer;
- a **closed-loop laser trigger** to the LaserDriver Pi over UDP or HTTP, with a stimulation lockout (one trigger per event);
- a **Stim. Output** TTL line that drives the GUI's Arduino Output plugin, for running without the LaserHAT;
- **stimulation latency** measured from the recording, also across streams;
- four **detection methods** to choose from: RMS (the original), Envelope, TKEO and Hilbert (power, low latency);
- an **in-plugin causal filter** (mains notches, Butterworth band-pass), on by default, a **noise channel** with its own threshold that can veto or re-reference, an **accelerometer veto in m/s²**, and a **decision log** of every candidate onset (see [Closed-loop vetoes](#closed-loop-vetoes));
- a **pulse test mode**, Pulse (test), on test pulses in the data;
- a **built-in viewer**, and optional **feature channels** for the LFP Viewer or recording.

## Installation

The plugin can be added via the Open Ephys GUI's built-in Plugin Installer. Press **ctrl-P** or **⌘P** to open the Plugin Installer, browse to "Ripple Detector", and click the "Install" button. The Ripple Detector plugin should now be available to use.

## Usage

Instructions for the original Ripple Detector plugin are available [here](https://open-ephys.github.io/gui-docs/User-Manual/Plugins/Ripple-Detector.html). The sections below describe this fork, including what it adds.

### Editor and Tuning panel

The editor holds only what is set in every session:

| Column | Settings |
|---|---|
| Ripple channel | Ripple Input, Ripple Output, CALIBRATE, Features |
| Other channels | Noise Input, Stim. Output, Mov. Output (while Mov. Detect is on) |
| Detection | Detect (method), Onset Std Dev (Pulse SDs in Pulse (test)), Laser Trigger + TEST, TUNING |
| Movement | Mov. Detect, Mov. Source, Mov. Input or Mov. Axes |

Every other hyperparameter is in the **Tuning** panel on the right of the viewer tab, which **TUNING** opens (or brings to the front). It is grouped into Detection (Detect and Onset Std Dev again, Offset Std Dev, Time Thresh., Refrac. Time, Smoothing, Hilbert Win., Max Duration, RMS Samples, and the Pulse (test) settings), Baseline, Filter, Noise veto, Movement (Mov. Std Dev, Min Time Steady, Min Move Time, or Acc. Thresh., Acc. Window, Acc. Scale), Stimulus (Stim. Lockout, Stim. Width, Stim. Input) and Laser link (Laser Host, Laser Via, Port). Only the settings that apply to the current method and modes are shown, and the panel scrolls when the tab is short. Where a setting sits does not change how it is saved: configurations saved before this layout load unchanged.

## Detection methods

The input channel can be unfiltered: by default the plugin notches it at 180 and 240 Hz and band-passes it to 150-250 Hz itself (**Filter**, under [Closed-loop vetoes](#closed-loop-vetoes)). If it is already band-passed upstream, for instance with the Bandpass Filter plugin, set Filter to **Notch** or **Off** in the Tuning panel, so it is not filtered and delayed twice. The **Detect** drop-down chooses the method: **RMS**, **Envelope** or **TKEO**, or the **Pulse (test)** mode described under [Test modes](#test-modes). All three methods share the same steps:

1. A **feature** is computed from the signal (below).
2. During a 20 s **calibration** the feature's values are collected and their mean and standard deviation (SD) are estimated. The onset threshold is *mean + `Onset Std Dev` x SD*. No ripples are reported while calibrating.
3. Once the feature has stayed above the onset threshold for `Time Thresh.`, the `Ripple Output` TTL goes high, the laser is triggered, and no new ripple can start for `Refrac. Time`.

| Method | Feature | TTL |
|---|---|---|
| **RMS** (default, the original algorithm) | The RMS of consecutive windows of `RMS Samples` samples | One window long. The onset is stamped at the start of the window that crossed, and decided once that window is complete |
| **Envelope** | The rectified signal, \|x\|, smoothed by a moving average of `Smoothing` ms (default 5) | High until the feature falls below the **offset threshold**, *mean + `Offset Std Dev` x SD* (default 2 SD), or for `Max Duration` ms at most (0 = no limit). Decided on the onset sample itself |
| **TKEO** | The Teager-Kaiser energy, x[n]² - x[n-1]·x[n+1], smoothed the same way. It is proportional to (amplitude × frequency)², so it favours the ripple band over slower activity that leaks through the filter | As Envelope |
| **Hilbert** | The Hilbert power I² + Q², from a causal all-pass Hilbert transformer (two chains of four 2nd-order all-pass sections, about 1.3-1.9 ms of delay across 150-250 Hz; an FIR transformer needs about 5 ms), smoothed the same way. The online form of `ephys_core.causal_swr`, which scored the hand-labelled 1210 ripples. Keep `Smoothing` under 8 ms: half the window adds to the latency. **Hilbert Win.** (Tuning panel, default 0) chooses the transformer: 0 is the all-pass one; a length in ms selects an FIR Hilbert transformer of that length instead (Hamming-windowed; `causal_swr` uses 12 ms), which delays the onset by half its length and is flat across 150-250 Hz from 10 ms on (at 6 ms a 150 Hz ripple's power swings between 63 and 100 %). Power squares the signal, so large transients stay above threshold longer than with Envelope; pair it with the noise veto | As Envelope |

Envelope and TKEO are causal versions of the classic offline detector (envelope, z-score, onset and offset thresholds, minimum duration). They check the threshold on every sample instead of once per window, and their TTL lasts as long as the ripple does. Their thresholds are not on the same scale as RMS's: each method's feature has its own distribution, so 5 SD of one is not 5 SD of another. The Tuning panel shows `Smoothing`, `Offset Std Dev` and `Max Duration` only for Envelope, TKEO and Hilbert; `RMS Samples` stays, since movement detection uses it too.

Hilbert was added after TKEO, so Pulse (test) moved down one place in **Detect**: a configuration saved with Pulse (test) selected loads with Hilbert, so set Detect again after loading one.

Each method has its own baseline, so changing the method recalibrates the stream (also during acquisition). The detector keeps one of each method per stream, so switching costs nothing on the processing thread. The choice is saved as `detect_method`. Configurations saved before this had `detect_mode`, with Periodic (test), which was removed; they load with RMS, so set Detect again after loading one.

Calibration runs automatically when acquisition starts, when Ripple Input, Noise Input or the method changes, and when the movement channels change. The **CALIBRATE** button (editor and viewer) restarts it, shows the progress while it runs, and has a tooltip describing the procedure. The viewer also prints the resulting baseline mean, SD and thresholds.

Notes:

- `Refrac. Time` is counted in samples from the event onset. The original plugin used wall-clock time, which drifted during File Reader playback.
- The onset needs at least one sample above the threshold even with `Time Thresh.` 0. (Before this, Envelope and TKEO started an event on any sample when it was 0.)

**Baseline** selects how the baseline statistics evolve after calibration:

- *Fixed* (default): the calibration values are used until the next calibration.
- *Adaptive*: the mean and standard deviation keep tracking the signal outside of detected events with an exponential time constant of `Adapt Tau` seconds, so the threshold follows slow drifts in signal amplitude during long sessions.

**Ripple Input** and **Noise Input** are drop-downs of the stream's channel names, so the channel is chosen by name even when a Channel Map upstream has reordered the channels. If the channel order changes later, for example after editing the Channel Map, each choice stays on the same channel name. Ripple Input defaults to the stream's first channel. Set it to **None** on a stream that should not be detected on, such as the headstage IMU's: such a stream emits no TTLs and fires no laser. (Ripple Input is saved as `ripple_input`. Configurations saved before it had a None entry fall back to the first channel once, so check it after loading one.)

**Detecting on another stream's channel (e.g. the LFP stream).** Below this stream's own channels, Ripple Input also lists the other streams' electrode channels, named after their stream, e.g. `LFPStream: LFP_A_CH1` for the GLANCE board's LFP stream when its LFP engine is on. Detection then reads that channel and runs at that stream's rate (2.5 kHz for an LFP stream decimated by 12, say). RMS Samples is still set in this stream's samples and is converted, so the RMS window keeps its duration; 128 at 30 kHz is about 4.3 ms. Noise Input then lists that stream's channels. The Ripple Output TTL, the laser trigger, the Stim. Input pairing and the feature channels stay on this stream, with the TTL edges mapped onto its samples to within one sample of the detection stream. The viewer shows the detection stream's signal, and its title names it. Ripple Input is locked during acquisition. Two cautions: set the LFP stream's own Ripple Input to None, so it does not detect on its own as well; and the ripple band (about 150-250 Hz) must lie inside the LFP filter's passband, since the firmware's low-pass and decimation filter also add their delay to the latency.

**Noise Input** is optional and defaults to **None**, in which case detection uses the ripple channel alone. Choosing a channel from the drop-down selects one that should not carry ripples, for example one far from the pyramidal layer or on a reference electrode. It is judged with the same method and settings as the ripple channel, against its own baseline (calibrated alongside the ripple channel). A ripple onset is vetoed, with no TTL and no laser trigger, when the noise channel is in an event at the onset's sample: with RMS, above its onset threshold in the same window; with Envelope and TKEO, past its onset threshold and not yet back below its offset threshold. An event that appears on both channels at once is treated as noise (movement, chewing, electrical artefact). Only the onset's sample is checked, so the veto never delays a stimulus. The noise channel does not also have to satisfy `Time Thresh.`, because the ripple onset already has; with the two channels' backgrounds differing, the noise channel often completes its own duration one window later, and requiring it let common-mode bursts through in testing. A vetoed onset still starts the refractory period. Selecting or changing the noise channel recalibrates the stream, and the log reports the number of vetoed onsets at the end of each run.

Movement gating (EMG / accelerometer) blocks ripple events while movement is detected. When movement blocks detection, a ripple TTL that is currently high is forced low. While `Mov. Detect` is OFF the editor hides Mov. Output and the Tuning panel hides the movement thresholds; the channel choice stays, since it must be set before ACC or EMG can be selected. The `Mov. Output` TTL line sits with the other TTL lines.

**Mov. Source** chooses where the movement channels come from: this stream, chosen with `Mov. Input`, or another stream, such as the headstage IMU's `IMUStream` when it is present, chosen with **Mov. Axes**. Mov. Axes opens a pop-up with a checkbox for each of the other stream's channels and a button per x/y/z group, such as `IMU_A_ACC` or `IMU_A_GYR`. Any number can be chosen; ACC takes the magnitude of their vector and EMG needs exactly one. They are saved by name (parameter `mov_channels`, comma-separated), and a saved name the stream does not have is kept but unused, so the button then reads e.g. `2 of 3`. The other stream's samples are read at its own rate in each block, and the movement times are converted to this stream's samples, so the movement TTL is placed to within a block. If the source stream is missing when a configuration loads, Mov. Source falls back to this stream. This is a first version for testing with the IMU; the thresholds that suit IMU data are still to be found.

### Closed-loop vetoes

These follow the offline analysis of the hand-labelled ripples of session 1210 (`ephys_core.causal_swr` and `ephys_core.motion` on the `swr-ground-truth` branch of ephys-core). The vetoes are off by default; the in-plugin filter is on (**Band+Notch**). A configuration saved with Filter Off keeps it Off, but one saved before the plugin had a Filter setting loads with Band+Notch, so set Filter to Off after loading one whose input is band-passed upstream. A suggested set-up for GLANCE: Detect **Hilbert** (onset 4-5 SD, Smoothing 4 ms) on a pyramidale contact (A_CH4 or A_CH8 rather than the raw power of A_CH6), Filter **Band+Notch** 150-250 Hz order 2 with notches 180, 240 (and no Bandpass Filter upstream), Noise Input a cortical contact such as A_CH28 with Noise Use **Veto** at 2 SD, and Mov. Detect **ACC m/s2** on the IMU stream's ACC_X/Y/Z at 1.2 m/s² over 500 ms.

**Filter** (Tuning panel) filters the ripple and noise channels inside the plugin, causally, before the method: **Notch** applies only the notches (`Notch Hz`, comma-separated, Q 30), for an input band-passed upstream by a filter without them; **Band+Notch** (default) adds a Butterworth band-pass `Filt. Low`-`Filt. High` of order `Filt. Order`. Notches come first, as in `causal_swr`; on these recordings the 180 Hz third mains harmonic carried most of the 120-250 Hz power. The design matches `scipy.signal` (`butter(..., output="sos")`, `iirnotch`) and is checked against it. Every filter adds delay to a 200 Hz ripple: about 6 ms for order 2 with the two notches, 10 ms for order 4 (16 ms at 160 Hz), so the order 4 of `causal_swr` explains part of its 26 ms onset latency; the default is order 2. The filter runs at the detection stream's rate, and changing it recalibrates.

**Noise Input** must be a different channel from Ripple Input: choosing the ripple channel is refused, and if Ripple Input is changed to the noise channel, Noise Input is set to None. **Noise Std Dev** (default 2 SD, as `causal_swr`'s `noise_threshold_sd`) is the noise channel's own onset threshold: a channel that should not see ripples vetoes on common-mode bursts well below a ripple's threshold. (Before this, the noise channel used the ripple channel's onset threshold.) **Noise Use** chooses what the channel does: **Veto** (default), **Subtract** (the noise channel is subtracted from the ripple channel before filtering, re-referencing it to a cortical contact, which caught more ripples at a similar share of real ones on 1210), or **Both**.

**Mov. Detect: ACC m/s2** is an absolute accelerometer veto, the online form of `ephys_core.motion.movement_gate`. The axes come from Mov. Axes (e.g. the IMU stream's `ACC_X`, `ACC_Y`, `ACC_Z`, in m/s²) or Mov. Input. Gravity is estimated per axis with a causal 2nd-order 1 Hz Butterworth low-pass started at rest on the first sample, the dynamic acceleration is \|acc − gravity\| across the axes (so the tilt of the sensor on the head does not matter), and ripples are blocked while its mean over the last `Acc. Window` (default 500 ms) is at or above `Acc. Thresh.` (default 1.2 m/s²). On 1210 that raised the share of real ripples among the detections from 13 % to 46 %. `Acc. Scale` converts the input to m/s²: 1 for the IMU stream, 9.81 / (V per g) for an analog accelerometer (about 28.9 for Intan aux channels in V). There is no calibration and no SD; Mov. Output goes high while blocked, the change is placed at the IMU sample that caused it, and the viewer shows the current value. The SD-based ACC and EMG modes are unchanged.

**Decision log.** Every candidate onset after calibration, whether it fired or not, is logged, and when acquisition stops each stream's log is written as CSV beside the recording (or in the recording parent directory when nothing was recorded), named `RippleDetector<node>_<stream>_decisions_<date-time>.csv`. Comment lines at the top give the settings; then one row per onset: `sample_number` (this stream's clock), `time_s`, `decision` (`fired` or `vetoed`), `veto` (`noise`, `movement` or `noise+movement`), `ripple_z` (the method's feature at the onset in baseline SDs), `noise_z` (the noise channel's), `acc_mean_ms2` (the ACC m/s2 score) and `stim_sent` (a laser trigger or Stim. Output pulse went out, rather than being dropped in Stim. Lockout). Up to 200 000 onsets per run are kept. The console log gives the counts, and the viewer shows onsets fired and blocked by movement.

### Viewing the detection feature

The plugin has a built-in viewer, opened with the tab / window buttons at the top right of the editor. It follows the stream selected in the editor and shows:

- the ripple channel as it enters the detector, in µV, with its own **Raw** range drop-down (if the input is band-pass filtered upstream, this is the filtered signal);
- with a noise channel selected, that channel as recorded directly under it, on the same µV scale, so the two can be compared side by side;
- the RMS feature in baseline standard deviations, so the detection threshold is a horizontal line at `Onset Std Dev`;
- with a noise channel selected, its RMS in its own baseline SDs (purple, sharing the threshold line), a purple strip where it is above threshold, and vetoed onsets (pink);
- detected events (green), periods blocked by movement (orange) and the calibration period (grey);
- with movement channels chosen, such as the IMU axes from Mov. Axes, a movement panel under the raw traces: one lane per channel (up to 12), each scaled to its own range over the window, with its name and range. It is shown whether or not Mov. Detect is on, so the IMU data can be watched without gating ripples with it. The panel's left label reads `view` or `gating`. Channels faster than 1 kHz are averaged down to 1 kHz;
- **Range** (vertical scale, in SD) and **Window** (2 to 30 s of history) drop-downs;
- the Tuning panel on the right (see [Editor and Tuning panel](#editor-and-tuning-panel)), with a CALIBRATE button with progress and the current baseline statistics (and the noise channel's, with its veto count) at its end.

### Streaming the detection feature

With the **Features** toggle (parameter `feature_out`) the plugin appends three continuous channels to each stream, so the quantity being thresholded can be watched in the LFP Viewer next to the raw traces, streamed to other plugins, and recorded alongside the raw data:

| Channel | Contents |
|---|---|
| `RIP_FEAT` | The windowed RMS of the ripple input channel (held constant across each window) |
| `RIP_THR` | The detection threshold, *baseline mean + `Onset Std Dev` x SD* (0 during calibration; follows the baseline in Adaptive mode). The feature crossing this line is what triggers detection |
| `RIP_EVENT` | Equal to the threshold while a ripple is detected (the TTL line is high), 0 otherwise |

The channels are typed as electrode channels and use the resolution (bit-volts) of the stream's first channel, so recordings keep the same scale as the input. Toggling the switch rebuilds the signal chain, which is why it is disabled during acquisition.

### Closed-loop laser trigger

With **Laser Trigger** on, every ripple onset fires the laser through the [LaserDriver](https://github.com/nriveira/LaserDriver) Pi, which pulses its GPIO 24 into the laser controller's fast edge input. **Laser Via** chooses how:

- **UDP** (default): a 20-byte datagram to `laserhat-brokerd`'s trigger port (17017; the broker runs with `--udp 192.168.17.10:17017`). The datagram is sent directly from the processing thread, as one non-blocking `sendto` with no allocation, in the same block as the TTL event. The broker raises the line and then acknowledges, and the acknowledgement carries the Pi's own receive-to-edge time and whether the laser was mid-pulse (the laser controller ignores a trigger while a pulse is running). Nothing is resent: a late pulse is worse than a missing one.
- **HTTP**: `POST /api/trigger_gpio` to the Pi's web GUI on port 8080, for a Pi without the UDP listener. The request blocks, so a sender thread makes it; it is timed to the first byte of the reply, which the Pi sends after firing.

| Control | Meaning |
|---|---|
| `Laser Trigger` | On/off; can be switched during acquisition |
| `Stim. Lockout` | After a trigger is sent, none is sent for this long (default 500 ms, 0 = off), whichever stream or mode asks: one UDP trigger per event. **Stim. Output** is limited the same way. Detections in the lockout keep their Ripple Output TTL and are counted as suppressed. Keep it longer than the laser pulse and its artefact |
| `TEST` | Fires once, whether or not `Laser Trigger` is on (and outside the lockout), and shows the answer on the button: the round trip in ms when it fired, `BUSY` (the laser was mid-pulse and ignores it), `NO MCU` (the Pi has not heard from the laser controller), `REJECTED` (the Pi answered but did not fire), `NO LINK` (no answer) or `SET HOST` |
| `Laser Host` | Numeric IPv4 address of the Pi (default 192.168.17.10, the rig's Pi; no host names, so a trigger never waits on a lookup) |
| `UDP` / `HTTP` + `Port` | Transport, and its port (UDP 17017, HTTP 8080) |

The plugin sends a trigger only where its Ripple Output TTL goes high, so every trigger has an event in the recording. The only other datagrams are the TEST button's and a PING whenever the signal chain updates, which the broker answers without touching the GPIO. Laser pulses with no event come from the LaserHAT side. To find which, run `Tools/laserhat_pulse_monitor.py` on the Pi. It logs every pulse the laser controller makes and whether a UDP trigger started it, or something else did: the BNC trigger input, button 1, the web GUI or UART. It also logs whether the controller was lost; a reset makes its output blink about 20 times at about 5 Hz while it boots, which looks like a pulse train on the Stim. Input.

The settings apply to every stream. The viewer panel and the log at the end of each run report how many triggers were sent, how many were suppressed by the lockout, how many were fired, fired while the laser was busy, rejected or left unanswered, with the round trip and, over UDP, the time from the Pi receiving the datagram to raising the line.

The UDP datagrams are in `Source/LaserTriggerUdp.h`, a mirror of LaserDriver `Pi/brokerd/udp_trigger.h`, checked byte for byte against LaserDriver's `Pi/udp_trigger.py` by `Tests/LaserTriggerUdpTests.cpp`. The HTTP request and reply parsing are in `Source/LaserTriggerHttp.h`, which mirrors `Pi/web_app.py`.

These numbers cover the network hop only; the next section measures the whole path from the recording.

### Arduino output without the LaserHAT

**Stim. Output** is the same trigger as a TTL line, for running with an Arduino and no LaserDriver Pi. The GUI's Arduino Output plugin talks to an Arduino running StandardFirmata; this plugin only sends it the TTL events.

1. Upload **StandardFirmata** to the Arduino (Arduino IDE: File → Examples → Firmata), and plug it in before starting the GUI, as Arduino Output lists the ports once.
2. Add **Arduino Output** after the Ripple Detector and choose the Arduino as its Device.
3. In the Ripple Detector, set **Stim. Output** to a line that nothing else in the stream uses, such as the line above the board's digital inputs. Leave **Laser Trigger** off.
4. Set Arduino Output's **Input line** to the same line. Its Output pin is the pin that pulses.

| Control | Meaning |
|---|---|
| `Stim. Output` | TTL line that goes high once per stimulus (default None). It rises where a laser trigger is sent, whether or not `Laser Trigger` is on, and needs no Pi. Can only be changed while stopped |
| `Stim. Width` | How long it stays high (default 50 ms) |
| `Stim. Lockout` | Applies as it does to the laser trigger: one pulse per event, and detections in the lockout send no pulse |

Each stimulus counts as sent for the stimulation latency, so **Stim. Input** and the relay to other streams work as with the laser. Wire the Arduino's pin to a digital input of the acquisition board to measure the latency, and use a different line for Stim. Input than for Stim. Output. The viewer panel and the log report how many pulses were sent and suppressed.

Why not use Ripple Output? It ignores the lockout, and it is too short: plugins act on TTL events once per processing block (23 ms at the usual 1024 samples at 44.1 kHz), so a 10 ms TTL reaches Arduino Output as its rising and falling edge together and the pin goes high only for the serial write. Stim. Output always falls in a later block than it rose, so the pin stays high for `Stim. Width` rounded to whole blocks, and for at least one block: 46 ms for the default 50 ms at that block size. Timing also depends on the block: the pulse starts when the block with the detection is processed, plus the serial write, so expect more latency and jitter than with the UDP trigger.

Two things to know about Arduino Output:

- It only sends the pin mode to the Arduino when it connects, which uses the Output pin set at that moment. An Output pin changed afterwards is not set up as an output, so keep the default **pin 13**, which is also the on-board LED.
- On Windows it lists only ports whose name starts with "Arduino", so a board that appears as "USB Serial Device" or "USB-SERIAL CH340" is not offered. With no device selected the plugin is disabled, which blocks acquisition.

### Measuring the stimulation latency

Record the stimulus controller's trigger on one of the acquisition board's digital inputs and select that line as **Stim. Input** (default: line 1; it can be set to none). Each ripple onset is then paired with the next rising edge on that line within 500 ms, and the difference between the two sample numbers is the measured latency. Both are counted on the acquisition clock, so this covers everything from the samples reaching the computer to the controller's trigger (detection, GUI buffering, the network request and the controller) and excludes the headstage-to-board and stimulator latencies, which have to be measured offline.

The latency is reported two ways:

- from the ripple TTL event, so it matches an offline comparison of the two lines in the recording. With RMS the event is stamped at the start of the window that crossed threshold;
- from the detection decision, the first sample at which the detector could have known: with RMS, the end of that window (the difference between the two is the windowing); with Envelope and TKEO, the event's own sample, so the two are the same.

The viewer panel shows the mean, range and last value, and the log gives the run's summary when acquisition stops. Onsets with no trigger within 500 ms are counted as *no stimulus* (e.g. the laser was busy or the request failed), and triggers with no onset before them as *no onset* (e.g. the laser's TEST button).

The pairing is in `Source/StimLatencyMeter.h` and is tested by `Tests/StimLatencyMeterTests.cpp`.

### Stimulus TTL on another stream

When the detection runs on one stream and the stimulus controller's TTL returns on another, for example a File Reader's stream and the acquisition board's digital input, the two have separate sample clocks and cannot be paired directly. Every onset is therefore also registered on each other stream that has a Stim. Input line, at the newest sample that stream had when the trigger was sent. That stream's latency then runs from the moment of sending to the TTL's return, on its own clock. It is shown in the viewer panel with the stream's name. To avoid stray "no stimulus" counts, set Stim. Input to none on streams without the stimulus line, such as the File Reader's.

### Test modes

**Pulse (test)**, the last entry of **Detect**, tests the stimulation loop without ripples. It responds exactly as to a ripple: Ripple Output TTL (10 ms), laser trigger, Stim. Output and stimulation latency. It bypasses the noise veto and movement gating and needs no calibration, and switching back to a method recalibrates the stream. The viewer marks each output TTL with a solid green line at its onset, and shows a banner for the mode. (Periodic (test), which responded on a timer, has been removed.)

**Pulse (test)** detects square test pulses in the continuous data of the Ripple Input channel, from the File Reader recording in `Resources/Test Recording` or from test pulses played into saline. Each detection triggers the LaserHAT, whose output TTL returns to the acquisition board's digital input (Stim. Input). The stimulation artefact in the continuous data is analysed offline.

- **Edge:** only rising edges count. The channel is compared with a slowly tracking baseline (20 ms time constant), and the threshold follows the channel's noise. A rise must exceed **Pulse SDs** times the noise SD (default 8), and at least **Min Step** (default 100 µV). The noise SD is estimated continuously, leaving out the pulses, so the same settings work on a quiet recording and on a noisy saline signal, for pulses of any amplitude that stands clear of the noise.
- **Min Width:** the signal must stay above the threshold for this long (default 0.3 ms; at least 75% of the samples, so noise riding on the pulse does not break it up). Spikes and short bursts are ignored and counted as "too short". The event time is the first sample above the threshold, so the latency runs from the pulse's actual edge; the decision comes Min Width later. Keep Min Width shorter than the test pulses.
- **Falling edges** and inverted pulses are ignored: a dip holds the baseline for up to 100 ms, so the return from it is not taken for a rise. If your chain inverts the test pulse, swap the wires driving it. Nothing is detected in the first 200 ms, while the first noise estimate is made.
- **Lockout:** after an edge, nothing is detected for **Lockout** (default 1000 ms), and detection re-arms only once the signal has settled back to its baseline. This hides the pulse's falling edge, the undershoot of an AC-coupled sound card and the stimulation's own artefact, so each test pulse gets exactly one response. Keep the lockout longer than the pulses and shorter than the gaps between them.
- **Viewer:** the pulse channel, and the signal minus the baseline in multiples of the current threshold (the threshold line sits at 1). The side panel shows the noise SD and the threshold in µV, the pulses detected, those too short, and the latency.

The test audio (1 ms pulses), its wiring and a step-by-step setup are in [Resources/Test Audio](Resources/Test%20Audio/README.md). `Tools/make_test_pulses.py` regenerates it with other pulse widths, amplitudes or gaps. The same pulses are also an Open Ephys recording, `Resources/Test Recording/structure.oebin`, which the **File Reader** plays back. `Tools/wav_to_openephys.py` converts any WAV the same way, and with `--stim-delay-ms` adds a simulated stimulation artefact at a known delay after every pulse, for testing an offline analysis.

### Adding a method

Detection algorithms live in `Source/DetectionMethods/` and have no dependency on JUCE or the GUI. To add one, subclass `DetectionMethod` (or `SampleFeatureMethod` for per-sample features with dual-threshold detection), add its name at the end of `getDetectionMethodNames()` in `DetectionMethodFactory.h`, raise `NUM_DETECTION_METHODS` and create it in `createDetectionMethod()`. It then appears in **Detect** before Pulse (test). Configurations save the position, so a new method added before the others would shift the saved choices. Add any new parameters in `RippleDetector::registerParameters()`, the viewer's Tuning panel (`RippleDetectorCanvas`, with its visibility in `updateParameterVisibility()`); put it on the editor only if it is set in every session. If it decides an onset after the onset's own sample, as RMS does, override `getDecisionLag()`.

### Testing the methods

`Tests/DetectionMethodTests.cpp` runs the methods over synthetic band-limited noise with ripple bursts, spike artefacts and amplitude drift, and checks the noise veto against common-mode bursts on two channels, for each method, and that no method starts an event below threshold with `Time Thresh.` 0. `Tests/LaserTriggerUdpTests.cpp` and `Tests/LaserTriggerHttpTests.cpp` check the laser trigger over UDP and HTTP, `Tests/StimLatencyMeterTests.cpp` the latency pairing, `Tests/VetoTests.cpp` the in-plugin filter (impulse response against `scipy.signal`), the Hilbert power, the noise channel's own threshold, the accelerometer veto (against `ephys_core.motion` on the same signal) and the decision log, `Tests/PulseEdgeDetectorTests.cpp` the pulse test mode's edge detector (rising edges only, noise levels from 3 to 300 µV, mixed pulse amplitudes, spikes, bursts and impulsive noise, a change in noise, AC coupling, stimulation artefacts, lockout and block sizes), and `Tests/TriggerLockoutTests.cpp` the stimulation lockout. All need only a C++17 compiler:

```bash
cmake -S Tests -B Tests/build && cmake --build Tests/build && ./Tests/build/detection_tests && ./Tests/build/laser_trigger_tests && ./Tests/build/latency_meter_tests && ./Tests/build/laser_trigger_udp_tests && ./Tests/build/pulse_edge_tests && ./Tests/build/trigger_lockout_tests && ./Tests/build/veto_tests && ./Tests/build/acc_axes_tests
```

## Building from source

First, follow the instructions on [this page](https://open-ephys.github.io/gui-docs/Developer-Guide/Compiling-the-GUI.html) to build the Open Ephys GUI.

Then, clone this repository into a directory at the same level as the `plugin-GUI`, e.g.:
 
```
Code
├── plugin-GUI
│   ├── Build
│   ├── Source
│   └── ...
├── OEPlugins
│   └── ripple-detector
│       ├── Build
│       ├── Source
│       └── ...
```

### Windows

**Requirements:** [Visual Studio](https://visualstudio.microsoft.com/) and [CMake](https://cmake.org/install/)

From the `Build` directory, enter:

```bash
cmake -G "Visual Studio 17 2022" -A x64 ..
```

Next, launch Visual Studio and open the `OE_PLUGIN_ripple-detector.sln` file that was just created. Select the appropriate configuration (Debug/Release) and build the solution.

Selecting the `INSTALL` project and manually building it will copy the `.dll` and any other required files into the GUI's `plugins` directory. The next time you launch the GUI from Visual Studio, the Ripple Detector plugin should be available.

Or build and install from the command line, still in `Build`, with the GUI closed (Windows locks the installed `.dll` while it runs):

```bash
cmake --build . --config Release --target INSTALL
```

After pulling changes, run the `cmake -G ...` step again before building: new source files are only picked up when the project is regenerated. The plugin must be built in the same configuration (Debug or Release) as the GUI it is installed into.


### Linux

**Requirements:** [CMake](https://cmake.org/install/)

From the `Build` directory, enter:

```bash
cmake -G "Unix Makefiles" ..
make install
```

This will build the plugin and copy the `.so` file into the GUI's `plugins` directory. The next time you launch the GUI compiled version of the GUI, the Ripple Detector plugin should be available.


### macOS

**Requirements:** [Xcode](https://developer.apple.com/xcode/) and [CMake](https://cmake.org/install/)

From the `Build` directory, enter:

```bash
cmake -G "Xcode" ..
```

Next, launch Xcode and open the `ripple-detector.xcodeproj` file that now lives in the “Build” directory.

Running the `ALL_BUILD` scheme will compile the plugin; running the `INSTALL` scheme will install the `.bundle` file to `/Users/<username>/Library/Application Support/open-ephys/plugins-api10`. The Ripple Detector plugin should be available the next time you launch the GUI from Xcode.

## Attribution

If you want to cite the ripple detector or know more about it, please refer to the paper below:

https://iopscience.iop.org/article/10.1088/1741-2552/ac857b

## References

Drieu, C., Todorova, R., & Zugaro, M. (2018a). Nested sequences of hippocampal assemblies during behavior support subsequent sleep replay. Science (New York, N.Y.), 362(6415), 675–679. https://doi.org/10.1126/science.aat2952

Drieu, C., Todorova, R., & Zugaro, M. (2018b). Bilateral recordings from dorsal hippocampal area CA1 from rats transported on a model train and sleeping. CRCNS.org. http://dx.doi.org/10.6080/K0Z899MM.

