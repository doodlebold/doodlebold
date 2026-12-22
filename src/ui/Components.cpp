#include "ui/Components.h"

#include "ui/Theme.h"

#include <QAbstractButton>
#include <QDoubleValidator>
#include <QFrame>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPainter>
#include <QPushButton>
#include <QStyle>
#include <QVBoxLayout>

namespace doodlebold::components {

QLabel* sectionHeading(const QString& text, QWidget* parent) {
    auto* label = new QLabel(text, parent);
    label->setProperty("role", "sectionTitle");  // the style sheet's overline: size, weight, letter spacing, colour
    label->setFont(Theme::font(Theme::TextRole::Overline));
    return label;
}

QFrame* sectionCard(const QString& title, QVBoxLayout*& body) {
    auto* card = new QFrame;
    card->setObjectName(QStringLiteral("optionsSection"));
    body = new QVBoxLayout(card);
    body->setContentsMargins(Theme::kCardPadding, Theme::kCardPadding - Theme::kCardTitleLift, Theme::kCardPadding, Theme::kCardPadding);
    body->setSpacing(Theme::kCardRowGap);
    body->addWidget(sectionHeading(title));
    return card;
}

QLabel* mutedLabel(const QString& text, QWidget* parent) {
    auto* label = new QLabel(text, parent);
    label->setProperty("role", "hint");  // the style sheet's TextMuted, so it follows the theme
    label->setWordWrap(true);
    return label;
}

QFrame* divider(QWidget* parent) {
    auto* line = new QFrame(parent);
    line->setProperty("role", "divider");
    line->setFixedHeight(Theme::kBorder);
    return line;
}

QGridLayout* termList(const QList<std::pair<QString, QString>>& terms, Density density) {
    const bool comfortable = density == Density::Comfortable;
    auto* grid = new QGridLayout;
    // Under its option as help text is: in by the check box's width, with help's hairline below so it sits as help does between rows.
    grid->setContentsMargins(Theme::kSpace5, 0, 0, Theme::kSpaceHair);
    grid->setHorizontalSpacing(comfortable ? Theme::comfortable::kLabelGap : Theme::compact::kLabelGap);
    grid->setVerticalSpacing(comfortable ? Theme::comfortable::kRowGap : Theme::compact::kRowGap);
    for (int row = 0; row < terms.size(); ++row) {
        auto* name = new QLabel(terms[row].first);
        name->setFont(Theme::font(Theme::TextRole::Label));
        grid->addWidget(name, row, 0, Qt::AlignTop);
        grid->addWidget(mutedLabel(terms[row].second), row, 1);
    }
    grid->setColumnStretch(1, 1);  // the descriptions take the width and wrap in it
    return grid;
}

QLabel* rightLabel(const QString& text, QWidget* parent) {
    auto* l = new QLabel(text, parent);
    l->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    return l;
}

QLineEdit* numberEdit(const QString& name, QWidget* parent) {
    // The largest number a field takes, so that any length, resolution or percentage fits while a stray paste doesn't.
    constexpr double kMostTyped = 1e7;
    // Decimals a field takes: a resolution or a length in inches needs a few.
    constexpr int kDecimals = 4;
    auto* e = new QLineEdit(parent);
    e->setObjectName(name);
    auto* v = new QDoubleValidator(0.0, kMostTyped, kDecimals, e);
    v->setNotation(QDoubleValidator::StandardNotation);
    v->setLocale(QLocale::c());
    e->setValidator(v);
    return e;
}

std::optional<double> parseNumber(const QString& text) {
    bool ok = false;
    const double v = QLocale::c().toDouble(text, &ok);
    if (!ok || !(v > 0))
        return std::nullopt;
    return v;
}

namespace {

class ReadoutLabel : public QLabel {
public:
    ReadoutLabel(QWidget* parent, const QString& longest) : QLabel(parent), m_longest(longest) {}
    QSize sizeHint() const override { return minimumSizeHint(); }
    QSize minimumSizeHint() const override {
        const int height = QLabel::minimumSizeHint().height();  // in the style sheet's font from here on
        return {fontMetrics().horizontalAdvance(m_longest), height};
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        style()->drawItemText(&p, contentsRect(), int(alignment()), palette(), isEnabled(),
                              fontMetrics().elidedText(text(), Qt::ElideRight, contentsRect().width()), foregroundRole());
    }

private:
    QString m_longest;
};

}

QLabel* readoutLabel(const QString& name, QWidget* parent, const QString& longest) {
    auto* label = new ReadoutLabel(parent, longest);
    label->setObjectName(name);
    return label;
}

void toolButton(QAbstractButton* button) {
    button->setFixedSize(Theme::compact::kControlMd, Theme::compact::kControlMd);
    button->setIconSize(QSize(Theme::kIconMd, Theme::kIconMd));
}

void destructiveButton(QPushButton* button) {
    button->setProperty("role", QStringLiteral("destructive"));
    button->setAutoDefault(false);
    button->setDefault(false);
    button->style()->unpolish(button);  // the style sheet's rule for the role, though the button was styled before it had it
    button->style()->polish(button);
}

QString tipHtml(const QString& name, const QString& keys, const QString& explanation) {
    // Qt's rich text takes a point size and a colour; the label's own padding is the style sheet's.
    QString html = QStringLiteral("<div style=\"font-weight:600;\">%1</div>").arg(name.toHtmlEscaped());
    if (!keys.isEmpty())
        html +=
            QStringLiteral(
                "<div style=\"font-size:%1pt; color:%2;\">%3</div>")  // ui-tokens: allow: rich text takes its size and colour inline, from the tokens
                .arg(Theme::font(Theme::TextRole::Caption).pointSizeF())
                .arg(Theme::color(Theme::Token::TextMuted).name(), keys.toHtmlEscaped());
    if (!explanation.isEmpty())
        html += QStringLiteral("<div>%1</div>").arg(explanation.toHtmlEscaped());
    return html;
}

void paintChecker(QPainter& painter, const QRect& area, int cell, QRgb light, QRgb dark) {
    painter.save();
    painter.setClipRect(area, painter.hasClipping() ? Qt::IntersectClip : Qt::ReplaceClip);
    for (int y = area.top(); y <= area.bottom(); y += cell)
        for (int x = area.left(); x <= area.right(); x += cell) {
            const int index = (x - area.left()) / cell + (y - area.top()) / cell;
            painter.fillRect(x, y, cell, cell, QColor::fromRgba(index % 2 ? dark : light));
        }
    painter.restore();
}

void plainMessage(QWidget* parent, QMessageBox::Icon icon, const QString& title, const QString& text) {
    QMessageBox box(icon, title, text, QMessageBox::Ok, parent);
    box.setTextFormat(Qt::PlainText);
    box.exec();
}

}
