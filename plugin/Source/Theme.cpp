#include "Theme.h"

namespace
{
    const juce::Identifier iconId { "icon" }, withTextId { "iconWithText" }, primaryId { "primary" }, menuId { "menu" }, plainId { "plain" }, raisedId { "raised" };

    juce::Rectangle<float> centredSquare (juce::Rectangle<float> r, float size) { return r.withSizeKeepingCentre (size, size); }

    void drawArrow (juce::Graphics& g, juce::Rectangle<float> r, juce::Colour c)
    {
        juce::Path p;
        p.startNewSubPath (r.getX(), r.getY());
        p.lineTo (r.getCentreX(), r.getBottom());
        p.lineTo (r.getRight(), r.getY());
        g.setColour (c);
        g.strokePath (p, juce::PathStrokeType (1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    /** A rounded frame open on connected sides, so neighbouring buttons read as one control. */
    juce::Path frame (const juce::Button& b, juce::Rectangle<float> r, float corner)
    {
        const bool left = b.isConnectedOnLeft(), right = b.isConnectedOnRight();
        juce::Path p;
        p.addRoundedRectangle (r.getX(), r.getY(), r.getWidth(), r.getHeight(), corner, corner, ! left, ! right, ! left, ! right);
        return p;
    }
}

juce::Font Theme::font (float height, bool bold)
{
    return juce::Font (juce::FontOptions (juce::Font::getSystemUIFontName(), height, bold ? juce::Font::bold : juce::Font::plain));
}

void Theme::setIcon (juce::Button& b, Icon i, bool withText)
{
    b.getProperties().set (iconId, (int) i);
    b.getProperties().set (withTextId, withText);
    b.repaint();
}
void Theme::setPrimary (juce::Button& b) { b.getProperties().set (primaryId, true); }
void Theme::setMenu (juce::Button& b)    { b.getProperties().set (menuId, true); }
void Theme::setPlain (juce::Button& b)   { b.getProperties().set (plainId, true); }

void Theme::setRaised (juce::Button& b)  { b.getProperties().set (raisedId, true); }

void Theme::drawIcon (juce::Graphics& g, Icon icon, juce::Rectangle<float> area, juce::Colour colour)
{
    // Drawn on a 24 x 24 grid.
    juce::Path fill, line;
    float weight = 1.8f;
    switch (icon)
    {
        case Icon::none: return;
        case Icon::play: fill.addTriangle (6.0f, 3.5f, 6.0f, 20.5f, 20.5f, 12.0f); break;
        case Icon::stop: fill.addRoundedRectangle (5.5f, 5.5f, 13.0f, 13.0f, 2.0f); break;
        case Icon::undo:
        case Icon::redo:
            line.startNewSubPath (8.5f, 4.5f);
            line.lineTo (4.0f, 9.0f);
            line.lineTo (8.5f, 13.5f);
            line.startNewSubPath (4.0f, 9.0f);
            line.lineTo (14.0f, 9.0f);
            line.cubicTo (22.0f, 9.0f, 22.0f, 19.0f, 15.5f, 19.0f);
            if (icon == Icon::redo)
                line.applyTransform (juce::AffineTransform::scale (-1.0f, 1.0f, 12.0f, 12.0f));
            break;
        case Icon::gear:
        {
            constexpr int teeth = 8;
            for (int i = 0; i < teeth * 4; ++i)
            {
                const float angle = juce::MathConstants<float>::twoPi * ((float) i - 0.5f) / (float) (teeth * 4);
                const auto p = juce::Point<float> (12.0f, 12.0f).getPointOnCircumference (i % 4 < 2 ? 10.0f : 7.6f, angle);
                if (i == 0) line.startNewSubPath (p); else line.lineTo (p);
            }
            line.closeSubPath();
            line = line.createPathWithRoundedCorners (1.2f);
            line.addEllipse (8.8f, 8.8f, 6.4f, 6.4f);
            break;
        }
        case Icon::waveform:
        {
            const float heights[] = { 3.0f, 9.0f, 17.0f, 21.0f, 11.0f, 4.0f };
            for (int i = 0; i < 6; ++i)
            {
                const float x = 2.5f + 3.8f * (float) i;
                line.startNewSubPath (x, 12.0f - heights[i] / 2.0f);
                line.lineTo (x, 12.0f + heights[i] / 2.0f);
            }
            break;
        }
        case Icon::headphones:
            line.startNewSubPath (3.5f, 17.0f);
            line.lineTo (3.5f, 12.5f);
            line.cubicTo (3.5f, 1.0f, 20.5f, 1.0f, 20.5f, 12.5f);
            line.lineTo (20.5f, 17.0f);
            fill.addRoundedRectangle (2.6f, 13.0f, 5.0f, 8.0f, 2.0f);
            fill.addRoundedRectangle (16.4f, 13.0f, 5.0f, 8.0f, 2.0f);
            break;
        case Icon::wand:
            line.startNewSubPath (3.5f, 20.5f);
            line.lineTo (15.0f, 9.0f);
            weight = 2.6f;
            for (const auto& [x, y, r] : { std::tuple { 18.0f, 5.5f, 4.2f }, std::tuple { 8.0f, 5.0f, 2.8f }, std::tuple { 19.5f, 15.5f, 2.8f } })
                fill.addStar ({ x, y }, 4, r * 0.32f, r);
            break;
        case Icon::info:
            line.addEllipse (2.5f, 2.5f, 19.0f, 19.0f);
            line.startNewSubPath (12.0f, 11.0f);
            line.lineTo (12.0f, 16.5f);
            fill.addEllipse (10.8f, 6.6f, 2.4f, 2.4f);
            break;
        case Icon::plus:
            line.startNewSubPath (12.0f, 5.0f);
            line.lineTo (12.0f, 19.0f);
            [[fallthrough]];
        case Icon::minus:
            line.startNewSubPath (5.0f, 12.0f);
            line.lineTo (19.0f, 12.0f);
            weight = 2.2f;
            break;
    }
    const auto t = juce::AffineTransform::scale (area.getWidth() / 24.0f, area.getHeight() / 24.0f).translated (area.getX(), area.getY());
    g.setColour (colour);
    g.fillPath (fill, t);
    g.strokePath (line, juce::PathStrokeType (weight, juce::PathStrokeType::curved, juce::PathStrokeType::rounded), t);
}

void Theme::drawLogo (juce::Graphics& g, juce::Rectangle<float> area)
{
    const float heights[] = { 0.55f, 0.36f, 1.0f, 0.62f, 0.34f };
    const float offsets[] = { -0.05f, 0.05f, 0.0f, 0.02f, -0.02f };
    const float step = area.getWidth() / 5.0f, width = step * 0.62f;
    for (int i = 0; i < 5; ++i)
    {
        const auto bar = juce::Rectangle<float> (width, area.getHeight() * heights[i])
                             .withCentre ({ area.getX() + step * ((float) i + 0.5f), area.getCentreY() + area.getHeight() * offsets[i] });
        for (const float glow : { 5.0f, 2.5f })
        {
            g.setColour (accent.withAlpha (0.10f));
            g.fillRoundedRectangle (bar.expanded (glow), width / 2.0f + glow);
        }
        g.setGradientFill ({ juce::Colour (0xffa8dcfa), 0.0f, bar.getY(), juce::Colour (0xff4a7fc4), 0.0f, bar.getBottom(), false });
        g.fillRoundedRectangle (bar, width / 2.0f);
    }
}

Theme::LookAndFeel::LookAndFeel()
{
    setColour (juce::ResizableWindow::backgroundColourId, panelBottom);
    setColour (juce::Label::textColourId, text);
    setColour (juce::TextButton::textColourOffId, text);
    setColour (juce::TextButton::textColourOnId, text);
    setColour (juce::ComboBox::textColourId, text);
    setColour (juce::ComboBox::backgroundColourId, control);
    setColour (juce::ComboBox::outlineColourId, outline);
    setColour (juce::PopupMenu::backgroundColourId, juce::Colour (0xff22273b));
    setColour (juce::PopupMenu::textColourId, text);
    setColour (juce::PopupMenu::headerTextColourId, textDim);
    setColour (juce::PopupMenu::highlightedBackgroundColourId, accent.withAlpha (0.28f));
    setColour (juce::PopupMenu::highlightedTextColourId, juce::Colours::white);
    setColour (juce::TooltipWindow::backgroundColourId, juce::Colour (0xff22273b));
    setColour (juce::TooltipWindow::textColourId, text);
    setColour (juce::TooltipWindow::outlineColourId, outline);
    setColour (juce::Slider::textBoxTextColourId, text);
    setColour (juce::Slider::textBoxOutlineColourId, outline);
    setColour (juce::Slider::textBoxBackgroundColourId, control);
    setColour (juce::Slider::textBoxHighlightColourId, accent.withAlpha (0.4f));
    setColour (juce::TextEditor::highlightColourId, accent.withAlpha (0.4f));
    setColour (juce::CaretComponent::caretColourId, text);
    setColour (juce::AlertWindow::backgroundColourId, juce::Colour (0xff22273b));
    setColour (juce::AlertWindow::textColourId, text);
    setColour (juce::AlertWindow::outlineColourId, outline);
}

void Theme::LookAndFeel::drawButtonBackground (juce::Graphics& g, juce::Button& b, const juce::Colour&, bool over, bool down)
{
    const auto& props = b.getProperties();
    const float alpha = b.isEnabled() ? 1.0f : 0.45f;
    if (props[plainId])
    {
        if (over && b.isEnabled())
        {
            g.setColour (controlHover);
            g.fillRoundedRectangle (b.getLocalBounds().toFloat().reduced (1.0f), 9.0f);
        }
        return;
    }
    // Room for the glow around a highlighted button is inside its bounds, so nothing is drawn outside them.
    const bool primary = props[primaryId], on = b.getToggleState();
    auto r = b.getLocalBounds().toFloat().reduced (b.isConnectedOnLeft() ? 0.0f : 2.5f, 2.5f);
    if (b.isConnectedOnRight()) r.setRight ((float) b.getWidth());
    const float corner = std::min (11.0f, r.getHeight() / 2.0f);
    const auto shape = frame (b, r, corner);

    if (primary)
    {
        const auto tint = on ? record : accent;
        for (const float glow : { 2.4f, 1.4f })
        {
            g.setColour (tint.withAlpha (0.22f));
            g.drawRoundedRectangle (r.expanded (glow * 0.6f), corner + glow * 0.6f, glow);
        }
        const float strength = down ? 0.62f : over ? 0.52f : 0.42f;
        g.setGradientFill ({ tint.withAlpha (strength), 0.0f, r.getY(), tint.withAlpha (strength * 0.6f), 0.0f, r.getBottom(), false });
        g.fillPath (shape);
        g.setColour (tint.withAlpha (0.9f));
        g.strokePath (shape, juce::PathStrokeType (1.2f));
        return;
    }
    const auto body = on ? accent.withAlpha (0.28f) : down ? controlDown : over && b.isEnabled() ? controlHover.brighter (props[raisedId] ? 0.12f : 0.0f) : props[raisedId] ? controlHover : control;
    g.setGradientFill ({ body.brighter (0.06f).withMultipliedAlpha (alpha), 0.0f, r.getY(), body.withMultipliedAlpha (alpha), 0.0f, r.getBottom(), false });
    g.fillPath (shape);
    g.setColour ((on ? accent : outline).withMultipliedAlpha (alpha));
    if (! b.isConnectedOnLeft() && ! b.isConnectedOnRight())
    {
        g.strokePath (shape, juce::PathStrokeType (1.0f));
    }
    else
    {
        // Only the outer edge of the group.
        juce::Graphics::ScopedSaveState state (g);
        g.reduceClipRegion (b.getLocalBounds());
        g.strokePath (frame (b, r.withTrimmedLeft (b.isConnectedOnLeft() ? -2.0f : 0.0f).withTrimmedRight (b.isConnectedOnRight() ? -2.0f : 0.0f), corner), juce::PathStrokeType (1.0f));
    }
}

void Theme::LookAndFeel::drawButtonText (juce::Graphics& g, juce::TextButton& b, bool, bool)
{
    const auto& props = b.getProperties();
    const auto icon = (Icon) (int) props.getWithDefault (iconId, 0);
    const bool withText = icon == Icon::none || (bool) props[withTextId];
    const bool on = b.getToggleState();
    const auto colour = (on && props[plainId] ? accent : text).withMultipliedAlpha (b.isEnabled() ? 1.0f : 0.35f);
    auto area = b.getLocalBounds().toFloat();
    if (! withText)
    {
        const float size = std::min (area.getHeight() * (props[plainId] ? 0.68f : 0.5f), 22.0f);
        drawIcon (g, icon, centredSquare (area, size), colour);
        return;
    }
    const auto f = font (14.5f);
    g.setFont (f);
    const float width = juce::GlyphArrangement::getStringWidth (f, b.getButtonText());
    if (icon != Icon::none)
    {
        constexpr float size = 17.0f, gap = 8.0f;
        area = area.withSizeKeepingCentre (width + size + gap + 4.0f, area.getHeight());
        drawIcon (g, icon, centredSquare (area.removeFromLeft (size), size), colour);
        area.removeFromLeft (gap);
    }
    if (props[menuId])
    {
        area = area.reduced (12.0f, 0.0f);
        drawArrow (g, area.removeFromRight (9.0f).withSizeKeepingCentre (9.0f, 5.0f), colour);
        area.removeFromRight (6.0f);
    }
    g.setColour (colour);
    g.drawText (b.getButtonText(), area, juce::Justification::centred, true);
}

/** A switch. */
void Theme::LookAndFeel::drawToggleButton (juce::Graphics& g, juce::ToggleButton& b, bool over, bool)
{
    const auto r = b.getLocalBounds().toFloat().reduced (1.0f);
    const bool on = b.getToggleState();
    g.setColour ((on ? accent.withMultipliedBrightness (0.92f) : controlDown).brighter (over ? 0.1f : 0.0f));
    g.fillRoundedRectangle (r, r.getHeight() / 2.0f);
    const float size = r.getHeight() - 5.0f;
    g.setColour (juce::Colours::white.withAlpha (on ? 0.96f : 0.75f));
    g.fillEllipse (on ? r.getRight() - size - 2.5f : r.getX() + 2.5f, r.getY() + 2.5f, size, size);
}

void Theme::LookAndFeel::drawComboBox (juce::Graphics& g, int width, int height, bool, int, int, int, int, juce::ComboBox& box)
{
    const auto r = juce::Rectangle<float> (0.0f, 0.0f, (float) width, (float) height).reduced (1.0f, 2.5f);
    const float alpha = box.isEnabled() ? 1.0f : 0.45f, corner = std::min (11.0f, r.getHeight() / 2.0f);
    g.setColour ((box.isMouseOver (true) && box.isEnabled() ? controlHover : control).withMultipliedAlpha (alpha));
    g.fillRoundedRectangle (r, corner);
    g.setColour (outline.withMultipliedAlpha (alpha));
    g.drawRoundedRectangle (r, corner, 1.0f);
    drawArrow (g, r.withTrimmedLeft (r.getWidth() - 21.0f).withSizeKeepingCentre (9.0f, 5.0f), text.withMultipliedAlpha (alpha));
}

void Theme::LookAndFeel::positionComboBoxText (juce::ComboBox& box, juce::Label& label)
{
    label.setBounds (7, 1, box.getWidth() - 27, box.getHeight() - 2);
    label.setFont (getComboBoxFont (box));
    label.setMinimumHorizontalScale (0.85f);
}

juce::Slider::SliderLayout Theme::LookAndFeel::getSliderLayout (juce::Slider& s)
{
    auto area = s.getLocalBounds();
    juce::Slider::SliderLayout layout;
    layout.textBoxBounds = area.removeFromRight (s.getTextBoxWidth());
    layout.sliderBounds = area.withTrimmedRight (12).reduced (7, 0); // the thumb stays inside at both ends
    return layout;
}

juce::Label* Theme::LookAndFeel::createSliderTextBox (juce::Slider& s)
{
    struct Box : juce::Label
    {
        void paint (juce::Graphics& g) override
        {
            const auto r = getLocalBounds().toFloat().reduced (1.0f, 2.0f);
            g.setColour (control);
            g.fillRoundedRectangle (r, 9.0f);
            g.setColour (outline);
            g.drawRoundedRectangle (r, 9.0f, 1.0f);
            if (! isBeingEdited())
            {
                g.setColour (text.withMultipliedAlpha (isEnabled() ? 1.0f : 0.4f));
                g.setFont (Theme::font (13.5f));
                g.drawText (getText(), getLocalBounds(), juce::Justification::centred, false);
            }
        }
    };
    auto* l = new Box();
    l->setJustificationType (juce::Justification::centred);
    l->setFont (font (13.5f));
    l->setKeyboardType (juce::TextInputTarget::decimalKeyboard);
    l->setColour (juce::Label::textColourId, s.findColour (juce::Slider::textBoxTextColourId));
    l->setColour (juce::TextEditor::textColourId, text);
    l->setColour (juce::TextEditor::backgroundColourId, juce::Colours::transparentBlack);
    l->setColour (juce::TextEditor::outlineColourId, juce::Colours::transparentBlack);
    l->setColour (juce::TextEditor::focusedOutlineColourId, juce::Colours::transparentBlack);
    return l;
}

void Theme::LookAndFeel::drawLinearSlider (juce::Graphics& g, int x, int y, int width, int height, float position, float, float,
                                           juce::Slider::SliderStyle, juce::Slider& s)
{
    const float alpha = s.isEnabled() ? 1.0f : 0.4f;
    const auto track = juce::Rectangle<float> ((float) x, (float) y + (float) height / 2.0f - 2.5f, (float) width, 5.0f);
    g.setColour (juce::Colour (0xff2c3147).withMultipliedAlpha (alpha));
    g.fillRoundedRectangle (track.expanded (5.0f, 0.0f), 2.5f);
    if (const auto lit = track.withRight (position).withTrimmedLeft (-5.0f); lit.getWidth() > 6.0f)
    {
        g.setColour (accent.withMultipliedAlpha (alpha));
        g.fillRoundedRectangle (lit, 2.5f);
    }
    const auto thumb = juce::Rectangle<float> (13.0f, 13.0f).withCentre ({ position, track.getCentreY() });
    g.setColour (juce::Colours::black.withAlpha (0.25f));
    g.fillEllipse (thumb.expanded (1.0f).translated (0.0f, 1.0f));
    g.setColour (juce::Colour (0xffdfe3f2).withMultipliedBrightness (s.isMouseOverOrDragging() ? 1.1f : 1.0f).interpolatedWith (control, 1.0f - alpha));
    g.fillEllipse (thumb);
}

void Theme::LookAndFeel::drawCornerResizer (juce::Graphics& g, int width, int height, bool over, bool)
{
    g.setColour (textDim.withAlpha (over ? 0.7f : 0.3f));
    for (const float d : { 0.35f, 0.65f })
        g.drawLine ((float) width * d, (float) height - 3.0f, (float) width - 3.0f, (float) height * d, 1.0f);
}

void Theme::LookAndFeel::drawPopupMenuBackground (juce::Graphics& g, int width, int height)
{
    g.fillAll (findColour (juce::PopupMenu::backgroundColourId));
    g.setColour (outline);
    g.drawRect (0, 0, width, height);
}

// ---- level meter -----------------------------------------------------------------

Theme::LevelMeter::LevelMeter()
{
    setTooltip ("Output level: -48 to 0 dB. The dot lights when the output goes over full scale.");
}

void Theme::LevelMeter::push (float peak)
{
    const float db = juce::Decibels::gainToDecibels (peak, -100.0f);
    shownDb = std::max (db, shownDb - 1.0f); // about 30 dB a second
    const int nowLit = juce::jlimit (0, bars, (int) std::ceil ((shownDb + 48.0f) / 48.0f * (float) bars));
    const int clip = peak > 1.0f ? 60 : std::max (0, clipTicks - 1);
    if (nowLit != lit || (clip > 0) != (clipTicks > 0))
        repaint();
    lit = nowLit;
    clipTicks = clip;
}

void Theme::LevelMeter::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat();
    const auto light = r.removeFromRight (16.0f);
    const float step = r.getWidth() / (float) bars;
    for (int i = 0; i < bars; ++i)
    {
        g.setColour (i < lit ? accent.interpolatedWith (juce::Colours::white, 0.15f) : juce::Colour (0xff3a4058));
        g.fillRect (r.getX() + step * (float) i, r.getY(), 1.7f, r.getHeight());
    }
    g.setColour (clipTicks > 0 ? record : juce::Colour (0xff3a4058));
    g.fillEllipse (centredSquare (light, clipTicks > 0 ? 7.0f : 4.0f));
}
