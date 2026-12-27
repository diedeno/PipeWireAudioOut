#include "PluginProcessor.h"
#include "PluginEditor.h"

namespace
{
    constexpr const char* kStateTag = "PipeWireAudioOutState";
    constexpr float kMinDb = -60.0f;

    template <typename Parameter>
    Parameter& add(juce::AudioProcessor& p, Parameter* parameter)
    {
        p.addParameter(parameter);
        return *parameter;
    }
}

PipeWireAudioOutProcessor::PipeWireAudioOutProcessor()
    : AudioProcessor(
          BusesProperties()
              .withInput("Input", juce::AudioChannelSet::stereo(), true)
              .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      sendLevel(add(*this, new juce::AudioParameterFloat(
          juce::ParameterID { "sendLevel", 1 }, "Send level",
          juce::NormalisableRange<float>(kMinDb, 12.0f, 0.1f), 0.0f,
          juce::AudioParameterFloatAttributes().withLabel("dB")))),
      muteHost(add(*this, new juce::AudioParameterBool(
          juce::ParameterID { "muteHost", 1 }, "Mute in MuseScore", false))),
      channel(OutputEngine::createChannel())
{
}

bool PipeWireAudioOutProcessor::isBusesLayoutSupported(
    const BusesLayout& layouts) const
{
    return layouts.getMainInputChannelSet() == juce::AudioChannelSet::stereo()
        && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void PipeWireAudioOutProcessor::prepareToPlay(double sampleRate, int)
{
    // Creates the ports shortly after, on the engine's own thread. They stay
    // for as long as the plugin is loaded, so connections survive stop/play.
    channel->requestPorts(sampleRate);
}

void PipeWireAudioOutProcessor::processBlock(
    juce::AudioBuffer<float>& audio,
    juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    const int frames = audio.getNumSamples();

    // A host that announces an offline render gets its audio untouched.
    if (audio.getNumChannels() < 2 || frames == 0 || isNonRealtime())
        return;

    int64_t position = 0;
    bool playing = false;

    if (auto* host = getPlayHead())
    {
        if (const auto info = host->getPosition())
        {
            position = info->getTimeInSamples().orFallback(0);
            playing = info->getIsPlaying();
        }
    }

    const float sendGain =
        juce::Decibels::decibelsToGain(sendLevel.get(), kMinDb);

    const float hostGain = muteHost.get() ? 0.0f : 1.0f;

    if (lastSendGain < 0.0f)
    {
        lastSendGain = sendGain;
        lastHostGain = hostGain;
    }

    channel->write(audio.getReadPointer(0), audio.getReadPointer(1),
                   static_cast<uint32_t>(frames), getSampleRate(),
                   position, playing, lastSendGain, sendGain);

    lastSendGain = sendGain;

    for (int side = 0; side < 2; ++side)
    {
        const float peak = audio.getMagnitude(side, 0, frames) * sendGain;

        if (peak > peaks[side].load(std::memory_order_relaxed))
            peaks[side].store(peak, std::memory_order_relaxed);
    }

    // What MuseScore itself gets back: unchanged, or silence.
    if (hostGain != 1.0f || lastHostGain != 1.0f)
        audio.applyGainRamp(0, frames, lastHostGain, hostGain);

    lastHostGain = hostGain;
}

// --------------------------------------------------
// Name, status
// --------------------------------------------------

void PipeWireAudioOutProcessor::setPortName(const juce::String& name)
{
    const auto trimmed = name.trim();

    {
        const juce::ScopedLock lock(nameLock);
        wantedName = trimmed;
    }

    channel->setName(trimmed.toStdString());

    updateHostDisplay(
        juce::AudioProcessor::ChangeDetails()
            .withNonParameterStateChanged(true));
}

juce::String PipeWireAudioOutProcessor::getWantedName() const
{
    const juce::ScopedLock lock(nameLock);
    return wantedName;
}

juce::String PipeWireAudioOutProcessor::getActualName() const
{
    return juce::String::fromUTF8(channel->getPortName().c_str());
}

void PipeWireAudioOutProcessor::setControlsTransport(bool shouldControl)
{
    if (shouldControl)
        channel->claimTransport();
    else
        channel->releaseTransport();

    updateHostDisplay(
        juce::AudioProcessor::ChangeDetails()
            .withNonParameterStateChanged(true));
}

juce::String PipeWireAudioOutProcessor::getTransportController() const
{
    return juce::String::fromUTF8(channel->transportController().c_str());
}

OutputEngine::Status PipeWireAudioOutProcessor::getStatus() const
{
    return OutputEngine::status(*channel);
}

float PipeWireAudioOutProcessor::takePeak(int side)
{
    return peaks[side].exchange(0.0f, std::memory_order_relaxed);
}

// --------------------------------------------------
// State
// --------------------------------------------------

void PipeWireAudioOutProcessor::getStateInformation(
    juce::MemoryBlock& destination)
{
    juce::XmlElement xml(kStateTag);

    xml.setAttribute("name", getWantedName());
    xml.setAttribute("sendLevel", static_cast<double>(sendLevel.get()));
    xml.setAttribute("muteHost", muteHost.get() ? 1 : 0);
    xml.setAttribute("transport", controlsTransport() ? 1 : 0);

    copyXmlToBinary(xml, destination);
}

void PipeWireAudioOutProcessor::setStateInformation(
    const void* data, int sizeInBytes)
{
    const auto xml = getXmlFromBinary(data, sizeInBytes);

    if (xml == nullptr || !xml->hasTagName(kStateTag))
        return;

    const auto name = xml->getStringAttribute("name").trim();

    {
        const juce::ScopedLock lock(nameLock);
        wantedName = name;
    }

    channel->setName(name.toStdString());

    sendLevel = static_cast<float>(xml->getDoubleAttribute("sendLevel", 0.0));
    muteHost = xml->getBoolAttribute("muteHost", false);

    // Off by default, and off in scores saved before this existed.
    if (xml->getBoolAttribute("transport", false))
        channel->claimTransport();
    else
        channel->releaseTransport();
}

juce::AudioProcessorEditor* PipeWireAudioOutProcessor::createEditor()
{
    return new PipeWireAudioOutEditor(*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    // Never deleted, on purpose. After a command-line export MuseScore
    // destroys its plugins from exit handlers, when JUCE's globals are
    // already gone; shutting JUCE down at that point crashes. Together with
    // "-z nodelete" (see CMakeLists.txt) this keeps JUCE usable to the end.
    [[maybe_unused]] static auto* keepJuceAlive =
        new juce::ScopedJuceInitialiser_GUI();

    return new PipeWireAudioOutProcessor();
}
