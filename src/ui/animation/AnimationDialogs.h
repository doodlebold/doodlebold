#pragma once

#include "core/animation/Animation.h"
#include "core/animation/AnimationGif.h"
#include "core/animation/AnimationVideo.h"
#include "core/animation/Composites.h"
#include "ui/Theme.h"

#include <QDialog>
#include <QFutureWatcher>

#include <functional>
#include <optional>
#include <vector>

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QHBoxLayout;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QRadioButton;
class QSlider;
class QSpinBox;
class QTimeEdit;

namespace doodlebold {

class ValueBar;

// Where Add Video puts the video's first picture: under the first frame, after the animation's last beat, or under a frame chosen.
enum class VideoAt {
    AnimationStart,
    AnimationEnd,
    Frame
};

// What Add Video … settles.
struct AddVideoChoice {
    // Percent: the opacity Add Video starts at, the pictures at full strength as an ordinary layer is made (decided 2026-12-14;
    // it was 40).
    static constexpr int kDefaultOpacity = 100;

    bool follow = true;       // Match my animation to the video: the animation takes `fps`, its frames grow to the video's length
    double fps = 12.0;
    VideoAt at = VideoAt::Frame;
    int atFrame = 0;          // with VideoAt::Frame, the frame its first picture goes under, from 0
    // Splice: the part of the video added, from `start` to `end` seconds into it. Not spliced: the whole video.
    bool spliced = false;
    double start = 0.0;
    double end = 0.0;
    int opacity = kDefaultOpacity;
    bool keepSound = true;
    bool lossless = false;
    int scale = VideoReference::kFullScale;    // VideoReference::scale, percent
    bool loop = true;         // a GIF's new canvas: whether it plays in a loop, at first as the GIF does

    // The beat of `animation` the video's first picture goes under.
    int startBeat(const Animation& animation) const;
};

// Where Add Video's dialog puts the video: in the canvas open, or in a new canvas made for it (New from File), which always
// matches the video's timing and has no frames to choose from.
enum class VideoInto {
    ThisCanvas,
    NewCanvas
};

// Add Video …: how the video lines up with the frames, its rate, how many of its pictures are taken and at what size, where it
// goes, its opacity, whether its sound becomes a sound clip, and how its pictures are cached; with what the frames are
// estimated to take on disk.
class AddVideoDialog : public QDialog {
    Q_OBJECT
public:
    static constexpr double kRates[] = {12.0, 15.0, 16.0, 24.0};
    // A GIF's, as the approved round 4 mock offers them: 16 left out, so "GIF's own N", longer than "Source N", fits the row.
    static constexpr double kGifRates[] = {12.0, 15.0, 24.0};
    // Percent of the size fitted into the canvas. At 50 % a picture has a quarter of the pixels, scaled up softer; below that a
    // 1080p video's details go, which tracing needs.
    static constexpr int kScales[] = {VideoReference::kFullScale, 75, 50};

    // `gif`: the file is a GIF, read by Doodlebold's own reader: its rate is "GIF's own", and it has no sound, no splice and no
    // cache; a new canvas of it has a Loop row and no Opacity.
    AddVideoDialog(const QString& fileName, const VideoInfo& info, const Animation& animation, const QSize& canvas,
                   QWidget* parent = nullptr, FrameCosts estimate = {}, VideoInto into = VideoInto::ThisCanvas,
                   const GifInfo* gif = nullptr);

    AddVideoChoice choice() const;
    void setFollow(bool follow);
    void setRate(double fps);  // one of the buttons, the source's rate, or a custom one
    int pictureCount() const;  // at the chosen rate
    QString summary() const;
    // Works out the estimate with `estimate` on a thread of Qt's pool and shows it when it comes: the dialog opens at once, and the
    // estimate (FFmpeg reading a few pictures, then packing them: 1.8 s for a 1080p video) follows. None: none is shown.
    void estimateWith(std::function<std::optional<FrameCosts>()> estimate);
    bool estimating() const;

private:
    // px: its width, as its least width was before it was fixed; room for the video's name and the choices on a line.
    static constexpr Theme::Px kAddVideoWidth{600};  // component metric: the dialog's fixed width
    void fitHeight();
    void reserveSummaryHeight();
    QString framesText(int frames, double fps, int skipped, int leastHold, int mostHold, bool fitted) const;
    QString estimateSentence(const QString& whileWorking, const QString& inFile) const;
    void update();
    double pickedRate() const;     // the rate the rate row shows
    void showRate(double fps);     // checks its button, or Custom at it, without update()
    void matchOrFit(bool fit);
    void keepSpliceInOrder();
    QString estimateText() const;
    struct Choice {
        QString text;
        int value;
        QString explanation;  // its tip
    };
    QButtonGroup* choiceRow(const QString& name, const std::vector<Choice>& choices, QHBoxLayout* row);

    VideoInfo m_info;
    std::optional<GifInfo> m_gif;
    bool m_newCanvas;
    FrameCosts m_estimate;  // estimateFrameCosts at each of kScales; empty, no estimate is shown
    QFutureWatcher<FrameCosts>* m_estimating = nullptr;
    int m_frames;
    double m_fps;
    int m_currentFrame;
    double m_matchRate = 0.0;  // the rate picked for Match, shown again when Fit is left
    QRadioButton* m_follow;
    QRadioButton* m_keep;
    QButtonGroup* m_rates;
    QPushButton* m_source;
    QPushButton* m_custom;
    QDoubleSpinBox* m_customRate;
    QButtonGroup* m_scales;
    QComboBox* m_addAt;
    QSpinBox* m_addAtFrame;  // with Frame chosen in m_addAt: the frame, from 1
    QLabel* m_addAtOf;       // "of N" beside it
    QTimeEdit* m_spliceStart;
    QTimeEdit* m_spliceEnd;
    int m_lengthMs;       // the video's length, as the Splice fields count it
    int m_leastSpliceMs;  // the least part Splice takes
    QSlider* m_opacity;
    QLabel* m_opacityText;
    QCheckBox* m_sound;
    QCheckBox* m_loop = nullptr;  // a GIF's new canvas only
    QPushButton* m_jpeg;
    QPushButton* m_lossless;
    QLabel* m_summary;
};

// Onion Skin (⋯ › Onion Skin Settings …): how many frames before and after the current one show faintly, and how strongly.
class OnionSkinDialog : public QDialog {
    Q_OBJECT
public:
    // The most frames either side an onion skin shows, as Timeline Settings offered.
    static constexpr int kMostFrames = 5;

    explicit OnionSkinDialog(const TimelineView& view, QWidget* parent = nullptr);
    TimelineView view() const;

private:
    QSpinBox* m_before;
    QSpinBox* m_after;
    ValueBar* m_strength;
    TimelineView m_view;
};

// Add Multiple Frames (the Frame menu's Add Multiple …): how many empty frames go after the frame you're on.
class AddFramesDialog : public QDialog {
    Q_OBJECT
public:
    // Frames the field starts at: the approved mock's 4.
    static constexpr int kDefaultCount = 4;
    // The most one Add Multiple adds: three digits, about 40 s at 24 fps, more than a scene's worth of drawings.
    static constexpr int kMostCount = 999;

    explicit AddFramesDialog(QWidget* parent = nullptr);
    int count() const;

private:
    QSpinBox* m_count;
};

// Repeat Frames (the Frame menu's Repeat …): how many times the selected frames play, the selection itself the first of them.
class RepeatFramesDialog : public QDialog {
    Q_OBJECT
public:
    // Times the field starts at: the approved mock's 3.
    static constexpr int kDefaultTimes = 3;
    static constexpr int kFewestTimes = 2;  // once is the selection as it is
    // The most times one Repeat takes: three digits, as Add Multiple's, so a loop of 4 frames at 24 fps can fill 2 min 46 s. The
    // layers a file holds stop longer selections sooner (animation_ops::repeatFrames).
    static constexpr int kMostTimes = 999;

    // `frames`: how many are selected, over all of `tracks` tracks.
    RepeatFramesDialog(int frames, int tracks, QWidget* parent = nullptr);
    int times() const;

private:
    QString addedText(int times) const;

    int m_frames;
    int m_tracks;
    QSpinBox* m_times;
};

// Repeat Composite (a block's Repeat …): how many times it plays its composite of `beats` frames; `now`, how often it does.
class RepeatCompositeDialog : public QDialog {
    Q_OBJECT
public:
    RepeatCompositeDialog(int beats, int now, QWidget* parent = nullptr);
    int times() const;

private:
    QSpinBox* m_times;
};

// Delete Composite, asked where any that go are played: on which tracks, and which of those are left with nothing.
class DeleteCompositesDialog : public QDialog {
    Q_OBJECT
public:
    DeleteCompositesDialog(const animation_ops::CompositeDeletion& deletion, const Animation& animation, QWidget* parent = nullptr);

private:
    static constexpr Theme::Px kDeleteWidth{348};  // component metric: the dialog's width, the approved mock's
    static constexpr int kNameShare = 4;  // a composite's name takes at most this part of it in a row, so its track has room too
    QWidget* usesList(const animation_ops::CompositeDeletion& deletion, const Animation& animation, bool several);
};

// Export GIF (File › Export › GIF (.gif)…): which beats, at what rate and size, how it loops, dithered or not, on its paper or
// clear; with a rough estimate of the file's size (estimateGifBytes).
class ExportGifDialog : public QDialog {
    Q_OBJECT
public:
    ExportGifDialog(const Animation& animation, const QSize& canvas, QWidget* parent = nullptr);
    GifExportSettings settings() const;
    QString summary() const;

private:
    void update();
    double pickedRate() const;

    Animation m_animation;
    QSize m_canvas;
    QButtonGroup* m_frames;
    QButtonGroup* m_rates;
    QPushButton* m_customRateButton;
    QDoubleSpinBox* m_customRate;
    QButtonGroup* m_scales;
    QButtonGroup* m_loops;
    QSpinBox* m_times;
    QCheckBox* m_dither;
    QCheckBox* m_transparent;
    QLabel* m_summary;
};

// "Delete the other 3 frames and keep frame 03 as an ordinary picture?"
QString keepOnlyQuestion(int frameCount, int currentFrame);
QString keepOnlyButtonText(int currentFrame);

}
