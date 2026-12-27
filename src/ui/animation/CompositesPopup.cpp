#include "ui/animation/CompositesPopup.h"

#include "core/animation/Composites.h"
#include "core/document/Document.h"
#include "ui/CanvasView.h"
#include "ui/Components.h"
#include "ui/RowDrag.h"
#include "ui/animation/ColourMenu.h"
#include "ui/animation/CompositeList.h"

#include <QApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace doodlebold {

namespace {

QIcon icon(const char* name) {
    return QIcon(QStringLiteral(":/icons/%1.svg").arg(QLatin1String(name)));
}
}

CompositesPopup::CompositesPopup(QWidget* window)
    : QFrame(window), m_list(new CompositeList(this)), m_search(new QLineEdit(this)), m_count(new QLabel(this)) {
    setObjectName(QStringLiteral("compositesPopup"));
    hide();  // a child of a window already shown
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(Theme::kSpace3, Theme::kSpace3, Theme::kSpace3, Theme::kSpace1);
    layout->setSpacing(Theme::kSpace2);
    auto* header = new QHBoxLayout;
    header->setSpacing(Theme::kSpaceHair);
    header->addWidget(components::sectionHeading(tr("Composites"), this), 1);
    m_new = tool("compositeNew", "plus", tr("New composite"));
    m_open = tool("compositeOpen", "arrow-right", tr("Open the composite"));
    m_copy = tool("compositeCopy", "copy", tr("Copy"), QStringLiteral("Ctrl+C"));
    m_paste = tool("compositePaste", "paste", tr("Paste"), QStringLiteral("Ctrl+V"));
    m_duplicate = tool("compositeDuplicate", "layer-duplicate", tr("Duplicate"), QStringLiteral("Shift+D"));
    m_delete = tool("compositeDelete", "layer-delete", tr("Delete"), QStringLiteral("Delete"));
    for (QToolButton* b : {m_new, m_open, m_copy, m_paste, m_duplicate, m_delete})
        header->addWidget(b);
    m_takeDrops = {m_open, m_copy, m_duplicate, m_delete};
    layout->addLayout(header);
    m_search->setObjectName(QStringLiteral("compositeSearch"));
    m_search->setPlaceholderText(tr("Search composites"));
    m_search->addAction(icon("search"), QLineEdit::LeadingPosition);
    QAction* clear = m_search->addAction(icon("close"), QLineEdit::TrailingPosition);
    clear->setToolTip(tr("Clear the search"));
    clear->setVisible(false);
    layout->addWidget(m_search);
    layout->addWidget(m_list);
    m_count->setObjectName(QStringLiteral("compositeCount"));
    m_count->setFont(Theme::font(Theme::TextRole::Caption));
    m_count->setProperty("role", "hint");
    layout->addWidget(m_count);
    setFixedWidth(kWidth);

    connect(m_search, &QLineEdit::textChanged, this, [this, clear](const QString& text) {
        clear->setVisible(!text.isEmpty());
        m_list->setSearch(text);
    });
    connect(clear, &QAction::triggered, m_search, &QLineEdit::clear);
    connect(m_new, &QToolButton::clicked, this, &CompositesPopup::newRequested);
    connect(m_open, &QToolButton::clicked, this, [this] { emit openRequested(chosen().front()); });
    connect(m_copy, &QToolButton::clicked, m_list, &CompositeList::copyRequested);
    connect(m_paste, &QToolButton::clicked, this, &CompositesPopup::pasteRequested);
    connect(m_duplicate, &QToolButton::clicked, m_list, &CompositeList::duplicateRequested);
    connect(m_delete, &QToolButton::clicked, m_list, &CompositeList::deleteRequested);
    connect(m_list, &CompositeList::chosenChanged, this, &CompositesPopup::sync);
    connect(m_list, &CompositeList::openRequested, this, &CompositesPopup::openRequested);
    connect(m_list, &CompositeList::menuRequested, this, &CompositesPopup::showMenu);
    connect(m_list, &CompositeList::pasteRequested, this, &CompositesPopup::pasteRequested);
    connect(m_list, &CompositeList::searchRequested, m_search, [this] { m_search->setFocus(Qt::ShortcutFocusReason); });
    // With none chosen the keys do nothing, rather than reach the canvas's layers.
    const auto onChosen = [this](void (CompositesPopup::*wanted)(const std::vector<int>&)) {
        return [this, wanted] {
            if (const std::vector<int> ids = chosen(); !ids.empty())
                emit(this->*wanted)(ids);
        };
    };
    connect(m_list, &CompositeList::copyRequested, this, onChosen(&CompositesPopup::copyRequested));
    connect(m_list, &CompositeList::duplicateRequested, this, onChosen(&CompositesPopup::duplicateRequested));
    connect(m_list, &CompositeList::deleteRequested, this, onChosen(&CompositesPopup::deleteRequested));
    connect(m_list, &CompositeList::dragged, this, &CompositesPopup::showDrag);
    connect(m_list, &CompositeList::dropped, this, &CompositesPopup::drop);
    connect(m_list, &CompositeList::dragEnded, this, &CompositesPopup::hideDrag);
    sync();
}

QToolButton* CompositesPopup::tool(const char* name, const char* iconName, const QString& tip, const QString& keys) {
    auto* b = new QToolButton(this);
    components::toolButton(b);
    b->setObjectName(QString::fromLatin1(name));
    b->setIcon(icon(iconName));
    b->setFocusPolicy(Qt::NoFocus);
    b->setAccessibleName(tip);
    b->setToolTip(components::tipHtml(tip, keys));
    return b;
}

void CompositesPopup::setDocument(Document* doc) {
    m_doc = doc;
    m_list->setDocument(doc);
}

void CompositesPopup::placeOver(const QWidget* card, const QWidget* button) {
    m_card = card;
    m_button = button;
    adjustSize();
    const int right = button->mapTo(parentWidget(), QPoint(button->width(), 0)).x();
    const int bottom = card->mapTo(parentWidget(), QPoint(0, 0)).y() - Theme::kSpace1;
    move(std::max(0, right - width()), std::max(0, bottom - height()));
}

void CompositesPopup::follow() {
    if (isVisible() && m_card && m_button)
        placeOver(m_card, m_button);
}

void CompositesPopup::setCanPaste(bool can) {
    m_canPaste = can;
    syncDrops();
}

std::vector<int> CompositesPopup::chosen() const {
    return m_list->chosen();
}

void CompositesPopup::choose(const std::vector<int>& ids) {
    m_search->clear();
    m_list->choose(ids);
}

// The popup grows upward with the canvas's composites until its list scrolls. A search leaves its height, so the field stays put.
void CompositesPopup::fitList() {
    const int height = std::min<int>(kListHeight, m_list->fullHeight());
    if (m_list->height() == height)
        return;
    m_list->setFixedHeight(height);
    follow();
}

void CompositesPopup::sync() {
    fitList();
    const int chosen = static_cast<int>(m_list->chosen().size());
    const int shown = static_cast<int>(m_list->shown().size());
    m_open->setEnabled(chosen == 1);
    for (QToolButton* b : {m_copy, m_duplicate, m_delete})
        b->setEnabled(chosen > 0);
    m_count->setText(chosen > 0                              ? tr("%1 selected").arg(chosen)
                     : !m_search->text().trimmed().isEmpty() ? tr("%1 found").arg(shown)
                     : shown == 1                            ? tr("1 composite")
                                                             : tr("%1 composites").arg(shown));
    syncDrops();
}

// The plus icon and Paste, which take no drop, are greyed while rows are dragged.
void CompositesPopup::syncDrops() {
    m_new->setEnabled(!m_list->dragsRows());
    m_paste->setEnabled(m_canPaste && !m_list->dragsRows());
}

void CompositesPopup::showMenu(const QPoint& globalPos) {
    const std::vector<int> ids = chosen();
    QMenu menu(this);
    menu.setObjectName(QStringLiteral("compositeMenu"));
    QAction* open = menu.addAction(tr("Open Composite"));
    QAction* rename = menu.addAction(tr("Rename …"));
    open->setEnabled(ids.size() == 1);
    rename->setEnabled(ids.size() == 1);
    std::vector<CompositeHandle> composites;
    for (const int id : ids)
        composites.push_back(m_doc->animation().composite(id));
    colour_menu::addTo(&menu, composites);
    menu.addSeparator();
    QAction* copy = menu.addAction(tr("Copy") + QStringLiteral("\tCtrl+C"));
    QAction* paste = menu.addAction(tr("Paste") + QStringLiteral("\tCtrl+V"));
    paste->setEnabled(m_canPaste);
    QAction* duplicate = menu.addAction(tr("Duplicate") + QStringLiteral("\tShift+D"));
    menu.addSeparator();
    QAction* remove = menu.addAction(tr("Delete") + QStringLiteral("\tDel"));
    m_menuOpen = true;
    QAction* picked = menu.exec(globalPos);
    m_menuOpen = false;
    if (picked == open && picked)
        emit openRequested(ids.front());
    else if (picked == rename && picked)
        emit renameRequested(ids.front());
    else if (const std::optional<int> colour = colour_menu::picked(&menu, picked))
        emit colourRequested(ids, *colour);
    else if (picked == copy && picked)
        emit copyRequested(ids);
    else if (picked == paste && picked)
        emit pasteRequested();
    else if (picked == duplicate && picked)
        emit duplicateRequested(ids);
    else if (picked == remove && picked)
        emit deleteRequested(ids);
}

QToolButton* CompositesPopup::dropButtonAt(const QPoint& globalPos) const {
    for (QToolButton* b : m_takeDrops)
        if (b->isEnabled() && b->rect().contains(b->mapFromGlobal(globalPos)))
            return b;
    return nullptr;
}

void CompositesPopup::showDrag(const QPoint& globalPos) {
    syncDrops();
    const QToolButton* under = dropButtonAt(globalPos);
    for (QToolButton* b : std::as_const(m_takeDrops))
        row_drag::setDropLook(b, !b->isEnabled() ? QString() : b == under ? row_drag::kUnderPointer : row_drag::kTakesDrop);
    emit dragged(globalPos);
}

void CompositesPopup::hideDrag() {
    syncDrops();
    for (QToolButton* b : std::as_const(m_takeDrops))
        row_drag::setDropLook(b, {});
    emit dragEnded();
}

void CompositesPopup::drop(const QPoint& globalPos) {
    if (QToolButton* button = dropButtonAt(globalPos))
        button->click();
    else
        emit dropped(chosen(), globalPos);
}

void CompositesPopup::showEvent(QShowEvent* event) {
    QFrame::showEvent(event);
    raise();
    qApp->installEventFilter(this);
}

void CompositesPopup::hideEvent(QHideEvent* event) {
    qApp->removeEventFilter(this);
    m_list->endDrag();
    QFrame::hideEvent(event);
    emit closed();
}

bool CompositesPopup::eventFilter(QObject* watched, QEvent* event) {
    // With another window in front, the list may not be told when its rows are let go.
    if (m_list->letGoUnseen(*event) || (watched == m_list && event->type() == QEvent::WindowDeactivate))
        m_list->endDrag();
    auto* w = qobject_cast<QWidget*>(watched);
    if (!w || w->window() != window() || m_menuOpen || w == this)
        return false;
    const bool moved = event->type() == QEvent::Resize || event->type() == QEvent::Move;
    if (moved && (w == m_card || w == window()))  // once the button has its new place too
        QMetaObject::invokeMethod(this, &CompositesPopup::follow, Qt::QueuedConnection);
    if (event->type() == QEvent::Hide && w == m_card)
        hide();
    const bool press = event->type() == QEvent::MouseButtonPress || event->type() == QEvent::TabletPress;
    if (press && (qobject_cast<CanvasView*>(w) || qobject_cast<CanvasView*>(w->parentWidget())))
        hide();  // and the press goes on to paint
    return takesEsc(w, event);
}

// Esc anywhere in the window is the popup's: it gives up a drag or a box under way, or clears the search, or closes.
bool CompositesPopup::takesEsc(QWidget* w, QEvent* event) {
    const bool asked = event->type() == QEvent::ShortcutOverride;  // before the window's own commands on Esc
    if ((!asked && event->type() != QEvent::KeyPress) || static_cast<QKeyEvent*>(event)->key() != Qt::Key_Escape ||
        w != QApplication::focusWidget())
        return false;
    event->accept();
    if (asked)
        return true;
    if (m_list->isDragging())
        m_list->giveUp();
    else if (m_search->hasFocus() && !m_search->text().isEmpty())
        m_search->clear();
    else
        hide();
    return true;
}

}
