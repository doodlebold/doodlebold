#include "ui/animation/CompositeThumbnails.h"

#include "core/animation/Composites.h"
#include "core/animation/FrameStore.h"
#include "core/document/Document.h"

#include <algorithm>

namespace doodlebold {

namespace {

// FNV-1a's 64-bit start and prime, over whole numbers: mixes what a picture is made of into its key.
constexpr quint64 kKeyStart = 0xcbf29ce484222325ULL;
constexpr quint64 kKeyPrime = 0x100000001b3ULL;

quint64 mixed(quint64 key, quint64 next) {
    return (key ^ next) * kKeyPrime;
}

}

CompositeThumbnails::CompositeThumbnails(int height, QObject* parent) : QObject(parent), m_height(height) {}

CompositeThumbnails::~CompositeThumbnails() {
    if (m_worker.joinable())
        m_worker.join();
}

void CompositeThumbnails::setDocument(Document* doc) {
    if (m_doc == doc)
        return;
    if (m_doc)
        m_doc->disconnect(this);
    m_doc = doc;
    ++m_generation;
    m_pictures.clear();
    m_wanted.clear();
    m_open.reset();
    if (!doc)
        return;
    connect(doc, &Document::animationChanged, this, &CompositeThumbnails::forgetDeleted);
    connect(doc, &Document::imageChanged, this, [this] { m_open.reset(); });
}

void CompositeThumbnails::forgetDeleted() {
    m_open.reset();
    std::erase_if(m_pictures, [this](const auto& entry) { return !m_doc->animation().composite(entry.first.first); });
}

// The composite with its tracks, which an open one has in the timeline.
CompositeHandle CompositeThumbnails::closed(int composite) {
    if (!m_doc)
        return nullptr;
    if (composite != m_doc->openCompositeId())
        return m_doc->animation().composite(composite);
    if (!m_open)
        m_open = animation_ops::withoutCopies(m_doc->state()).animation.composite(composite);
    return m_open;
}

quint64 CompositeThumbnails::keyOf(const Composite& composite, int beat) const {
    const CanvasBackground& paper = m_doc->state().background;
    quint64 key = mixed(kKeyStart, quint64(paper.mode) << 32 | paper.color.rgb());
    for (const animation_ops::ShownFrame& s : animation_ops::shownInside(composite, beat))
        key = mixed(mixed(key, reinterpret_cast<quintptr>(s.frame->layers.get())), quint64(s.opacity));
    return key;
}

QImage CompositeThumbnails::picture(int composite, int beat) {
    const CompositeHandle shown = closed(composite);
    if (!shown || shown->tracks.empty())
        return {};
    const Place place{composite, animation_ops::pictureStart(*shown, beat)};
    const auto it = m_pictures.find(place);
    const bool current = it != m_pictures.end() && it->second.key == keyOf(*shown, place.second);
    if (!current && std::ranges::find(m_wanted, place) == m_wanted.end()) {
        m_wanted.push_back(place);
        // Not from here: this is asked while painting.
        QMetaObject::invokeMethod(this, &CompositeThumbnails::makeNext, Qt::QueuedConnection);
    }
    return it != m_pictures.end() ? it->second.image : QImage();
}

void CompositeThumbnails::makeNext() {
    if (m_making || m_wanted.empty())
        return;  // the one being made asks for the next
    const Place place = m_wanted.front();
    m_wanted.pop_front();
    const CompositeHandle shown = closed(place.first);
    Picture picture;
    if (shown && place.second < shown->beats())
        picture.key = keyOf(*shown, place.second);
    if (const auto it = m_pictures.find(place); picture.key == 0 || (it != m_pictures.end() && it->second.key == picture.key)) {
        makeNext();  // deleted or shortened since it was asked for, or asked for again while it was being made
        return;
    }
    for (const animation_ops::ShownFrame& s : animation_ops::shownInside(*shown, place.second))
        picture.frames.emplace_back(s.frame->layers);
    if (m_worker.joinable())
        m_worker.join();  // the last one is made: it said so before it ended
    m_making = true;
    m_worker = std::thread([this, place, picture = std::move(picture), generation = m_generation,
                            make = m_doc->compositeThumbnailMaker(shown, place.second, m_height)]() mutable {
        picture.image = make();
        // Run on the window's thread; this object waits for the thread before it goes, so it is still here.
        QMetaObject::invokeMethod(
            this, [this, place, picture = std::move(picture), generation]() mutable { keep(place, std::move(picture), generation); },
            Qt::QueuedConnection);
    });
}

void CompositeThumbnails::keep(Place place, Picture picture, int generation) {
    m_making = false;
    if (generation == m_generation) {
        m_pictures[place] = std::move(picture);
        emit made(place.first);
    }
    makeNext();
}

}
