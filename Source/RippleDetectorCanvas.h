#ifndef __RIPPLE_DETECTOR_CANVAS_H
#define __RIPPLE_DETECTOR_CANVAS_H

#include <VisualizerWindowHeaders.h>

#include <array>
#include <map>
#include <vector>

#include "FeatureFifo.h"
#include "RippleDetector.h"

/**
    Live view of the ripple detection features.

    Shows, for the stream selected in the editor, the ripple channel as it enters the
    detector and, below it, the selected method's z-scored feature together with the detection
    threshold, detected events, the movement-blocked state and the calibration progress.
    When movement channels are chosen (e.g. the headstage IMU's axes), they are drawn in a
    movement panel, each in its own lane and scaled to its own range.
    With a noise channel selected, its feature is drawn against its own baseline and vetoed
    onsets are marked.

    The Tuning panel on the right holds the detection hyperparameters that are not on the
    editor (timing, baseline, filter, noise veto, movement thresholds, stimulus and laser
    link), grouped by section and scrolling when the tab is short. Only the settings that
    apply to the current method and modes are shown.
*/
class RippleDetectorCanvas : public Visualizer,
                             public ComboBox::Listener,
                             public Button::Listener
{
public:
    RippleDetectorCanvas (RippleDetector* processor);
    ~RippleDetectorCanvas() override {}

    /** Pulls new data from the processor and redraws */
    void refresh() override;

    /** Called when the tab becomes visible again */
    void refreshState() override;

    /** Called when the processor's settings or the selected stream change */
    void updateSettings() override;

    void beginAnimation() override;
    void endAnimation() override;

    void paint (Graphics& g) override;
    void resized() override;

    void comboBoxChanged (ComboBox* comboBox) override;
    void buttonClicked (Button* button) override;

    void saveCustomParametersToXml (XmlElement* xml) override;
    void loadCustomParametersFromXml (XmlElement* xml) override;

private:
    static constexpr int NUM_FEATURES = FeatureFifo::NUM_FEATURES;
    static constexpr int HISTORY_SECONDS = 60; // data kept per stream
    static constexpr int BIN_MS = 1; // display resolution
    static constexpr int PANEL_WIDTH = 250; // Tuning panel on the right
    static constexpr int TOOLBAR_HEIGHT = 36;

    /** Min / max of every feature over one display bin, plus the OR of the status flags */
    struct Bin
    {
        std::array<float, NUM_FEATURES> mn;
        std::array<float, NUM_FEATURES> mx;
        uint8_t flags;
    };

    /** Ring buffer of display bins for one stream */
    struct StreamDisplay
    {
        std::vector<Bin> bins;
        size_t head { 0 };
        size_t count { 0 };
        Bin current;
        int samplesInBin { 0 };
        double binSamples { 1.0 }; // fractional at rates that are not a multiple of 1 kHz (e.g. an LFP stream)
        double binFill { 0.0 }; // samples towards the current bin, carrying the fraction over
        float rate { 0.0f }; // the detection rate the bins were made for

        void reset (float sampleRate);
        void clearCurrent();
        void accumulate (const float* const* values, const uint8_t* flags, int numSamples);
        void push();

        /** Returns the bin 'age' bins before the newest, or nullptr */
        const Bin* fromNewest (size_t age) const;
    };

    /** The movement channels of one stream, at their own (decimated) rate */
    struct MovementDisplay
    {
        std::vector<std::vector<float>> traces; // one ring per trace
        size_t head { 0 };
        size_t count { 0 };
        float rate { 0.0f };
        uint32_t version { 0 };
        StringArray names;
        String sourceName;
        bool gating { false };

        void reset (const RippleDetector::MovementView& view);
        void push (const float* const* values, int numTraces, int numSamples);
        float fromNewest (int trace, size_t age) const;
    };

    uint16 currentStreamId() const;

    /** Drains the processor queues of every stream into the display rings */
    void pullData (bool discard);

    void drawPlot (Graphics& g);

    /** Draws the movement channels of the stream into 'area' */
    void drawMovement (Graphics& g, Rectangle<int> area, const MovementDisplay& display, int windowSeconds);

    /** Draws the ripple channel's raw trace into 'area' */
    /** Draws one channel as recorded (feature RAW or NOISE_RAW), shaded by the flags in 'shadeFlags' */
    void drawRaw (Graphics& g, Rectangle<int> area, const StreamDisplay* display, size_t numBins,
                  int feature, const String& title, Colour colour, uint8_t shadeFlags);

    /** Min / max of one feature and the OR of the flags over the bins behind pixel column px; false if none */
    static bool columnStats (const StreamDisplay* display, size_t numBins, int width, int px, int feature,
                             float& mn, float& mx, uint8_t& flags);
    /** Tuning panel: a section title, or a parameter editor of the stream (or of the processor) */
    enum class RowKind
    {
        TextBox,
        ComboBox,
        TtlLine
    };

    struct TuningRow
    {
        Label* header { nullptr };
        ParameterEditor* editor { nullptr };
        String name;
        bool streamScope { true };
    };

    void addSection (const String& title);
    void addTuningRow (const String& name, RowKind kind, bool streamScope = true);

    /** The Tuning panel's editor of a parameter, or nullptr */
    ParameterEditor* getTuningEditor (const String& name) const;
    void setTuningRowVisible (const String& name, bool visible);

    /** Points the stream-scoped editors at the parameters of the stream selected in the editor */
    void updateTuningEditors();
    void updateParameterVisibility();

    RippleDetector* processor;
    std::map<uint16, StreamDisplay> displays;
    std::map<uint16, MovementDisplay> movDisplays;

    std::unique_ptr<Label> streamLabel;
    std::unique_ptr<Label> rangeLabel;
    std::unique_ptr<ComboBox> rangeCombo;
    std::unique_ptr<Label> windowLabel;
    std::unique_ptr<ComboBox> windowCombo;
    std::unique_ptr<Label> rawRangeLabel;
    std::unique_ptr<ComboBox> rawRangeCombo;
    std::unique_ptr<Label> panelTitle;
    Component panelContent;
    Viewport panelViewport;
    OwnedArray<Label> sectionLabels;
    OwnedArray<ParameterEditor> tuningEditors;
    std::vector<TuningRow> tuningRows;
    std::unique_ptr<UtilityButton> calibrateButton;
    std::unique_ptr<Label> statsLabel;

    /** Updates the calibrate button text and the baseline read-out */
    void updateCalibrationInfo();

    Rectangle<int> plotArea;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (RippleDetectorCanvas);
};

#endif
