#include "core/brush/BrushPack.h"

#include "PictureTestSupport.h"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "miniz.h"

using namespace doodlebold;
using namespace doodlebold::testing;

namespace {

QByteArray png(int grey) {
    QImage image(24, 24, QImage::Format_Grayscale8);
    image.fill(grey);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return bytes;
}

// The pack of the parity list's picture: blot maps, bristles, a
// folder of another kind, and textures, with a file that's no picture.
const std::vector<std::pair<QString, QByteArray>>& packFiles() {
    static const std::vector<std::pair<QString, QByteArray>> files = {
        {QStringLiteral("blotmap/one.png"), png(10)},
        {QStringLiteral("blotmap/two.png"), png(20)},
        {QStringLiteral("bristle/hairs.png"), png(30)},
        {QStringLiteral("bristle/more hairs.png"), png(40)},
        {QStringLiteral("scatter/dots.png"), png(50)},
        {QStringLiteral("Textures/grain.png"), png(60)},
        {QStringLiteral("Textures/weave.png"), png(70)},
        {QStringLiteral("readme.txt"), QByteArray("hello")},
        {QStringLiteral("Textures/.DS_Store"), QByteArray("x")},
    };
    return files;
}

void writeFolder(const QString& root) {
    for (const auto& [path, bytes] : packFiles()) {
        const QString file = QDir(root).filePath(path);
        QDir().mkpath(QFileInfo(file).path());
        QFile out(file);
        ASSERT_TRUE(out.open(QIODevice::WriteOnly));
        out.write(bytes);
    }
}

void writeZip(const QString& file) {
    mz_zip_archive zip{};
    ASSERT_TRUE(mz_zip_writer_init_heap(&zip, 0, 0));
    for (const auto& [path, bytes] : packFiles())
        ASSERT_TRUE(
            mz_zip_writer_add_mem(&zip, path.toUtf8().constData(), bytes.constData(), size_t(bytes.size()), MZ_DEFAULT_COMPRESSION));
    void* data = nullptr;
    size_t size = 0;
    ASSERT_TRUE(mz_zip_writer_finalize_heap_archive(&zip, &data, &size));
    QFile out(file);
    ASSERT_TRUE(out.open(QIODevice::WriteOnly));
    out.write(static_cast<const char*>(data), qint64(size));
    mz_free(data);
    mz_zip_writer_end(&zip);
}

const PackFolder* folderNamed(const BrushPack& pack, const QString& name) {
    for (const PackFolder& f : pack.folders)
        if (f.name == name)
            return &f;
    return nullptr;
}

void expectTheTestPack(const BrushPack& pack) {
    ASSERT_TRUE(pack.error.isEmpty()) << pack.error.toStdString();
    EXPECT_EQ(pack.pictureCount(), 7);
    ASSERT_EQ(pack.folders.size(), 4u);
    EXPECT_EQ(folderNamed(pack, QStringLiteral("blotmap"))->guess, PackUse::BlotMap);
    EXPECT_EQ(folderNamed(pack, QStringLiteral("bristle"))->guess, PackUse::Bristle);
    EXPECT_EQ(folderNamed(pack, QStringLiteral("scatter"))->guess, PackUse::Skip);
    EXPECT_EQ(folderNamed(pack, QStringLiteral("Textures"))->guess, PackUse::TextureAndPaper);
    EXPECT_EQ(folderNamed(pack, QStringLiteral("Textures"))->pictures.size(), 2);
    EXPECT_EQ(pack.leftOut, QStringList{QStringLiteral("readme.txt")}) << "the desktop's clutter isn't listed";
}

std::vector<PackUse> guesses(const BrushPack& pack) {
    std::vector<PackUse> out;
    out.reserve(pack.folders.size());
    for (const PackFolder& f : pack.folders)
        out.push_back(f.guess);
    return out;
}

}

TEST(BrushPack, FolderNamesSayWhatTheirPicturesAre) {
    EXPECT_EQ(guessFolder(QStringLiteral("pack/Blot Maps")).guess, PackUse::BlotMap);
    EXPECT_EQ(guessFolder(QStringLiteral("Hair")).guess, PackUse::Bristle);
    EXPECT_EQ(guessFolder(QStringLiteral("Paper Textures")).guess, PackUse::PaperTexture) << "paper before texture";
    EXPECT_EQ(guessFolder(QStringLiteral("grains")).guess, PackUse::TextureAndPaper);
    EXPECT_EQ(guessFolder(QStringLiteral("Brush Tips")).guess, PackUse::Shape);
    EXPECT_EQ(guessFolder(QStringLiteral("brush blots")).guess, PackUse::BlotMap) << "blot before brush";
    EXPECT_EQ(guessFolder(QStringLiteral("misc")).guess, PackUse::Skip);
    EXPECT_EQ(guessFolder(QStringLiteral("misc")).why, QStringLiteral("No kind in the folder's name"));
    EXPECT_EQ(guessFolder(QStringLiteral("blotmap")).why, QStringLiteral("Folder \"blotmap\""));
    EXPECT_EQ(picturesPerFile(PackUse::TextureAndPaper), 2);
    EXPECT_EQ(picturesPerFile(PackUse::Skip), 0);
}

TEST(BrushPack, FolderPackInstalls) {
    QTemporaryDir dir;
    const QString root = dir.filePath(QStringLiteral("Test Pack"));
    writeFolder(root);
    const BrushPack pack = readBrushPack(root);
    EXPECT_EQ(pack.name, QStringLiteral("Test Pack"));
    EXPECT_FALSE(pack.zip);
    expectTheTestPack(pack);

    BrushResourceLibrary library(dir.filePath(QStringLiteral("brushes")), BrushResourceLibrary::BuiltIns::Left);
    int changes = 0;
    QObject::connect(&library, &BrushResourceLibrary::changed, [&] { ++changes; });
    const PackInstall installed = installBrushPack(library, pack, guesses(pack));
    EXPECT_TRUE(installed.written);
    EXPECT_EQ(installed.added, 8) << "2 blot maps, 2 bristles, 2 textures, 2 papers; scatter left out";
    EXPECT_EQ(changes, 1);
    EXPECT_EQ(library.ofKind(ResourceKind::BlotMap).size(), 2u);
    EXPECT_EQ(library.ofKind(ResourceKind::Bristle).size(), 2u);
    EXPECT_EQ(library.ofKind(ResourceKind::Shape).size(), 0u);
    EXPECT_NE(library.texture(QStringLiteral("grain")), nullptr);
    EXPECT_NE(library.paperTexture(QStringLiteral("grain")), nullptr);
    EXPECT_EQ(qGray(library.form(QStringLiteral("one"))->image.pixel(1, 1)), 10);

    const PackInstall again = installBrushPack(library, pack, guesses(pack));
    EXPECT_EQ(again.added, 8);
    EXPECT_NE(library.form(QStringLiteral("one 2")), nullptr) << "a second install keeps the first";
}

// Two folders' pictures whose names differ only in case would be one file on Windows and macOS: both are kept.
TEST(BrushPack, NamesDifferByMoreThanCase) {
    QTemporaryDir dir;
    const QString root = dir.filePath(QStringLiteral("Test Pack"));
    writeFolder(root);
    ASSERT_TRUE(QFile::rename(root + QStringLiteral("/scatter/dots.png"), root + QStringLiteral("/scatter/ONE.png")));
    const BrushPack pack = readBrushPack(root);
    BrushResourceLibrary library(dir.filePath(QStringLiteral("brushes")), BrushResourceLibrary::BuiltIns::Left);
    const PackInstall installed = installBrushPack(library, pack, std::vector<PackUse>(pack.folders.size(), PackUse::BlotMap));
    EXPECT_EQ(installed.added, 7);
    EXPECT_EQ(library.ofKind(ResourceKind::BlotMap).size(), 7u);
}

TEST(BrushPack, AZipPackIsReadAsTheFolderIs) {
    QTemporaryDir dir;
    const QString file = dir.filePath(QStringLiteral("Test Pack.zip"));
    writeZip(file);
    const BrushPack pack = readBrushPack(file);
    EXPECT_EQ(pack.name, QStringLiteral("Test Pack"));
    EXPECT_TRUE(pack.zip);
    expectTheTestPack(pack);

    BrushResourceLibrary library(dir.filePath(QStringLiteral("brushes")), BrushResourceLibrary::BuiltIns::Left);
    std::vector<PackUse> uses(pack.folders.size(), PackUse::Skip);
    for (std::size_t i = 0; i < pack.folders.size(); ++i)
        if (pack.folders[i].name == QLatin1String("scatter"))
            uses[i] = PackUse::Shape;  // ticked by the user
    const PackInstall installed = installBrushPack(library, pack, uses);
    EXPECT_EQ(installed.added, 1);
    ASSERT_NE(library.form(QStringLiteral("dots")), nullptr);
    EXPECT_EQ(library.form(QStringLiteral("dots"))->kind, ResourceKind::Shape);
    EXPECT_EQ(qGray(library.form(QStringLiteral("dots"))->image.pixel(1, 1)), 50);
}

TEST(BrushPack, WhatIsNotAPackSaysSo) {
    QTemporaryDir dir;
    const QString notZip = dir.filePath(QStringLiteral("broken.zip"));
    QFile out(notZip);
    ASSERT_TRUE(out.open(QIODevice::WriteOnly));
    out.write("not a zip");
    out.close();
    EXPECT_FALSE(readBrushPack(notZip).error.isEmpty());
    const QString empty = dir.filePath(QStringLiteral("empty"));
    QDir().mkpath(empty);
    EXPECT_EQ(readBrushPack(empty).error, QStringLiteral("There are no pictures in it."));
}

// A pack's .png that holds PostScript is read as PNG or refused, never handed by its content to Qt's PostScript reader (KDE's, where
// installed), which runs Ghostscript on it.
TEST(BrushPack, PackPngIsNeverPostScript) {
    const ProgramReaders readers;
    if (!ProgramReaders::readPostScript())
        GTEST_SKIP() << "no PostScript reader or Ghostscript here";
    QTemporaryDir packDir, libraryDir;
    ASSERT_TRUE(QDir(packDir.path()).mkpath(QStringLiteral("shapes")));
    ASSERT_TRUE(writeFile(packDir.filePath(QStringLiteral("shapes/square.png")), kPostScriptSquare));
    const BrushPack pack = readBrushPack(packDir.path());
    ASSERT_EQ(pack.folders.size(), 1u);
    BrushResourceLibrary library(libraryDir.path(), BrushResourceLibrary::BuiltIns::Left);
    const PackInstall installed = installBrushPack(library, pack, {PackUse::Shape});
    EXPECT_EQ(installed.added, 0) << "the pack's .png was drawn by Ghostscript";
}

// The same on every machine: a pack's pictures are read only in the allowed formats (io::kAllowedPictureFormats). A PPM, which Qt reads
// with no plugin, is refused under a .png name and left out under its own; a JPEG named .png is read by its content.
TEST(BrushPack, PackReadsOnlyAllowedFormats) {
    QTemporaryDir packDir, libraryDir;
    ASSERT_TRUE(QDir(packDir.path()).mkpath(QStringLiteral("shapes")));
    ASSERT_TRUE(writeFile(packDir.filePath(QStringLiteral("shapes/ppm.png")), ppmPicture()));
    ASSERT_TRUE(writeFile(packDir.filePath(QStringLiteral("shapes/ppm.ppm")), ppmPicture()));
    ASSERT_TRUE(writeFile(packDir.filePath(QStringLiteral("shapes/svg.png")), svgPicture()));
    QImage grey(8, 8, QImage::Format_RGB32);
    grey.fill(Qt::gray);
    ASSERT_TRUE(grey.save(packDir.filePath(QStringLiteral("shapes/jpeg.png")), "JPEG"));
    const BrushPack pack = readBrushPack(packDir.path());
    ASSERT_EQ(pack.folders.size(), 1u);
    EXPECT_EQ(pack.leftOut, QStringList{QStringLiteral("shapes/ppm.ppm")});
    BrushResourceLibrary library(libraryDir.path(), BrushResourceLibrary::BuiltIns::Left);
    const PackInstall installed = installBrushPack(library, pack, {PackUse::Shape});
    EXPECT_EQ(installed.added, 1);
    EXPECT_NE(library.form(QStringLiteral("jpeg")), nullptr);
    EXPECT_EQ(installed.unreadable, (QStringList{QStringLiteral("shapes/ppm.png"), QStringLiteral("shapes/svg.png")}));
}

// A pack's pictures take the decode budget before they are decoded: a 2048² PNG of a few KB installs when it fits, and is unreadable
// under a budget smaller than its decoded picture (16 MiB).
TEST(BrushPack, PackPicturesTakeTheBudget) {
    constexpr int kSide = 2048;
    constexpr std::int64_t kBudgetBytes = std::int64_t(4) << 20;
    QTemporaryDir packDir, libraryDir;
    ASSERT_TRUE(QDir(packDir.path()).mkpath(QStringLiteral("shapes")));
    QImage blank(kSide, kSide, QImage::Format_RGB32);
    blank.fill(Qt::white);
    ASSERT_TRUE(blank.save(packDir.filePath(QStringLiteral("shapes/blank.png"))));
    const BrushPack pack = readBrushPack(packDir.path());
    BrushResourceLibrary library(libraryDir.path(), BrushResourceLibrary::BuiltIns::Left);
    EXPECT_EQ(installBrushPack(library, pack, {PackUse::Shape}).added, 1);
    const DecodeBudgetOf budget(kBudgetBytes);
    const PackInstall refused = installBrushPack(library, pack, {PackUse::Shape});
    EXPECT_EQ(refused.added, 0);
    EXPECT_EQ(refused.unreadable, QStringList{QStringLiteral("shapes/blank.png")});
}

// A pack's pictures are read up to kLargestPictureSide a side, checked on the size their file claims before they are decoded. One pixel
// more either way is refused, though it would decode.
TEST(BrushPack, PackPicturesUpTo8192ASide) {
    constexpr int kLargest = BrushResourceLibrary::kLargestPictureSide;
    static_assert(kLargest == 8192);
    constexpr int kThin = 8;  // the other side, so each file is small and the installed picture keeps a row after scaling
    QTemporaryDir packDir, libraryDir;
    ASSERT_TRUE(QDir(packDir.path()).mkpath(QStringLiteral("shapes")));
    ASSERT_TRUE(saveBlankPng(packDir.filePath(QStringLiteral("shapes/wide.png")), QSize(kLargest, kThin)));
    ASSERT_TRUE(saveBlankPng(packDir.filePath(QStringLiteral("shapes/tall.png")), QSize(kThin, kLargest)));
    ASSERT_TRUE(saveBlankPng(packDir.filePath(QStringLiteral("shapes/too wide.png")), QSize(kLargest + 1, kThin)));
    ASSERT_TRUE(saveBlankPng(packDir.filePath(QStringLiteral("shapes/too tall.png")), QSize(kThin, kLargest + 1)));
    const BrushPack pack = readBrushPack(packDir.path());
    ASSERT_EQ(pack.folders.size(), 1u);
    BrushResourceLibrary library(libraryDir.path(), BrushResourceLibrary::BuiltIns::Left);
    const PackInstall installed = installBrushPack(library, pack, {PackUse::Shape});
    EXPECT_EQ(installed.added, 2);
    EXPECT_NE(library.form(QStringLiteral("wide")), nullptr);
    EXPECT_NE(library.form(QStringLiteral("tall")), nullptr);
    EXPECT_EQ(installed.unreadable, (QStringList{QStringLiteral("shapes/too tall.png"), QStringLiteral("shapes/too wide.png")}));
}
