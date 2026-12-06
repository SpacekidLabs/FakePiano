#include "PluginEditor.h"

#include "BinaryData.h"
#include "UI/KeyShapes.h"
#include "UI/UpdateBanner.h"

namespace
{
// Lab paper palette, shared with the other SpaceKidLabs plug-ins.
const auto ink = juce::Colour (0xff1d1d1b);
const auto card = juce::Colour (0xfffbf9f3);
const auto soft = juce::Colour (0xff8c877c);
const auto track = juce::Colour (0xffd6cdb8);
const auto meterTrack = juce::Colour (0xffd9d1bf);
const auto felt = juce::Colour (0xffc4501f);
const auto paper = juce::Colour (0xffe4ddcc);

juce::Font uiFont (float points, bool bold = false)
{
    return juce::Font (juce::FontOptions()
                           .withName ("Avenir Next")
                           .withStyle (bold ? "Demi Bold" : "Medium")
                           .withPointHeight (points));
}

juce::Font monoFont (float points)
{
    return juce::Font (juce::FontOptions().withName ("Menlo").withPointHeight (points));
}

// Text with extra space between letters, centred on a point.
void drawSpaced (juce::Graphics& g, const juce::String& text, const juce::Font& font,
                 float spacing, float centreX, float baseline)
{
    juce::GlyphArrangement glyphs;
    glyphs.addLineOfText (font, text, 0.0f, baseline);
    for (int i = 1; i < glyphs.getNumGlyphs(); ++i)
        glyphs.moveRangeOfGlyphs (i, -1, spacing, 0.0f);
    const auto width = glyphs.getBoundingBox (0, -1, true).getWidth();
    glyphs.moveRangeOfGlyphs (0, -1, centreX - width * 0.5f, 0.0f);
    glyphs.draw (g);
}

juce::Image loadImage (const void* data, int size)
{
    return juce::ImageCache::getFromMemory (data, size);
}
} // namespace

//==============================================================================
class FakePianoAudioProcessorEditor::Style final : public juce::LookAndFeel_V4
{
public:
    Style()
    {
        setColour (juce::PopupMenu::backgroundColourId, card);
        setColour (juce::PopupMenu::textColourId, ink);
        setColour (juce::PopupMenu::headerTextColourId, soft);
        setColour (juce::PopupMenu::highlightedBackgroundColourId, ink);
        setColour (juce::PopupMenu::highlightedTextColourId, card);
        setColour (juce::AlertWindow::backgroundColourId, card);
        setColour (juce::AlertWindow::textColourId, ink);
        setColour (juce::AlertWindow::outlineColourId, ink);
        setColour (juce::TextEditor::backgroundColourId, juce::Colours::white);
        setColour (juce::TextEditor::textColourId, ink);
        setColour (juce::TextEditor::outlineColourId, ink);
        setColour (juce::TextEditor::focusedOutlineColourId, felt);
        setColour (juce::TextButton::textColourOffId, ink);
        setColour (juce::TextButton::textColourOnId, card);
    }

    void drawButtonBackground (juce::Graphics& g, juce::Button& button, const juce::Colour&,
                               bool over, bool down) override
    {
        const auto area = button.getLocalBounds().toFloat().reduced (0.75f);
        // a toggled-on button (the update banner's "Get the update") is filled with its accent
        if (button.getToggleState())
            g.setColour (button.findColour (juce::TextButton::buttonOnColourId)
                             .withMultipliedBrightness (down ? 0.85f : (over ? 1.1f : 1.0f)));
        else
            g.setColour (down ? track : (over ? card : card.withAlpha (0.75f)));
        g.fillRoundedRectangle (area, 6.0f);
        g.setColour (ink);
        g.drawRoundedRectangle (area, 6.0f, 1.5f);
    }

    juce::Font getTextButtonFont (juce::TextButton&, int) override { return uiFont (12.5f); }
    juce::Font getPopupMenuFont() override { return uiFont (13.0f); }
    juce::Font getAlertWindowMessageFont() override { return uiFont (13.0f); }
    juce::Font getAlertWindowTitleFont() override { return uiFont (14.0f, true); }

    void drawRotarySlider (juce::Graphics& g, int x, int y, int width, int height,
                           float position, float startAngle, float endAngle,
                           juce::Slider& slider) override
    {
        const auto centre = juce::Rectangle<int> (x, y, width, height).toFloat().getCentre();
        const auto radius = static_cast<float> (juce::jmin (width, height)) * 0.5f - 8.0f;
        const auto angle = startAngle + position * (endAngle - startAngle);
        const auto accent = slider.findColour (juce::Slider::rotarySliderFillColourId);
        const juce::PathStrokeType stroke (radius / 6.0f, juce::PathStrokeType::curved,
                                           juce::PathStrokeType::rounded);

        juce::Path arc;
        arc.addCentredArc (centre.x, centre.y, radius, radius, 0.0f, startAngle, endAngle, true);
        g.setColour (track);
        g.strokePath (arc, stroke);

        juce::Path value;
        value.addCentredArc (centre.x, centre.y, radius, radius, 0.0f, startAngle, angle, true);
        g.setColour (accent);
        g.strokePath (value, stroke);

        const auto faceSize = radius * 1.4f;
        const auto face = juce::Rectangle<float> (faceSize, faceSize).withCentre (centre);
        g.setColour (card);
        g.fillEllipse (face);
        g.setColour (ink);
        g.drawEllipse (face, radius / 16.0f);
        g.drawLine ({ centre, centre.getPointOnCircumference (radius * 0.5f, angle) }, radius / 13.0f);
    }
};

//==============================================================================
class FakePianoAudioProcessorEditor::Knob final : public juce::Component
{
public:
    Knob (juce::AudioProcessorValueTreeState& state, const juce::String& parameterId,
          const juce::String& title, juce::Colour accent, bool isBig = false)
        : name (title), big (isBig)
    {
        auto& parameter = *state.getParameter (parameterId);
        slider.setSliderStyle (juce::Slider::RotaryVerticalDrag);
        slider.setTextBoxStyle (juce::Slider::NoTextBox, true, 0, 0);
        slider.setRotaryParameters (juce::degreesToRadians (-135.0f),
                                    juce::degreesToRadians (135.0f), true);
        slider.setMouseDragSensitivity (180);
        slider.setColour (juce::Slider::rotarySliderFillColourId, accent);
        attachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (
            state, parameterId, slider);
        slider.setDoubleClickReturnValue (
            true, static_cast<double> (parameter.convertFrom0to1 (parameter.getDefaultValue())));
        slider.onValueChange = [this] { repaint(); };
        slider.setWantsKeyboardFocus (false);
        slider.setMouseClickGrabsKeyboardFocus (false);
        addAndMakeVisible (slider);
    }

    void resized() override
    {
        slider.setBounds (getLocalBounds().withSizeKeepingCentre (dial(), dial()).withY (0));
    }

    void paint (juce::Graphics& g) override
    {
        g.setColour (ink);
        const auto labelBaseline = static_cast<float> (dial()) + (big ? 15.0f : 13.0f);
        drawSpaced (g, name, uiFont (big ? 12.5f : 9.5f, true), big ? 3.0f : 1.0f,
                    static_cast<float> (getWidth()) * 0.5f, labelBaseline);
        g.setFont (monoFont (big ? 12.5f : 11.0f));
        g.drawText (valueText(), juce::Rectangle<int> (0, juce::roundToInt (labelBaseline) + 3, getWidth(), 16),
                    juce::Justification::centred);
    }

private:
    int dial() const noexcept { return big ? 106 : 62; }

    juce::String valueText() const
    {
        const auto value = slider.getValue();
        if (name == "OUTPUT")
            return (value < -0.05 ? juce::String::fromUTF8 ("\xe2\x88\x92") : juce::String())
                   + juce::String (std::abs (value), 1) + " dB";
        return juce::String (juce::roundToInt (value * 100.0)) + " %";
    }

    juce::String name;
    bool big = false;
    juce::Slider slider;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> attachment;
};

//==============================================================================
class FakePianoAudioProcessorEditor::PresetBox final : public juce::Component
{
public:
    explicit PresetBox (fakepiano::PresetManager& manager) : presets (manager) {}

    void paint (juce::Graphics& g) override
    {
        const auto area = getLocalBounds().toFloat().reduced (0.75f);
        g.setColour (isMouseOver() ? card : card.withAlpha (0.75f));
        g.fillRoundedRectangle (area, 6.0f);
        g.setColour (ink);
        g.drawRoundedRectangle (area, 6.0f, 1.5f);
        g.setFont (uiFont (12.5f));
        g.drawText (presets.getCurrentName(), getLocalBounds().reduced (11, 0),
                    juce::Justification::centredLeft, true);

        juce::Path arrow;
        const auto cx = static_cast<float> (getWidth()) - 16.0f;
        const auto cy = static_cast<float> (getHeight()) * 0.5f;
        arrow.addTriangle (cx - 4.5f, cy - 2.0f, cx + 4.5f, cy - 2.0f, cx, cy + 3.0f);
        g.fillPath (arrow);
    }

    void mouseEnter (const juce::MouseEvent&) override { repaint(); }
    void mouseExit (const juce::MouseEvent&) override { repaint(); }

    void mouseDown (const juce::MouseEvent&) override
    {
        juce::PopupMenu menu;
        const auto current = presets.getCurrentName();
        menu.addSectionHeader ("FACTORY");
        const auto factory = presets.getFactoryNames();
        for (int i = 0; i < factory.size(); ++i)
            menu.addItem (1 + i, factory[i], true, factory[i] == current);

        const auto user = presets.getUserNames();
        menu.addSectionHeader ("YOURS");
        if (user.isEmpty())
            menu.addItem (999, "None saved yet", false);
        for (int i = 0; i < user.size(); ++i)
            menu.addItem (1000 + i, user[i], true, user[i] == current);

        juce::Component::SafePointer<PresetBox> safe (this);
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this)
                                .withMinimumWidth (getWidth()),
                            [safe] (int result) {
                                if (safe == nullptr || result <= 0)
                                    return;
                                if (result >= 1000)
                                    safe->presets.loadUser (result - 1000);
                                else
                                    safe->presets.loadFactory (result - 1);
                                safe->repaint();
                            });
    }

private:
    fakepiano::PresetManager& presets;
};

//==============================================================================
class FakePianoAudioProcessorEditor::Meter final : public juce::Component
{
public:
    void push (float left, float right)
    {
        const std::array<float, 2> incoming { left, right };
        for (std::size_t i = 0; i < 2; ++i)
        {
            const auto db = juce::Decibels::gainToDecibels (incoming[i], -48.0f);
            levels[i] = juce::jmax (juce::jmap (db, -48.0f, 0.0f, 0.0f, 1.0f), levels[i] - 0.04f);
        }
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        for (std::size_t i = 0; i < 2; ++i)
        {
            const auto bar = juce::Rectangle<float> (0.0f, 6.0f + 7.0f * static_cast<float> (i),
                                                     static_cast<float> (getWidth()), 4.0f);
            g.setColour (meterTrack);
            g.fillRect (bar);
            g.setColour (ink);
            g.fillRect (bar.withWidth (bar.getWidth() * juce::jlimit (0.0f, 1.0f, levels[i])));
        }
    }

private:
    std::array<float, 2> levels {};
};

//==============================================================================
// The rendered keyboard. Each key's outline comes from Blender, so a click lands
// on the key it looks like, and a held key shows the pressed-down render.
class FakePianoAudioProcessorEditor::Keys final : public juce::Component
{
public:
    explicit Keys (juce::MidiKeyboardState& keyboardState) : keyboard (keyboardState)
    {
        whiteDown = loadImage (BinaryData::whitedown2x_png, BinaryData::whitedown2x_pngSize);
        blackDown = loadImage (BinaryData::blackdown2x_png, BinaryData::blackdown2x_pngSize);
        for (const auto& shape : fakepiano::ui::keyShapes)
            keys.push_back ({ shape.midi, shape.black, toPath (shape.points, shape.count),
                              toPath (shape.top, shape.topCount), toPath (shape.up, shape.upCount) });
    }

    // Called from the editor's timer; repaints only when a key changed.
    void refresh()
    {
        std::bitset<128> now;
        for (const auto& key : keys)
            now[static_cast<std::size_t> (key.midi)] = keyboard.isNoteOnForChannels (0xffff, key.midi);
        if (now != down)
        {
            down = now;
            repaint();
        }
    }

    void paint (juce::Graphics& g) override
    {
        g.setImageResamplingQuality (juce::Graphics::highResamplingQuality);
        const auto band = getLocalBounds().toFloat();

        auto anyWhiteDown = false;
        for (const auto& key : keys)
        {
            if (key.black || ! isDown (key.midi))
                continue;
            anyWhiteDown = true;
            juce::Graphics::ScopedSaveState saved (g);
            g.reduceClipRegion (key.outline);
            g.drawImage (whiteDown, band);
            g.setColour (felt.withAlpha (0.2f));
            g.fillPath (key.top);
        }

        // Black keys sit over the white ones. A pressed one comes from the black-down
        // render; an up one next to a pressed white key is put back from the
        // white-down render, where it is up and its neighbours are down.
        for (const auto& key : keys)
        {
            if (! key.black)
                continue;
            const auto pressed = isDown (key.midi);
            if (! pressed && ! (anyWhiteDown && (isDown (key.midi - 1) || isDown (key.midi + 1))))
                continue;
            juce::Graphics::ScopedSaveState saved (g);
            g.reduceClipRegion (pressed ? key.outline : key.up);
            g.drawImage (pressed ? blackDown : whiteDown, band);
            if (pressed)
            {
                g.setColour (felt.withAlpha (0.45f));
                g.fillPath (key.top);
            }
        }
    }

    bool hitTest (int x, int y) override
    {
        return keyAt ({ static_cast<float> (x), static_cast<float> (y) }) != nullptr;
    }

    void mouseDown (const juce::MouseEvent& event) override { play (event.position); }
    void mouseDrag (const juce::MouseEvent& event) override { play (event.position); }
    void mouseUp (const juce::MouseEvent&) override { release(); }

private:
    struct Key
    {
        int midi;
        bool black;
        juce::Path outline;
        juce::Path top;
        juce::Path up;
    };

    template <std::size_t N>
    static juce::Path toPath (const float (&points)[N][2], int count)
    {
        juce::Path path;
        for (int i = 0; i < count; ++i)
        {
            const auto index = static_cast<std::size_t> (i);
            const juce::Point<float> point { points[index][0], points[index][1] - fakepiano::ui::keyBandTop };
            if (i == 0)
                path.startNewSubPath (point);
            else
                path.lineTo (point);
        }
        path.closeSubPath();
        return path;
    }

    bool isDown (int midi) const { return keyboard.isNoteOnForChannels (0xffff, midi); }

    static bool inRange (int midi) noexcept
    {
        return midi >= fakepiano::FeltPianoEngine::minimumMidiNote
               && midi <= fakepiano::FeltPianoEngine::maximumMidiNote;
    }

    const Key* keyAt (juce::Point<float> point) const
    {
        for (const auto black : { true, false })
            for (const auto& key : keys)
                if (key.black == black && key.outline.contains (point))
                    return &key;
        return nullptr;
    }

    void play (juce::Point<float> point)
    {
        const auto* key = keyAt (point);
        const auto note = key != nullptr && inRange (key->midi) ? key->midi : -1;
        if (note == heldNote)
            return;
        release();
        if (note < 0)
            return;
        // nearer the front of the key plays louder
        const auto velocity = juce::jlimit (0.3f, 1.0f, 0.3f + point.y / static_cast<float> (getHeight()));
        keyboard.noteOn (1, note, velocity);
        heldNote = note;
        refresh();
    }

    void release()
    {
        if (heldNote >= 0)
            keyboard.noteOff (1, heldNote, 0.0f);
        heldNote = -1;
        refresh();
    }

    juce::MidiKeyboardState& keyboard;
    std::vector<Key> keys;
    juce::Image whiteDown, blackDown;
    std::bitset<128> down;
    int heldNote = -1;
};

//==============================================================================
// The felt rail's lever on the fallboard (FakePiano#15): a slot with a round
// handle, left = off, right = on. It shows the rail as the engine has it, so
// the middle pedal (CC 66) moves it too; a click flips the saved setting.
class FakePianoAudioProcessorEditor::FeltLever final : public juce::Component
{
public:
    explicit FeltLever (FakePianoAudioProcessor& owner)
        : processor (owner),
          parameter (*owner.getParameterState().getParameter ("feltmute")),
          attachment (parameter, [this] (float) { repaint(); })
    {
        attachment.sendInitialUpdate();
        setWantsKeyboardFocus (false);
        setMouseClickGrabsKeyboardFocus (false);
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
    }

    void refresh()
    {
        if (processor.isFeltMuteOn() != shownOn)
            repaint();
    }

    void paint (juce::Graphics& g) override
    {
        shownOn = processor.isFeltMuteOn();
        g.setColour (ink);
        drawSpaced (g, "FELT MUTE", uiFont (9.0f, true), 1.0f, 32.0f, 10.0f);
        const auto slot = juce::Rectangle<float> (8.0f, 17.0f, 48.0f, 14.0f);
        g.setColour (shownOn ? felt.withAlpha (0.25f) : track);
        g.fillRoundedRectangle (slot, 7.0f);
        g.setColour (ink);
        g.drawRoundedRectangle (slot, 7.0f, 1.3f);
        const auto handle = juce::Rectangle<float> (18.0f, 18.0f)
                                .withCentre ({ shownOn ? slot.getRight() - 7.0f : slot.getX() + 7.0f,
                                               slot.getCentreY() });
        g.setColour (shownOn ? felt : card);
        g.fillEllipse (handle);
        g.setColour (ink);
        g.drawEllipse (handle, 1.4f);
    }

    void mouseUp (const juce::MouseEvent& event) override
    {
        if (event.mouseWasClicked())
            attachment.setValueAsCompleteGesture (parameter.getValue() > 0.5f ? 0.0f : 1.0f);
    }

private:
    FakePianoAudioProcessor& processor;
    juce::RangedAudioParameter& parameter;
    juce::ParameterAttachment attachment;
    bool shownOn = false;
};

//==============================================================================
class FakePianoAudioProcessorEditor::Content final : public juce::Component
{
public:
    Content (FakePianoAudioProcessor& processor, FakePianoAudioProcessorEditor& editor)
        : backdrop (loadImage (BinaryData::backdrop2x_png, BinaryData::backdrop2x_pngSize)),
          presetBox (processor.getPresets()), keys (processor.getKeyboardState()),
          feltLever (processor)
    {

        auto& presets = processor.getPresets();
        previous.onClick = [this, &presets] { presets.step (-1); presetBox.repaint(); };
        next.onClick = [this, &presets] { presets.step (1); presetBox.repaint(); };
        randomise.onClick = [this, &presets] { presets.randomise(); presetBox.repaint(); };
        save.onClick = [&editor] { editor.showSaveDialog(); };

        for (auto* component : std::initializer_list<juce::Component*> {
                 &previous, &presetBox, &next, &save, &randomise, &meter, &keys, &feltLever })
            addAndMakeVisible (component);
        // Keys belong to the DAW (its computer keyboard and space bar): nothing
        // here takes keyboard focus when clicked (FakePiano#11).
        for (auto* button : { &previous, &next, &save, &randomise })
        {
            button->setWantsKeyboardFocus (false);
            button->setMouseClickGrabsKeyboardFocus (false);
        }
        keys.setMouseClickGrabsKeyboardFocus (false);

        constexpr std::array<const char*, 6> ids {
            "felt", "dynamics", "mechanics", "imperfection", "stereo", "output"
        };
        for (std::size_t i = 0; i < knobs.size(); ++i)
        {
            knobs[i] = std::make_unique<Knob> (processor.getParameterState(), ids[i],
                                               juce::String (ids[i]).toUpperCase(), ink);
            addAndMakeVisible (*knobs[i]);
        }
        realism = std::make_unique<Knob> (processor.getParameterState(), "realism",
                                          "REALISM", felt, true);
        addAndMakeVisible (*realism);
        addChildComponent (updateBanner); // shows itself when a newer version is out
    }

    void paint (juce::Graphics& g) override
    {
        g.setImageResamplingQuality (juce::Graphics::highResamplingQuality);
        g.drawImage (backdrop, getLocalBounds().toFloat());

        // maker's name on the fallboard
        const auto centreX = static_cast<float> (getWidth()) * 0.5f;
        g.setColour (ink);
        drawSpaced (g, "FAKEPIANO", uiFont (15.0f, true), 9.0f, centreX, 224.0f);
        g.setColour (soft);
        drawSpaced (g, "SPACEKIDLABS", uiFont (9.0f), 3.0f, centreX, 239.0f);
    }

    void resized() override
    {
        previous.setBounds (16, 13, 26, 28);
        presetBox.setBounds (50, 13, 219, 28);
        next.setBounds (277, 13, 26, 28);
        save.setBounds (311, 13, 50, 28);
        randomise.setBounds (368, 13, 70, 28);
        meter.setBounds (699, 15, 64, 24);
        feltLever.setBounds (22, 208, 64, 36); // on the fallboard, left of the name

        // Realism is the big knob in the middle, three small knobs either side.
        constexpr int bigWidth = 150, smallWidth = 92, top = 48;
        const auto bigX = (getWidth() - bigWidth) / 2;
        realism->setBounds (bigX, top, bigWidth, 150);
        const auto gap = (bigX - 16 - smallWidth * 3) / 3;
        for (std::size_t i = 0; i < knobs.size(); ++i)
        {
            const auto slot = static_cast<int> (i % 3);
            const auto x = i < 3 ? 16 + slot * (smallWidth + gap)
                                 : bigX + bigWidth + gap + slot * (smallWidth + gap);
            knobs[i]->setBounds (x, top + 22, smallWidth, 100);
        }

        const auto bandTop = static_cast<int> (fakepiano::ui::keyBandTop);
        keys.setBounds (0, bandTop, getWidth(), getHeight() - bandTop);

        // "Update available", bottom centre over the keys
        updateBanner.setBounds (juce::Rectangle<int> (UpdateBanner::width, UpdateBanner::height)
                                    .withCentre ({ getWidth() / 2, getHeight() - 36 }));
    }

    juce::TextButton previous { juce::String::fromUTF8 ("\xe2\x80\xb9") };
    juce::TextButton next { juce::String::fromUTF8 ("\xe2\x80\xba") };
    juce::TextButton save { "Save" };
    juce::TextButton randomise { "Random" };
private:
    juce::Image backdrop;

public:
    PresetBox presetBox;
    Meter meter;
    Keys keys;
    FeltLever feltLever;

private:
    std::array<std::unique_ptr<Knob>, 6> knobs;
    std::unique_ptr<Knob> realism;
    UpdateBanner updateBanner { "fakepiano", "FakePiano", JucePlugin_VersionString, felt };
};

//==============================================================================
FakePianoAudioProcessorEditor::FakePianoAudioProcessorEditor (FakePianoAudioProcessor& owner)
    : AudioProcessorEditor (&owner), ownerProcessor (owner), style (std::make_unique<Style>())
{
    setLookAndFeel (style.get());
    content = std::make_unique<Content> (ownerProcessor, *this);
    content->setBounds (0, 0, designWidth, designHeight);
    addAndMakeVisible (*content);

    setResizable (true, true);
    setResizeLimits (designWidth * 4 / 5, designHeight * 4 / 5, designWidth * 8 / 5,
                     designHeight * 8 / 5);
    getConstrainer()->setFixedAspectRatio (static_cast<double> (designWidth) / designHeight);
    setSize (designWidth, designHeight);
    startTimerHz (30);
}

FakePianoAudioProcessorEditor::~FakePianoAudioProcessorEditor()
{
    stopTimer();
    setLookAndFeel (nullptr);
}

void FakePianoAudioProcessorEditor::paint (juce::Graphics& g)
{
    g.fillAll (paper);
}

void FakePianoAudioProcessorEditor::resized()
{
    content->setTransform (juce::AffineTransform::scale (
        static_cast<float> (getWidth()) / static_cast<float> (designWidth)));
}

void FakePianoAudioProcessorEditor::timerCallback()
{
    content->feltLever.refresh();
    content->keys.refresh();
    content->meter.push (ownerProcessor.takePeak (0), ownerProcessor.takePeak (1));
    content->presetBox.repaint(); // the host may restore a session under us
}

void FakePianoAudioProcessorEditor::showSaveDialog()
{
    auto* window = new juce::AlertWindow ("Save sound", "Name your sound. It is kept with your presets.",
                                          juce::MessageBoxIconType::NoIcon, this);
    window->setLookAndFeel (style.get());
    window->addTextEditor ("name", ownerProcessor.getPresets().getCurrentName());
    window->addButton ("Save", 1, juce::KeyPress (juce::KeyPress::returnKey));
    window->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));

    juce::Component::SafePointer<FakePianoAudioProcessorEditor> safe (this);
    window->enterModalState (true, juce::ModalCallbackFunction::create ([safe, window] (int result) {
                                 if (safe != nullptr && result == 1)
                                 {
                                     safe->ownerProcessor.getPresets().saveUser (
                                         window->getTextEditorContents ("name"));
                                     safe->content->presetBox.repaint();
                                 }
                             }),
                             true);
}

