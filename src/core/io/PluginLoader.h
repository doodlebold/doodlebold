#pragma once

#include "core/io/FormatRegistry.h"

#include <QStringList>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace doodlebold {
class PluginFilter;
}

namespace doodlebold::io {

// What the user said about a plugin file, by its contents (SHA-256): a plugin reads and writes the files opened and saved with it,
// so none is loaded before they say yes to it, and a changed file is asked about again.
enum class PluginChoice {
    Unasked,
    Allowed,
    Refused,
};

// What a plugin is and adds, as it last described itself when it loaded: kept by its hash, so Options › Plugins shows it while it is
// off. Its texts are the plugin's own, unchecked: they are shown as plain text.
struct PluginSummary {
    QString name, description, sourceUrl;
    QStringList formats;  // the formats it added, each as its name and extensions: "Farbfeld image (.ff)"
    QStringList filters = {};  // the filters it added to the Effects menu, by name

    bool operator==(const PluginSummary&) const = default;
};

struct FoundPlugin {
    QString path;
    QString hash;  // SHA-256 of the file, in hex
    PluginChoice choice = PluginChoice::Unasked;
    bool heldBack = false;  // allowed, but not loaded this time: the last crash was in it (pluginsNamedIn)
    std::optional<PluginSummary> summary = std::nullopt;  // none before it has loaded once (savedPluginSummary)
};

struct PluginLoadReport {
    QStringList loaded;              // the names of the plugins that added a format or a filter
    QStringList notes;               // one per plugin, format or filter skipped, for the user
    std::vector<FoundPlugin> found;  // every plugin file seen, loaded or not
    std::vector<std::shared_ptr<const PluginFilter>> filters;  // the filters the loaded plugins added, in their order
};

using PluginChoiceOf = std::function<PluginChoice(const QString& hash)>;

// Where plugins are looked for at start: "plugins" in the program's data folder, then "plugins" next to the program.
QStringList pluginFolders();

// The library files in `folders`, in the order they would load.
QStringList pluginFiles(const QStringList& folders = pluginFolders());

// SHA-256 of a file, in hex; empty if it can't be read.
QString pluginHash(const QString& path);

// What the user said, kept in the settings by hash. Unasked forgets the plugin, its summary too.
PluginChoice savedPluginChoice(const QString& hash);
void savePluginChoice(const QString& hash, const QString& path, PluginChoice choice);

// What the plugin said of itself the last time it loaded, kept in the settings by hash.
std::optional<PluginSummary> savedPluginSummary(const QString& hash);
void savePluginSummary(const QString& hash, const PluginSummary& summary);

// The plugin files `crashReport` names as modules on its crashing stack, of `paths`: Doodlebold's crash report gives each frame
// as module+offset (CrashReport.cpp), so a crash inside a plugin names its file.
QStringList pluginsNamedIn(const QString& crashReport, const QStringList& paths);

// The plugin files in `folders` with what the user said about each, loading none: for a start without plugins, whose Options still
// turns them on and off. A file that can't be read is left out.
std::vector<FoundPlugin> findFormatPlugins(const QStringList& folders = pluginFolders(), const PluginChoiceOf& choiceOf = savedPluginChoice);

// Loads the format plugins (plugins/include/doodlebold/format_plugin.h) in `folders` that `choiceOf` says were allowed, in order and
// by file name, and adds their formats to `registry` after the built-in ones. A plugin is hashed before it is loaded, and runs in a
// process of its own (PluginHost), from a copy checked against that hash: its code never runs in Doodlebold. Those unasked or
// refused are listed in `found` and not loaded, as are allowed ones `heldBack` names (file paths).
// A file that isn't a plugin, a plugin built for another interface version and a format that doesn't fit are skipped with a note.
// A plugin can't take an extension a built-in format has, apart from those of the read-only "Other pictures" of Qt's image plugins,
// nor one an earlier plugin took.
PluginLoadReport loadFormatPlugins(FormatRegistry& registry, const QStringList& folders = pluginFolders(),
                                   const PluginChoiceOf& choiceOf = savedPluginChoice, const QStringList& heldBack = {});

// Loads one plugin the user has just allowed, as loadFormatPlugins would have, and updates its summary.
void loadAllowedPlugin(FoundPlugin& plugin, FormatRegistry& registry, PluginLoadReport& report);

}
