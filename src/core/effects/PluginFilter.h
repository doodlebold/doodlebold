#pragma once

#include "core/io/PluginHost.h"

#include <QString>
#include <QStringList>

#include <cstdint>
#include <functional>
#include <mutex>
#include <vector>

namespace doodlebold {

// One value a plugin filter's dialog asks for, checked (PluginLoader): a slider's range holds its start, a choice has its entries.
struct FilterSetting {
    enum class Kind {
        Slider,
        Check,
        Choice
    };
    Kind kind = Kind::Slider;
    QString label;
    double minimum = 0, maximum = 1, start = 0;  // a check box's start is 0 or 1, a choice's its index
    int decimals = 0;
    QString suffix;
    QStringList choices;

    bool operator==(const FilterSetting&) const = default;
};

// A filter a plugin adds to the Effects menu (plugins/include/doodlebold/format_plugin.h), as the loader checked it, and the way to
// run it: through the plugin's helper (io::PluginHost), one call at a time.
class PluginFilter {
public:
    // Fills `out` with the rectangle's width × height new pixels; returns DOODLEBOLD_OK, or an error with `why`.
    using Run = std::function<int(const io::PluginHost::FilterCall& rect, std::vector<std::uint16_t>& out, QString& why)>;
    // What apply() returns when the job asking was cancelled before its turn came: nothing was run.
    static constexpr int kCancelled = -2;

    PluginFilter(QString plugin, QString pluginFile, QString id, QString name, QString description, int reach,
                 std::vector<FilterSetting> settings, Run run);

    const QString& plugin() const { return m_plugin; }          // the plugin's name, the filter's submenu
    const QString& pluginFile() const { return m_pluginFile; }  // its file's name, which tells plugins of one name apart
    const QString& id() const { return m_id; }
    const QString& name() const { return m_name; }
    const QString& description() const { return m_description; }
    int reach() const { return m_reach; }
    const std::vector<FilterSetting>& settings() const { return m_settings; }

    // One call at a time. A job's call that waited behind another is dropped once the job has been cancelled (rect.cancelled):
    // while the preview's values change, only the newest job's calls are made, not one for every value passed.
    int apply(const io::PluginHost::FilterCall& rect, std::vector<std::uint16_t>& out, QString& why) const;

private:
    QString m_plugin, m_pluginFile, m_id, m_name, m_description;
    mutable std::mutex m_mutex;  // one call at a time
    int m_reach = 0;
    std::vector<FilterSetting> m_settings;
    Run m_run;
};

}
