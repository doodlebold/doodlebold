#include "ui/BlendModeList.h"

#include "core/layers/BlendMode.h"

#include <QComboBox>

#include <optional>

namespace doodlebold {

void listBlendModes(QComboBox* list, bool withPassThrough) {
    list->clear();
    bool lastWasSeparator = true;
    const auto addMode = [&](BlendMode mode) {
        list->addItem(blendModeName(mode), static_cast<int>(mode));
        lastWasSeparator = false;
    };
    const auto addSeparator = [&] {
        if (!lastWasSeparator)
            list->insertSeparator(list->count());
        lastWasSeparator = true;
    };
    if (withPassThrough) {
        addMode(BlendMode::PassThrough);
        addSeparator();
    }
    for (const std::optional<BlendMode>& entry : blendModeMenuOrder()) {
        if (entry)
            addMode(*entry);
        else
            addSeparator();
    }
    // The eight modes that apply opacity as a PSD layer does are one group below the others.
    addSeparator();
    for (const BlendMode mode : {BlendMode::LinearBurn, BlendMode::LinearDodge, BlendMode::LinearLight, BlendMode::ColorBurn,
                                 BlendMode::ColorDodge, BlendMode::VividLight, BlendMode::HardMixShape, BlendMode::DifferenceShape})
        addMode(mode);
}

}
