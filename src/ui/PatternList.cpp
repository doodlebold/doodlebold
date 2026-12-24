#include "ui/PatternList.h"

#include "core/io/PictureFormats.h"
#include "ui/Theme.h"
#include "ui/panels/BrushResourceList.h"

#include <QFileDialog>
#include <QFileInfo>
#include <QStandardItemModel>

#include <utility>

namespace doodlebold {

namespace {

// Every named value here: docs/brush-engine/layer-styles.md.
constexpr Theme::Px kThumbnail{28};  // component metric: a picture in the list, as in the brush panel's lists
constexpr Theme::Px kHeight{36};     // component metric: the closed list, its picture with kSpace1 round it
constexpr int kImportIndex = 0;
constexpr int kNameRole = Qt::UserRole + 1;  // a Resources picture's name
constexpr int kKindRole = Qt::UserRole + 2;  // and its ResourceKind; an entry without one is the canvas's own picture

}

PatternList::PatternList(BrushResourceLibrary* library, std::shared_ptr<const PatternPicture> picture, QWidget* parent)
    : QComboBox(parent), m_library(library), m_picture(std::move(picture)) {
    setIconSize(QSize(kThumbnail, kThumbnail));
    setFixedHeight(kHeight);
    setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    rebuild();
    connect(this, &QComboBox::activated, this, &PatternList::onActivated);
    if (m_library)
        connect(m_library, &BrushResourceLibrary::changed, this, &PatternList::rebuild);
}

void PatternList::addHeading(const QString& text) {
    addItem(text);
    setItemData(count() - 1, Theme::font(Theme::TextRole::Overline), Qt::FontRole);
    if (auto* rows = qobject_cast<QStandardItemModel*>(model()))
        rows->item(count() - 1)->setFlags(Qt::NoItemFlags);
}

void PatternList::rebuild() {
    clear();
    const auto addPicture = [this](const BrushResource& r) {
        addItem(QIcon(resourceThumbnail(r, kThumbnail, devicePixelRatioF())), r.name);
        setItemData(count() - 1, r.name, kNameRole);
    };
    addItem(tr("Choose from Computer…"));
    insertSeparator(count());
    const std::pair<ResourceKind, QString> groups[] = {{ResourceKind::PaperTexture, tr("Paper Textures")},
                                                       {ResourceKind::Texture, tr("Brush Textures")},
                                                       {ResourceKind::Pattern, tr("From Computer")}};
    for (const auto& [kind, title] : groups) {
        const auto pictures = m_library ? m_library->ofKind(kind) : std::vector<const BrushResource*>{};
        if (pictures.empty())
            continue;
        addHeading(title);
        for (const BrushResource* r : pictures) {
            addPicture(*r);
            setItemData(count() - 1, static_cast<int>(kind), kKindRole);
        }
    }
    if (m_picture && indexOfPicture() < 0) {
        addHeading(tr("In This Canvas"));
        addPicture({m_picture->name, ResourceKind::Pattern, m_picture->image, {}, false, {}});
    }
    setImportOffered(false);
    showPicture();
}

// The chosen picture's row: the Resources picture of its name if its pixels are the same (a name alone may since be another picture's),
// else the canvas's own row.
int PatternList::indexOfPicture() const {
    for (int i = 0; i < count(); ++i) {
        if (!itemData(i, kNameRole).isValid() || itemData(i, kNameRole).toString() != m_picture->name)
            continue;
        const QVariant kind = itemData(i, kKindRole);
        if (!kind.isValid())
            return i;
        const BrushResource* r = m_library ? m_library->lookup(static_cast<ResourceKind>(kind.toInt()), m_picture->name) : nullptr;
        if (r && PatternPicture::make(r->name, r->image)->id == m_picture->id)
            return i;
    }
    return -1;
}

// Selects the chosen picture's row, or the first picture's.
void PatternList::showPicture() {
    int row = m_picture ? indexOfPicture() : -1;
    for (int i = 0; i < count() && row < 0; ++i)
        if (itemData(i, kNameRole).isValid())
            row = i;
    setCurrentIndex(row);
}

std::shared_ptr<const PatternPicture> PatternList::picture() {
    if (!m_picture && currentIndex() >= 0 && m_library) {
        const auto kind = static_cast<ResourceKind>(currentData(kKindRole).toInt());
        if (const BrushResource* r = m_library->lookup(kind, currentData(kNameRole).toString()))
            m_picture = PatternPicture::make(r->name, r->image);
    }
    return m_picture;
}

void PatternList::onActivated(int index) {
    if (index == kImportIndex) {
        showPicture();
        if (const QString path = askFile(); !path.isEmpty())
            importFile(path);
        return;
    }
    if (itemData(index, kKindRole).isValid())
        m_picture = nullptr;  // picture() makes the row's
    if (picture())
        emit chosen();
}

void PatternList::importFile(const QString& path) {
    if (!m_library)
        return;
    const auto imported = m_library->importImage(ResourceKind::Pattern, path);
    if (!imported.ok()) {
        emit refused(tr("%1 could not be imported: %2").arg(QFileInfo(path).fileName(), describe(imported.error())));
        return;
    }
    if (const BrushResource* r = m_library->lookup(ResourceKind::Pattern, imported.value()))
        m_picture = PatternPicture::make(r->name, r->image);
    rebuild();
    emit chosen();
}

QString PatternList::askFile() {
    QStringList patterns;
    for (const QString& suffix : io::allowedPictureSuffixes())
        patterns << QStringLiteral("*.") + suffix;
    return QFileDialog::getOpenFileName(this, tr("Choose a Pattern"), QString(), tr("Images (%1)").arg(patterns.join(QLatin1Char(' '))));
}

// Offered only in the open list: the arrow keys on the closed one step through the pictures, and would open the file dialog at its top.
void PatternList::setImportOffered(bool offered) {
    if (auto* rows = qobject_cast<QStandardItemModel*>(model()))
        rows->item(kImportIndex)->setEnabled(offered);
}

void PatternList::showPopup() {
    setImportOffered(true);
    QComboBox::showPopup();
}

void PatternList::hidePopup() {
    QComboBox::hidePopup();
    setImportOffered(false);
}

}
