#include "ui/LayerStylesDialog.h"

#include "core/layers/Compositor.h"
#include "core/layers/LayerStack.h"
#include "ui/BlendModeList.h"
#include "ui/Components.h"
#include "ui/PatternList.h"
#include "ui/Theme.h"
#include "ui/ValueBar.h"

#include <QAbstractButton>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QVBoxLayout>

namespace doodlebold {

namespace {

// Every named value here: docs/brush-engine/layer-styles.md.
constexpr Theme::Px kWideControl{240};    // component metric: a control of a style with one card of settings
constexpr Theme::Px kNarrowControl{129};  // component metric: a control of Bevel & Emboss, whose two cards stand side by side
constexpr Theme::Px kSwatchWidth{32};     // component metric: a colour beside its blend mode
constexpr Theme::Px kPreviewWidth{140};   // component metric: the preview's picture
constexpr Theme::Px kPreviewHeight{100};  // component metric: and its height
constexpr Theme::Px kPreviewSquare{52};   // component metric: the side of the square the preview shows the styles on
// The preview is a picture, not chrome. Its ground is a middle grey, on which a light glow and a dark shadow both show; its square is
// lighter, so that the darks inside it show, and not white, so that the lights do.
constexpr QRgb kPreviewGround = 0xff737373;  // ui-tokens: allow (the preview's picture, described above)
constexpr QRgb kPreviewInk = 0xffb4b4ba;     // ui-tokens: allow (the preview's picture, described above)

// A colour as a button. The colour itself is the user's, not themed; only its edge is.
class Swatch : public QAbstractButton {
public:
    explicit Swatch(QRgb colour) : m_colour(colour) { setFixedSize(kSwatchWidth, Theme::comfortable::kControlMd); }

    void setColour(QRgb colour) {
        m_colour = colour;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        // Two fills, not a pen: a line 2 px wide leaves corner pixels out.
        const int border = Theme::kBorder;
        p.fillRect(rect(), Theme::color(hasFocus() ? Theme::Token::FocusRing : Theme::Token::BorderStrong));
        p.fillRect(rect().adjusted(border, border, -border, -border), QColor(m_colour));
    }

private:
    QRgb m_colour;
};

QCheckBox* checkBox(const QString& text, const char* name, bool on) {
    auto* box = new QCheckBox(text);
    box->setObjectName(QLatin1String(name));
    box->setChecked(on);
    return box;
}

}

// The Preview box: a grey square with the ticked styles, drawn by the canvas's own compositor, one of its pixels to one of the screen's,
// as the canvas is at 100 %. The picture is made when the values change; a paint only shows it.
class LayerStylesDialog::PreviewBox : public QWidget {
public:
    explicit PreviewBox(QWidget* parent) : QWidget(parent) {
        setObjectName(QStringLiteral("stylesPreviewBox"));
        setAccessibleName(LayerStylesDialog::tr("Preview"));
        setFixedSize(kPreviewWidth, kPreviewHeight);
    }

    void show(LayerStyles styles) {
        styles.pattern.offset = {};  // how far the layer was moved, which this square wasn't
        m_styles = styles;
        draw();
    }

protected:
    bool event(QEvent* event) override {
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
        if (event->type() == QEvent::DevicePixelRatioChange)
            draw();
#endif
        return QWidget::event(event);
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.drawPixmap(rect(), m_picture);
    }

private:
    void draw() {
        const double ratio = devicePixelRatioF();
        const QSize size = (QSizeF(this->size()) * ratio).toSize();
        const int side = qRound(kPreviewSquare * ratio);
        LayerStack layers(size);
        LayerNode square = layers.makeRaster(QString());
        square.pixels.fill(QRect((size.width() - side) / 2, (size.height() - side) / 2, side, side), QColor(kPreviewInk));
        square.props.styles = m_styles;
        layers.insert(std::move(square), kNoLayer, -1);
        QImage drawn(size, QImage::Format_RGBA8888_Premultiplied);
        Compositor::renderOpaque(layers, drawn.rect(), QColor(kPreviewGround), &drawn);
        m_picture = rounded(drawn, Theme::kRadiusXs * ratio);
        update();
    }
    static QPixmap rounded(const QImage& picture, double radius) {
        QPixmap out(picture.size());
        out.fill(Qt::transparent);
        QPainterPath shape;
        shape.addRoundedRect(QRectF(picture.rect()), radius, radius);
        QPainter p(&out);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(picture);
        p.drawPath(shape);
        return out;
    }

    LayerStyles m_styles;
    QPixmap m_picture;
};

LayerStylesDialog::LayerStylesDialog(const QString& layer, const LayerStyles& styles, int light, BrushResourceLibrary* library,
                                     QWidget* parent)
    : QDialog(parent), m_before(styles), m_styles(styles), m_light(light) {
    setObjectName(QStringLiteral("layerStylesDialog"));
    setWindowTitle(tr("Layer Styles: %1").arg(layer));
    m_styles.setGlobalLight(m_light);  // a layer without styles yet has the start values' own

    makeList();
    m_patterns = new PatternList(library, m_styles.pattern.picture);
    m_pages = new QStackedWidget;
    for (int style = 0; style < StyleCount; ++style)
        m_pages->addWidget(makePage(static_cast<Style>(style)));

    QVBoxLayout* previewCard = nullptr;
    QFrame* card = components::sectionCard(tr("Preview"), previewCard);
    m_box = new PreviewBox(card);
    previewCard->addWidget(m_box, 0, Qt::AlignHCenter);

    // As wide as the preview's card, and as tall as its rows inside the style sheet's border and padding.
    m_list->setFixedSize(card->sizeHint().width(),
                         StyleCount * m_list->item(0)->sizeHint().height() + 2 * (Theme::kSpace2 + Theme::kBorder));

    auto* left = new QVBoxLayout;
    left->setSpacing(Theme::kCardGap);
    left->addWidget(m_list);
    left->addWidget(card);
    auto* columns = new QHBoxLayout;
    columns->setSpacing(Theme::kCardGap);
    columns->addLayout(left);
    columns->addWidget(m_pages, 1);

    m_preview = checkBox(tr("Preview"), "stylesPreview", true);
    connect(m_preview, &QCheckBox::toggled, this, &LayerStylesDialog::changed);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    auto* bottom = new QHBoxLayout;
    bottom->addWidget(m_preview);
    bottom->addStretch();
    bottom->addWidget(buttons);

    auto* layout = new QVBoxLayout(this);
    Theme::padDialog(layout);
    layout->addLayout(columns);
    layout->addLayout(bottom);

    connect(m_patterns, &PatternList::refused, this, &LayerStylesDialog::refused);
    int first = 0;
    while (first < DropShadow && !isOn(static_cast<Style>(first)))
        ++first;  // the first that is on, else Drop Shadow, the last
    m_list->setCurrentRow(first);
    m_list->setFocus();
    m_box->show(m_styles);
}

bool LayerStylesDialog::isPreviewOn() const {
    return m_preview->isChecked();
}

// A row's tick turns its style on and off; pressing its name shows its settings and turns it on; the arrow keys only show them.
void LayerStylesDialog::makeList() {
    m_list = new QListWidget;
    m_list->setObjectName(QStringLiteral("stylesList"));
    m_list->setAccessibleName(tr("Layer Styles"));
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    const QString names[StyleCount] = {tr("Bevel & Emboss"),  tr("Stroke"),     tr("Inner Shadow"), tr("Inner Glow"),
                                       tr("Pattern Overlay"), tr("Outer Glow"), tr("Drop Shadow")};
    for (int style = 0; style < StyleCount; ++style) {
        auto* row = new QListWidgetItem(names[style], m_list);
        row->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        row->setCheckState(isOn(static_cast<Style>(style)) ? Qt::Checked : Qt::Unchecked);
        row->setSizeHint(QSize(0, Theme::comfortable::kControlMd));
    }
    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) { m_pages->setCurrentIndex(row); });
    connect(m_list, &QListWidget::itemPressed, this, [this] { m_tickPressed = false; });
    connect(m_list, &QListWidget::itemChanged, this, &LayerStylesDialog::onItemChanged);
    connect(m_list, &QListWidget::itemClicked, this, [this](QListWidgetItem* row) {
        if (!m_tickPressed)
            row->setCheckState(Qt::Checked);
    });
}

void LayerStylesDialog::onItemChanged(QListWidgetItem* item) {
    m_tickPressed = true;
    const auto style = static_cast<Style>(m_list->row(item));
    m_list->setCurrentRow(style);
    bool& on = isOn(style);
    if (on == (item->checkState() == Qt::Checked))
        return;
    on = !on;
    if (on && style == PatternOverlay)
        m_styles.pattern.picture = m_patterns->picture();
    showValues();
}

bool& LayerStylesDialog::isOn(Style style) {
    switch (style) {
    case BevelEmboss: return m_styles.bevel.on;
    case Stroke: return m_styles.stroke.on;
    case InnerShadow: return m_styles.innerShadow.on;
    case InnerGlow: return m_styles.innerGlow.on;
    case PatternOverlay: return m_styles.pattern.on;
    case OuterGlow: return m_styles.outerGlow.on;
    case DropShadow:
    case StyleCount: break;
    }
    return m_styles.dropShadow.on;
}

// A setting of `style` changed, which turns the style on.
void LayerStylesDialog::touched(Style style) {
    if (isOn(style))
        showValues();
    else
        m_list->item(style)->setCheckState(Qt::Checked);  // onItemChanged
}

void LayerStylesDialog::showValues() {
    m_box->show(m_styles);
    emit changed();
}

QWidget* LayerStylesDialog::makePage(Style style) {
    auto* page = new QWidget;
    auto* cards = new QHBoxLayout(page);
    cards->setContentsMargins(0, 0, 0, 0);
    cards->setSpacing(Theme::kCardGap);
    const auto addCard = [&](const QString& title, int controlWidth) {
        QVBoxLayout* body = nullptr;
        cards->addWidget(components::sectionCard(title, body), 1);
        auto* grid = new QGridLayout;
        Theme::spaceFields(grid);
        body->addLayout(grid);
        body->addStretch();
        grid->setColumnStretch(2, 1);  // what the controls don't take
        return Fields{style, grid, controlWidth};
    };
    switch (style) {
    case BevelEmboss: {
        const Fields structure = addCard(tr("Structure"), kNarrowControl);
        addBevel(structure, addCard(tr("Shading"), kNarrowControl));
        break;
    }
    case Stroke: addStroke(addCard(tr("Stroke"), kWideControl)); break;
    case InnerShadow: addShadow(addCard(tr("Inner Shadow"), kWideControl), m_styles.innerShadow, tr("Choke")); break;
    case InnerGlow: addGlow(addCard(tr("Inner Glow"), kWideControl), m_styles.innerGlow, tr("Choke")); break;
    case PatternOverlay: addPattern(addCard(tr("Pattern Overlay"), kWideControl)); break;
    case OuterGlow: addGlow(addCard(tr("Outer Glow"), kWideControl), m_styles.outerGlow, tr("Spread")); break;
    case DropShadow: addShadow(addCard(tr("Drop Shadow"), kWideControl), m_styles.dropShadow, tr("Spread")); break;
    case StyleCount: break;
    }
    return page;
}

void LayerStylesDialog::addBevel(const Fields& structure, const Fields& shading) {
    LayerStyles::Bevel& b = m_styles.bevel;
    addChoice(structure, tr("Style"), QStringLiteral("style"),
              {tr("Outer Bevel"), tr("Inner Bevel"), tr("Emboss"), tr("Pillow Emboss"), tr("Stroke Emboss")}, b.style);
    addChoice(structure, tr("Technique"), QStringLiteral("technique"), {tr("Smooth"), tr("Chisel Hard"), tr("Chisel Soft")}, b.technique);
    addBar(structure, tr("Depth"), QStringLiteral("depth"), {LayerStyles::kLeastDepth, LayerStyles::kMostDepth}, QStringLiteral("%"),
           b.depth);
    addChoice(structure, tr("Direction"), QStringLiteral("direction"), {tr("Up"), tr("Down")}, b.down);
    addBar(structure, tr("Size"), QStringLiteral("size"), {0, LayerStyles::kMostSize}, tr(" px"), b.size);
    addBar(structure, tr("Soften"), QStringLiteral("soften"), {0, LayerStyles::kMostSoften}, tr(" px"), b.soften);

    addLight(shading, b.light);
    addBar(shading, tr("Altitude"), QStringLiteral("altitude"), {0, LayerStyles::kMostAltitude}, QStringLiteral("°"), b.altitude);
    addPaint(shading, tr("Highlight"), QStringLiteral("highlight"), b.highlight);
    addPaint(shading, tr("Shadow"), QStringLiteral("shadow"), b.shade);
}

void LayerStylesDialog::addStroke(const Fields& f) {
    LayerStyles::Stroke& s = m_styles.stroke;
    addBar(f, tr("Size"), QStringLiteral("size"), {LayerStyles::kLeastStroke, LayerStyles::kMostStroke}, tr(" px"), s.size);
    addChoice(f, tr("Position"), QStringLiteral("position"), {tr("Outside"), tr("Inside"), tr("Center")}, s.position);
    addPaint(f, tr("Blend Mode"), {}, s.paint);
}

void LayerStylesDialog::addShadow(const Fields& f, LayerStyles::Shadow& shadow, const QString& spread) {
    addPaint(f, tr("Blend Mode"), {}, shadow.paint);
    addLight(f, shadow.light);
    addBar(f, tr("Distance"), QStringLiteral("distance"), {0, LayerStyles::kMostDistance}, tr(" px"), shadow.distance);
    addBar(f, spread, QStringLiteral("spread"), {0, LayerStyles::kMostPercent}, QStringLiteral("%"), shadow.spread);
    addBar(f, tr("Size"), QStringLiteral("size"), {0, LayerStyles::kMostSize}, tr(" px"), shadow.size);
}

void LayerStylesDialog::addGlow(const Fields& f, LayerStyles::Glow& glow, const QString& spread) {
    addPaint(f, tr("Blend Mode"), {}, glow.paint);
    if (f.style == InnerGlow)
        addChoice(f, tr("Source"), QStringLiteral("source"), {tr("Edge"), tr("Center")}, glow.source);
    addBar(f, spread, QStringLiteral("spread"), {0, LayerStyles::kMostPercent}, QStringLiteral("%"), glow.spread);
    addBar(f, tr("Size"), QStringLiteral("size"), {0, LayerStyles::kMostSize}, tr(" px"), glow.size);
}

void LayerStylesDialog::addPattern(const Fields& f) {
    LayerStyles::Pattern& pattern = m_styles.pattern;
    QComboBox* mode = modeList(f, QStringLiteral("mode"), pattern.mode);
    mode->setFixedWidth(f.controlWidth);
    addRow(f, tr("Blend Mode"), mode);
    addBar(f, tr("Opacity"), QStringLiteral("opacity"), {0, LayerStyles::kMostPercent}, QStringLiteral("%"), pattern.opacity);
    m_patterns->setObjectName(controlName(f.style, QStringLiteral("picture")));
    m_patterns->setFixedWidth(f.controlWidth);
    addRow(f, tr("Pattern"), m_patterns);
    connect(m_patterns, &PatternList::chosen, this, [this] {
        m_styles.pattern.picture = m_patterns->picture();
        touched(PatternOverlay);
    });
    addBar(f, tr("Scale"), QStringLiteral("scale"), {LayerStyles::kLeastPatternScale, LayerStyles::kMostPatternScale}, QStringLiteral("%"),
           pattern.scale);
}

// "stylesStrokeSize": what the tests find a control by.
QString LayerStylesDialog::controlName(Style style, const QString& setting) {
    static const char* const names[StyleCount] = {"Bevel", "Stroke", "InnerShadow", "InnerGlow", "Pattern", "OuterGlow", "DropShadow"};
    return QStringLiteral("styles%1%2%3").arg(QLatin1String(names[style]), setting.left(1).toUpper(), setting.mid(1));
}

void LayerStylesDialog::addRow(const Fields& f, const QString& label, QWidget* control) {
    const int row = f.grid->rowCount();
    if (!label.isEmpty()) {
        control->setAccessibleName(label);
        f.grid->addWidget(components::rightLabel(tr("%1 :").arg(label), nullptr), row, 0);
    }
    f.grid->addWidget(control, row, 1);
}

ValueBar* LayerStylesDialog::addBar(const Fields& f, const QString& label, const QString& name, std::pair<int, int> range,
                                    const QString& suffix, int& value, const std::function<void()>& then) {
    auto* bar = new ValueBar;
    bar->setObjectName(controlName(f.style, name));
    bar->setRange(range.first, range.second);
    bar->setSuffix(suffix);
    bar->setValue(value);
    bar->setFixedWidth(f.controlWidth);
    connect(bar, &ValueBar::valueChanged, this, [this, style = f.style, &value, then](double v) {
        value = qRound(v);
        if (then)
            then();
        touched(style);
    });
    addRow(f, label, bar);
    return bar;
}

// `names` in the order of Choice's values.
template <typename Choice>
void LayerStylesDialog::addChoice(const Fields& f, const QString& label, const QString& name, const QStringList& names, Choice& value) {
    auto* list = new QComboBox;
    list->setObjectName(controlName(f.style, name));
    list->addItems(names);
    list->setCurrentIndex(static_cast<int>(value));
    list->setFixedWidth(f.controlWidth);
    connect(list, &QComboBox::currentIndexChanged, this, [this, style = f.style, &value](int index) {
        value = static_cast<Choice>(index);
        touched(style);
    });
    addRow(f, label, list);
}

QComboBox* LayerStylesDialog::modeList(const Fields& f, const QString& name, BlendMode& mode) {
    auto* list = new QComboBox;
    list->setObjectName(controlName(f.style, name));
    listBlendModes(list, false);
    list->setCurrentIndex(list->findData(static_cast<int>(mode)));
    connect(list, &QComboBox::currentIndexChanged, this, [this, list, style = f.style, &mode](int index) {
        mode = static_cast<BlendMode>(list->itemData(index).toInt());
        touched(style);
    });
    return list;
}

// A blend mode with its colour beside it, and the opacity under them. `what` tells the bevel's two apart.
void LayerStylesDialog::addPaint(const Fields& f, const QString& label, const QString& what, LayerStyles::Paint& paint) {
    auto* swatch = new Swatch(paint.colour);
    swatch->setObjectName(controlName(f.style, what + QStringLiteral("Color")));
    swatch->setToolTip(components::tipHtml(tr("Color")));
    swatch->setAccessibleName(tr("%1 color").arg(label));
    connect(swatch, &QAbstractButton::clicked, this, [this, swatch, style = f.style, &paint] {
        const QColor picked = QColorDialog::getColor(QColor(paint.colour), this, tr("Color"));
        if (!picked.isValid())
            return;
        paint.colour = picked.rgb();
        swatch->setColour(paint.colour);
        touched(style);
    });

    QComboBox* mode = modeList(f, what + QStringLiteral("Mode"), paint.mode);
    mode->setAccessibleName(label);
    auto* both = new QWidget;
    both->setFixedWidth(f.controlWidth);
    auto* row = new QHBoxLayout(both);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(Theme::kSpace2);
    mode->setFixedWidth(f.controlWidth - kSwatchWidth - Theme::kSpace2);
    row->addWidget(mode);
    row->addWidget(swatch);
    addRow(f, label, both);
    addBar(f, tr("Opacity"), what + QStringLiteral("Opacity"), {0, LayerStyles::kMostPercent}, QStringLiteral("%"), paint.opacity);
}

void LayerStylesDialog::addLight(const Fields& f, LayerStyles::Light& light) {
    auto* global = new QCheckBox(tr("Use Global Light"));
    global->setObjectName(controlName(f.style, QStringLiteral("globalLight")));
    global->setChecked(light.global);
    connect(global, &QCheckBox::toggled, this, [this, style = f.style, &light](bool on) {
        light.global = on;  // switched off, the light stays where it is shown
        if (on)
            light.angle = m_light;
        showLights();
        touched(style);
    });
    addRow(f, {}, global);

    ValueBar* angle = addBar(f, tr("Angle"), QStringLiteral("angle"), {-LayerStyles::kMostAngle, LayerStyles::kMostAngle},
                             QStringLiteral("°"), light.angle, [this, &light] {
                                 if (light.global)
                                     turnGlobalLight(light.angle);
                             });
    m_angles.emplace_back(angle, &light);
}

void LayerStylesDialog::turnGlobalLight(int angle) {
    m_light = angle;
    m_styles.setGlobalLight(angle);
    showLights();
}

// Every Angle bar from its style: those with Use Global Light move together.
void LayerStylesDialog::showLights() {
    for (const auto& [bar, light] : m_angles) {
        const QSignalBlocker quiet(bar);
        bar->setValue(light->angle);
    }
}

}
