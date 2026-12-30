#include "core/io/PluginLoader.h"

#include "core/effects/PluginFilter.h"
#include "core/io/PluginFormat.h"
#include "core/io/PluginHost.h"
#include "core/util/AppIdentity.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLibrary>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>

#include <cmath>
#include <memory>

namespace doodlebold::io {

namespace {

// Where the user's say about each plugin is kept, under its hash.
const QString kChoicesGroup = QStringLiteral("plugins/");
const QString kAllowed = QStringLiteral("allowed");
const QString kRefused = QStringLiteral("refused");
// A plugin's summary, under its hash beside the user's choice.
const QString kSummaryName = QStringLiteral("name");
const QString kSummaryDescription = QStringLiteral("description");
const QString kSummarySource = QStringLiteral("source");
const QString kSummaryFormats = QStringLiteral("formats");
const QString kSummaryFilters = QStringLiteral("filters");

// The interface versions this program loads: plugins built for any other are skipped.
constexpr std::uint32_t kOldestApiVersion = 1;
constexpr std::uint32_t kMaxFormatsPerPlugin = 64;
// A filter's name, a setting's label and a choice are a menu entry or a label: past this many characters they are cut, so a
// plugin's long text can't widen the menu or the dialog. As Options › Plugins cuts a plugin's name.
constexpr qsizetype kMostFilterTextCharacters = 64;

QString tr(const char* text) {
    return QCoreApplication::translate("PluginLoader", text);
}

QString fileOf(const QString& path) {
    return QDir::toNativeSeparators(path);
}

// The registered format that already reads or writes `extension` and keeps it.
const DocumentFormat* ownerOf(const FormatRegistry& registry, const QString& extension) {
    for (const auto& f : registry.all())
        if (!f->yieldsToPlugins() && f->extensions().contains(extension))
            return f.get();
    return nullptr;
}

QString checkPlugin(const PluginHost::Description& plugin) {
    if (plugin.apiVersion < kOldestApiVersion || plugin.apiVersion > DOODLEBOLD_PLUGIN_API_VERSION)
        return tr("it was built for plugin interface version %1, and this version of Doodlebold loads version %2.")
            .arg(plugin.apiVersion)
            .arg(DOODLEBOLD_PLUGIN_API_VERSION);
    if (plugin.formats.empty() && plugin.filters.empty())
        return tr("it gives no formats or filters.");
    if (plugin.formats.size() > kMaxFormatsPerPlugin)
        return tr("it gives no formats.");
    return {};
}

QString checkFormat(const PluginHost::Format& format, const FormatRegistry& registry) {
    if (format.structSize < sizeof(doodlebold_format))
        return tr("its description is too short.");
    if (format.id.isEmpty() || format.name.isEmpty())
        return tr("it has no id, name or extensions.");
    if (!format.reads && !format.writes)
        return tr("it can neither open nor save.");
    if (registry.byId(format.id))
        return tr("a format with the id \"%1\" is already loaded.").arg(format.id);
    return {};
}

// The format's extensions that are free to take; a note for each one that isn't.
QStringList freeExtensions(const PluginHost::Format& format, const FormatRegistry& registry, const QString& label, QStringList& notes) {
    static const QRegularExpression valid(QStringLiteral("^[a-z0-9_-]{1,16}$"));
    QStringList out;
    for (const QString& raw : format.extensions.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        const QString ext = raw.trimmed().toLower();
        if (!valid.match(ext).hasMatch() || out.contains(ext))
            continue;
        if (const DocumentFormat* owner = ownerOf(registry, ext)) {
            notes << tr("%1: .%2 files stay with %3.").arg(label, ext, owner->name());
            continue;
        }
        out << ext;
    }
    return out;
}

// A line of a plugin's text, cut past kMostFilterTextCharacters.
QString cut(const QString& line) {
    return line.size() > kMostFilterTextCharacters ? line.left(kMostFilterTextCharacters - 1) + QChar(0x2026) : line;
}

// A plugin's text for a menu entry or a label: on one line, and cut.
QString shortened(const QString& text) {
    return cut(text.simplified());
}

// The text after a slider's value: as shortened(), but a space the plugin starts it with stays, as it parts the value from its unit
// ("60 px").
QString suffixText(const QString& text) {
    const QString line = text.simplified();
    return !line.isEmpty() && text.startsWith(QLatin1Char(' ')) ? cut(QLatin1Char(' ') + line) : cut(line);
}

bool isWhole(double v) {
    return std::isfinite(v) && v == std::floor(v);
}

// The setting as the dialog shows it, or why it can't be.
Result<FilterSetting, QString> checkSetting(const PluginHost::Setting& s) {
    using R = Result<FilterSetting, QString>;
    if (s.structSize < sizeof(doodlebold_setting))
        return R::failure(tr("a setting's description is too short."));
    FilterSetting out;
    out.label = shortened(s.label);
    if (out.label.isEmpty())
        return R::failure(tr("a setting has no label."));
    switch (s.kind) {
    case DOODLEBOLD_SETTING_SLIDER:
        if (!std::isfinite(s.minimum) || !std::isfinite(s.maximum) || !(s.minimum < s.maximum) ||
            !(s.start >= s.minimum && s.start <= s.maximum))
            return R::failure(tr("the slider \"%1\" has no range, or starts outside it.").arg(out.label));
        if (s.decimals < 0 || s.decimals > DOODLEBOLD_MOST_SETTING_DECIMALS)
            return R::failure(tr("the slider \"%1\" has %2 decimals, and %3 at most are shown.")
                                  .arg(out.label)
                                  .arg(s.decimals)
                                  .arg(DOODLEBOLD_MOST_SETTING_DECIMALS));
        out.kind = FilterSetting::Kind::Slider;
        out.minimum = s.minimum, out.maximum = s.maximum, out.start = s.start, out.decimals = s.decimals;
        out.suffix = suffixText(s.suffix);
        return out;
    case DOODLEBOLD_SETTING_CHECK:
        if (s.start != 0 && s.start != 1)
            return R::failure(tr("the check box \"%1\" starts at neither 0 nor 1.").arg(out.label));
        out.kind = FilterSetting::Kind::Check;
        out.start = s.start;
        return out;
    case DOODLEBOLD_SETTING_CHOICE:
        for (const QString& choice : s.choices.split(QLatin1Char(';'), Qt::SkipEmptyParts))
            if (const QString shown = shortened(choice); !shown.isEmpty())
                out.choices << shown;
        if (out.choices.isEmpty() || out.choices.size() > qsizetype(DOODLEBOLD_MOST_SETTING_CHOICES))
            return R::failure(tr("the choice \"%1\" has %2 entries, and it may have 1 to %3.")
                                  .arg(out.label)
                                  .arg(out.choices.size())
                                  .arg(DOODLEBOLD_MOST_SETTING_CHOICES));
        if (!isWhole(s.start) || s.start < 0 || s.start >= double(out.choices.size()))
            return R::failure(tr("the choice \"%1\" starts at no entry of its own.").arg(out.label));
        out.kind = FilterSetting::Kind::Choice;
        out.start = s.start;
        return out;
    default: return R::failure(tr("the setting \"%1\" is of no kind Doodlebold knows.").arg(out.label));
    }
}

// The filter's settings as the dialog shows them, or why the filter can't be added.
Result<std::vector<FilterSetting>, QString> checkFilter(const PluginHost::Filter& f) {
    using R = Result<std::vector<FilterSetting>, QString>;
    if (f.structSize < sizeof(doodlebold_filter))
        return R::failure(tr("its description is too short."));
    if (f.id.isEmpty() || shortened(f.name).isEmpty())
        return R::failure(tr("it has no id or name."));
    if (!f.applies)
        return R::failure(tr("it has no apply()."));
    if (f.reach < 0 || f.reach > DOODLEBOLD_MOST_FILTER_REACH)
        return R::failure(
            tr("it reads %1 px round each pixel, and a filter may read %2 px at most.").arg(f.reach).arg(DOODLEBOLD_MOST_FILTER_REACH));
    if (!f.settingsListed)
        return R::failure(
            tr("it has %1 settings, and a filter may have %2 at most.").arg(f.settingCount).arg(DOODLEBOLD_MOST_FILTER_SETTINGS));
    std::vector<FilterSetting> settings;
    for (const PluginHost::Setting& s : f.settings) {
        Result<FilterSetting, QString> checked = checkSetting(s);
        if (!checked)
            return R::failure(checked.error());
        settings.push_back(std::move(checked.value()));
    }
    return settings;
}

// Adds the plugin's filters that fit, the plugin's from the file `file`; returns each one added by name.
QStringList addFilters(const std::shared_ptr<PluginHost>& host, const PluginHost::Description& plugin, const QString& file,
                       PluginLoadReport& report) {
    const QString pluginLabel = plugin.name.isEmpty() ? QStringLiteral("?") : plugin.name;
    QStringList added, ids;
    for (std::uint32_t i = 0; i < plugin.filters.size(); ++i) {
        const PluginHost::Filter& filter = plugin.filters[i];
        const QString label = tr("Plugin \"%1\", filter %2").arg(pluginLabel).arg(i + 1);
        Result<std::vector<FilterSetting>, QString> settings = checkFilter(filter);
        if (settings && ids.contains(filter.id))
            settings = Result<std::vector<FilterSetting>, QString>::failure(tr("an earlier filter has the id \"%1\".").arg(filter.id));
        const auto loadedBefore = [&](const std::shared_ptr<const PluginFilter>& f) {
            return f->plugin() == shortened(pluginLabel) && f->id() == filter.id;
        };
        if (settings && std::ranges::any_of(report.filters, loadedBefore))
            settings =
                Result<std::vector<FilterSetting>, QString>::failure(tr("a filter with the id \"%1\" is already loaded.").arg(filter.id));
        if (!settings) {
            report.notes << tr("%1 was skipped: %2").arg(label, settings.error());
            continue;
        }
        ids << filter.id;
        added << shortened(filter.name);
        report.filters.push_back(std::make_shared<PluginFilter>(
            shortened(pluginLabel), file, filter.id, shortened(filter.name), filter.description.simplified(), filter.reach,
            std::move(settings.value()), [host, i](const PluginHost::FilterCall& rect, std::vector<std::uint16_t>& out, QString& why) {
                return host->filter(i, rect, out, why);
            }));
    }
    return added;
}

// Adds what the plugin's formats can; returns each one added as its name and extensions.
QStringList addFormats(const std::shared_ptr<PluginHost>& host, const PluginHost::Description& plugin, FormatRegistry& registry,
                       PluginLoadReport& report) {
    const QString pluginLabel = plugin.name.isEmpty() ? QStringLiteral("?") : plugin.name;
    QStringList added;
    for (std::uint32_t i = 0; i < plugin.formats.size(); ++i) {
        const PluginHost::Format& format = plugin.formats[i];
        const QString label = tr("Plugin \"%1\", format %2").arg(pluginLabel).arg(i + 1);
        if (const QString why = checkFormat(format, registry); !why.isEmpty()) {
            report.notes << tr("%1 was skipped: %2").arg(label, why);
            continue;
        }
        QStringList extensions = freeExtensions(format, registry, label, report.notes);
        if (extensions.isEmpty()) {
            report.notes << tr("%1 was skipped: it has no extension left to take.").arg(label);
            continue;
        }
        added << QStringLiteral("%1 (.%2)").arg(format.name, extensions.join(QStringLiteral(", .")));
        registry.add(std::make_unique<PluginFormat>(host, i, format, std::move(extensions)));
    }
    return added;
}

// The plugin runs in a helper of its own (PluginHost), from a copy checked against the hash the user allowed: its code never runs
// in Doodlebold. What it said of itself is kept for Options, and given back; none when it didn't load.
std::optional<PluginSummary> loadPlugin(const QString& path, const QString& hash, FormatRegistry& registry, PluginLoadReport& report) {
    QString why;
    const QString copy = PluginHost::copiedForHelper(path, hash, &why);
    if (copy.isEmpty()) {
        report.notes << tr("\"%1\" wasn't loaded: %2.").arg(fileOf(path), why);
        return std::nullopt;
    }
    auto host = std::make_shared<PluginHost>(copy, QFileInfo(path).fileName());
    const auto description = host->describe();
    if (!description) {
        report.notes << tr("\"%1\" was skipped: %2.").arg(fileOf(path), description.error());
        return std::nullopt;
    }
    if (const QString refused = checkPlugin(description.value()); !refused.isEmpty()) {
        report.notes << tr("\"%1\" was skipped: %2").arg(fileOf(path), refused);
        return std::nullopt;
    }
    const PluginHost::Description& plugin = description.value();
    const PluginSummary summary{plugin.name, plugin.description, plugin.sourceUrl, addFormats(host, plugin, registry, report),
                                addFilters(host, plugin, QFileInfo(path).fileName(), report)};
    if (!summary.formats.isEmpty() || !summary.filters.isEmpty())
        report.loaded << (plugin.name.isEmpty() ? QStringLiteral("?") : plugin.name);
    savePluginSummary(hash, summary);
    return summary;
}

}

QStringList pluginFolders() {
    const QString data = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QStringList out;
    if (!data.isEmpty())
        out << QDir(data).filePath(QStringLiteral("plugins"));
    out << QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("plugins"));
    return out;
}

QString pluginHash(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&file))
        return {};
    return QString::fromLatin1(hash.result().toHex());
}

PluginChoice savedPluginChoice(const QString& hash) {
    const QString choice = app_identity::settings().value(kChoicesGroup + hash + QStringLiteral("/choice")).toString();
    return choice == kAllowed ? PluginChoice::Allowed : choice == kRefused ? PluginChoice::Refused : PluginChoice::Unasked;
}

void savePluginChoice(const QString& hash, const QString& path, PluginChoice choice) {
    QSettings s = app_identity::settings();
    if (choice == PluginChoice::Unasked) {
        s.remove(kChoicesGroup + hash);
        return;
    }
    s.setValue(kChoicesGroup + hash + QStringLiteral("/choice"), choice == PluginChoice::Allowed ? kAllowed : kRefused);
    s.setValue(kChoicesGroup + hash + QStringLiteral("/path"), path);  // shown in Options; the hash decides
}

std::optional<PluginSummary> savedPluginSummary(const QString& hash) {
    QSettings s = app_identity::settings();
    s.beginGroup(kChoicesGroup + hash);
    if (!s.contains(kSummaryName))
        return std::nullopt;
    return PluginSummary{s.value(kSummaryName).toString(), s.value(kSummaryDescription).toString(), s.value(kSummarySource).toString(),
                         s.value(kSummaryFormats).toStringList(), s.value(kSummaryFilters).toStringList()};
}

void savePluginSummary(const QString& hash, const PluginSummary& summary) {
    QSettings s = app_identity::settings();
    s.beginGroup(kChoicesGroup + hash);
    s.setValue(kSummaryName, summary.name);
    s.setValue(kSummaryDescription, summary.description);
    s.setValue(kSummarySource, summary.sourceUrl);
    s.setValue(kSummaryFormats, summary.formats);
    s.setValue(kSummaryFilters, summary.filters);
}

QStringList pluginsNamedIn(const QString& crashReport, const QStringList& paths) {
    // A frame is "name.dll+0x…" on Windows, and "/path/libname.so(+0x…)" (glibc's backtrace) elsewhere.
    static const QRegularExpression frame(QStringLiteral(R"((?:^|[\s/\\])([^\s/\\()+]+)(?:\+0x|\(\+0x|\())"),
                                          QRegularExpression::MultilineOption);
    QSet<QString> modules;
    for (auto it = frame.globalMatch(crashReport); it.hasNext();)
        modules.insert(it.next().captured(1).toLower());
    QStringList named;
    for (const QString& path : paths)
        if (modules.contains(QFileInfo(path).fileName().toLower()))
            named << path;
    return named;
}

QStringList pluginFiles(const QStringList& folders) {
    QStringList files;
    for (const QString& folder : folders)
        for (const QFileInfo& file : QDir(folder).entryInfoList(QDir::Files, QDir::Name))
            if (QLibrary::isLibrary(file.fileName()))
                files << file.absoluteFilePath();
    return files;
}

std::vector<FoundPlugin> findFormatPlugins(const QStringList& folders, const PluginChoiceOf& choiceOf) {
    std::vector<FoundPlugin> found;
    for (const QString& path : pluginFiles(folders))
        if (const QString hash = pluginHash(path); !hash.isEmpty())
            found.push_back({path, hash, choiceOf(hash), false, savedPluginSummary(hash)});
    return found;
}

PluginLoadReport loadFormatPlugins(FormatRegistry& registry, const QStringList& folders, const PluginChoiceOf& choiceOf,
                                   const QStringList& heldBack) {
    PluginLoadReport report;
    for (const QString& path : pluginFiles(folders)) {
        FoundPlugin found{path, pluginHash(path)};
        if (found.hash.isEmpty()) {
            report.notes << tr("\"%1\" was skipped: it can't be read.").arg(fileOf(found.path));
            continue;
        }
        found.choice = choiceOf(found.hash);
        found.heldBack = found.choice == PluginChoice::Allowed && heldBack.contains(found.path);
        if (found.choice == PluginChoice::Allowed && !found.heldBack)
            found.summary = loadPlugin(found.path, found.hash, registry, report);
        if (!found.summary)
            found.summary = savedPluginSummary(found.hash);  // off, held back, or not loaded this time: as it last said
        report.found.push_back(std::move(found));
    }
    return report;
}

void loadAllowedPlugin(FoundPlugin& plugin, FormatRegistry& registry, PluginLoadReport& report) {
    if (auto loaded = loadPlugin(plugin.path, plugin.hash, registry, report))
        plugin.summary = std::move(loaded);
}

}
