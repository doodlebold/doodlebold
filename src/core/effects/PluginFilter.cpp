#include "core/effects/PluginFilter.h"

#include <utility>

namespace doodlebold {

PluginFilter::PluginFilter(QString plugin, QString id, QString name, QString description, int reach, std::vector<FilterSetting> settings,
                           Run run)
    : m_plugin(std::move(plugin)),
      m_id(std::move(id)),
      m_name(std::move(name)),
      m_description(std::move(description)),
      m_reach(reach),
      m_settings(std::move(settings)),
      m_run(std::move(run)) {}

int PluginFilter::apply(const io::PluginHost::FilterCall& rect, std::vector<std::uint16_t>& out, QString& why) const {
    const std::scoped_lock lock(m_mutex);
    if (rect.cancelled && rect.cancelled->load())
        return kCancelled;
    return m_run(rect, out, why);
}

}
