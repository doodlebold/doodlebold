#pragma once

#include "core/io/DocumentFormat.h"
#include "core/io/PluginHost.h"

#include <doodlebold/format_plugin.h>

#include <memory>

namespace doodlebold {

// A file format from a plugin (plugins/include/doodlebold/format_plugin.h): the plugin's C functions, behind the same interface
// as the built-in formats. It keeps its plugin's helper while it lives.
class PluginFormat : public DocumentFormat {
public:
    // A format of a plugin that runs in its own process (io::PluginHost): the only way Doodlebold loads plugins. `extensions`: the
    // plugin's, less any a built-in format already has (PluginLoader decides).
    PluginFormat(std::shared_ptr<io::PluginHost> host, std::uint32_t index, const io::PluginHost::Format& format, QStringList extensions);

    // For tests only: a format whose read() and write() are `format`'s functions, called in this process, so a test can reach
    // PluginFormat's own checks with nothing in front of them. It takes no library and loads nothing: the program loads every plugin
    // through io::PluginHost, and never runs a plugin's code inside Doodlebold. Its extensions are `format`'s.
    static PluginFormat fromFunctionsForTests(const doodlebold_format& format);

    QString id() const override { return m_id; }
    QString name() const override { return m_name; }
    QStringList extensions() const override { return m_extensions; }
    bool canRead() const override { return m_host ? m_reads : m_format.read != nullptr; }
    bool canWrite() const override { return m_host ? m_writes : m_format.write != nullptr; }
    bool isLossless() const override { return (m_format.flags & DOODLEBOLD_FORMAT_LOSSLESS) != 0; }
    Features features() const override;
    bool recognizes(QIODevice& device) const override;

    FileResult<LoadedDocument> read(QIODevice& device) const override;
    FileResult<> write(const DocumentContent& content, QIODevice& device, const ExportOptions& options) const override;

private:
    explicit PluginFormat(const doodlebold_format& format);

    std::shared_ptr<io::PluginHost> m_host;
    std::uint32_t m_index = 0;  // the format's number in its plugin
    bool m_reads = false, m_writes = false, m_recognizes = false;
    doodlebold_format m_format;
    QString m_id;
    QString m_name;
    QStringList m_extensions;
};

}
