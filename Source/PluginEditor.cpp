#include "PluginEditor.h"

PipeWireAudioOutEditor::PipeWireAudioOutEditor(PipeWireAudioOutProcessor& p)
    : AudioProcessorEditor(&p),
      processor(p),
      levelAttachment(p.sendLevel, levelSlider),
      muteAttachment(p.muteHost, muteToggle)
{
    titleLabel.setText("PipeWire Audio Out", juce::dontSendNotification);
    titleLabel.setFont(juce::FontOptions(22.0f, juce::Font::bold));
    titleLabel.setJustificationType(juce::Justification::centred);

    nameEditor.setText(processor.getWantedName(), juce::dontSendNotification);
    nameEditor.setSelectAllWhenFocused(true);
    nameEditor.setJustification(juce::Justification::centredLeft);

    // Commit on Return, Tab/click-away and window close, not just Return.
    nameEditor.onReturnKey = [this] { commitName(); };
    nameEditor.onFocusLost = [this] { commitName(); };

    levelSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    levelSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 75, 24);
    levelSlider.setTextValueSuffix(" dB");
    levelSlider.setDoubleClickReturnValue(true, 0.0);

    transportToggle.onClick = [this]
    {
        processor.setControlsTransport(transportToggle.getToggleState());
        refreshStatus();
    };

    statusLabel.setJustificationType(juce::Justification::centred);
    detailLabel.setJustificationType(juce::Justification::centred);
    detailLabel.setColour(juce::Label::textColourId, juce::Colour(0xffa8b0ba));

    for (auto* c : std::initializer_list<juce::Component*> {
             &titleLabel, &nameLabel, &nameEditor, &levelLabel, &levelSlider,
             &muteToggle, &transportToggle, &statusLabel, &detailLabel })
        addAndMakeVisible(c);

    setSize(460, 322);
    refreshStatus();
    startTimerHz(20);
}

PipeWireAudioOutEditor::~PipeWireAudioOutEditor()
{
    // Closing the window right after typing still keeps the name.
    if (nameEditor.getText().trim() != processor.getWantedName())
        processor.setPortName(nameEditor.getText());
}

void PipeWireAudioOutEditor::commitName()
{
    if (nameEditor.getText().trim() != processor.getWantedName())
        processor.setPortName(nameEditor.getText());

    refreshStatus();
}

void PipeWireAudioOutEditor::paint(juce::Graphics& g)
{
    g.fillAll(juce::Colour(0xff20242a));
    g.setColour(juce::Colour(0xff414a55));
    g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(8.0f), 10.0f, 1.0f);

    // Two bars, -60..0 dB.
    for (int side = 0; side < 2; ++side)
    {
        auto bar = meterArea.toFloat().withHeight(5.0f)
                       .translated(0.0f, side * 8.0f);

        g.setColour(juce::Colour(0xff2d333b));
        g.fillRect(bar);

        const float db = juce::Decibels::gainToDecibels(meter[side], -60.0f);
        const float length = juce::jlimit(0.0f, 1.0f, (db + 60.0f) / 60.0f);

        g.setColour(db > 0.0f ? juce::Colours::orangered
                              : juce::Colours::lightgreen);
        g.fillRect(bar.withWidth(bar.getWidth() * length));
    }
}

void PipeWireAudioOutEditor::resized()
{
    auto area = getLocalBounds().reduced(24, 18);

    titleLabel.setBounds(area.removeFromTop(36));
    area.removeFromTop(12);

    auto row = area.removeFromTop(30);
    nameLabel.setBounds(row.removeFromLeft(95));
    nameEditor.setBounds(row);
    area.removeFromTop(10);

    row = area.removeFromTop(30);
    levelLabel.setBounds(row.removeFromLeft(95));
    levelSlider.setBounds(row);
    area.removeFromTop(8);

    meterArea = area.removeFromTop(14);
    area.removeFromTop(12);

    muteToggle.setBounds(area.removeFromTop(28));
    area.removeFromTop(4);
    transportToggle.setBounds(area.removeFromTop(28));
    area.removeFromTop(12);

    statusLabel.setBounds(area.removeFromTop(26));
    detailLabel.setBounds(area.removeFromTop(24));
}

void PipeWireAudioOutEditor::timerCallback()
{
    for (int side = 0; side < 2; ++side)
        meter[side] = juce::jmax(processor.takePeak(side), meter[side] * 0.85f);

    repaint(meterArea);

    if (++tick % 10 == 0)
        refreshStatus();
}

void PipeWireAudioOutEditor::refreshStatus()
{
    const auto status = processor.getStatus();
    const auto name = processor.getActualName();
    const bool ready = status.connected && name.isNotEmpty();

    // Follow a restored state, but never while the user is typing.
    if (!nameEditor.hasKeyboardFocus(true)
        && nameEditor.getText().trim() != processor.getWantedName())
        nameEditor.setText(processor.getWantedName(), juce::dontSendNotification);

    // Only one channel can hold it; the others show which one does.
    const bool mine = processor.controlsTransport();
    const auto controller = processor.getTransportController();

    transportToggle.setToggleState(mine, juce::dontSendNotification);
    transportToggle.setEnabled(mine || controller.isEmpty());
    transportToggle.setButtonText(
        mine || controller.isEmpty()
            ? juce::String("Control JACK transport")
            : "JACK transport is controlled by " + controller);

    nameEditor.setTextToShowWhenEmpty(
        name.isNotEmpty() ? name : juce::String("Automatic"),
        juce::Colours::grey);

    statusLabel.setText(
        ready ? juce::String::fromUTF8(status.clientName.c_str())
                    + ":" + name + "_L / _R"
              : juce::String(status.connected ? "Creating ports..."
                                              : "JACK / PipeWire not connected"),
        juce::dontSendNotification);

    statusLabel.setColour(
        juce::Label::textColourId,
        ready ? juce::Colours::lightgreen : juce::Colours::orange);

    juce::String detail;

    if (ready && status.hostRate > 0.0)
    {
        detail << juce::String(status.hostRate / 1000.0, 1) << " kHz";

        if (status.hostRate != status.jackRate)
            detail << " -> " << juce::String(status.jackRate / 1000.0, 1) << " kHz";

        if (status.latencyMs > 0.0)
            detail << "   |   buffer "
                   << juce::roundToInt(status.latencyMs) << " ms";

        detail << "   |   dropouts " << juce::String(status.dropouts);
    }

    detailLabel.setText(detail, juce::dontSendNotification);
}
