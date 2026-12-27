#pragma once

#include "core/brush/BrushResources.h"
#include "core/layers/LayerStyles.h"

#include <QComboBox>
#include <QPointer>

#include <memory>

namespace doodlebold {

// The Pattern Overlay's list: the paper textures, the brush textures and the patterns of Resources, and "Choose from Computer…", which
// adds a picture to Resources' patterns. A picture the canvas came with that Resources don't have stays in the list too.
class PatternList : public QComboBox {
    Q_OBJECT
public:
    PatternList(BrushResourceLibrary* library, std::shared_ptr<const PatternPicture> picture, QWidget* parent = nullptr);

    // The picture shown: the one chosen, or until one is, the list's first. Null when there is none at all.
    std::shared_ptr<const PatternPicture> picture();
    void importFile(const QString& path);

    void showPopup() override;
    void hidePopup() override;

signals:
    void chosen();
    void refused(const QString& message);

protected:
    virtual QString askFile();

private:
    void rebuild();
    void onActivated(int index);
    void addHeading(const QString& text);
    void setImportOffered(bool offered);
    int indexOfPicture() const;
    void showPicture();

    QPointer<BrushResourceLibrary> m_library;
    std::shared_ptr<const PatternPicture> m_picture;  // null until one is chosen
};

}
