#pragma once

#include <JuceHeader.h>

#include "PluginProcessor.h"

class PipeWireAudioOutEditor final
    : public juce::AudioProcessorEditor,
      private juce::Timer
{
public:
    explicit PipeWireAudioOutEditor(PipeWireAudioOutProcessor&);
    ~PipeWireAudioOutEditor() override;

    void paint(juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override;
    void refreshStatus();
    void commitName();

    PipeWireAudioOutProcessor& processor;

    juce::Label titleLabel;
    juce::Label nameLabel { {}, "Port name" };
    juce::TextEditor nameEditor;
    juce::Label levelLabel { {}, "Send level" };
    juce::Slider levelSlider;
    juce::ToggleButton muteToggle { "Mute in MuseScore (send to JACK only)" };
    juce::ToggleButton transportToggle;
    juce::Label statusLabel;
    juce::Label detailLabel;

    juce::SliderParameterAttachment levelAttachment;
    juce::ButtonParameterAttachment muteAttachment;

    juce::Rectangle<int> meterArea;
    float meter[2] {};
    int tick = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PipeWireAudioOutEditor)
};
