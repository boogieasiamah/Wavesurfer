#pragma once
#include <juce_audio_utils/juce_audio_utils.h>
#include "PluginProcessor.h"
#include "ui/WaveSurferUI.h"
#include "ui/PresetBar.h"

// ==============================================================================
// WAVESURFER — editor. Everything is laid out on a fixed 1060 x 664 canvas that
// is scaled as a whole, so the window resizes with a locked aspect ratio.
// ==============================================================================
class WaveSurferEditor : public juce::AudioProcessorEditor, private juce::Timer {
public:
    static constexpr int baseW = 1060, baseH = 664;

    explicit WaveSurferEditor(WaveSurferProcessor&);
    ~WaveSurferEditor() override;

    void paint(juce::Graphics&) override {}
    void resized() override;

    void refresh();   // pulls engine state; public so the snapshot tool can drive it
    wsui::PresetBar& getPresetBar() noexcept { return presetBar; }

private:
    void timerCallback() override { refresh(); }

    struct Canvas : juce::Component {
        explicit Canvas(WaveSurferEditor& e) : ed(e) {}
        void paint(juce::Graphics&) override;
        WaveSurferEditor& ed;
    };

    WaveSurferProcessor& proc;
    wsui::Theme theme;
    wsui::LnF lnf { theme };
    Canvas canvas { *this };

    wsui::Display display { theme, proc };
    wsui::PresetBar presetBar { theme, proc, *this };
    std::unique_ptr<wsui::Knob> recover, tame, amount, bias, brighten, boost, output, lowLimit, highLimit;
    std::unique_ptr<wsui::Segmented> reference;
    juce::TextButton lookaheadBtn { "Lookahead" }, gainMatchBtn { "Loudness" }, deltaBtn { "Delta" },
                     clipBtn { "Clip" }, bypassBtn { "Bypass" }, loadRefBtn { "Load Ref" };
    std::unique_ptr<juce::FileChooser> refChooser;
    int refStatusShown = -1; juce::String refNameShown;
    void chooseReference();
    std::vector<std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment>> buttonAttachments;
    juce::TooltipWindow tooltips { this, 600 };

    float recShown = 0.0f, tameShown = 0.0f, brightShown = 0.0f;
    int latencyMsShown = -1;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(WaveSurferEditor)
};
