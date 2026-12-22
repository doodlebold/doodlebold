#pragma once

#include "core/animation/Animation.h"

#include <QImage>
#include <QObject>
#include <QPointer>

#include <deque>
#include <map>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

namespace doodlebold {

class Document;

// Small pictures of what the canvas's composites show, one for each picture inside, whichever blocks play it and however often: for
// the blocks in the timeline and the rows of the Composites popup. Each is made on a thread of its own, one at a time, as a frame's
// thumbnail is, and made again only when a frame it shows was changed, not as the playhead moves over a block.
class CompositeThumbnails : public QObject {
    Q_OBJECT
public:
    // `height` pixels high.
    explicit CompositeThumbnails(int height, QObject* parent = nullptr);
    ~CompositeThumbnails() override;

    void setDocument(Document* doc);
    // What the composite shows at `beat` of it (0 … its beats). One not made yet, or no longer right, is made for made() to tell;
    // until then the last picture made of that beat, or a null image.
    QImage picture(int composite, int beat);

signals:
    void made(int composite);

private:
    using Place = std::pair<int, int>;  // a composite's id, and the first beat of the picture
    struct Picture {
        quint64 key = 0;  // 0: of nothing
        QImage image;
        // The frames it was made of (keyOf keys them by address): held weakly, so no address is used again meanwhile.
        std::vector<std::weak_ptr<const FrameLayers>> frames;
    };

    CompositeHandle closed(int composite);
    quint64 keyOf(const Composite& composite, int beat) const;
    void forgetDeleted();
    void makeNext();
    void keep(Place place, Picture picture, int generation);

    const int m_height;
    QPointer<Document> m_doc;
    std::map<Place, Picture> m_pictures;
    std::deque<Place> m_wanted;
    CompositeHandle m_open;  // the open composite as it would close now; null until asked for, and after each change
    std::thread m_worker;
    bool m_making = false;
    int m_generation = 0;  // of another document's: let go when made
};

}
