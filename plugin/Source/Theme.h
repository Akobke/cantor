#pragma once

#include <JuceHeader.h>

/** Colours, icons and control drawing of the Cantor editor. */
namespace Theme
{
    const juce::Colour backdrop { 0xff14152a }, panelTop { 0xff282e48 }, panelBottom { 0xff171a2a };
    const juce::Colour outline { 0xff363c56 }, control { 0xff1b1f30 }, controlHover { 0xff262b41 }, controlDown { 0xff30374f };
    const juce::Colour text { 0xffe9ecf6 }, textDim { 0xffa9afc6 }, accent { 0xff6fbdea }, record { 0xffe0526a };
    const juce::Colour warning { 0xffffb35c };

    enum class Icon { none, play, stop, undo, redo, gear, waveform, headphones, wand, info, minus, plus };
    /** The icon drawn into `area`, filled or stroked in `colour`. */
    void drawIcon (juce::Graphics&, Icon, juce::Rectangle<float> area, juce::Colour colour);
    /** The five bars of the logo, with their glow. */
    void drawLogo (juce::Graphics&, juce::Rectangle<float> area);

    juce::Font font (float height, bool bold = false);

    /** Buttons keep their text (tooltips, accessibility); these say how they look. */
    void setIcon (juce::Button&, Icon, bool withText = false);
    void setPrimary (juce::Button&);  // the highlighted action
    void setMenu (juce::Button&);     // text with an arrow: opens a menu
    void setPlain (juce::Button&);    // an icon without a frame
    void setRaised (juce::Button&);   // a lighter button

    class LookAndFeel : public juce::LookAndFeel_V4
    {
    public:
        LookAndFeel();

        void drawButtonBackground (juce::Graphics&, juce::Button&, const juce::Colour&, bool over, bool down) override;
        void drawButtonText (juce::Graphics&, juce::TextButton&, bool over, bool down) override;
        void drawToggleButton (juce::Graphics&, juce::ToggleButton&, bool over, bool down) override;
        void drawComboBox (juce::Graphics&, int width, int height, bool down, int, int, int, int, juce::ComboBox&) override;
        juce::Font getComboBoxFont (juce::ComboBox&) override { return font (14.0f); }
        juce::Font getPopupMenuFont() override { return font (14.0f); }
        void positionComboBoxText (juce::ComboBox&, juce::Label&) override;
        void drawLinearSlider (juce::Graphics&, int x, int y, int width, int height, float position, float, float,
                               juce::Slider::SliderStyle, juce::Slider&) override;
        juce::Slider::SliderLayout getSliderLayout (juce::Slider&) override;
        juce::Label* createSliderTextBox (juce::Slider&) override;
        void drawCornerResizer (juce::Graphics&, int width, int height, bool over, bool dragging) override;
        void drawPopupMenuBackground (juce::Graphics&, int width, int height) override;
    };

    /** Output level as thin bars, with a clip light. */
    class LevelMeter : public juce::Component, public juce::SettableTooltipClient
    {
    public:
        LevelMeter();
        /** `peak` since the last call (1 = full scale). Falls back slowly by itself. */
        void push (float peak);
        void paint (juce::Graphics&) override;

    private:
        static constexpr int bars = 28;
        float shownDb = -100.0f;
        int lit = 0, clipTicks = 0;
    };
}
