#include "core/document/EditError.h"

#include "core/io/FileLimits.h"
#include "core/layers/LayerStack.h"

#include <QCoreApplication>

namespace doodlebold {

QString describe(EditError e) {
    switch (e) {
    case EditError::NoSuchLayer: return QCoreApplication::translate("EditError", "There is no such layer.");
    case EditError::NotForThisLayer: return QCoreApplication::translate("EditError", "This operation does not apply to this layer.");
    case EditError::NotARasterLayer: return QCoreApplication::translate("EditError", "This works on layers, not folders.");
    case EditError::LayerLocked: return QCoreApplication::translate("EditError", "The layer is locked.");
    case EditError::LayerHidden: return QCoreApplication::translate("EditError", "The layer is hidden.");
    case EditError::HiddenInTransformedFolder:
        return QCoreApplication::translate("EditError",
                                           "You cannot transform a hidden layer. This folder contains at least one hidden layer.");
    case EditError::HiddenInMovedFolder:
        return QCoreApplication::translate("EditError",
                                           "You cannot move a hidden layer. This folder contains at least one hidden layer.");
    case EditError::LastLayer: return QCoreApplication::translate("EditError", "A canvas keeps at least one layer.");
    case EditError::NothingBelow: return QCoreApplication::translate("EditError", "There is no layer below to merge into.");
    case EditError::InvalidMove: return QCoreApplication::translate("EditError", "The layer cannot be moved there.");
    case EditError::FoldersTooDeep:
        return QCoreApplication::translate("EditError", "Folders can only be nested %1 levels deep.").arg(LayerStack::kMaxFolderLevels);
    case EditError::NoChange: return QCoreApplication::translate("EditError", "Nothing to change.");
    case EditError::StrokeInProgress: return QCoreApplication::translate("EditError", "Finish the current stroke first.");
    case EditError::InvalidTransform: return QCoreApplication::translate("EditError", "That transformation is not possible.");
    case EditError::SizeMismatch: return QCoreApplication::translate("EditError", "That does not fit the canvas size.");
    case EditError::NoLayerMask: return QCoreApplication::translate("EditError", "The layer has no layer mask.");
    case EditError::HasLayerMask: return QCoreApplication::translate("EditError", "The layer has a layer mask already.");
    case EditError::MaskDisabled: return QCoreApplication::translate("EditError", "The layer mask is switched off.");
    case EditError::NoCloneSource: return QCoreApplication::translate("EditError", "Alt+click to set the clone source.");
    case EditError::CloneOnMask:
        return QCoreApplication::translate("EditError", "The Clone does not paint layer masks. Select the layer instead.");
    case EditError::LastFrame: return QCoreApplication::translate("EditError", "An animation keeps at least one frame.");
    case EditError::NoSuchFrame: return QCoreApplication::translate("EditError", "There is no such frame.");
    case EditError::LastTrack: return QCoreApplication::translate("EditError", "An animation keeps at least one track.");
    case EditError::LastShownTrack: return QCoreApplication::translate("EditError", "At least one track stays shown.");
    case EditError::NoSuchTrack: return QCoreApplication::translate("EditError", "There is no such track.");
    case EditError::TrackLocked: return QCoreApplication::translate("EditError", "The track is locked.");
    case EditError::TrackHidden: return QCoreApplication::translate("EditError", "The track is hidden.");
    case EditError::UndoLetGo:
        return QCoreApplication::translate("EditError", "Steps were let go to keep within the memory or the disk space set in Options › Performance.");
    case EditError::CanvasSizeOutOfRange:
        return QCoreApplication::translate("EditError", "Canvases are 1 to %1 pixels wide and high.").arg(kMaxCanvasSide);
    case EditError::FilterFailed: return QCoreApplication::translate("EditError", "The plugin's filter failed, so the layer is as it was.");
    case EditError::Cancelled: return QCoreApplication::translate("EditError", "Cancelled: the canvas is as it was.");
    case EditError::InComposite: return QCoreApplication::translate("EditError", "This frame is in a composite. Open it to change it.");
    case EditError::NestedComposite: return QCoreApplication::translate("EditError", "A composite can't go inside another one.");
    case EditError::NoSuchComposite: return QCoreApplication::translate("EditError", "There is no such composite.");
    case EditError::CompositeInUse: return QCoreApplication::translate("EditError", "It is used in the timeline, so it was kept.");
    case EditError::CompositeOpen: return QCoreApplication::translate("EditError", "Go back to the timeline first.");
    case EditError::MoreThanAFileHolds: return QCoreApplication::translate("EditError", "That would make more than a file holds.");
    case EditError::MoreLayersThanAFile:
        return QCoreApplication::translate("EditError", "That would make more layers than a file holds (%1).").arg(file_limits::kMaxLayers);
    case EditError::TooManyLayers:
        return QCoreApplication::translate("EditError", "That would make more layers than a file holds (%1): add a shorter part of the "
                                                        "video, or at a lower frame rate.")
            .arg(file_limits::kMaxLayers);
    }
    return {};
}

}
