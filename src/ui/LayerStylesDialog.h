#pragma once

#include "core/layers/LayerStyles.h"

#include <QDialog>
#include <QString>
#include <QStringList>

#include <functional>
#include <utility>
#include <vector>

class QCheckBox;
class QComboBox;
class QGridLayout;
class QListWidget;
class QListWidgetItem;
class QStackedWidget;

namespace doodlebold {

class BrushResourceLibrary;
class PatternList;
class ValueBar;

// Layer Styles: the seven styles in a list, each with its settings beside it, and a small picture with the ticked ones. It changes no
// canvas: changed() says there are new values to show, and its owner shows them, keeps them on OK or puts the canvas back
// (MainWindow::showLayerStyles).
class LayerStylesDialog : public QDialog {
    Q_OBJECT
public:
    // The list's rows, the styles drawn last at its top.
    enum Style {
        BevelEmboss,
        Stroke,
        InnerShadow,
        InnerGlow,
        PatternOverlay,
        OuterGlow,
        DropShadow,
        StyleCount
    };

    // The styles `layer` has, and the canvas's Global Light, `light`.
    LayerStylesDialog(const QString& layer, const LayerStyles& styles, int light, BrushResourceLibrary* library, QWidget* parent = nullptr);

    const LayerStyles& styles() const { return m_styles; }
    const LayerStyles& stylesBefore() const { return m_before; }  // those it opened with
    int light() const { return m_light; }
    bool isPreviewOn() const;

signals:
    void changed();  // the values, or Preview
    void refused(const QString& message);

private:
    // One style's settings while its page is made: where its next row goes, and how wide its controls are.
    struct Fields {
        Style style;
        QGridLayout* grid;
        int controlWidth;
    };
    class PreviewBox;

    void makeList();
    QWidget* makePage(Style style);
    void addBevel(const Fields& structure, const Fields& shading);
    void addStroke(const Fields& f);
    void addShadow(const Fields& f, LayerStyles::Shadow& shadow, const QString& spread);
    void addGlow(const Fields& f, LayerStyles::Glow& glow, const QString& spread);
    void addPattern(const Fields& f);

    // Each control writes its setting into m_styles and says so (touched).
    static QString controlName(Style style, const QString& setting);
    void addRow(const Fields& f, const QString& label, QWidget* control);
    ValueBar* addBar(const Fields& f, const QString& label, const QString& name, std::pair<int, int> range, const QString& suffix,
                     int& value, const std::function<void()>& then = {});
    template <typename Choice>
    void addChoice(const Fields& f, const QString& label, const QString& name, const QStringList& names, Choice& value);
    QComboBox* modeList(const Fields& f, const QString& name, BlendMode& mode);
    void addPaint(const Fields& f, const QString& label, const QString& what, LayerStyles::Paint& paint);
    void addLight(const Fields& f, LayerStyles::Light& light);

    bool& isOn(Style style);
    void touched(Style style);
    void onItemChanged(QListWidgetItem* item);
    void turnGlobalLight(int angle);
    void showLights();
    void showValues();

    const LayerStyles m_before;
    LayerStyles m_styles;
    int m_light;
    QListWidget* m_list = nullptr;
    QStackedWidget* m_pages = nullptr;
    PreviewBox* m_box = nullptr;
    QCheckBox* m_preview = nullptr;
    PatternList* m_patterns = nullptr;
    std::vector<std::pair<ValueBar*, LayerStyles::Light*>> m_angles;  // the Angle bar of each style that has a light
    bool m_tickPressed = false;  // the press on the list ticked or unticked its row, so it isn't also one that turns the row on
};

}
