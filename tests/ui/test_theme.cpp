#include "ui/Components.h"
#include "ui/DoodleboldStyle.h"
#include "ui/tools/CanvasCursor.h"
#include "ui/Theme.h"
#include "ScreenshotSupport.h"

#include <QCursor>
#include <QDir>
#include <QMainWindow>
#include <QMdiArea>
#include <QPainter>
#include <QMenuBar>
#include <QMdiSubWindow>
#include <QStyle>
#include <QStyleFactory>
#include <QStyleOption>
#include <QFile>
#include <QGridLayout>
#include <QLabel>
#include <QRegularExpression>
#include <QTemporaryDir>

#include <cmath>

#include <gtest/gtest.h>

using namespace doodlebold;
using Theme::Token;

namespace {

// Draws the chrome at `percent` for one test, then at the size the run was started at again.
class AtUiSize {
public:
    explicit AtUiSize(int percent) : m_before(Theme::uiSize()) { Theme::setUiSize(percent); }
    ~AtUiSize() { Theme::setUiSize(m_before); }
    AtUiSize(const AtUiSize&) = delete;
    AtUiSize& operator=(const AtUiSize&) = delete;

private:
    int m_before;
};

void write(const QString& path, const char* text) {
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(text);
}

void writeCosmicTheme(const QString& root) {
    const QString dir = root + QStringLiteral("/com.system76.CosmicTheme.Dark/v2/");
    write(dir + QStringLiteral("background"), R"((
    base: "#2B2E34FF",
    component: (
        base: "#40434AFF",
        hover: "#53565CFF",
        pressed: "#66696EFF",
        on_disabled: "#FFFFFFA6",
    ),
    divider: "#55585DFF",
    on: "#FFFFFFFF",
))");
    write(dir + QStringLiteral("primary"), R"((
    base: "#383B42FF",
    component: (
        base: "#484C52FF",
    ),
    divider: "#606368FF",
    on: "#FFFFFFFF",
))");
    write(dir + QStringLiteral("accent"), R"((
    base: "#E79CFEFF",
    hover: "#CD91DFFF",
    on: "#000000FF",
))");
    write(dir + QStringLiteral("destructive"), R"((
    base: "#FD8CA4FF",
))");
    write(dir + QStringLiteral("corner_radii"), R"((
    radius_0: (0.0, 0.0, 0.0, 0.0),
    radius_xs: (4.0, 4.0, 4.0, 4.0),
    radius_s: (8.0, 8.0, 8.0, 8.0),
))");
}

}

TEST(Theme, ReadsTheCosmicDarkTheme) {
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    writeCosmicTheme(root.path());
    const auto v = Theme::cosmic(root.path());
    ASSERT_TRUE(v);
    const auto c = [&](Token t) { return v->colors[static_cast<int>(t)]; };
    EXPECT_EQ(c(Token::Window), QColor(0x2b, 0x2e, 0x34));
    EXPECT_EQ(c(Token::Surface), QColor(0x38, 0x3b, 0x42));
    EXPECT_EQ(c(Token::Border), QColor(0x55, 0x58, 0x5d));
    EXPECT_EQ(c(Token::Accent), QColor(0xe7, 0x9c, 0xfe));
    EXPECT_EQ(c(Token::AccentHover), QColor(0xcd, 0x91, 0xdf));
    EXPECT_EQ(c(Token::AccentText), QColor(Qt::black)) << "text on a light accent is dark, as COSMIC says";
    EXPECT_EQ(c(Token::Danger), QColor(0xfd, 0x8c, 0xa4));
    EXPECT_EQ(c(Token::Hover), QColor(0x53, 0x56, 0x5c));
    EXPECT_LT(c(Token::Base).lightness(), c(Token::Window).lightness()) << "wells sit below the window";
    EXPECT_EQ(v->radius, Theme::builtIn().radius) << "COSMIC's radii are not taken: Doodlebold's own everywhere";
    EXPECT_EQ(v->radiusSmall, Theme::builtIn().radiusSmall);
    EXPECT_EQ(c(Token::Selected), QColor(0xe7, 0x9c, 0xfe)) << "COSMIC marks the current item with its accent";
    EXPECT_EQ(c(Token::SelectedText), QColor(Qt::black));
    EXPECT_EQ(v->name, QStringLiteral("COSMIC (dark)"));
}

TEST(Theme, NoCosmicThemeMeansNone) {
    QTemporaryDir root;
    EXPECT_FALSE(Theme::cosmic(root.path()));
    write(root.path() + QStringLiteral("/com.system76.CosmicTheme.Dark/v2/background"), "( base: \"nonsense\", )");
    EXPECT_FALSE(Theme::cosmic(root.path())) << "no usable colours";
}

TEST(Theme, BuiltInIsNeutralBlue) {
    const Theme::Values v = Theme::builtIn();
    const auto c = [&](Token t) { return v.colors[static_cast<int>(t)]; };
    for (Token t : {Token::Window, Token::Surface, Token::Base, Token::Border, Token::Fill})
        EXPECT_LE(c(t).hslSaturation(), 40) << "near-grey: " << static_cast<int>(t);
    EXPECT_GT(c(Token::Surface).lightness(), c(Token::Window).lightness()) << "cards stand out from the workspace";
    EXPECT_GT(c(Token::Base).lightness(), c(Token::Surface).lightness()) << "fields stand out in a card";
    EXPECT_GT(c(Token::Fill).lightness(), c(Token::Base).lightness()) << "a value bar's filled part shows";
    EXPECT_EQ(c(Token::Selected), c(Token::Accent));
    EXPECT_GT(c(Token::Accent).hslSaturation(), 150);
    const auto luminance = [](const QColor& col) {
        const auto lin = [](double u) { return u <= 0.04045 ? u / 12.92 : std::pow((u + 0.055) / 1.055, 2.4); };
        return 0.2126 * lin(col.redF()) + 0.7152 * lin(col.greenF()) + 0.0722 * lin(col.blueF());
    };
    const double ratio = (luminance(c(Token::SelectedText)) + 0.05) / (luminance(c(Token::Selected)) + 0.05);
    EXPECT_GE(ratio, 4.5);
    EXPECT_GT(v.cardRadius, v.radius);
}

TEST(Theme, StyleSheetPlaceholders) {
    const AtUiSize size(Theme::kDesignUiSize);  // the px below are the design values
    Theme::Values v = Theme::builtIn();
    v.colors[static_cast<int>(Token::Accent)] = QColor(1, 2, 3);
    v.radius = Theme::Px{9};
    v.radiusSmall = Theme::Px{5};
    EXPECT_EQ(Theme::styleSheet(QStringLiteral("a { color: @Accent; background: @Accent~90; border-radius: @radius; }"), v),
              QStringLiteral("a { color: #010203; background: rgba(1, 2, 3, 90); border-radius: 9px; }"));
    EXPECT_EQ(Theme::styleSheet(QStringLiteral("b { x: @radiusSmall; } /* @unknown */"), v),
              QStringLiteral("b { x: 5px; } /* @unknown */"));
    EXPECT_EQ(
        Theme::styleSheet(QStringLiteral("c { padding: @space1 @space3; border-radius: @radiusLg; min-height: @compactInnerMd; }"), v),
        QStringLiteral("c { padding: 4px 12px; border-radius: 14px; min-height: 22px; }"));
    EXPECT_TRUE(Theme::styleSheet(QStringLiteral("@captionSize"), v).endsWith(QStringLiteral("pt")));
}

// Every length is its 100 % value × the UI size, rounded half up, and never under 1 px unless it is 0 (option C of the UI
// size: the chrome is drawn at the size, with no scale factor of Qt's).
TEST(UiSize, LengthsRoundHalfUp) {
    {
        const AtUiSize size(Theme::kDesignUiSize);
        EXPECT_EQ(int(Theme::kBorder), 1);
        EXPECT_EQ(int(Theme::compact::kControlMd), 24);
    }
    {
        const AtUiSize size(75);
        EXPECT_EQ(int(Theme::kBorder), 1);              // 0.75
        EXPECT_EQ(int(Theme::kBorderStrong), 2);        // 1.5, half up
        EXPECT_EQ(int(Theme::kSpace1), 3);
        EXPECT_EQ(int(Theme::compact::kControlMd), 18);
        EXPECT_EQ(Theme::scaled(0), 0);
        EXPECT_EQ(Theme::scaled(-4), -3);               // an overhang the other way, rounded as its length
    }
    {
        const AtUiSize size(50);
        EXPECT_EQ(int(Theme::kBorder), 1);  // 0.5, and never under 1 px
        EXPECT_EQ(int(Theme::kBorderStrong), 1);
    }
    {
        const AtUiSize size(150);
        EXPECT_EQ(int(Theme::kBorder), 2);  // 1.5, half up
        EXPECT_EQ(int(Theme::kIconMd), 24);
        EXPECT_DOUBLE_EQ(double(Theme::kGlyphStroke), 2.25);  // strokes are antialiased: not rounded
    }
}

// Fusion works some of its sizes out from others it asks the style for (a tab's icon from the small icon): each is scaled once.
TEST(UiSize, FusionsOwnSizesAreScaledOnce) {
    test::applyTheme();
    QWidget plain;
    for (const QStyle::PixelMetric metric : {QStyle::PM_SmallIconSize, QStyle::PM_TabBarIconSize, QStyle::PM_ToolBarIconSize,
                                             QStyle::PM_ScrollBarExtent, QStyle::PM_LayoutHorizontalSpacing}) {
        int design = 0;
        {
            const AtUiSize size(Theme::kDesignUiSize);
            design = plain.style()->pixelMetric(metric, nullptr, &plain);
        }
        const AtUiSize size(2 * Theme::kDesignUiSize);
        EXPECT_EQ(plain.style()->pixelMetric(metric, nullptr, &plain), 2 * design) << metric;
    }
}

// A value made of several lengths is worked out from the rounded lengths, so it agrees with the parts it is made of: at 75 % a
// compact control's inside is 18 − 2 × 1, not 22 × 0.75 rounded.
TEST(UiSize, StyleSheetUsesRounded) {
    const AtUiSize size(75);
    EXPECT_EQ(Theme::styleSheet(QStringLiteral("c { padding: @space1; min-height: @compactInnerMd; margin: -@sliderThumbOverhang; }"),
                                Theme::builtIn()),
              QStringLiteral("c { padding: 3px; min-height: 16px; margin: -3px; }"));
}

// The app font and the type roles follow the UI size; applying the theme again doesn't scale them twice.
TEST(UiSize, FontsFollowTheUiSize) {
    test::applyTheme();
    const double body = Theme::font(Theme::TextRole::Body).pointSizeF();
    const double title = Theme::font(Theme::TextRole::Title).pointSizeF();
    {
        const AtUiSize size(Theme::uiSize() * 2);
        test::applyTheme();
        test::applyTheme();
        EXPECT_DOUBLE_EQ(Theme::font(Theme::TextRole::Body).pointSizeF(), 2 * body);
        EXPECT_DOUBLE_EQ(Theme::font(Theme::TextRole::Title).pointSizeF(), 2 * title);
        EXPECT_DOUBLE_EQ(QApplication::font().pointSizeF(), 2 * body);
    }
    test::applyTheme();
    EXPECT_DOUBLE_EQ(Theme::font(Theme::TextRole::Body).pointSizeF(), body);
}

TEST(Components, TermListUsesRowGap) {
    const QList<std::pair<QString, QString>> terms = {{QStringLiteral("One"), QStringLiteral("The first.")},
                                                      {QStringLiteral("Two"), QStringLiteral("The second.")}};
    const struct {
        components::Density density;
        int rowGap;
        int labelGap;
    } densities[] = {{components::Density::Comfortable, Theme::comfortable::kRowGap, Theme::comfortable::kLabelGap},
                     {components::Density::Compact, Theme::compact::kRowGap, Theme::compact::kLabelGap}};
    for (const auto& d : densities) {
        QWidget host;
        QGridLayout* list = components::termList(terms, d.density);
        host.setLayout(list);
        host.adjustSize();
        EXPECT_EQ(list->verticalSpacing(), d.rowGap);
        EXPECT_EQ(list->horizontalSpacing(), d.labelGap);
        const QRect first = list->itemAtPosition(0, 1)->widget()->geometry();
        const QRect second = list->itemAtPosition(1, 1)->widget()->geometry();
        EXPECT_EQ(second.top() - first.bottom() - 1, d.rowGap) << "laid out, the rows keep the gap";
        const QRect name = list->itemAtPosition(0, 0)->widget()->geometry();
        EXPECT_EQ(first.left() - name.right() - 1, d.labelGap);
        EXPECT_EQ(qobject_cast<QLabel*>(list->itemAtPosition(1, 1)->widget())->property("role").toString(), QStringLiteral("hint"));
    }
}

TEST(Theme, BuiltInRolesKeepTheirContrast) {
    const Theme::Values v = Theme::builtIn();
    const auto c = [&](Token t) { return v.colors[static_cast<int>(t)]; };
    const auto luminance = [](const QColor& col) {
        const auto lin = [](double u) { return u <= 0.04045 ? u / 12.92 : std::pow((u + 0.055) / 1.055, 2.4); };
        return 0.2126 * lin(col.redF()) + 0.7152 * lin(col.greenF()) + 0.0722 * lin(col.blueF());
    };
    const auto ratio = [&](Token a, Token b) {
        const double la = luminance(c(a)), lb = luminance(c(b));
        return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
    };
    for (Token ground : {Token::Window, Token::Surface, Token::AlternateBase, Token::Base}) {
        EXPECT_GE(ratio(Token::TextMuted, ground), 4.5) << static_cast<int>(ground);
        EXPECT_GE(ratio(Token::TextAccent, ground), 4.5) << static_cast<int>(ground);
        EXPECT_GE(ratio(Token::FocusRing, ground), 3.0) << static_cast<int>(ground);
    }
    for (Token fill : {Token::Accent, Token::AccentHover, Token::AccentPressed, Token::Selected})
        EXPECT_GE(ratio(Token::AccentText, fill), 4.5) << static_cast<int>(fill);
    // The destructive button's red, as approved: white text 5.26, 4.63 and 6.27 : 1.
    for (Token fill : {Token::DangerFill, Token::DangerHover, Token::DangerPressed})
        EXPECT_GE(ratio(Token::DangerText, fill), 4.5) << static_cast<int>(fill);
    EXPECT_NEAR(ratio(Token::DangerText, Token::DangerFill), 5.26, 0.01);
    EXPECT_NEAR(ratio(Token::DangerText, Token::DangerHover), 4.63, 0.01);
    EXPECT_NEAR(ratio(Token::DangerText, Token::DangerPressed), 6.27, 0.01);
    EXPECT_GE(ratio(Token::AccentText, Token::DangerFill), 3.0) << "its focus ring, AccentText, shows on the red";
    EXPECT_GE(ratio(Token::Hover, Token::Base), 1.1) << "a hovered control can be told from a resting one";
    EXPECT_GT(c(Token::Pressed).lightness(), c(Token::Hover).lightness());
}

TEST(Theme, StyleSheetIsFilled) {
    QFile f(QStringLiteral(":/theme/doodlebold-dark.qss"));
    ASSERT_TRUE(f.open(QIODevice::ReadOnly | QIODevice::Text));
    QString sheet = Theme::styleSheet(QString::fromUtf8(f.readAll()), Theme::builtIn());
    sheet.remove(QRegularExpression(QStringLiteral(R"(/\*.*?\*/)"), QRegularExpression::DotMatchesEverythingOption));
    EXPECT_FALSE(sheet.contains(QLatin1Char('@'))) << qPrintable(sheet.mid(sheet.indexOf(QLatin1Char('@')), 40));
    EXPECT_TRUE(sheet.contains(Theme::builtIn().colors[static_cast<int>(Token::Selected)].name())) << "the built-in current-item pill";
}

TEST(DoodleboldStyle, TitleBarButtonsAndHitTesting) {
    DoodleboldStyle style(QStyleFactory::create(QStringLiteral("Fusion")));
    QStyleOptionTitleBar bar;
    bar.rect = QRect(0, 0, 400, DoodleboldStyle::kTitleBarHeight);
    bar.titleBarFlags = Qt::SubWindow | Qt::WindowSystemMenuHint | Qt::WindowMinMaxButtonsHint;
    bar.subControls = QStyle::SC_All;
    const QRect close = style.subControlRect(QStyle::CC_TitleBar, &bar, QStyle::SC_TitleBarCloseButton);
    const QRect maximize = style.subControlRect(QStyle::CC_TitleBar, &bar, QStyle::SC_TitleBarMaxButton);
    const QRect minimize = style.subControlRect(QStyle::CC_TitleBar, &bar, QStyle::SC_TitleBarMinButton);
    EXPECT_EQ(close.size(), QSize(DoodleboldStyle::kButtonSize, DoodleboldStyle::kButtonSize));
    EXPECT_GT(close.left(), maximize.right());
    EXPECT_GT(maximize.left(), minimize.right());
    EXPECT_TRUE(style.subControlRect(QStyle::CC_TitleBar, &bar, QStyle::SC_TitleBarSysMenu).isEmpty());
    EXPECT_TRUE(style.subControlRect(QStyle::CC_TitleBar, &bar, QStyle::SC_TitleBarNormalButton).isEmpty());
    const QRect label = style.subControlRect(QStyle::CC_TitleBar, &bar, QStyle::SC_TitleBarLabel);
    EXPECT_EQ(label.center().x(), bar.rect.center().x()) << "the title is centred";
    EXPECT_LT(label.right(), minimize.left());
    for (const auto& [rect, sub] : {std::pair{close, QStyle::SC_TitleBarCloseButton}, std::pair{maximize, QStyle::SC_TitleBarMaxButton},
                                    std::pair{minimize, QStyle::SC_TitleBarMinButton}})
        EXPECT_EQ(style.hitTestComplexControl(QStyle::CC_TitleBar, &bar, rect.center()), sub);

    bar.titleBarState = Qt::WindowMaximized;
    EXPECT_EQ(style.subControlRect(QStyle::CC_TitleBar, &bar, QStyle::SC_TitleBarNormalButton), maximize)
        << "Restore takes Maximize's place";
    EXPECT_EQ(style.pixelMetric(QStyle::PM_TitleBarHeight), DoodleboldStyle::kTitleBarHeight);
}

TEST(DoodleboldStyle, SavesAScreenshotOfCanvasWindows) {
    test::applyTheme();
    QMdiArea area;
    area.resize(700, 420);
    area.setBackground(Theme::color(Token::Base));
    for (const QString& title : {QStringLiteral("NewCanvas1 (35.7%)"), QStringLiteral("NewCanvas2 (35.7%)")}) {
        auto* canvas = new QWidget;
        canvas->setAutoFillBackground(true);
        canvas->setPalette(QPalette(Qt::white));
        QMdiSubWindow* w = area.addSubWindow(canvas);
        w->setWindowTitle(title);
        w->resize(420, 300);
        const int n = int(area.subWindowList().size());
        w->move(n * 40, n * 30);
        w->show();
    }
    area.show();
    QCoreApplication::processEvents();
    EXPECT_TRUE(test::saveScreenshot(area.grab(), QStringLiteral("canvas_windows")));
}

TEST(DoodleboldStyle, SavesAScreenshotOfAMaximizedCanvas) {
    test::applyTheme();
    QMainWindow window;
    window.resize(700, 300);
    window.menuBar()->addMenu(QStringLiteral("File"));
    window.menuBar()->addMenu(QStringLiteral("Edit"));
    auto* area = new QMdiArea;
    area->setBackground(Theme::color(Token::Base));
    window.setCentralWidget(area);
    auto* canvas = new QWidget;
    canvas->setAutoFillBackground(true);
    canvas->setPalette(QPalette(Qt::white));
    QMdiSubWindow* w = area->addSubWindow(canvas);
    w->setWindowTitle(QStringLiteral("NewCanvas1 (35.7%)"));
    window.show();
    w->showMaximized();
    QCoreApplication::processEvents();
    EXPECT_TRUE(test::saveScreenshot(window.grab(), QStringLiteral("canvas_maximized")));
}

TEST(DoodleboldStyle, DisabledIconsFade) {
    DoodleboldStyle style(QStyleFactory::create(QStringLiteral("Fusion")));
    QPixmap white(8, 8);
    white.fill(Qt::white);
    const QImage faded = style.generatedIconPixmap(QIcon::Disabled, white, nullptr).toImage();
    EXPECT_NEAR(qAlpha(faded.pixel(4, 4)), int(255 * DoodleboldStyle::kDisabledIconOpacity), 2);
    EXPECT_EQ(style.generatedIconPixmap(QIcon::Normal, white, nullptr).toImage().pixel(4, 4), white.toImage().pixel(4, 4));
}

TEST(CanvasCursor, RotateCursorIsACurvedDoubleArrow) {
    const QCursor cursor = canvasCursor(CanvasGlyph::Rotate);
    const QPixmap pixmap = cursor.pixmap();
    ASSERT_FALSE(pixmap.isNull());
    EXPECT_EQ(cursor.hotSpot(), QPoint(16, 16));
    const QImage image = pixmap.toImage();
    int ink = 0;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            ink += qAlpha(image.pixel(x, y)) > 0;
    EXPECT_GT(ink, 100);
    EXPECT_EQ(qAlpha(image.pixel(32, 40)), 0) << "the curve's middle is open below";
    EXPECT_TRUE(test::saveScreenshot(QPixmap::fromImage(image.scaled(128, 128)), QStringLiteral("rotate_cursor")));
}

TEST(DoodleboldStyle, SelectBoxesAreFlat) {
    test::applyTheme();
    DoodleboldStyle style(QStyleFactory::create(QStringLiteral("Fusion")));
    QStyleOptionComboBox box;
    box.rect = QRect(0, 0, 120, 24);
    box.state = QStyle::State_Enabled;
    box.subControls = QStyle::SC_All;
    QImage img(box.rect.size(), QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    {
        QPainter p(&img);
        style.drawComplexControl(QStyle::CC_ComboBox, &box, &p, nullptr);
    }
    const QColor well = Theme::color(Token::Base);
    for (int y : {5, 12, 18})
        EXPECT_EQ(img.pixelColor(40, y), well) << "one colour from top to bottom, y " << y;
}

TEST(DoodleboldStyle, TheActiveCanvasHasNoColouredOutline) {
    test::applyTheme();
    DoodleboldStyle style(QStyleFactory::create(QStringLiteral("Fusion")));
    QStyleOptionTitleBar bar;
    bar.rect = QRect(0, 0, 300, DoodleboldStyle::kTitleBarHeight);
    bar.state = QStyle::State_Enabled | QStyle::State_Active;
    bar.titleBarFlags = Qt::SubWindow | Qt::WindowSystemMenuHint;
    bar.subControls = QStyle::SC_All;
    QImage img(bar.rect.size(), QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    {
        QPainter p(&img);
        style.drawComplexControl(QStyle::CC_TitleBar, &bar, &p, nullptr);
    }
    const int m = DoodleboldStyle::frameMargin();
    EXPECT_EQ(img.pixelColor(150, m), Theme::color(Token::Border));
    EXPECT_EQ(img.pixelColor(m, test::px(25)), Theme::color(Token::Border));
    EXPECT_EQ(img.pixelColor(150, 0).alpha(), 0) << "the margin where the pointer resizes shows what is behind";
    EXPECT_EQ(img.pixelColor(150, test::px(20)), Theme::color(Token::Surface)) << "the header is the top of a card";
    EXPECT_EQ(img.pixelColor(m + 1, m + 1).alpha(), 0) << "its corner is rounded";
}

// Qt's own tick in a menu is drawn without smoothing, which showed as steps at this size.
TEST(DoodleboldStyle, MenuTickHasSmoothEdges) {
    test::applyTheme();
    DoodleboldStyle style(QStyleFactory::create(QStringLiteral("Fusion")));
    QStyleOptionMenuItem item;
    item.rect = QRect(0, 0, DoodleboldStyle::kIndicatorSize, DoodleboldStyle::kIndicatorSize);
    item.state = QStyle::State_Enabled | QStyle::State_On;
    item.palette.setColor(QPalette::Text, Qt::red);
    QImage img(item.rect.size(), QImage::Format_ARGB32);
    img.fill(Qt::transparent);
    {
        QPainter p(&img);
        style.drawPrimitive(QStyle::PE_IndicatorMenuCheckMark, &item, &p, nullptr);
    }
    int drawn = 0, soft = 0;
    for (int y = 0; y < img.height(); ++y)
        for (int x = 0; x < img.width(); ++x) {
            const QColor c = img.pixelColor(x, y);
            if (c.alpha() == 0)
                continue;
            ++drawn;
            soft += c.alpha() < 255 ? 1 : 0;
            EXPECT_EQ(c.rgb(), QColor(Qt::red).rgb()) << "the item's own text colour, at " << x << "," << y;
        }
    EXPECT_GT(drawn, 0);
    EXPECT_GT(soft, 0) << "every pixel of it is full or empty";
}
