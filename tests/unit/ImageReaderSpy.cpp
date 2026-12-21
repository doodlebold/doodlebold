// Built as a static plugin, so that it joins Qt's picture readers in this test binary without a plugin folder.
#define QT_STATICPLUGIN

#include "ImageReaderSpy.h"

#include <QImageIOPlugin>
#include <QtPlugin>

#include <atomic>

namespace {

std::atomic<int> g_offers{0};

}

class ImageReaderSpyPlugin : public QImageIOPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID QImageIOHandlerFactoryInterface_iid FILE "ImageReaderSpy.json")

public:
    // Asked with no device, Qt is only listing the formats it reads: the spy lists none, so no test sees it there.
    Capabilities capabilities(QIODevice* device, const QByteArray& /*format*/) const override {
        if (device)
            ++g_offers;
        return {};
    }
    QImageIOHandler* create(QIODevice* /*device*/, const QByteArray& /*format*/) const override { return nullptr; }
};

Q_IMPORT_PLUGIN(ImageReaderSpyPlugin)

int doodlebold::test::imageReaderSpyOffers() {
    return g_offers;
}

#include "ImageReaderSpy.moc"
