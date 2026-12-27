#pragma once

#include "core/util/Result.h"

#include <QImage>
#include <QObject>
#include <QString>

#include <array>
#include <memory>
#include <optional>
#include <vector>

class QImageReader;

namespace doodlebold {

struct BrushSettings;

// The kinds of picture the panels' lists hold. Three of them are lists of tip shapes, the Texture and PaperTexture ones of
// surfaces; a PaperTexture is what a layer's paper (LayerPaper) shows. A Pattern, in colour, is for the Layer Styles' Pattern Overlay
// alone: no brush list offers one.
enum class ResourceKind {
    BlotMap,
    Bristle,
    Shape,
    Texture,
    PaperTexture,
    Pattern
};
inline constexpr std::array kResourceKinds = {ResourceKind::BlotMap, ResourceKind::Bristle,      ResourceKind::Shape,
                                              ResourceKind::Texture, ResourceKind::PaperTexture, ResourceKind::Pattern};

// The folder inside the library that holds a kind's pictures.
QString resourceFolder(ResourceKind kind);
inline bool isForm(ResourceKind kind) {
    return kind == ResourceKind::BlotMap || kind == ResourceKind::Bristle || kind == ResourceKind::Shape;
}
// Whether a brush or tool can paint with the kind; the others belong to layers.
inline bool isForTools(ResourceKind kind) {
    return isForm(kind) || kind == ResourceKind::Texture;
}
// Whether two kinds share a list, and so a name space: the three kinds of form are one list.
inline bool sameList(ResourceKind a, ResourceKind b) {
    return a == b || (isForm(a) && isForm(b));
}
// Whether two names are one file's: Windows and macOS don't tell "Blots" from "blots", and a picture is kept in a file of its name.
inline bool sameFileName(const QString& a, const QString& b) {
    return a.compare(b, Qt::CaseInsensitive) == 0;
}

// A brush shape's settings, from a file beside its picture with the same name and ".ini", in the reference's layout: a
// [Parameters] section of `Key = value` lines, `;` starting a comment. A key the file leaves out keeps the reference's own default,
// which is what each starts at here.
struct ShapeSettings {
    int density = 100;  // Density, %
    int angleControl = 1;  // Angle Control: 0 none, 1 auto (along the stroke), 2 with the pen
    int angle = 0;  // degrees
    int angleJitter = 0;  // %
    int scaling = 100;  // %
    int sizeJitter = 0;  // %
    int spacing = 25;  // % of the size
    int scattering = 0;  // %
    bool highQuality = false;  // HQ Down Scaling
    // Doodlebold's own key, OneStroke, which the reference's files don't have: the stamps lay as one continuous stroke, each
    // pixel as dark as the darkest stamp over it, so close stamps don't add up toward solid. A property of the shape, not a setting:
    // it isn't put into a tool's settings, so another shape chosen after it paints as before.
    bool oneStroke = false;
};
// The settings in such a file, or none if it can't be read.
std::optional<ShapeSettings> readShapeSettings(const QString& path);
// A brush shape's settings put into a tool's, as choosing the shape does.
void applyShapeSettings(BrushSettings& settings, const ShapeSettings& shape);

// One picture, as its kind is kept (asKept).
struct BrushResource {
    QString name;
    ResourceKind kind = ResourceKind::BlotMap;
    QImage image;
    QString file;
    bool builtIn = false;  // one of the pictures that come with Doodlebold; it can't be removed or renamed
    std::optional<ShapeSettings> shapeSettings;  // a brush shape's settings file, if it has one
};

// Doodlebold's own blot maps leave their white ground empty, so no band runs along a stroke's middle. Only the built-in pictures:
// a user's own, even one that takes a built-in's name, paints by the blot-map rule alone.
inline bool groundLaysNothing(const BrushResource& resource) {
    return resource.builtIn && resource.kind == ResourceKind::BlotMap;
}

enum class ResourceError {
    Unreadable,
    Empty,
    WriteFailed,
    BuiltIn,
    NameTaken,
    NotFound,
};
QString describe(ResourceError error);

// The pictures that come with Doodlebold, and the user's own in the library folder, one sub-folder per kind. Any image Qt
// reads can be imported: kept as its kind is (asKept) and stored as PNG. A user's picture with the name of a built-in one in the
// same list takes its place.
class BrushResourceLibrary : public QObject {
    Q_OBJECT
public:
    // The names of "no form" and "no texture"; they head the lists and have no bitmap.
    static const QString kSimpleCircle;
    static const QString kNoTexture;
    // The second entry of the texture list; it has no bitmap of its own.
    static const QString kLayerPaper;
    // Larger imports are scaled down to this many pixels a side, so each picture the library keeps decoded holds at most 1 MiB, or 4 MiB
    // for a Pattern in colour; detail past 1024 samples is lost on tips wider than that. It came with the starting point (8621d01).
    static constexpr int kMaxImportSide = 1024;
    // The largest brush picture read, in pixels a side, checked against the size its file claims before anything is decoded (import,
    // packs and the brushes folder at start): at most about 256 MiB to decode at 8 bits a channel (8192² × 4 bytes), where the largest
    // canvas's side allowed 1 GiB, or 2 GiB at 16 bits, for a picture an import keeps at kMaxImportSide. Chosen on 2026-12-20.
    static constexpr int kLargestPictureSide = 8192;

    // Left: only the user's own pictures, for tests that count what they added.
    enum class BuiltIns {
        Included,
        Left
    };
    // What an import does when the list already has its name: take the next free "name 2", or replace that picture.
    enum class SameName {
        Renumber,
        Replace
    };

    explicit BrushResourceLibrary(QString folder, QObject* parent = nullptr);
    BrushResourceLibrary(QString folder, BuiltIns builtIns, QObject* parent = nullptr);
    ~BrushResourceLibrary() override;

    static QString defaultFolder();
    QString folder() const { return m_folder; }
    // Where the user's pictures of `kind` are kept.
    QString kindFolder(ResourceKind kind) const;

    void reload();

    // The entries of each list, by name. The "none" entries are not in these lists.
    std::vector<const BrushResource*> forms() const;
    std::vector<const BrushResource*> textures() const;
    std::vector<const BrushResource*> paperTextures() const;
    // The entries of one kind only, by name.
    std::vector<const BrushResource*> ofKind(ResourceKind kind) const;
    // By name; null for the "none" names and for names not found (a tool may name a form that was deleted).
    const BrushResource* form(const QString& name) const;
    const BrushResource* texture(const QString& name) const;
    const BrushResource* paperTexture(const QString& name) const;
    // The entry a new resource of `kind` named `name` would meet: among the forms of any kind for a form, else among its own
    // kind; null if the name is free of entries (it may still be reserved, see isReserved()).
    const BrushResource* lookup(ResourceKind kind, const QString& name) const;
    // The names of the "none" entries and the layer paper entry, which no resource may take; a file so named gets " (file)" added.
    static bool isReserved(const QString& name);
    static QString safeName(const QString& name);

    // Adds an image file as a resource of kind, named after the file; returns the name.
    Result<QString, ResourceError> importImage(ResourceKind kind, const QString& path, SameName sameName = SameName::Renumber);
    // A name in kind's list that is free (or reserved, see isReserved()) made from `base`: base, else "base 2" and on.
    QString uniqueName(ResourceKind kind, const QString& base) const;

    // A resource ready to be written: `image` is as its kind is kept (asKept), `name` is a free, file-safe name.
    struct NewResource {
        ResourceKind kind = ResourceKind::BlotMap;
        QString name;
        QImage image;
    };
    // Writes the resources and reads the folder again once; emits changed() once. Stops at the first one that cannot be written.
    Result<void, ResourceError> add(const std::vector<NewResource>& resources);
    // The user's pictures only: a built-in one stays.
    bool remove(ResourceKind kind, const QString& name);
    // Renames one of the user's pictures, its file too; emits renamed() and then changed(). Returns the name it took, made
    // file-safe. A built-in name may be taken, and that picture then gives way; another of the user's may not.
    Result<QString, ResourceError> rename(ResourceKind kind, const QString& name, const QString& newName);

signals:
    void changed();
    void renamed(doodlebold::ResourceKind kind, const QString& from, const QString& to);

private:
    const BrushResource* find(ResourceKind kind, const QString& name) const;
    const BrushResource* findUser(ResourceKind kind, const QString& name) const;
    std::vector<const BrushResource*> sorted(bool (*wanted)(ResourceKind)) const;
    void gather();

    QString m_folder;
    BuiltIns m_builtIns;
    std::vector<std::unique_ptr<BrushResource>> m_user;
    std::vector<const BrushResource*> m_shown;  // the user's, and the built-ins none of them replaces
};

// Greyscale as the library stores it: luma, with any transparency laid over white first.
QImage toGreyscale(const QImage& image);
// The picture as the library keeps that kind: a Pattern in its colours with its transparency (Format_RGBA8888), any other in greyscale.
QImage asKept(ResourceKind kind, const QImage& image);

// How large a brush picture is kept: as its file holds it (the brushes folder, whose pictures an import made), or scaled down to
// BrushResourceLibrary::kMaxImportSide (an import).
enum class BrushPictureSize {
    AsStored,
    Imported
};

// A brush picture from `reader` (pointed at its file by io::openAllowedPicture), in colour. Null if it can't be read, or if the size its
// file claims is past what a brush picture may be or past the decode budget, which is checked before anything is decoded.
QImage readBrushPicture(QImageReader& reader, BrushPictureSize size);
// A TGA brush picture, read by Doodlebold's own TGA reader alone (readTruecolourTga), within the same size limit and budget. Null for a
// TGA that reader doesn't take, which is never handed to Qt's or KDE's TGA readers.
QImage readBrushTga(const QByteArray& bytes, BrushPictureSize size);

// The pictures that come with Doodlebold, read once from the program's resources.
const std::vector<BrushResource>& builtInResources();

}
