#include "core/animation/FrameLayers.h"

#include "core/animation/FrameStore.h"
#include "core/io/FileSwap.h"

#include <QDebug>

#include <algorithm>

namespace doodlebold {

namespace {

void collectIds(const LayerNode& n, std::vector<LayerId>& out) {
    out.push_back(n.props.id);
    for (const LayerNode& c : n.children)
        collectIds(c, out);
}

// The layers as a file's loader reads into them: settings, masks and text as they are, the pixels empty (as the store's packed
// outline keeps them).
FrameNodes withoutPixels(const FrameNodes& nodes) {
    FrameNodes out = nodes;
    const auto strip = [](const auto& self, std::vector<LayerNode>& list) -> void {
        for (LayerNode& n : list) {
            n.pixels = TiledImage(n.pixels.size());
            self(self, n.children);
        }
    };
    strip(strip, out);
    return out;
}

bool sameImage(const TiledImage& a, const TiledImage& b) {
    return a.size() == b.size() && a.tiles() == b.tiles();
}

bool sameLayer(const LayerNode& a, const LayerNode& b) {
    if (!(a.props == b.props) || !sameImage(a.pixels, b.pixels) || a.mask != b.mask || a.text != b.text ||
        a.children.size() != b.children.size())
        return false;
    return std::ranges::equal(a.children, b.children, sameLayer);
}

}

bool layerHasDrawing(const LayerNode& n) {
    if (n.isFolder())
        return std::ranges::any_of(n.children, [](const LayerNode& c) { return layerHasDrawing(c); });
    return !n.pixels.isEmpty();
}

bool sameLayers(const FrameNodes& a, const std::vector<const LayerNode*>& b) {
    return std::ranges::equal(a, b, [](const LayerNode& x, const LayerNode* y) { return sameLayer(x, *y); });
}

std::shared_ptr<const FrameLayers> FrameLayers::make(FrameNodes nodes) {
    if (nodes.empty())
        return nullptr;
    auto handle = std::make_shared<FrameLayers>(Key{}, std::move(nodes));
    if (const std::shared_ptr<FrameStore> store = FrameStore::shared()) {
        handle->m_store = store;
        {
            const std::scoped_lock lock(handle->m_mutex);
            store->adopt(*handle, *handle->m_resident, false);
        }
        store->trim();
    }
    return handle;
}

FrameLayers::FrameLayers(Key, FrameNodes nodes) : m_resident(std::make_shared<const FrameNodes>(std::move(nodes))) {
    m_live = m_resident;
    for (const LayerNode& n : *m_resident)
        collectIds(n, m_ids);
    std::ranges::sort(m_ids);
    m_hasDrawing = std::ranges::any_of(*m_resident, [](const LayerNode& n) { return layerHasDrawing(n); });
}

std::shared_ptr<const FrameLayers> FrameLayers::fromFile(FrameNodes outline, bool hasDrawing, Loader load,
                                                       std::shared_ptr<const FrameFileRef> ref) {
    if (outline.empty())
        return nullptr;
    auto handle = std::make_shared<FrameLayers>(Key{}, std::make_shared<const FrameNodes>(std::move(outline)), hasDrawing, std::move(load));
    handle->m_fileRef = std::move(ref);
    handle->m_store = FrameStore::shared();  // given to it when first read
    return handle;
}

FrameLayers::FrameLayers(Key, FrameLease outline, bool hasDrawing, Loader load)
    : m_load(std::move(load)), m_outline(std::move(outline)), m_hasDrawing(hasDrawing) {
    for (const LayerNode& n : *m_outline)
        collectIds(n, m_ids);
    std::ranges::sort(m_ids);
}

void FrameLayers::keepIn(Loader load, std::shared_ptr<const FrameFileRef> ref) const {
    const std::shared_ptr<FrameStore> store = m_store.lock();
    {
        const std::scoped_lock lock(m_mutex);
        if (!m_outline) {
            FrameLease from = liveNodes();
            if (!from && m_packed)
                from = FrameLease(m_packed, &m_packed->outline);
            if (!from)
                return;
            m_outline = std::make_shared<const FrameNodes>(withoutPixels(*from));
        }
        m_load = std::move(load);
        m_fileRef = std::move(ref);
        m_packed.reset();  // the file is its copy now: the store's packed tiles go once no other frame shares them
        if (store)
            store->letGoFreely(*this);
    }
    if (store)
        store->trim();
}

void FrameLayers::dropFile() const {
    const std::scoped_lock lock(m_mutex);
    if (!m_load || !liveNodes())
        return;
    m_load = nullptr;
    m_outline.reset();
    m_fileRef.reset();
    if (const std::shared_ptr<FrameStore> store = m_store.lock())
        store->packAgain(*this);
}

std::shared_ptr<const FrameFileRef> FrameLayers::fileRef() const {
    const std::scoped_lock lock(m_mutex);
    return m_fileRef;
}

bool FrameLayers::inFile() const {
    const std::scoped_lock lock(m_mutex);
    return m_load != nullptr;
}

FrameLease FrameLayers::outline() const {
    const std::scoped_lock lock(m_mutex);
    if (FrameLease nodes = liveNodes())
        return nodes;
    if (m_packed)
        return {m_packed, &m_packed->outline};
    return m_outline;
}

std::shared_ptr<const PackedFrame> FrameLayers::packedOnly() const {
    const std::scoped_lock lock(m_mutex);
    return liveNodes() ? nullptr : m_packed;
}

FrameLayers::~FrameLayers() {
    if (const std::shared_ptr<FrameStore> store = m_store.lock())
        store->forget(this);
}

FrameLease FrameLayers::liveNodes() const {
    return m_resident ? m_resident : m_live.lock();
}

// Brought back, when nobody holds the layers, from the file that is the frame's copy or else from the store's packed tiles; the
// store then keeps them as the most recently used, and lets go of others past its budget (trim, outside this handle's lock).
FrameLease FrameLayers::read() const {
    const std::shared_ptr<FrameStore> store = m_store.lock();
    FrameLease nodes;
    bool fromFile = false;
    {
        // Before this handle's lock, never after: a save that keeps readers out takes that lock (keepIn).
        const io::FileReading reading;
        const std::scoped_lock lock(m_mutex);
        nodes = liveNodes();
        if (!nodes) {
            bool failed = false;
            if (m_packed && !m_load) {
                nodes = std::make_shared<const FrameNodes>(FrameStore::unpack(*m_packed, store.get(), failed));
            } else {  // its copy is a file
                std::optional<FrameNodes> loaded = m_load ? m_load(*m_outline) : std::nullopt;
                if (!loaded) {
                    // Kept as nothing: the next read tries the file again (moved away and back, say). Meanwhile it shows
                    // without its pixels, and is never saved so. The loader names the file to the user.
                    m_damaged = true;
                    return m_outline;
                }
                m_damaged = false;  // read whole this time
                fromFile = true;
                nodes = std::make_shared<const FrameNodes>(std::move(*loaded));
            }
            m_live = nodes;
            if (failed) {
                // Said once for the frame, not for each tile or read: the user is told once a run (tellReadFailed).
                if (!m_damaged)
                    qWarning() << "An animation frame's tiles could not be read back from the frame store; they show transparent";
                m_damaged = true;
                if (store)
                    store->tellReadFailed();
            }
        }
        if (!store)
            return nodes;
        if (m_resident) {
            store->touch(*this);
        } else {
            m_resident = nodes;
            store->adopt(*this, *nodes, m_packed != nullptr || m_load != nullptr);
        }
    }
    store->trim();
    // A frame read from its file is whole until the store packs it: whoever reads one (the playhead, the read-ahead, export,
    // saving) goes no faster than the store packs them, or playing through a file just opened would keep them all whole. Waited
    // for outside this handle's lock, which packing it takes.
    if (fromFile)
        store->waitForJobsAtMost(FrameStore::kJobsAhead);
    return nodes;
}

FrameLease FrameLayers::peek() const {
    const std::shared_ptr<FrameStore> store = m_store.lock();
    const io::FileReading reading;  // before the lock, as in read()
    const std::scoped_lock lock(m_mutex);
    if (FrameLease nodes = liveNodes())
        return nodes;
    if (m_packed && !m_load) {
        bool failed = false;
        FrameNodes unpacked = FrameStore::unpack(*m_packed, store.get(), failed);
        return failed ? nullptr : std::make_shared<const FrameNodes>(std::move(unpacked));
    }
    std::optional<FrameNodes> loaded = m_load ? m_load(*m_outline) : std::nullopt;
    return loaded ? std::make_shared<const FrameNodes>(std::move(*loaded)) : nullptr;
}

QImage FrameLayers::previewImage() const {
    std::shared_ptr<const FramePreview> preview;
    {
        const std::scoped_lock lock(m_mutex);
        preview = m_preview;
    }
    return preview ? preview->image() : QImage();
}

bool FrameLayers::inMemory() const {
    const std::scoped_lock lock(m_mutex);
    return liveNodes() != nullptr;
}

bool FrameLayers::holds(LayerId id) const {
    return std::ranges::binary_search(m_ids, id);
}

}
