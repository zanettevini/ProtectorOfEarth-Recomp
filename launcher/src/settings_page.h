// settings_page.h: the "Game" and "Experimental" tabs of the launcher's Settings page (findings/63).
//
// Each tab lists options of ben10_poe.ini from the table the game itself
// uses (src/settings/option_table.h): Game has the options of the game's
// own PC Settings menu and a few more (skip the intro videos); Experimental
// has rendering and performance choices for testing, and diagnostics that
// write more to the log. A change is written to ben10_poe.ini at once and
// used the next time the game starts. An option at its default has no
// line in the file.

#pragma once

#include "ui.h"

#include <map>
#include <string>

namespace launcher
{
class SettingsPage
{
public:
    // The settings file to show; read again when it is another one or has
    // changed on disk (the game's own menu saved it).
    void open(const std::string &settingsFile);
    // tab: option_table::kGame or option_table::kExperimental.
    void draw(unsigned tab, const ui::Fonts &fonts, float k, bool gameRunning, bool (*ensureFile)(void *),
              void *ensureContext);

private:
    void load();
    bool write(const char *key, const char *variable, const std::string &value, bool isDefault,
               bool (*ensureFile)(void *), void *ensureContext);

    std::string m_file;
    long long m_stamp = -1;                     // the file's last write time when read
    std::map<std::string, std::string> m_values; // short name -> value (lines in the file)
    std::string m_status;
    bool m_statusError = false;
};
} // namespace launcher
