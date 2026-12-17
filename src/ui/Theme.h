#pragma once

#include <QColor>
#include <QString>

#include <algorithm>
#include <optional>

class QApplication;
class QFont;
class QFormLayout;
class QGridLayout;
class QLayout;

// Doodlebold's UI design system: the one source of every colour, size, spacing, radius, font and duration the chrome uses.
// The canvas and the user's own colours (pickers, swatches, thumbnails) are not themed. tools/lint_ui_theme_tokens.py checks
// that the UI code takes its values from here.
namespace doodlebold::Theme {

// Colours by role. A light or dark theme changes only the values (builtIn(), cosmic()), never the code that uses them.
enum class Token {
    Window,         // background: the main window, the panel area behind the cards
    Base,           // surface-raised: fields, tool cells, value bars, a secondary button's resting fill
    AlternateBase,  // surface-alt: alternate rows, disabled fields, inset settings boxes
    Surface,        // surface: cards, menus, tooltips, toasts, pills
    Border,
    BorderStrong,   // check box frames, scroll bar handles, a floating pill's edge
    BorderDisabled,
    Text,           // text-primary
    TextMuted,      // text-secondary: only on Window, Surface, AlternateBase or Base (4.5:1 or better there)
    TextDisabled,
    Accent,         // the active tool, the selection, primary buttons, slider thumbs
    AccentHover,    // a primary button under the pointer; the playhead and current frame
    AccentText,     // on-accent: text and marks on Accent, AccentHover, AccentPressed or Selected
    Danger,
    Hover,          // control-hover: any control under the pointer
    Pressed,        // control-pressed: any control held down
    Selected,       // selection: the current item (layer row, tool cell, checked button)
    SelectedText,   // on-selection
    Fill,           // a value bar's filled part
    AntDark,        // canvas only: marching ants' dashes (black in every theme, so they read on any picture)
    AntLight,       // canvas only
    SelectionTint,  // canvas only: the selection shown as an area while the Selection Pen / Eraser is active
    TextAccent,     // text-accent: links and accent-coloured text (Accent itself is too dark for text: 3.5:1 on Window)
    AccentPressed,  // a primary button held down
    FocusRing,      // the 1 px outline of the control with keyboard focus (on a Selected fill, AccentText instead)
    Success,
    Warning,
    Shadow,         // the one shadow colour (alpha included): a slider thumb's, an overlay's
    DangerFill,     // a destructive button's fill (role="destructive"): an action that deletes, at most one per dialog
    DangerHover,    // a destructive button under the pointer
    DangerPressed,  // a destructive button held down
    DangerText,     // text on DangerFill, DangerHover or DangerPressed
};
inline constexpr int kTokenCount = static_cast<int>(Token::DangerText) + 1;

// The UI size (Options › View › UI size), percent: the whole chrome is drawn at it, with no scale factor of Qt's. Every px
// value in this file and every component metric is written as it is at kDesignUiSize; Px and PxF give it at the UI size this
// run draws at. setUiSize sets that once at start, before the theme is applied and before any widget is made.
inline constexpr int kDesignUiSize = 100;
void setUiSize(int percent);
int uiSize();
namespace detail {
inline int uiSizePercent = kDesignUiSize;  // written only by setUiSize; read inline, as painters read sizes
}

// A whole-px length at the UI size: `design` × the UI size, rounded half up, never under 1 px unless it is 0 (a negative
// length, such as an overhang, the same in the other direction). Worked out in integers, so every machine rounds the same.
// At kDesignUiSize it is `design` itself.
inline int scaled(int design) {
    const int percent = detail::uiSizePercent;
    if (percent == kDesignUiSize || design == 0)
        return design;
    const int magnitude = std::max(1, ((design < 0 ? -design : design) * percent + kDesignUiSize / 2) / kDesignUiSize);
    return design < 0 ? -magnitude : magnitude;
}
// A fractional length (a stroke's width, letter spacing) at the UI size: not rounded, as it is drawn antialiased.
inline double scaledF(double design) {
    const int percent = detail::uiSizePercent;
    return percent == kDesignUiSize ? design : design * percent / kDesignUiSize;
}

// The UI size as a factor of kDesignUiSize, for a drawing made in 100 % coordinates as a whole (a glyph's path, scaled once
// when it is made).
inline double uiScale() {
    return scaledF(1.0);
}

// A size token or component metric: its value at kDesignUiSize, read as an int at the UI size. It is a constant, but reading
// it is not, so the compiler refuses to freeze it at its design value in another constant: a value made from several lengths
// is a function of the rounded lengths (`int height() { return kInner + 2 * Theme::kSpace1; }`), never a length of its own.
struct Px {
    int design;
    operator int() const { return scaled(design); }
};
// The same for a fractional length, read as a double.
struct PxF {
    double design;
    operator double() const { return scaledF(design); }
};

// Spacing scale, px: a 4 px grid, with a 2 px hairline for space inside one control. Built from the values the chrome used
// most (4 ×33, 6 ×28, 2 ×24, 10 ×17, 8 ×16 sites at 8fde570); the strays snapped to the nearest step (approved).
inline constexpr Px kSpaceHair{2};  // inside a control: a card's title to its content, between chip parts
inline constexpr Px kSpace1{4};     // between neighbouring controls in a bar; between stacked bars
inline constexpr Px kSpace2{8};     // label to control in a panel; rows of settings; dialog field rows
inline constexpr Px kSpace3{12};    // a panel's padding; label to field in a dialog; between option cards
inline constexpr Px kSpace4{16};    // a dialog's padding and sections
inline constexpr Px kSpace5{24};    // columns in a dialog; help text indented under its check box
inline constexpr Px kSpace6{32};    // reserved: nothing uses it yet

// Corner radius scale, px. Nested corners: an element that fills its container's content box takes the container's radius
// minus the padding between them, never less than kRadiusXs.
inline constexpr Px kRadiusXs{4};   // check boxes, key caps, thumbnails, frame cells, badges, chips, slider grooves
inline constexpr Px kRadiusSm{6};   // fields, spin boxes, menu items, tooltips, list items, tabs in a tab group, tool buttons,
                                    // tool tray cells
inline constexpr Px kRadiusMd{10};  // buttons, combo boxes, value bars, layer rows, menus, toasts
inline constexpr Px kRadiusLg{14};  // cards and panels, canvas window frames, the replay bar
// Pills, switches, thumbs and meters are fully round: their radius is half their height, worked out where they are drawn.

// Icon sizes, px.
inline constexpr Px kIconSm{12};  // inline marks: lock, link, share, signs
inline constexpr Px kIconMd{16};  // every icon on a button
inline constexpr Px kIconLg{20};  // reserved

// Border widths, px.
inline constexpr Px kBorder{1};        // edges and the focus ring
inline constexpr Px kBorderStrong{2};  // a selected ring, a drop target, the mask target, a colour swatch's ring
inline constexpr PxF kGlyphStroke{1.5};  // the line width of icons drawn in code (1.3 to 1.6 before)

// The fill of a floating surface over the canvas (toasts, the replay bar), alpha 0-255: the canvas barely shows through.
inline constexpr int kFloatingAlpha = 245;

// The overlay elevation's shadow (the replay bar over the canvas): blur and downward offset in px, black at this alpha (50 %).
inline constexpr Px kOverlayShadowBlur = kSpace6;
inline constexpr Px kOverlayShadowOffset = kSpace3;
inline constexpr int kOverlayShadowAlpha = 128;

// Motion, ms. The toast's own durations, the only animation in the chrome, became the scale.
inline constexpr int kMotionFast = 160;  // a short move (a toast sliding to its place)
inline constexpr int kMotionBase = 200;  // fades
inline constexpr int kMotionSlow = 360;  // an emphasis (a toast's shake)

// The two densities. Compact: the menu and quick bars, the status bar, every dock card (timeline included), the canvas
// windows' headers, floating pills, menus, tooltips and toasts. Comfortable: every dialog. No panel picks its own values.
namespace compact {
inline constexpr Px kPadding = kSpace3;     // a card's edge to its content
inline constexpr Px kControlGap = kSpace1;  // between the controls of one row or bar
inline constexpr Px kLabelGap = kSpace2;    // a label to its control
inline constexpr Px kRowGap = kSpace2;      // between rows of settings
inline constexpr Px kStackGap = kSpace1;    // between stacked bars (the timeline's)
inline constexpr Px kSectionGap = kSpace3;  // between one section and the next, its heading included
inline constexpr Px kControlSm{20};        // small controls: inline toggles, chips (px tall)
inline constexpr Px kControlMd{24};        // buttons, tool buttons, value bars, fields, combo boxes
inline constexpr Px kControlLg{32};        // the floating bars' buttons (quick-shape pill, replay bar)
}
namespace comfortable {
inline constexpr Px kPadding = kSpace4;
inline constexpr Px kControlGap = kSpace3;
inline constexpr Px kLabelGap = kSpace3;
inline constexpr Px kRowGap = kSpace2;
inline constexpr Px kSectionGap = kSpace4;
inline constexpr Px kControlSm{24};
inline constexpr Px kControlMd{28};
inline constexpr Px kControlLg{32};
}

// The names the panels used before the scale; kept so the panels read as before.
inline constexpr Px kPanelRowGap = compact::kRowGap;
inline constexpr Px kPanelColumnGap = compact::kLabelGap;
inline constexpr Px kPanelSectionGap = compact::kSectionGap;
// Options' pages: each section a card with kCardPadding inside it, kCardTitleLift less above its title, its rows kCardRowGap
// apart, and the cards kCardGap apart.
inline constexpr Px kCardPadding = comfortable::kPadding;
inline constexpr Px kCardTitleLift = kSpace1;
inline constexpr Px kCardRowGap = kSpace3;
inline constexpr Px kCardGap = kSpace3;
// The workspace's one gap: between two panel cards, between a card and the canvas, and between either and the window's edges, the
// menu bar and the status bar. 10, between kSpace2 and kSpace3, picked by eye on a 175 % screen: the 14 and 19 px between the cards
// before, and 4 at the window's left edge against 9 at its right, read as uneven and too roomy.
inline constexpr Px kWorkspaceGap{10};

// Type roles. Sizes are relative to the app font (the system size, at least 9 pt), so the chrome follows the system's
// text size; at 9 pt they are: caption and overline 8 pt, body, label and body-strong 9 pt, title 11 pt, heading 14 pt. The app
// font and the steps between the roles are then × the UI size (not rounded), as every length is.
enum class TextRole {
    Caption,     // small secondary text: a tip's shortcut, a layer's blend mode, ruler labels, badges
    Overline,    // section and card titles: small capitals, letter-spaced
    Body,
    Label,       // values inside controls
    BodyStrong,  // primary buttons, dock titles, a tip's name, headlines
    Title,       // a title inside a dialog
    Heading,     // the About box's name
    Mono,        // diagnostics and licence text
};
inline constexpr double kCaptionDelta = -1.0;    // pt from the app font, at kDesignUiSize
inline constexpr double kTitleDelta = 2.0;       // pt
inline constexpr double kHeadingDelta = 5.0;     // pt
inline constexpr PxF kOverlineSpacing{0.6};  // px of letter spacing in small capitals
// The fonts of the roles, made from the app font when the theme is applied: a painter reads one, it never builds it.
const QFont& font(TextRole role);

// Data colours: not themed and not chrome. They mark the user's own sorting (track labels) or a layer's state, and keep the
// same value in every theme (kept as they were).
inline constexpr QRgb kClipBar = 0xffe83f6f;    // a clipping layer's bar
inline constexpr QRgb kMaskFrame = 0xffe21e48;  // the mask being painted on
inline constexpr QRgb kDriveMeter = 0xff32a0f0;  // the drive usage meter (the memory meter is Success)
// The transparency checkerboard's two greys, by where it is drawn: still as each was (question 5's interim answer).
inline constexpr QRgb kCheckerLight = 0xfff2f3f5;
inline constexpr QRgb kCheckerDark = 0xff9a9da3;

enum class Metric {
    Radius,         // kRadiusMd
    RadiusSmall,    // kRadiusSm
    Gap,            // kSpace1: between neighbouring controls or cells
    Padding,        // kSpace1: between a panel's edge and its content
    CardRadius,     // kRadiusLg
    CardGap,        // kSpaceHair: a panel card's own margin in its dock; two of them and the separator make kWorkspaceGap
    DialogPadding,  // a dialog's outer margins and the space between its sections
    FieldSpacing,   // between the rows of a dialog's fields
    FieldGap,       // between a field's label and the field, and between the controls of one row
};

// Where the values come from: Doodlebold's own (BuiltIn), or the desktop's COSMIC theme when DOODLEBOLD_THEME=cosmic asks for
// it and there is one (Auto).
enum class Source {
    Auto,
    BuiltIn
};

struct Values {
    QColor colors[kTokenCount];
    // Corners and spacing are Doodlebold's own in every theme (mixed radii looked strange). Kept as lengths, read at the UI size.
    Px radius = kRadiusMd;
    Px radiusSmall = kRadiusSm;
    Px cardRadius = kRadiusLg;
    Px cardGap = kSpaceHair;
    Px gap = kSpace1;
    Px padding = kSpace1;
    Px dialogPadding = comfortable::kPadding;
    Px fieldSpacing = comfortable::kRowGap;
    Px fieldGap = comfortable::kLabelGap;
    QString name;
};

QColor color(Token token);
int metric(Metric metric);
// Gives a dialog's outer layout the DialogPadding all round and between its sections. A dialog keeps the size of its content
// (it cannot be stretched) unless it is `resizable` (one whose list or log can use the room).
void padDialog(QLayout* layout, bool resizable = false);
void spaceFields(QGridLayout* grid);
void spaceFields(QFormLayout* form);
const Values& current();

Values builtIn();
// The COSMIC desktop's dark theme from its configuration under `configRoot` (normally $XDG_CONFIG_HOME/cosmic or
// ~/.config/cosmic, then /usr/share/cosmic), mapped onto Doodlebold's tokens; empty when none is found. The icons are
// drawn for a dark theme, so the dark entries are used even while COSMIC is in light mode.
std::optional<Values> cosmic(const QString& configRoot);
// Fills a style sheet's placeholders: @Name is the colour of Token::Name, @Name~A the same colour with alpha A (0-255), and
// @name the px value of a size token (radiusMd, space3, controlMd, …, listed in Theme.cpp); @captionSize and @titleSize are
// the type roles' sizes in pt.
QString styleSheet(const QString& source, const Values& values);

// Applies a theme. With Source::Auto and DOODLEBOLD_THEME=cosmic the COSMIC theme is used where there is one.
void apply(QApplication& app, Source source = Source::Auto);

}
