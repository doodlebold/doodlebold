#pragma once

#include "core/io/FileLimits.h"
#include "core/util/Result.h"

#include <doodlebold/format_plugin.h>

#include <QByteArray>
#include <QString>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

namespace doodlebold::io {

// One format plugin's own process, doodlebold-plugin-host (src/plugin_host, plugin-process-design): the plugin's code never runs in
// Doodlebold. It starts on first use, ends by itself after a minute with nothing to do, and starts again when needed. Calls are made
// one at a time, on the caller's thread, which waits for the helper: a helper that crashes or is stopped fails that call alone.
//
// Windows starts it in an AppContainer (no network, none of the user's files) and refuses plugins where one can't be made; Linux
// starts it without new rights, network or more processes, and holds it to the system calls its loop needs (seccomp).
class PluginHost {
public:
    struct Format {
        std::uint32_t structSize = 0;
        QString id, name, extensions;
        std::uint32_t flags = 0;
        bool recognizes = false, reads = false, writes = false;
    };
    // A filter's setting and the filter, as the plugin gives them, unchecked (PluginLoader checks them). A struct shorter than
    // this version's has only its size.
    struct Setting {
        std::uint32_t structSize = 0;
        std::int32_t kind = 0;
        QString label;
        double minimum = 0, maximum = 0, start = 0;
        std::int32_t decimals = 0;
        QString suffix, choices;
    };
    struct Filter {
        std::uint32_t structSize = 0;
        QString id, name, description;
        std::int32_t reach = 0;
        bool applies = false;  // it has apply()
        std::uint32_t settingCount = 0;
        bool settingsListed = false;  // its settings follow: false past DOODLEBOLD_MOST_FILTER_SETTINGS or without them
        std::vector<Setting> settings;
    };
    struct Description {
        QString name;
        QString description, sourceUrl;  // as the plugin gives them, unchecked: empty for one built before them
        std::uint32_t apiVersion = 0;
        std::vector<Format> formats;
        std::vector<Filter> filters;  // none for a plugin built before them
    };
    // One rectangle for a filter: the rectangle and its canvas, the settings' values and the seed, and `pixels`, the rectangle
    // grown by the filter's reach on every side, (width + 2 reach) × (height + 2 reach) RGBA 16-bit values, straight alpha.
    struct FilterCall {
        std::int32_t canvasWidth = 0, canvasHeight = 0;
        std::int32_t x = 0, y = 0, width = 0, height = 0;
        std::int32_t reach = 0;
        std::uint32_t seed = 0;
        std::vector<double> settings;
        const std::uint16_t* pixels = nullptr;
        const std::atomic<bool>* cancelled = nullptr;  // the asking job's: once set, the call isn't made (PluginFilter::apply)
    };

    // What read() and write() return when the helper ended mid-call, broke the protocol or was stopped by the user; the reason goes
    // to the call's set_error.
    static constexpr int kStopped = -1;

    // `plugin`: the approved copy the helper loads (copiedForHelper), `label` the name shown in questions and errors.
    PluginHost(QString plugin, QString label);
    ~PluginHost();
    PluginHost(const PluginHost&) = delete;
    PluginHost& operator=(const PluginHost&) = delete;

    Result<Description, QString> describe();
    bool recognizes(std::uint32_t format, const QByteArray& head);
    // The plugin's read() and write(), its calls back to `host` made here, as if it ran in this process. A read's layers are held,
    // while they arrive, to `budget`, the one the read's document is built within: a layer past it fails the read as too large.
    int read(std::uint32_t format, const doodlebold_read_host* host, file_limits::DecodeBudget& budget);
    int write(std::uint32_t format, const doodlebold_write_host* host);
    // The plugin's filter `filter` over one rectangle: `out` gets its width × height new pixels. Returns DOODLEBOLD_OK, or the
    // plugin's error or kStopped with `why` saying what went wrong.
    int filter(std::uint32_t filter, const FilterCall& call, std::vector<std::uint16_t>& out, QString& why);

    // A copy of the approved plugin file where the helper may load it, named by its hash and checked against it, so the file loaded
    // is the one the user allowed. Empty, with `why`, when it can't be made.
    static QString copiedForHelper(const QString& plugin, const QString& hash, QString* why);

    // Asked when a helper has sent and taken nothing for hangSeconds(): true to keep waiting, false to stop it. Called on the
    // waiting thread.
    static void setHangHandler(std::function<bool(const QString& plugin)> keepWaiting);
    // How long a helper may send nothing before the user is asked, in seconds: 15; tests shorten it.
    static std::atomic<int>& hangSeconds();
    // doodlebold-plugin-host next to the program; tests point it at their build's.
    static QString helperPath();
    static void setHelperPath(const QString& path);

private:
    class Process;
    enum class Wait { Got, Ended, Stopped };

    bool ensureRunning(QString* why);
    // Moves `size` bytes to or from the helper with `some`, given how many are done: it returns how many more it moved, or -1 once
    // the helper has ended. Asks the user whether to wait on whenever the helper moves none for the hang time, and stops it if not;
    // a filter call whose job was cancelled (m_cancelled) is stopped then without asking.
    template <typename Some>
    Wait moveAll(std::size_t size, Some some);
    // False when the helper has ended, or the user stopped it; a receive() after that says which.
    bool send(std::uint32_t type, const QByteArray& body);
    Wait receive(std::uint32_t& type, QByteArray& body);
    // Why the helper is gone once a message to it couldn't be sent. One that failed as it started has said why before it ended,
    // and that is still waiting to be read.
    QString whyItEnded();
    int relayRead(const doodlebold_read_host* host, file_limits::DecodeBudget& budget);
    int relayWrite(const doodlebold_write_host* host);
    int relayFilter(const FilterCall& call, std::vector<std::uint16_t>& out, QString& why);
    int stopped(void* context, void (*setError)(void*, const char*), const QString& why);

    QString m_plugin, m_label;
    std::mutex m_mutex;
    std::unique_ptr<Process> m_process;
    QString m_lastEnd;  // why the helper last ended, for the error
    const std::atomic<bool>* m_cancelled = nullptr;  // the filter call's FilterCall::cancelled, while it is made
};

}
