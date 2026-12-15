#pragma once

#include "core/animation/Animation.h"
#include "core/animation/AnimationGif.h"
#include "core/animation/AnimationVideo.h"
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

    // The beat of `animation` the video's first picture goes under.
    int startBeat(const Animation& animation) const;
};

// Where Add Video's dialog puts the video: in the canvas open, or in a new canvas made for it (New from Video), which always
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
    // Percent of the size fitted into the canvas. At 50 % a picture has a quarter of the pixels, scaled up softer; below that a
    // 1080p video's details go, which tracing needs.
    static constexpr int kScales[] = {VideoReference::kFullScale, 75, 50};

    AddVideoDialog(const QString& fileName, const VideoInfo& info, const Animation& animation, const QSize& canvas,
                   QWidget* parent = nullptr, FrameCosts estimate = {}, VideoInto into = VideoInto::ThisCanvas);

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

// Open GIF (File › Open on a GIF of more than one picture): its timing, frame rate and loop, before its pictures become frames.
class OpenGifDialog : public QDialog {
    Q_OBJECT
public:
    OpenGifDialog(const QString& fileName, const GifInfo& info, QWidget* parent = nullptr);
    GifOpenChoice choice() const;
    void setTiming(GifTiming timing);
    QString summary() const;

private:
    void update();

    GifInfo m_info;
    double m_gifRate;
    QButtonGroup* m_timing;
    QLabel* m_timingNote;
    QDoubleSpinBox* m_rate;
    QLabel* m_rateNote;
    QCheckBox* m_loop;
    QLabel* m_summary;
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
