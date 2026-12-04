#include "UpdateBanner.h"

namespace
{
    constexpr juce::int64 day = 24 * 60 * 60;

    // Lab paper palette, as in the editor
    const auto ink = juce::Colour (0xff1d1d1b);
    const auto card = juce::Colour (0xfffbf9f3);

    bool envSet (const char* key) { return juce::SystemStats::getEnvironmentVariable (key, {}).isNotEmpty(); }

    juce::var load (const juce::File& file)
    {
        auto v = juce::JSON::parse (file.loadFileAsString());
        return v.isObject() ? v : juce::var (new juce::DynamicObject());
    }

    void store (const juce::File& file, const juce::var& v)
    {
        file.getParentDirectory().createDirectory();
        file.replaceWithText (juce::JSON::toString (v, true));
    }

    // The latest version and where to get it, or nothing when the site can't be reached. On Windows that is the
    // Windows zip on the windows-test pre-release, when the site knows one; elsewhere the release page.
    std::pair<juce::String, juce::String> fetch (const juce::String& slug)
    {
        int status = 0;
        auto stream = juce::URL ("https://spacekidlabs.com/api/update/" + slug)
                          .createInputStream (juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress)
                                                  .withConnectionTimeoutMs (10000)
                                                  .withStatusCode (&status));
        if (stream == nullptr || status != 200)
            return {};
        const auto v = juce::JSON::parse (stream->readEntireStreamAsString());
        const auto version = v["latest"].toString();
        auto link = v["url"].toString();
       #if JUCE_WINDOWS
        if (const auto zip = v["windows"].toString(); zip.isNotEmpty())
            link = zip;
       #endif
        // Only ever open a GitHub release page of ours
        if (version.isEmpty() || ! link.startsWith ("https://github.com/SpacekidLabs/"))
            return {};
        return { version, link };
    }
}

UpdateBanner::UpdateBanner (juce::String slugIn, juce::String nameIn, juce::String versionIn, juce::Colour accentIn)
    : slug (std::move (slugIn)), name (std::move (nameIn)), current (std::move (versionIn)), accent (accentIn)
{
    setVisible (false);
    for (auto* b : { &getButton, &notNowButton, &stopButton })
        addAndMakeVisible (b);
    getButton.setToggleState (true, juce::dontSendNotification); // drawn filled with the accent
    getButton.setColour (juce::TextButton::buttonOnColourId, accent);
    getButton.setColour (juce::TextButton::textColourOnId, card);
    getButton.onClick = [this] { juce::URL (url).launchInDefaultBrowser(); };
    notNowButton.setTooltip ("Hide until the next version");
    notNowButton.onClick = [this]
    {
        setVisible (false);
        save ([v = latest] (juce::DynamicObject& o) { o.setProperty ("skipped", v); });
    };
    stopButton.setTooltip ("Don't look for updates again");
    stopButton.onClick = [this]
    {
        setVisible (false);
        save ([] (juce::DynamicObject& o) { o.setProperty ("off", true); });
    };

    if (envSet ("SPACEKIDLABS_UPDATE_OFF"))
        return;

    const bool testing = envSet ("SPACEKIDLABS_UPDATE_TEST");
    const auto installed = testing ? juce::String ("0.0.0") : current;
    const auto file = settingsFile (name);
    // Off the message thread; the banner is only touched back on it, if it still exists
    juce::Thread::launch ([safe = juce::Component::SafePointer<UpdateBanner> (this), site = slug, installed, file, testing]
    {
        auto settings = load (file);
        auto* o = settings.getDynamicObject();
        if ((bool) o->getProperty ("off") && ! testing)
            return;
        const auto now = juce::Time::currentTimeMillis() / 1000;
        const auto last = (juce::int64) o->getProperty ("last_check");
        if (testing || now - last >= day || o->getProperty ("latest").toString().isEmpty())
        {
            const auto [version, link] = fetch (site);
            if (version.isNotEmpty())
            {
                o->setProperty ("latest", version);
                o->setProperty ("url", link);
                o->setProperty ("last_check", now);
                store (file, settings);
            }
        }
        const auto version = o->getProperty ("latest").toString();
        const auto link = o->getProperty ("url").toString();
        const bool skipped = ! testing && o->getProperty ("skipped").toString() == version;
        if (link.startsWith ("https://") && isNewer (version, installed) && ! skipped)
            juce::MessageManager::callAsync ([safe, version, link]
            {
                if (safe != nullptr)
                    safe->found (version, link);
            });
    });
}

void UpdateBanner::found (const juce::String& version, const juce::String& link)
{
    latest = version;
    url = link;
    getButton.setTooltip (url);
    setVisible (true);
    toFront (false);
    if (onShow)
        onShow();
    repaint();
}

void UpdateBanner::save (std::function<void (juce::DynamicObject&)> change)
{
    const auto file = settingsFile (name);
    auto settings = load (file);
    change (*settings.getDynamicObject());
    store (file, settings);
}

void UpdateBanner::paint (juce::Graphics& g)
{
    const auto area = getLocalBounds().toFloat().reduced (0.75f);
    g.setColour (card);
    g.fillRoundedRectangle (area, 8.0f);
    g.setColour (ink);
    g.drawRoundedRectangle (area, 8.0f, 1.5f);

    // an accent dot, then "<name> <version> is out"
    auto text = getLocalBounds().reduced (16, 0).removeFromLeft (textWidth);
    const auto dot = text.removeFromLeft (16).toFloat();
    g.setColour (accent);
    g.fillEllipse (juce::Rectangle<float> (8.0f, 8.0f).withCentre ({ dot.getX() + 4.0f, dot.getCentreY() }));
    g.setColour (ink);
    g.setFont (juce::Font (juce::FontOptions().withName ("Avenir Next").withStyle ("Demi Bold").withPointHeight (13.5f)));
    g.drawFittedText (name + " " + latest + " is out", text, juce::Justification::centredLeft, 1, 0.8f);
}

void UpdateBanner::resized()
{
    auto area = getLocalBounds().reduced (10, 9);
    area.removeFromLeft (textWidth + 12);
    getButton.setBounds (area.removeFromLeft (124));
    area.removeFromLeft (8);
    notNowButton.setBounds (area.removeFromLeft (80));
    area.removeFromLeft (8);
    stopButton.setBounds (area.removeFromLeft (110));
}

bool UpdateBanner::isNewer (const juce::String& latest, const juce::String& current)
{
    auto parts = [] (juce::String v)
    {
        v = v.trim().trimCharactersAtStart ("vV").upToFirstOccurrenceOf ("-", false, false).upToFirstOccurrenceOf ("+", false, false);
        juce::StringArray tokens;
        tokens.addTokens (v, ".", {});
        return tokens;
    };
    const auto a = parts (latest), b = parts (current);
    for (int i = 0; i < juce::jmax (a.size(), b.size()); ++i)
    {
        const auto x = a[i].getLargeIntValue(), y = b[i].getLargeIntValue();
        if (x != y)
            return x > y;
    }
    return false;
}

juce::File UpdateBanner::settingsFile (const juce::String& name)
{
    const auto base = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory);
   #if JUCE_MAC
    return base.getChildFile ("Application Support/SpaceKidLabs").getChildFile (name).getChildFile ("updates.json");
   #else
    return base.getChildFile ("SpaceKidLabs").getChildFile (name).getChildFile ("updates.json");
   #endif
}
