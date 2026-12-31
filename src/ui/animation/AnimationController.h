#pragma once

#include "core/animation/AnimationOps.h"
#include "core/animation/AnimationVideo.h"
#include "core/animation/Composites.h"
#include "core/document/EditError.h"
#include "core/ffmpeg/Ffmpeg.h"
#include "ui/animation/AnimationDialogs.h"
#include "ui/animation/FrameStrip.h"
#include "ui/animation/SoundPlayback.h"

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QTimer>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <vector>
#include <optional>
#include <thread>

class QWidget;

namespace doodlebold {

class CompositesPopup;
class Document;
class TimelinePanel;

// Carries out the timeline's and the menus' animation commands on the current canvas: frames, holds, playback, sound clips,
// Add Video (a video's pictures read with FFmpeg into a cache on disk, a GIF's by Doodlebold's own reader, then made frames of their
// own), New from File and Export Video. The questions go through protected virtuals, so tests can answer without dialogs.
class AnimationController : public QObject {
    Q_OBJECT
public:
    using ToolsSource = std::function<std::optional<FfmpegTools>(bool ask)>;

    AnimationController(TimelinePanel* panel, ToolsSource tools, QWidget* dialogParent, QObject* parent = nullptr);
    ~AnimationController() override;

    void setDocument(Document* doc);
    Document* document() const { return m_doc.data(); }
    TimelinePanel* panel() const { return m_panel; }

    // The frames the commands act on: the timeline's selection while it is shown, else the current frame.
    std::vector<int> targetFrames() const;
    // The same of every track (decided 2026-12-15): what Duplicate, Delete and Hold act on.
    std::vector<animation_ops::FrameCell> targetCells() const;
    // Whether the current canvas has its timeline open; each canvas keeps its own.
    bool timelineShown() const;
    void setTimelineShown(bool shown);
    void setTimelineShown(Document* doc, bool shown);

    void newFrame();
    void addFrames();  // Add Multiple …: as many empty frames as asked for after the current one, one undo step
    void duplicateFrames(bool selection = true);
    void repeatFrames();  // Repeat …: the selected frames of every track, copied as many times as asked for, one undo step
    void deleteFrames(bool selection = true);
    // Composites (CompositeCommands.cpp): one of the selected frames, and what the block's menu, the timeline's top bar
    // and the Composites popup ask for.
    void makeComposite();
    void newComposite();
    void openComposite(int id, int beat = 0);
    void closeComposite();
    void breakApart(int block);
    void showComposites(bool shown);
    CompositesPopup* compositesPopup();  // made the first time it is asked for
    // The composite whose block refuses to be drawn on at the playhead, and the beat of it shown there; id 0 if none does.
    struct ShownComposite {
        int id = 0;
        int beat = 0;
        QString name;
    };
    ShownComposite shownComposite() const;
    void changeHold(int delta);
    void addTrack();
    void deleteTrack(int track);
    void clearTrack(int track);
    void setTrackHidden(int track, bool hidden);
    void setHold(int hold);
    void setHoldAlways(bool always);
    void setLoop(bool loop);
    void setSoundStart(int id, double seconds);
    void setSoundEnd(int id, double seconds);
    void setTrackLocked(int track, bool locked);
    void clearFrames();
    void deleteSelected();
    // Ctrl+C, Ctrl+X and Ctrl+V while frames are chosen in the timeline: the selected frames of a drawn track are kept here (for
    // this canvas or another of its size); Ctrl+V puts copies after the last selected frame. Cut and Paste are one undo step
    // each.
    void copyFrames();
    void cutFrames();
    void pasteFrames();
    bool keepOnlyThisFrame();
    void previousFrame();
    void nextFrame();
    void togglePlay();
    void stop();
    bool isPlaying() const { return m_playTimer.isActive(); }
    const std::vector<int>& playingSounds() const;  // the clips playback is playing
    const SoundPlayback& soundPlayback() const { return *m_sound; }
    SoundPlayback& soundPlayback() { return *m_sound; }
    bool addSound();
    bool addSoundFile(const QString& file, const QByteArray& bytes, double seconds);
    bool addVideo();
    bool addVideoFile(Document* doc, const QString& file, VideoInto into = VideoInto::ThisCanvas);
    bool readVideoPictures(const VideoFrames& pictures, const FfmpegTools& tools, const QString& file);
    void putInOlderVideo(Document* doc);
    // File › New from File…: a video or a GIF chosen, then the Add Video dialog, as a new canvas.
    bool newFromFile();
    // New from File on `file`, as File › Open does for a GIF of more than one picture: false if it wasn't opened (cancelled or
    // unreadable, which is said).
    bool newFromFile(const QString& file);
    bool exportVideo();
    // File › Export › GIF (.gif)…: Export GIF's dialog, where to write it, then FFmpeg with a progress bar and Cancel.
    bool exportGif();
    void showOnionSettings();

    // A clip's waveform once FFmpeg has decoded it (it starts decoding the first time it is asked); nullptr until then.
    const SoundPeaks* soundPeaks(const SoundClip& clip);
    // FFmpeg has just been set up: the clips that waited for it are decoded now, not only from the next Play.
    void ffmpegSetUp();
    void waitForPeaks();  // for tests: until every clip asked for is decoded

signals:
    void message(const QString& text);
    void refused(const QString& why);
    void timelineShownChanged(bool shown);
    void playingChanged(bool playing);
    // Play has started and a sound it reaches is silent, as FFmpeg isn't set up. Once for each canvas while it is open.
    void soundSilent();
    void documentCreated(doodlebold::Document* doc);

protected:
    virtual bool confirmKeepOnly(int frameCount, int currentFrame);
    virtual QString askVideoFile();
    // The dialog, with the estimate of what the frames will take on disk read from the video's own pictures (`tools`).
    // The same dialog for a GIF, with the estimate read from its own pictures (no FFmpeg).
    virtual std::optional<AddVideoChoice> askAddGif(const QString& file, const GifInfo& info, const Animation& animation,
                                                    const QSize& canvas, VideoInto into);
    virtual std::optional<AddVideoChoice> askAddVideo(const QString& file, const VideoInfo& info, const FfmpegTools& tools,
                                                      const Document& doc, VideoInto into);
    virtual QString askSoundFile();
    virtual QString askExportPath(const QString& suggested);
    virtual std::optional<GifExportSettings> askExportGif(const Document& doc);
    virtual QString askGifPath(const QString& suggested);
    virtual void showError(const QString& title, const QString& text);
    virtual std::optional<int> askFrameCount();
    virtual std::optional<int> askRepeatTimes(int frames, int tracks);
    virtual std::optional<int> askRepeatComposite(int beats, int now);
    virtual bool confirmDeleteComposites(const animation_ops::CompositeDeletion& deletion);
    virtual QColor askColour(const QColor& now, const QString& title);  // Custom …; an invalid one: cancelled
    virtual std::optional<TimelineView> askOnionSkin(const TimelineView& now);

private:
    template <typename T> void report(const T& result) {
        if (!result && result.error() != EditError::NoChange)
            emit refused(describe(result.error()));
    }
    void connectComposites();
    void repeatBlock(animation_ops::FrameCell cell);
    void keepCopied(animation_ops::CopiedFrames copied);
    void colourComposites(const std::vector<int>& ids, int which);
    void colourTrack(int track, int which);
    void copyComposites(const std::vector<int>& ids);
    void pasteComposites();
    void duplicateComposites(const std::vector<int>& ids);
    void deleteComposites(const std::vector<int>& ids);
    QStringList keptBecause(const animation_ops::CompositeDeletion& deletion) const;
    std::optional<FrameStrip::CompositeDrop> compositeDropAt(const QPoint& globalPos) const;
    void dropComposites(const std::vector<int>& ids, const QPoint& globalPos);
    std::optional<GifInfo> readGif(const QString& file, const QString& title);
    bool newFromGif(const QString& file);
    // A GIF's pictures as the frames of a track of their own, as Add Video makes a video's (Doodlebold's GIF reader, no FFmpeg).
    bool putInGif(Document* doc, const QString& file, const GifInfo& info, const AddVideoChoice& choice, VideoInto into);
    void playTick();
    void playTo(int beat);
    void syncSound();
    void forget(Document* doc);
    std::shared_ptr<const DecodedSound> decodedSound(const SoundClip& clip);
    void retryWithFfmpeg();
    void tellOfSilentSound(const std::vector<SoundClip>& heard);

    TimelinePanel* m_panel;
    ToolsSource m_tools;
    QPointer<QWidget> m_parent;
    QPointer<Document> m_doc;
    // What was copied last, frames or composites; the other is empty.
    animation_ops::CopiedFrames m_copiedFrames;
    animation_ops::CopiedComposites m_copiedComposites;
    QPointer<CompositesPopup> m_popup;

    QTimer m_playTimer;
    QElapsedTimer m_playClock;
    int m_playStartBeat = 0;
    int m_beat = 0;
    std::unique_ptr<SoundPlayback> m_sound;
    QTimer m_prepareTimer;  // the clips are made ready to play a moment after they change, not at Play

    std::vector<QMetaObject::Connection> m_docConnections;
    std::set<Document*> m_known;  // documents whose end is watched
    // By a clip's bytes; nullptr: decoding, or unreadable.
    std::map<std::shared_ptr<const QByteArray>, std::shared_ptr<const DecodedSound>> m_sounds;
    std::set<std::shared_ptr<const QByteArray>> m_withoutFfmpeg;  // of those, the ones asked for while FFmpeg wasn't set up
    std::set<const Document*> m_toldSilent;  // the canvases soundSilent() was said for
    std::vector<std::thread> m_measurers;
    int m_measuring = 0;
};

}
