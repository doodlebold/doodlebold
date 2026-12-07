#pragma once

#include "core/tools/ToolBoxJson.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

#include <optional>

namespace doodlebold {

// One tool as a painter saved it, for a bench to paint with: a file holding a slot of tools.json and the global options beside it,
//   {"options": {"stabilizer": {"value": n}}, "slot": {"tool": key, "name": …, "settings": {…}}}
struct BenchToolSlot {
    BrushSettings settings;
    BrushOptions options;
};

// Read as the app reads its tools.json: the slot is put in a tool box of its own, so every setting goes through the same reader and a
// key this build doesn't know is left out as it would be there. Nothing if the file isn't one.
inline std::optional<BenchToolSlot> readBenchToolSlot(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return std::nullopt;
    const QJsonObject saved = QJsonDocument::fromJson(file.readAll()).object();
    if (!saved.value(QLatin1String("slot")).isObject())
        return std::nullopt;
    QJsonObject box = toJson(defaultToolBoxState());  // for the format's version, which the reader checks
    box.insert(QLatin1String("groups"), QJsonArray{QJsonObject{{QLatin1String("name"), QLatin1String("Bench")},
                                                               {QLatin1String("cells"), QJsonArray{saved.value(QLatin1String("slot"))}}}});
    box.insert(QLatin1String("current"), QJsonObject{{QLatin1String("group"), 0}, {QLatin1String("slot"), 0}});
    box.insert(QLatin1String("options"), saved.value(QLatin1String("options")));
    const auto state = toolBoxStateFromJson(box);
    if (!state.ok() || state.value().groups.empty() || state.value().groups.front().cells.empty() ||
        !state.value().groups.front().cells.front())
        return std::nullopt;
    return BenchToolSlot{state.value().groups.front().cells.front()->settings, state.value().options};
}

}
