#include "ui/animation/CompositeList.h"

#include "core/animation/Composites.h"
#include "core/document/Document.h"
#include "ui/RowDrag.h"
#include "ui/animation/CompositeInk.h"
#include "ui/animation/TrackLabels.h"

#include <QCollator>
#include <QContextMenuEvent>
#include <QCursor>
#include <QKeyEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <QTabletEvent>

#include <algorithm>

namespace doodlebold {

namespace {

using Theme::Token;

constexpr Theme::Px kColourWidth{4};  // component metric: the composite's colour at a row's left
constexpr Theme::Px kDragStart{4};    // component metric: how far a pressed row moves before it is dragged, or a box is drawn
// The selection box over the rows: the accent at this alpha (0-255), the approved mock's 23.5 %, inside a white edge.
constexpr int kBoxAlpha = 60;  // component metric, described above
// While a box is held past the list's top or bottom, it scrolls every kBoxScrollMs, by a kBoxScrollShare-th of how far past, up to
// kBoxScrollMost px: about 330 px, or seven rows, a second.
constexpr int kBoxScrollMs = 30;
constexpr int kBoxScrollShare = 4;
constexpr Theme::Px kBoxScrollMost{10};  // component metric, described above

bool isDuplicate(const QKeyEvent* key) {
    return key->key() == Qt::Key_D && key->modifiers() == Qt::ShiftModifier;
}

bool isPen(const QMouseEvent& event) {
    return event.pointingDevice()->type() == QInputDevice::DeviceType::Stylus;
}

bool isArrow(const QKeyEvent* key) {
    return (key->key() == Qt::Key_Up || key->key() == Qt::Key_Down) && !(key->modifiers() & (Qt::ControlModifier | Qt::AltModifier));
}

// "Open now" on the open composite's row, on its colour: ends at `end`, in the middle of the name's line or at `highest`. Returns
// where it begins.
int paintOpenTag(QPainter& p, const QPoint& end, int highest, const QColor& colour, const QColor& ink) {
    const QFont font = Theme::font(Theme::TextRole::Caption);
    const QString words = CompositeList::tr("Open now");
    const int width = QFontMetrics(font).horizontalAdvance(words) + 2 * Theme::kSpace2;
    const int height = Theme::compact::kControlSm;
    const QRect tag(end.x() - width, std::max(highest, end.y() - height / 2), width, height);
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(colour);
    p.drawRoundedRect(tag, Theme::kRadiusSm, Theme::kRadiusSm);
    p.setFont(font);
    p.setPen(ink);
    p.drawText(tag, Qt::AlignCenter, words);
    p.restore();
    return tag.left();
}

// "8 frames · 2 tracks · Used 3 times".
QString aboutText(int frames, int tracks, int uses) {
    const QString used = CompositeList::usesText(uses);
    return QStringLiteral("%1 · %2 · %3")
        .arg(frames == 1 ? CompositeList::tr("1 frame") : CompositeList::tr("%1 frames").arg(frames),
             tracks == 1 ? CompositeList::tr("1 track") : CompositeList::tr("%1 tracks").arg(tracks), used);
}

}

QString CompositeList::usesText(int uses) {
    return uses == 0 ? tr("Not used") : uses == 1 ? tr("Used 1 time") : tr("Used %1 times").arg(uses);
}

CompositeList::CompositeList(QWidget* parent) : QAbstractScrollArea(parent), m_thumbs(kPictureHeight * 2) {
    setObjectName(QStringLiteral("compositeList"));
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setFocusPolicy(Qt::StrongFocus);
    viewport()->setAutoFillBackground(false);
    connect(&m_thumbs, &CompositeThumbnails::made, this, [this] { viewport()->update(); });
    m_boxScroll.setInterval(kBoxScrollMs);
    connect(&m_boxScroll, &QTimer::timeout, this, [this] {
        const int past = m_pointer.y() < 0 ? m_pointer.y() : std::max(0, m_pointer.y() - viewport()->height() + 1);
        if (past == 0)
            return;
        verticalScrollBar()->setValue(verticalScrollBar()->value() +
                                      std::clamp<int>(past / kBoxScrollShare, -kBoxScrollMost, kBoxScrollMost));
        moveBox();
    });
}

void CompositeList::setDocument(Document* doc) {
    if (m_doc == doc)
        return;
    if (m_doc)
        m_doc->disconnect(this);
    endDrag();  // another canvas's composites may have the same ids
    m_doc = doc;
    m_thumbs.setDocument(doc);
    m_chosen.clear();
    m_anchor = m_cursor = 0;
    if (doc)
        connect(doc, &Document::animationChanged, this, &CompositeList::readRows);
    readRows();
}

void CompositeList::setSearch(const QString& text) {
    m_search = text.trimmed();
    readRows();
    verticalScrollBar()->setValue(0);
}

std::vector<int> CompositeList::alphabetical(const Document& doc) {
    QCollator order;
    order.setNumericMode(true);
    order.setCaseSensitivity(Qt::CaseInsensitive);
    std::vector<CompositeHandle> all = doc.animation().composites;
    std::ranges::stable_sort(all, [&](const CompositeHandle& a, const CompositeHandle& b) { return order.compare(a->name, b->name) < 0; });
    std::vector<int> ids;
    for (const CompositeHandle& c : all)
        ids.push_back(c->id);
    return ids;
}

int CompositeList::fullHeight() const {
    const int rows = m_doc ? static_cast<int>(m_doc->animation().composites.size()) : 0;
    return std::max(1, rows) * (kRowHeight + kRowGap) - kRowGap;
}

void CompositeList::readRows() {
    m_rows.clear();
    if (m_doc) {
        const Animation& a = m_doc->animation();
        for (const int id : alphabetical(*m_doc)) {
            const CompositeHandle c = a.composite(id);
            if (!c->name.contains(m_search, Qt::CaseInsensitive))
                continue;
            const bool open = id == a.openComposite();  // its tracks are the timeline's meanwhile
            const int tracks = open ? a.trackCount() : static_cast<int>(c->tracks.size());
            const QColor colour = track_labels::colour(*c);
            m_rows.push_back({id, colour, c->name, aboutText(open ? a.totalBeats() : c->beats(), tracks, animation_ops::blocksOf(a, id)),
                              open, open ? composite_ink::inkOn(colour) : QColor()});
        }
        std::erase_if(m_chosen, [&a](int id) { return !a.composite(id); });
    }
    const int height = static_cast<int>(m_rows.size()) * (kRowHeight + kRowGap) - kRowGap;
    verticalScrollBar()->setRange(0, std::max(0, height - viewport()->height()));
    verticalScrollBar()->setPageStep(viewport()->height());
    verticalScrollBar()->setSingleStep(kRowHeight + kRowGap);
    viewport()->update();
    emit chosenChanged();
    if (m_drag == Drag::Rows && chosen().empty())
        endDrag();  // undone meanwhile: nothing is left to drop
}

void CompositeList::resizeEvent(QResizeEvent* event) {
    QAbstractScrollArea::resizeEvent(event);
    readRows();
}

std::vector<int> CompositeList::shown() const {
    std::vector<int> ids;
    for (const Row& r : m_rows)
        ids.push_back(r.id);
    return ids;
}

std::vector<int> CompositeList::chosen() const {
    std::vector<int> ids = shown();
    std::erase_if(ids, [this](int id) { return !m_chosen.contains(id); });
    return ids;
}

void CompositeList::choose(const std::vector<int>& ids) {
    m_anchor = m_cursor = ids.empty() ? 0 : ids.front();
    setChosen({ids.begin(), ids.end()});
    if (!ids.empty())
        showRow(rowOf(ids.front()));
}

void CompositeList::setChosen(std::set<int> ids) {
    m_chosen = std::move(ids);
    viewport()->update();
    emit chosenChanged();
}

int CompositeList::rowOf(int id) const {
    const auto it = std::ranges::find(m_rows, id, &Row::id);
    return it == m_rows.end() ? -1 : static_cast<int>(it - m_rows.begin());
}

QRect CompositeList::rowRect(int row) const {
    return QRect(0, row * (kRowHeight + kRowGap) - verticalScrollBar()->value(), viewport()->width(), kRowHeight);
}

int CompositeList::rowAt(const QPoint& pos) const {
    for (int i = 0; i < static_cast<int>(m_rows.size()); ++i)
        if (rowRect(i).contains(pos))
            return i;
    return -1;
}

void CompositeList::showRow(int row) {
    if (row < 0)
        return;
    const QRect r = rowRect(row);
    if (r.top() < 0)
        verticalScrollBar()->setValue(verticalScrollBar()->value() + r.top());
    else if (r.bottom() >= viewport()->height())
        verticalScrollBar()->setValue(verticalScrollBar()->value() + r.bottom() + 1 - viewport()->height());
}

void CompositeList::clickRow(int row, Qt::KeyboardModifiers mods) {
    const int id = m_rows[static_cast<std::size_t>(row)].id;
    std::set<int> ids = mods & Qt::ControlModifier ? m_chosen : std::set<int>{};
    m_cursor = id;
    if (const int from = rowOf(m_anchor); (mods & Qt::ShiftModifier) && from >= 0) {
        for (int i = std::min(from, row); i <= std::max(from, row); ++i)
            ids.insert(m_rows[static_cast<std::size_t>(i)].id);
    } else {
        m_anchor = id;
        if (!ids.erase(id))
            ids.insert(id);
    }
    setChosen(std::move(ids));
}

void CompositeList::step(int by, bool extend) {
    if (m_rows.empty())
        return;
    const int from = rowOf(m_cursor);
    const int to = from < 0 ? 0 : std::clamp(from + by, 0, static_cast<int>(m_rows.size()) - 1);
    clickRow(to, extend ? Qt::ShiftModifier : Qt::NoModifier);
    showRow(to);
}

// The keys that are the list's while it has the keyboard, before the window's commands of the same keys.
bool CompositeList::event(QEvent* event) {
    if (event->type() == QEvent::ShortcutOverride) {
        const auto* key = static_cast<QKeyEvent*>(event);
        if (key->matches(QKeySequence::SelectAll) || key->matches(QKeySequence::Copy) || key->matches(QKeySequence::Paste) ||
            key->matches(QKeySequence::Find) || key->matches(QKeySequence::Delete) || isDuplicate(key) || isArrow(key)) {
            event->accept();
            return true;
        }
    }
    return QAbstractScrollArea::event(event);
}

void CompositeList::keyPressEvent(QKeyEvent* event) {
    if (event->matches(QKeySequence::SelectAll)) {
        const std::vector<int> ids = shown();
        setChosen({ids.begin(), ids.end()});
    } else if (event->matches(QKeySequence::Copy)) {
        emit copyRequested();
    } else if (event->matches(QKeySequence::Paste)) {
        emit pasteRequested();
    } else if (event->matches(QKeySequence::Find)) {
        emit searchRequested();
    } else if (event->matches(QKeySequence::Delete)) {
        emit deleteRequested();
    } else if (isDuplicate(event)) {
        emit duplicateRequested();
    } else if (isArrow(event)) {
        step(event->key() == Qt::Key_Up ? -1 : 1, event->modifiers() & Qt::ShiftModifier);
    } else {
        event->ignore();
    }
}

// The viewport's hover, for the row under the pointer, and whether the pen is down.
bool CompositeList::viewportEvent(QEvent* event) {
    if (event->type() == QEvent::TabletPress || event->type() == QEvent::TabletRelease)
        m_penDown = event->type() == QEvent::TabletPress;
    if (event->type() == QEvent::Enter || event->type() == QEvent::Leave)
        viewport()->update();
    if (event->type() == QEvent::Polish)
        viewport()->setMouseTracking(true);
    return QAbstractScrollArea::viewportEvent(event);
}

void CompositeList::mousePressEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton)
        return;
    endDrag();  // one whose release never came
    setFocus(Qt::MouseFocusReason);
    m_byPen = isPen(*event);
    m_pressPos = m_pointer = event->position().toPoint();
    const int row = rowAt(m_pressPos);
    m_pressedId = row < 0 ? 0 : m_rows[static_cast<std::size_t>(row)].id;
    m_adds = event->modifiers() & Qt::ControlModifier;
    m_wasChosen = m_chosen.contains(m_pressedId);
    if (row >= 0 && (event->modifiers() & Qt::ShiftModifier)) {
        clickRow(row, event->modifiers());
        return;
    }
    m_drag = Drag::Pending;
    // A press on one of several chosen drags them all; a click alone chooses it on the release.
    if (m_adds || row < 0)
        startBox();
    else if (!m_wasChosen)
        clickRow(row, Qt::NoModifier);
}

void CompositeList::startBox() {
    m_boxBase = m_chosen;
    m_boxStart = inList(m_pressPos);
    if (!m_adds)
        setChosen({});
}

void CompositeList::mouseMoveEvent(QMouseEvent* event) {
    m_pointer = event->position().toPoint();
    if (m_drag == Drag::None) {
        viewport()->update();  // the row under the pointer
        return;
    }
    if (m_drag == Drag::Pending) {
        if ((m_pointer - m_pressPos).manhattanLength() < kDragStart)
            return;
        const bool box = m_pressedId == 0 || m_adds;
        if (!box && rowOf(m_pressedId) < 0) {
            endDrag();
            return;
        }
        m_drag = box ? Drag::Box : Drag::Rows;
        if (box)
            m_boxScroll.start();
        else  // the list keeps the pointer until it is let go, so its cursor shows over the buttons and the timeline too
            viewport()->setCursor(row_drag::cursor(viewport()->devicePixelRatioF()));
        viewport()->update();
    }
    if (m_drag == Drag::Box)
        moveBox();
    else
        emit dragged(event->globalPosition().toPoint());
}

// A place in the viewport as one in the list, kept inside what is shown of it.
QPoint CompositeList::inList(const QPoint& pos) const {
    return QPoint(std::clamp(pos.x(), 0, std::max(0, viewport()->width() - 1)),
                  std::clamp(pos.y(), 0, std::max(0, viewport()->height() - 1)) + verticalScrollBar()->value());
}

// The rows the box touches, with those chosen before it when it adds.
void CompositeList::moveBox() {
    const QRect box = QRect(m_boxStart, inList(m_pointer)).normalized().translated(0, -verticalScrollBar()->value());
    std::set<int> ids = m_adds ? m_boxBase : std::set<int>{};
    for (int i = 0; i < static_cast<int>(m_rows.size()); ++i)
        if (rowRect(i).intersects(box))
            ids.insert(m_rows[static_cast<std::size_t>(i)].id);
    setChosen(std::move(ids));
}

void CompositeList::endDrag() {
    const bool rows = m_drag == Drag::Rows;
    m_drag = Drag::None;
    m_boxScroll.stop();
    viewport()->unsetCursor();
    viewport()->update();
    if (rows)
        emit dragEnded();
}

void CompositeList::giveUp() {
    if (m_drag == Drag::Box)
        setChosen(m_boxBase);
    endDrag();
}

bool CompositeList::letGoUnseen(const QEvent& event) const {
    if (m_drag == Drag::None)
        return false;
    switch (event.type()) {
    case QEvent::MouseButtonPress: {
        const auto& press = static_cast<const QMouseEvent&>(event);
        return m_drag != Drag::Pending && press.button() == Qt::LeftButton && isPen(press) == m_byPen;
    }
    case QEvent::MouseMove: {
        const auto& move = static_cast<const QMouseEvent&>(event);
        return !(move.buttons() & Qt::LeftButton) && isPen(move) == m_byPen;
    }
    case QEvent::TabletMove: {  // where a widget takes the pen's events, no mouse move is made from them
        const auto& pen = static_cast<const QTabletEvent&>(event);
        return m_byPen && m_penDown && pen.buttons() == Qt::NoButton && pen.pressure() <= 0.0;
    }
    default: return false;
    }
}

void CompositeList::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton || m_drag == Drag::None)
        return;
    if (m_drag == Drag::Rows) {
        endDrag();  // first: a drop on Delete may open a dialog
        emit dropped(event->globalPosition().toPoint());
        return;
    }
    if (const int row = rowOf(m_pressedId); m_drag == Drag::Pending && row >= 0 && (m_adds || m_wasChosen)) {
        clickRow(row, m_adds ? Qt::ControlModifier : Qt::NoModifier);
    } else if (m_drag == Drag::Box) {
        const std::vector<int> ids = chosen();
        m_anchor = m_cursor = ids.empty() ? 0 : ids.front();
    }
    endDrag();
}

void CompositeList::mouseDoubleClickEvent(QMouseEvent* event) {
    const int row = rowAt(event->position().toPoint());
    if (event->button() == Qt::LeftButton && row >= 0 && event->modifiers() == Qt::NoModifier)
        emit openRequested(m_rows[static_cast<std::size_t>(row)].id);
    else
        mousePressEvent(event);  // two quick clicks elsewhere are two clicks
}

void CompositeList::contextMenuEvent(QContextMenuEvent* event) {
    const int row = rowAt(event->pos());
    if (row < 0)
        return;
    setFocus(Qt::MouseFocusReason);
    if (!m_chosen.contains(m_rows[static_cast<std::size_t>(row)].id))
        clickRow(row, Qt::NoModifier);
    emit menuRequested(event->globalPos());
}

void CompositeList::paintEvent(QPaintEvent*) {
    QPainter p(viewport());
    p.setRenderHint(QPainter::Antialiasing);
    if (m_rows.empty() && !m_search.isEmpty()) {
        p.setFont(Theme::font(Theme::TextRole::Body));
        p.setPen(Theme::color(Token::TextMuted));
        p.drawText(viewport()->rect().adjusted(Theme::kSpace1, Theme::kSpace4, 0, 0), Qt::AlignLeft | Qt::AlignTop,
                   tr("No composite is called that."));
    }
    for (int i = 0; i < static_cast<int>(m_rows.size()); ++i)
        if (const QRect r = rowRect(i); r.intersects(viewport()->rect()))
            paintRow(p, r, m_rows[static_cast<std::size_t>(i)]);
    if (m_drag != Drag::Box)
        return;
    const QRect box = QRect(m_boxStart, inList(m_pointer)).normalized().translated(0, -verticalScrollBar()->value());
    QColor fill = Theme::color(Token::Accent);
    fill.setAlpha(kBoxAlpha);
    const double half = Theme::kBorder / 2.0;  // the edge is crisp with its middle half its width inside
    p.setPen(QPen(Theme::color(Token::AccentText), Theme::kBorder));
    p.setBrush(fill);
    p.drawRect(QRectF(box).adjusted(half, half, -half, -half));
}

void CompositeList::paintRow(QPainter& p, const QRect& r, const Row& row) {
    const bool chosen = m_chosen.contains(row.id);
    const bool hovered = m_drag == Drag::None && r.contains(viewport()->mapFromGlobal(QCursor::pos())) && viewport()->underMouse();
    QPainterPath shape;
    shape.addRoundedRect(r, Theme::kRadiusMd, Theme::kRadiusMd);
    p.save();
    p.setClipPath(shape);
    p.fillRect(r, Theme::color(chosen ? Token::Accent : hovered ? Token::Hover : Token::Base));
    p.fillRect(QRect(r.left(), r.top(), kColourWidth, r.height()), row.colour);
    p.restore();
    const QRect picture(r.left() + Theme::kSpace3, r.top() + (r.height() - kPictureHeight) / 2, kPictureWidth, kPictureHeight);
    QPainterPath frame;
    frame.addRoundedRect(picture, Theme::kRadiusXs, Theme::kRadiusXs);
    p.save();
    p.setClipPath(frame);
    p.fillRect(picture, Theme::color(Token::Window));
    if (const QImage image = m_thumbs.picture(row.id, 0); !image.isNull()) {
        const QSize fitted = image.size().scaled(picture.size(), Qt::KeepAspectRatio);
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawImage(QRect(picture.center() - QPoint((fitted.width() - 1) / 2, (fitted.height() - 1) / 2), fitted), image);
    }
    p.restore();
    const int left = picture.right() + 1 + Theme::kSpace2;
    const QRect text(left, r.top(), r.right() + 1 - Theme::kSpace2 - left, r.height());
    const int tall = QFontMetrics(Theme::font(Theme::TextRole::Body)).height();
    const int top = r.top() + (r.height() - 2 * tall) / 2;
    int nameEnd = text.right() + 1;
    if (row.open)
        nameEnd = paintOpenTag(p, QPoint(nameEnd, top + tall / 2), r.top() + Theme::kSpace1, row.colour, row.ink) - Theme::kSpace2;
    const auto line = [&](const QRect& at, Theme::TextRole role, Token ink, const QString& words) {
        const QFont font = Theme::font(role);
        p.setFont(font);
        p.setPen(Theme::color(chosen ? Token::AccentText : ink));
        p.drawText(at, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
                   QFontMetrics(font).elidedText(words, Qt::ElideRight, at.width()));
    };
    line(QRect(text.left(), top, std::max(0, nameEnd - text.left()), tall), Theme::TextRole::Label, Token::Text, row.name);
    line(QRect(text.left(), top + tall, text.width(), tall), Theme::TextRole::Body, Token::TextMuted, row.about);
    if (chosen && m_drag == Drag::Rows)
        row_drag::fade(p, r);
}

}
