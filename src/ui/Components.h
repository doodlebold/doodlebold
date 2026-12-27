#pragma once

#include <QRgb>
#include <QString>

#include <QList>
#include <QMessageBox>

#include <optional>
#include <utility>

class QAbstractButton;
class QFrame;
class QGridLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QPainter;
class QRect;
class QVBoxLayout;
class QWidget;

// The design system's shared pieces (Theme.h): screens build from these instead of styling their own.
// Buttons are styled by the style sheet: a QPushButton is Secondary, the dialog's default button or role="primary" is
// Primary, a QToolButton is the tool button; toolButton() gives it the one size.
namespace doodlebold::components {

// A section's title in a panel or an options card: small capitals in secondary text (TextRole::Overline).
QLabel* sectionHeading(const QString& text, QWidget* parent = nullptr);

// An options card: Surface, the large radius, comfortable padding and its title; `body` receives the card's layout for the
// rows under the title.
QFrame* sectionCard(const QString& title, QVBoxLayout*& body);

// Secondary text (TextMuted), wrapped: hints, help under an option, a dialog's subtitle.
QLabel* mutedLabel(const QString& text, QWidget* parent = nullptr);

// A line across a dialog between two parts of it, as a menu's separators are.
QFrame* divider(QWidget* parent = nullptr);

// The two densities of Theme.h: comfortable in a dialog, compact everywhere else.
enum class Density { Compact, Comfortable };

// A list of names, each with its description beside it (choices and what each trades, under an option): names in the Label type
// role, descriptions as mutedLabel(), rows the density's row gap apart and the columns its label gap, indented as the help under
// an option is.
QGridLayout* termList(const QList<std::pair<QString, QString>>& terms, Density density);

// A dialog field's label, right-aligned before its field ("Width :").
QLabel* rightLabel(const QString& text, QWidget* parent);
// A field for a number, typed with a dot for decimals whatever the language; parseNumber() reads it.
QLineEdit* numberEdit(const QString& name, QWidget* parent);
// The number in such a field; none unless it is above zero.
std::optional<double> parseNumber(const QString& text);

// A dialog's line of text that follows what is typed. It asks for the width of `longest`, whatever it holds, so the dialog keeps its
// size; without one, for none, and takes what its column has. A text too long for it ends in "…".
QLabel* readoutLabel(const QString& name, QWidget* parent, const QString& longest = {});

// The tool button's one size: a compact control square with a medium icon.
void toolButton(QAbstractButton* button);

// A button that deletes, in the destructive red (role="destructive"): at most one per dialog, and never the default, so Enter
// doesn't delete.
void destructiveButton(QPushButton* button);

// A tip: the name in body-strong, then the shortcut in a caption in secondary text, then the explanation; any part may be
// empty except the name.
QString tipHtml(const QString& name, const QString& keys = {}, const QString& explanation = {});

// A message with an OK button, waited for, its text shown as the characters it holds: for text that may come from a file or a plugin
// (a file's name, notes or errors), which a box left to decide would draw as markup (formatting, a picture, a link).
void plainMessage(QWidget* parent, QMessageBox::Icon icon, const QString& title, const QString& text);

// The transparency checkerboard under the user's colours and thumbnails, in `cell` px squares. Its greys are not themed.
void paintChecker(QPainter& painter, const QRect& area, int cell, QRgb light, QRgb dark);

}
