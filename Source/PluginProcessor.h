#pragma once

#include <JuceHeader.h>

#include <atomic>

#include "OutputEngine.h"

class PipeWireAudioOutProcessor final
    : public juce::AudioProcessor
{
public:
    PipeWireAudioOutProcessor();

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}

    using juce::AudioProcessor::processBlock;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& destination) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    // ---- Message-thread API (used by the editor) ----

    // Empty = automatic ("Channel 1", "Channel 2", ...).
    void setPortName(const juce::String& name);
    juce::String getWantedName() const;

    // The name in use, without _L / _R. Empty while not registered.
    juce::String getActualName() const;

    OutputEngine::Status getStatus() const;

    // One channel controls the JACK transport for all of MuseScore.
    void setControlsTransport(bool shouldControl);
    bool controlsTransport() const { return channel->controlsTransport(); }
    juce::String getTransportController() const;   // empty = nobody

    // Peak since the last call, as sent to JACK.
    float takePeak(int side);

    juce::AudioParameterFloat& sendLevel;
    juce::AudioParameterBool& muteHost;

private:
    std::shared_ptr<OutputEngine::Channel> channel;

    mutable juce::CriticalSection nameLock;
    juce::String wantedName;

    std::atomic<float> peaks[2] { { 0.0f }, { 0.0f } };

    // Audio thread. Negative = no block yet, so start at the set level
    // instead of fading from the default.
    float lastSendGain = -1.0f;
    float lastHostGain = -1.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PipeWireAudioOutProcessor)
};
