// live_settings.h: the port's options as one list, changed while the game
// runs (the in-game PC Settings screen, src/menus/pc_settings_screen.cpp)
// and saved to ben10_poe.ini (findings/41, 44).
//
// WHAT IT IS FOR
//   Every option is an environment variable (BEN10_*), read by the part
//   of the port it belongs to, mostly once at start. settings_file.cpp
//   fills the variables from ben10_poe.ini before main(). This list adds
//   what a menu needs:
//     - each option's name in the file, label, choices and default;
//     - "appliers": a part of the port that can take a new value while
//       the game runs registers a function for its variable; an option
//       without one is saved and takes effect at the next start;
//     - which variables were set by the environment (a .bat file), which
//       win over the file;
//     - saving: the file's own lines are kept, an option's line is
//       replaced (or added);
//
// Its own small library (ben10_settings, CMakeLists.txt): the game and the
// window's presenter (ben10_native) both use it.

#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace ben10::settings
{
    // A choice: the value written to the variable and the file, and what the
    // menu shows.
    struct Choice
    {
        const char *value;
        const char *label;
    };

    struct Option
    {
        const char *key;      // name in ben10_poe.ini (short name)
        const char *variable; // environment variable (BEN10_...)
        const char *section;  // menu section: "Display", "Graphics", "Controls"
        const char *label;    // menu label (nullptr: file only, not in the menu)
        const char *help;     // one line under the label (may be nullptr)
        const char *byDefault; // the value when neither the file nor the environment sets one
        std::vector<Choice> choices; // empty: free text (file only)
    };

    // Every option a player can set, in menu order.
    const std::vector<Option> &options();
    const Option *find(const char *variable);

    // The value in effect: the variable's, else the option's default.
    std::string current(const Option &option);

    // A new value from the menu: the variable is set (so parts that read it
    // later see it) and, when a part registered an applier, it is told.
    // Returns true when the change took effect now, false when it applies
    // at the next start.
    bool change(const Option &option, const std::string &value);

    // How many times change() was called: what was learnt about the PC's
    // speed before a change may not hold after it. Any thread.
    unsigned changes();

    // A part of the port that can change `variable` while the game runs.
    // Called on the game thread (the PC Settings screen runs inside a native
    // call of the pause script), so an applier that touches the window or
    // the renderer hands the value over (an atomic, a deferred request);
    // the function returns true when it took the value. A later registration replaces an earlier one.
    using Applier = bool (*)(const std::string &value);
    void registerApplier(const char *variable, Applier applier);
    bool live(const Option &option);

    // Variables the environment had set before the file was read
    // (settings_file.cpp records them): the file's value is ignored for
    // them at the next start.
    void markFromEnvironment(const char *variable);
    bool fromEnvironment(const Option &option);

    // ben10_poe.ini: the file in use or where a new one goes (empty when
    // unknown). See settings_file.cpp for the search order.
    std::string filePath();

    // Writes `changes` (variable, value) into the file: an existing line
    // for the option (commented or not) becomes "key = value", others are
    // added at the end; the rest of the file is kept as it was. The old
    // file is kept as ben10_poe.ini.bak. False with `error` filled on
    // failure.
    bool save(const std::vector<std::pair<std::string, std::string>> &changes, std::string &error);

    // BEN10_PRESENT_FILTER=auto (the default): the scaling the GS mode
    // picked (bilinear for a picture larger than the PS2's), set by its
    // set-up (native_install.cpp, pgs_mirror.cpp).
    void setAutomaticFilter(bool linear);
    bool automaticFilter();


    // Short name -> variable, for the file's parser ("" when unknown).
    std::string variableForKey(const std::string &key);
}
