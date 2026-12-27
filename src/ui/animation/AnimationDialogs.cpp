#include "ui/animation/AnimationDialogs.h"

#include "ui/Components.h"
#include "ui/Theme.h"
#include "ui/ValueBar.h"
#include "ui/animation/CompositeInk.h"

#include <QButtonGroup>
#include <QCoreApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QFontMetrics>
#include <QLabel>
#include <QPainter>
#include <QPromise>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QSlider>
#include <QSpinBox>
#include <QThreadPool>
#include <QTime>
#include <QTimeEdit>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <span>
#include <utility>

namespace doodlebold {

namespace {

QPushButton* choiceButton(const QString& text, const QString& name, QWidget* parent) {
    auto* b = new QPushButton(text, parent);
    b->setObjectName(name);
    b->setCheckable(true);
    b->setAutoDefault(false);
    b->setFocusPolicy(Qt::TabFocus);
    return b;
}

QString rateText(double fps) {
    return std::abs(fps - std::round(fps)) < 1e-6 ? QString::number(std::lround(fps)) : QString::number(fps, 'f', 3);
}

QString frameNumber(int frame) {
    return QStringLiteral("%1").arg(frame + 1, 2, 10, QLatin1Char('0'));
}

// The Splice fields' format: hours, minutes, seconds and milliseconds, as video editors show a time.
const QString kSpliceFormat = QStringLiteral("hh:mm:ss:zzz");
constexpr double kMsPerSecond = 1000.0;

QTime timeOfMs(int ms) {
    return QTime::fromMSecsSinceStartOfDay(ms);
}

// ms: the longest video length the Splice fields hold, the last millisecond of their day (a QTime wraps at 24 hours). ffprobe's
// length is the file's claim: a longer one is shown as this, and would wrap an int's milliseconds past 24.8 days.
constexpr int kLongestSpliceMs = 24 * 60 * 60 * 1000 - 1;

// As long as the estimate it stands for, so the dialog, fitted to its text, keeps its height when the estimate comes (on 1366 × 768
// at 150 % it takes 694 px of the 720).
QString workingOutText() {
    return QCoreApplication::translate("AddVideoDialog", "Working out the disk space the frames will take while you work, until the "
                                                         "canvas is saved, and in its saved file …");
}

// Bytes: a size with as many characters as any the estimate shows ("1,023.9 GiB": four digits, a separator and a decimal), for the
// summary's least height.
constexpr qint64 kLongestSizeBytes = 1023LL * 1024 * 1024 * 1024 + 900LL * 1024 * 1024 * 1024 / 1000;

// A row's widgets kept (the dialog's choices read them) but not shown: the row isn't added.
void hideRow(QLayout* row) {
    for (int i = 0; i < row->count(); ++i)
        if (QWidget* w = row->itemAt(i)->widget())
            w->hide();
    delete row;
}

}

int AddVideoChoice::startBeat(const Animation& animation) const {
    switch (at) {
    case VideoAt::AnimationStart: return 0;
    case VideoAt::AnimationEnd: return animation.totalBeats();
    case VideoAt::Frame: return animation.startBeat(atFrame);
    }
    return 0;
}

AddVideoDialog::AddVideoDialog(const QString& fileName, const VideoInfo& info, const Animation& animation, const QSize& canvas,
                               QWidget* parent, FrameCosts estimate, VideoInto into, const GifInfo* gif)
    : QDialog(parent), m_info(info), m_gif(gif ? std::optional(*gif) : std::nullopt), m_newCanvas(into == VideoInto::NewCanvas),
      m_estimate(std::move(estimate)), m_frames(animation.frameCount()), m_fps(animation.fps), m_currentFrame(animation.currentFrame()) {
    setObjectName(QStringLiteral("addVideoDialog"));
    const bool newCanvas = m_newCanvas;
    const QString name = newCanvas ? tr("New from File") : tr("Add Video");  // the command it was opened by
    setWindowTitle(name);
    auto* layout = new QVBoxLayout(this);
    layout->setSpacing(Theme::comfortable::kSectionGap);

    auto* title = new QLabel(name, this);
    title->setFont(Theme::font(Theme::TextRole::Title));
    const QString sound = info.hasSound ? tr("with sound") : tr("no sound");
    const QString loops = !gif                  ? QString()
                          : gif->loopCount < 0  ? tr("loops forever")
                          : gif->loopCount == 0 ? tr("plays once")
                                                : tr("plays %n times", nullptr, gif->loopCount + 1);  // n repeats after the first
    auto* about = new QLabel(gif ? tr("<b>%1</b> · %2 × %3 · %n pictures · %4 s · %5 fps · %6", nullptr, gif->pictureCount())
                                       .arg(fileName.toHtmlEscaped())
                                       .arg(info.size.width())
                                       .arg(info.size.height())
                                       .arg(info.seconds, 0, 'f', 1)
                                       .arg(rateText(info.fps), loops)
                                 : tr("<b>%1</b> · %2 × %3 · %4 s · %5 fps · %6.")
                                       .arg(fileName.toHtmlEscaped())
                                       .arg(info.size.width())
                                       .arg(info.size.height())
                                       .arg(info.seconds, 0, 'f', 1)
                                       .arg(rateText(info.fps), sound),
                             this);
    about->setObjectName(QStringLiteral("videoAbout"));
    about->setWordWrap(true);
    layout->addWidget(title);
    layout->addWidget(about);

    auto* form = new QGridLayout;
    Theme::spaceFields(form);
    int row = 0;
    const auto addRow = [&](const QString& label, QLayout* content) {
        auto* l = new QLabel(label, this);
        form->addWidget(l, row, 0, Qt::AlignTop | Qt::AlignLeft);
        form->addLayout(content, row, 1);
        ++row;
    };

    m_follow = new QRadioButton(tr("Match my animation to the video"), this);
    m_follow->setObjectName(QStringLiteral("videoFollow"));
    m_keep = new QRadioButton(tr("Fit the video to my animation"), this);
    m_keep->setObjectName(QStringLiteral("videoKeepTiming"));
    // What each choice does is in its tip, so the dialog fits a small screen at a large UI size (1366 × 768 at 150 %).
    m_follow->setToolTip(components::tipHtml(
        m_follow->text(), {},
        tr("Your animation switches to the frame rate below, and the current drawing track grows to the video's length, a frame "
           "for each of its pictures. Your %n frames keep their places.",
           nullptr, m_frames)));
    m_keep->setToolTip(components::tipHtml(
        m_keep->text(), {},
        tr("Your animation keeps its %1 fps and its %n frames. The video is sampled at that rate, so it still plays at its real "
           "speed.",
           nullptr, m_frames)
            .arg(rateText(m_fps))));
    // A new canvas has no timing of its own to keep: it always matches the video.
    if (newCanvas) {
        m_follow->hide();
        m_keep->hide();
    } else {
        // Side by side, not stacked: a row less, for Splice's on a small screen at a large UI size (1280 × 720 at 150 %).
        auto* timing = new QHBoxLayout;
        timing->setSpacing(Theme::comfortable::kControlGap);
        timing->addWidget(m_follow);
        timing->addWidget(m_keep);
        timing->addStretch(1);
        addRow(tr("Timing"), timing);
    }

    m_rates = new QButtonGroup(this);
    auto* rates = new QHBoxLayout;
    rates->setSpacing(Theme::kSpace1);  // the rates are one segmented choice, closer than separate controls
    int id = 0;
    const std::span<const double> offered = gif ? std::span<const double>(kGifRates) : std::span<const double>(kRates);
    for (double fps : offered) {
        auto* b = choiceButton(rateText(fps), QStringLiteral("videoRate%1").arg(rateText(fps)), this);
        b->setProperty("fps", fps);
        m_rates->addButton(b, id++);
        rates->addWidget(b);
    }
    // The video's own rate, within the timeline's: New from Video starts at it, so a 120 fps video's is 60, or its pictures would
    // be read at 120 a second for a timeline that plays 60, at half speed.
    const double sourceRate = std::clamp(info.fps, Animation::kMinFps, Animation::kMaxFps);
    m_source = choiceButton(gif ? tr("GIF's own %1").arg(rateText(sourceRate)) : tr("Source %1").arg(rateText(sourceRate)),
                            QStringLiteral("videoRateSource"), this);
    m_source->setProperty("fps", sourceRate);
    if (sourceRate != info.fps)
        m_source->setToolTip(components::tipHtml(m_source->text(), {},
                                                 tr("The video's own rate is %1 fps; a timeline plays at most %2.")
                                                     .arg(rateText(info.fps), rateText(Animation::kMaxFps))));
    m_rates->addButton(m_source, id++);
    rates->addWidget(m_source);
    m_custom = choiceButton(tr("Custom"), QStringLiteral("videoRateCustom"), this);
    m_rates->addButton(m_custom, id++);
    rates->addWidget(m_custom);
    m_customRate = new QDoubleSpinBox(this);
    m_customRate->setObjectName(QStringLiteral("videoCustomRate"));
    m_customRate->setRange(Animation::kMinFps, Animation::kMaxFps);
    m_customRate->setDecimals(3);
    m_customRate->setSuffix(tr(" fps"));
    m_customRate->setValue(std::clamp(info.fps, Animation::kMinFps, Animation::kMaxFps));
    rates->addWidget(m_customRate);
    rates->addStretch(1);
    addRow(tr("Frame rate"), rates);

    // Add at: the animation's start or end, or a frame typed in, the one you're on at first.
    m_addAt = new QComboBox(this);
    m_addAt->setObjectName(QStringLiteral("videoAddAt"));
    m_addAt->addItem(tr("Animation Start"), int(VideoAt::AnimationStart));
    m_addAt->addItem(tr("Animation End"), int(VideoAt::AnimationEnd));
    m_addAt->addItem(tr("Frame"), int(VideoAt::Frame));
    m_addAt->setCurrentIndex(m_addAt->findData(int(VideoAt::Frame)));
    m_addAt->setToolTip(components::tipHtml(tr("Add at"), {},
                                            tr("Where the video's first picture goes: under the first frame, after "
                                               "the last, or under the frame you pick.")));
    m_addAtFrame = new QSpinBox(this);
    m_addAtFrame->setObjectName(QStringLiteral("videoAddAtFrame"));
    m_addAtFrame->setRange(1, m_frames);
    m_addAtFrame->setValue(std::clamp(m_currentFrame + 1, 1, m_frames));
    m_addAtOf = components::mutedLabel(tr("of %1").arg(m_frames), this);
    m_addAtOf->setWordWrap(false);
    m_addAtOf->setObjectName(QStringLiteral("videoAddAtOf"));
    if (newCanvas) {
        m_addAt->setCurrentIndex(m_addAt->findData(int(VideoAt::AnimationStart)));  // a new canvas has nothing before it
        for (QWidget* w : {static_cast<QWidget*>(m_addAt), static_cast<QWidget*>(m_addAtFrame), static_cast<QWidget*>(m_addAtOf)})
            w->hide();
    } else {
        auto* addAtRow = new QHBoxLayout;
        addAtRow->setSpacing(Theme::comfortable::kControlGap);
        addAtRow->addWidget(m_addAt);
        auto* frame = new QHBoxLayout;
        frame->setSpacing(Theme::comfortable::kLabelGap);  // "of N" is the frame field's own label
        frame->addWidget(m_addAtFrame);
        frame->addWidget(m_addAtOf);
        addAtRow->addLayout(frame);
        addAtRow->addStretch(1);
        addRow(tr("Add at"), addAtRow);
    }

    // Splice: the whole video unless a part is picked. The least part is one of the video's own pictures, so FFmpeg has one to
    // read whatever the rate picked.
    m_lengthMs = int(std::lround(std::min(info.seconds * kMsPerSecond, double(kLongestSpliceMs))));
    m_leastSpliceMs = std::min(m_lengthMs, int(std::ceil(kMsPerSecond / std::max(info.fps, Animation::kMinFps))));
    const auto spliceField = [&](const char* name, int ms, const QString& tip) {
        auto* field = new QTimeEdit(this);
        field->setObjectName(QString::fromLatin1(name));
        field->setDisplayFormat(kSpliceFormat);
        field->setTimeRange(timeOfMs(0), timeOfMs(m_lengthMs));
        field->setTime(timeOfMs(ms));
        field->setToolTip(components::tipHtml(tr("Splice"), {}, tip));
        return field;
    };
    m_spliceStart = spliceField("videoSpliceStart", 0, tr("Where the part of the video to add starts, in hours, minutes, seconds and "
                                                          "milliseconds. The sound is cut to the same part."));
    m_spliceEnd = spliceField("videoSpliceEnd", m_lengthMs, tr("Where the part of the video to add ends. At first, the whole video."));
    keepSpliceInOrder();
    auto* spliceRow = new QHBoxLayout;
    spliceRow->setSpacing(Theme::comfortable::kLabelGap);  // "to" is a label between the times
    spliceRow->addWidget(m_spliceStart);
    spliceRow->addWidget(new QLabel(tr("to"), this));
    spliceRow->addWidget(m_spliceEnd);
    spliceRow->addStretch(1);
    // A GIF is taken whole (its pictures aren't cut by time): no Splice, no Sound, no Frame cache.
    if (gif)
        hideRow(spliceRow);
    else
        addRow(tr("Splice"), spliceRow);

    const QSize fit = fittedSize(info.size, canvas);
    const QString fitted = fit == info.size ? tr("The video's own size; the canvas keeps its size.")
                                            : tr("Fitted into the canvas (%1 × %2). The canvas keeps its size.").arg(fit.width()).arg(fit.height());
    std::vector<Choice> scales;
    for (const int scale : kScales)
        scales.push_back({QStringLiteral("%1%").arg(scale), scale,
                          scale == VideoReference::kFullScale
                              ? fitted
                              : fitted + QLatin1Char(' ') +
                                    tr("Read at %1 % of that and scaled up to fill it: softer, and smaller on disk.").arg(scale)});
    auto* sizes = new QHBoxLayout;
    sizes->setSpacing(Theme::kSpace1);  // one segmented choice, as the rates
    m_scales = choiceRow(QStringLiteral("videoScale"), scales, sizes);
    sizes->addStretch(1);
    addRow(tr("Size"), sizes);

    m_opacity = new QSlider(Qt::Horizontal, this);
    m_opacity->setObjectName(QStringLiteral("videoOpacity"));
    m_opacity->setRange(0, 100);
    m_opacity->setValue(AddVideoChoice::kDefaultOpacity);
    constexpr Theme::Px kOpacityWidth{220};  // px (component metric)
    m_opacity->setFixedWidth(kOpacityWidth);
    m_opacityText = new QLabel(this);
    auto* opacityRow = new QHBoxLayout;
    opacityRow->addWidget(m_opacity);
    opacityRow->addWidget(m_opacityText);
    opacityRow->addStretch(1);
    if (gif && newCanvas)
        hideRow(opacityRow);  // a new canvas of a GIF shows it as it is
    else
        addRow(tr("Opacity"), opacityRow);

    m_sound = new QCheckBox(tr("Keep the video's sound as a sound lane"), this);
    m_sound->setObjectName(QStringLiteral("videoKeepSound"));
    m_sound->setChecked(info.hasSound);
    m_sound->setEnabled(info.hasSound);
    auto* soundRow = new QHBoxLayout;
    soundRow->addWidget(m_sound);
    if (gif)
        hideRow(soundRow);
    else
        addRow(tr("Sound"), soundRow);
    if (gif && newCanvas) {
        m_loop = new QCheckBox(gif->loops() ? tr("Play in a loop, as the GIF does") : tr("Play in a loop"), this);
        m_loop->setObjectName(QStringLiteral("videoLoop"));
        m_loop->setChecked(gif->loops());
        auto* loopRow = new QHBoxLayout;
        loopRow->addWidget(m_loop);
        addRow(tr("Loop"), loopRow);
    }

    m_jpeg = choiceButton(tr("JPEG"), QStringLiteral("videoCacheJpeg"), this);
    m_lossless = choiceButton(tr("Lossless"), QStringLiteral("videoCacheLossless"), this);
    // Said in the summary until Splice's row left no room for it on a small screen at a large UI size (1280 × 720 at 150 %).
    for (QPushButton* b : {m_jpeg, m_lossless})
        b->setToolTip(components::tipHtml(b->text(), {},
                                          tr("The frames are cached on disk and only those near the one you draw on are kept in "
                                             "memory. The video file is not changed.")));
    auto* cache = new QButtonGroup(this);
    cache->addButton(m_jpeg);
    cache->addButton(m_lossless);
    m_jpeg->setChecked(true);
    auto* cacheRow = new QHBoxLayout;
    cacheRow->addWidget(m_jpeg);
    cacheRow->addWidget(m_lossless);
    cacheRow->addStretch(1);
    if (gif)
        hideRow(cacheRow);
    else
        addRow(tr("Frame cache"), cacheRow);
    layout->addLayout(form);

    m_summary = new QLabel(this);
    m_summary->setObjectName(QStringLiteral("videoSummary"));
    m_summary->setWordWrap(true);
    layout->addWidget(m_summary);

    auto* buttons = new QDialogButtonBox(this);
    QPushButton* add = buttons->addButton(newCanvas ? tr("Create") : tr("Add Video"), QDialogButtonBox::AcceptRole);
    add->setObjectName(QStringLiteral("addVideoButton"));
    add->setDefault(true);
    buttons->addButton(QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    m_follow->setChecked(true);
    if (newCanvas)
        m_source->setChecked(true);  // the video's own rate, even where a button of the same rate comes first
    else
        showRate(m_fps);
    connect(m_keep, &QAbstractButton::toggled, this, &AddVideoDialog::matchOrFit);
    for (QTimeEdit* field : {m_spliceStart, m_spliceEnd})
        connect(field, &QTimeEdit::timeChanged, this, [this] {
            keepSpliceInOrder();
            update();
        });
    connect(m_rates, &QButtonGroup::idClicked, this, &AddVideoDialog::update);
    connect(m_customRate, &QDoubleSpinBox::valueChanged, this, &AddVideoDialog::update);
    connect(m_opacity, &QSlider::valueChanged, this, &AddVideoDialog::update);
    connect(m_addAt, &QComboBox::currentIndexChanged, this, &AddVideoDialog::update);  // the frame field shows only for Frame
    connect(m_lossless, &QAbstractButton::toggled, this, &AddVideoDialog::update);  // the estimate is for the pictures cached
    // Not to be stretched (feedback: "it should not be able to be stretched"): its width fixed, its height its contents' at that
    // width. The summary keeps the height of its longest text, so the dialog never changes size as choices change (round 4).
    setFixedWidth(kAddVideoWidth);
    reserveSummaryHeight();
    update();
}

// A segmented choice of `choices`, the first chosen, each button named `name` and its value with its explanation as its tip; the
// group's ids are the values.
QButtonGroup* AddVideoDialog::choiceRow(const QString& name, const std::vector<Choice>& choices, QHBoxLayout* row) {
    auto* group = new QButtonGroup(this);
    for (const auto& [text, value, explanation] : choices) {
        QPushButton* b = choiceButton(text, name + QString::number(value), this);
        b->setToolTip(components::tipHtml(text, {}, explanation));
        group->addButton(b, value);
        row->addWidget(b);
    }
    group->buttons().constFirst()->setChecked(true);
    connect(group, &QButtonGroup::idClicked, this, &AddVideoDialog::update);
    return group;
}

void AddVideoDialog::fitHeight() {
    ensurePolished();  // the style sheet's control heights first, or the height is measured short
    setFixedHeight(layout()->totalHeightForWidth(kAddVideoWidth));
}

// `frames` at `fps` and how they are read: for a GIF, how long its frames are held where some are held, its length, and the
// `skipped` pictures no frame shows.
QString AddVideoDialog::framesText(int frames, double fps, int skipped, int leastHold, int mostHold, bool fitted) const {
    QString text;
    if (m_gif) {
        text = tr("<b>%n frames</b> at %1 fps", nullptr, frames).arg(rateText(fps));
        if (mostHold > 1)
            text += leastHold == mostHold ? tr(", held %n beats each", nullptr, mostHold) : tr(", held %1 to %2 beats").arg(leastHold).arg(mostHold);
        text += tr(", %1 s as the GIF plays").arg(QString::number(m_info.seconds, 'f', 1));
        text += skipped > 0 ? tr("; %n of its %1 pictures are skipped.", nullptr, skipped).arg(m_gif->pictureCount()) : tr(".");
    } else {
        text = tr("<b>%n frames</b> at %1 fps.", nullptr, frames).arg(rateText(fps));
    }
    if (fitted)
        text += QLatin1Char(' ') + (m_gif ? tr("The GIF is sampled at your animation's rate.") : tr("The video is sampled at your animation's rate."));
    return text;
}

// The summary's least height: that of the longest text it can show at the dialog's width, with the most frames (the highest
// rate), pictures skipped, Fit's sentence and the estimate's longest wording, so no choice makes the dialog grow or shrink.
void AddVideoDialog::reserveSummaryHeight() {
    ensurePolished();
    const QMargins margins = layout()->contentsMargins();
    const int width = kAddVideoWidth - margins.left() - margins.right();
    VideoReference whole;
    whole.seconds = m_info.seconds;
    whole.fps = Animation::kMaxFps;
    // Most digits: the frames at the highest rate, holds of one to the longest, and all but one picture skipped (a GIF's clauses).
    const QString longest = framesText(whole.pictureCount(), Animation::kMaxFps, m_gif ? m_gif->pictureCount() - 1 : 0, 1,
                                       m_gif ? AnimationFrame::kMaxHold : 1, !m_newCanvas);
    // A size as long as any it shows: four digits and a decimal.
    const QString largest = locale().formattedDataSize(kLongestSizeBytes);
    const QString estimates[] = {workingOutText(), estimateSentence(largest, largest)};
    int height = 0;
    for (const QString& estimate : estimates) {
        m_summary->setText(longest + QLatin1Char(' ') + estimate);
        height = std::max(height, m_summary->heightForWidth(width));
    }
    m_summary->setMinimumHeight(height);
}

void AddVideoDialog::setFollow(bool follow) {
    (follow ? m_follow : m_keep)->setChecked(true);
}

void AddVideoDialog::setRate(double fps) {
    showRate(fps);
    update();
}

double AddVideoDialog::pickedRate() const {
    if (m_custom->isChecked())
        return m_customRate->value();
    const QAbstractButton* b = m_rates->checkedButton();
    return b ? b->property("fps").toDouble() : m_fps;
}

void AddVideoDialog::showRate(double fps) {
    for (QAbstractButton* b : m_rates->buttons())
        if (b != m_custom && std::abs(b->property("fps").toDouble() - fps) < 1e-6) {
            b->setChecked(true);
            return;
        }
    m_custom->setChecked(true);
    const QSignalBlocker block(m_customRate);  // its valueChanged would update() part way
    m_customRate->setValue(fps);
}

// Fit shows the animation's own rate in the rate row, greyed out, as the rate the video is sampled at; Match shows the rate picked
// for it again.
void AddVideoDialog::matchOrFit(bool fit) {
    if (fit) {
        m_matchRate = pickedRate();
        showRate(m_fps);
    } else {
        showRate(m_matchRate);
    }
    update();
}

// The start can't pass the end less the least part, nor the end come before the start and it.
void AddVideoDialog::keepSpliceInOrder() {
    const QSignalBlocker blockStart(m_spliceStart), blockEnd(m_spliceEnd);
    m_spliceStart->setMaximumTime(timeOfMs(m_spliceEnd->time().msecsSinceStartOfDay() - m_leastSpliceMs));
    m_spliceEnd->setMinimumTime(timeOfMs(m_spliceStart->time().msecsSinceStartOfDay() + m_leastSpliceMs));
}

AddVideoChoice AddVideoDialog::choice() const {
    AddVideoChoice c;
    c.follow = m_follow->isChecked();
    c.fps = c.follow ? pickedRate() : m_fps;
    c.at = VideoAt(m_addAt->currentData().toInt());
    c.atFrame = m_addAtFrame->value() - 1;
    const int startMs = m_spliceStart->time().msecsSinceStartOfDay();
    const int endMs = m_spliceEnd->time().msecsSinceStartOfDay();
    c.spliced = startMs > 0 || endMs < m_lengthMs;
    c.start = startMs / kMsPerSecond;
    c.end = endMs < m_lengthMs ? endMs / kMsPerSecond : m_info.seconds;  // to its end: the length FFmpeg gave, not rounded
    c.opacity = m_opacity->value();
    c.keepSound = m_sound->isEnabled() && m_sound->isChecked();
    c.lossless = m_lossless->isChecked();
    c.scale = m_scales->checkedId();
    c.loop = m_loop ? m_loop->isChecked() : true;
    return c;
}

int AddVideoDialog::pictureCount() const {
    if (m_gif)
        return static_cast<int>(gifFrames(*m_gif, choice().fps).size());  // a picture held over several beats is one frame
    VideoReference v;
    v.seconds = choice().end - choice().start;
    v.fps = choice().fps;
    return v.pictureCount();
}

void AddVideoDialog::estimateWith(std::function<std::optional<FrameCosts>()> estimate) {
    auto promise = std::make_shared<QPromise<FrameCosts>>();
    m_estimating = new QFutureWatcher<FrameCosts>(this);  // gone with the dialog: a result after it is never shown
    connect(m_estimating, &QFutureWatcherBase::finished, this, [this] {
        if (m_estimating->future().resultCount() > 0)
            m_estimate = m_estimating->future().result();
        m_estimating->deleteLater();
        m_estimating = nullptr;
        update();
    });
    m_estimating->setFuture(promise->future());
    // The global pool, which the program waits for as it ends, so the estimate never outlives what it uses.
    QThreadPool::globalInstance()->start([promise, estimate = std::move(estimate)] {
        promise->start();
        if (const std::optional<FrameCosts> costs = estimate())
            promise->addResult(*costs);
        promise->finish();
    });
    update();
}

bool AddVideoDialog::estimating() const {
    return m_estimating != nullptr;
}

// What the frames are estimated to take on disk at the chosen size and pictures, or nothing without an estimate.
QString AddVideoDialog::estimateText() const {
    if (m_estimating)
        return workingOutText();
    const std::vector<FrameCost>& costs = m_lossless->isChecked() ? m_estimate.lossless : m_estimate.jpeg;
    const auto at = std::ranges::find(kScales, choice().scale);
    if (costs.size() != std::size(kScales) || at == std::end(kScales))
        return {};
    const FrameCost& cost = costs[std::size_t(at - std::begin(kScales))];
    const auto size = [&](double perFrame) { return locale().formattedDataSize(qint64(perFrame * pictureCount())); };
    return estimateSentence(size(cost.storeBytes), size(cost.fileBytes));
}

QString AddVideoDialog::estimateSentence(const QString& whileWorking, const QString& inFile) const {
    return tr("About %1 of disk space while you work, until the canvas is saved, and at most %2 in its saved file.").arg(whileWorking, inFile);
}

QString AddVideoDialog::summary() const {
    return m_summary->text();
}

void AddVideoDialog::update() {
    const bool follow = m_follow->isChecked();
    for (QAbstractButton* b : m_rates->buttons())
        b->setEnabled(follow);
    m_customRate->setEnabled(follow && m_custom->isChecked());
    m_opacityText->setText(QStringLiteral("%1%").arg(m_opacity->value()));
    if (!m_addAt->isHidden()) {  // New from Video has no frames to pick
        const bool atFrame = choice().at == VideoAt::Frame;
        m_addAtFrame->setVisible(atFrame);
        m_addAtOf->setVisible(atFrame);
    }
    int leastHold = 1, mostHold = 1;
    if (m_gif) {
        const std::vector<GifFrame> held = gifFrames(*m_gif, choice().fps);
        const auto [least, most] = std::ranges::minmax_element(held, {}, &GifFrame::hold);
        if (least != held.end()) {
            leastHold = least->hold;
            mostHold = most->hold;
        }
    }
    const QString frames = framesText(pictureCount(), choice().fps, m_gif ? gifPicturesSkipped(*m_gif, choice().fps) : 0, leastHold,
                                      mostHold, !follow);
    const QString estimate = estimateText();
    m_summary->setText(estimate.isEmpty() ? frames : frames + QLatin1Char(' ') + estimate);
    if (layout())
        fitHeight();
}

namespace {

// A dialog's fields as the approved mocks lay them out: a muted name beside each field, comfortable spacing.
QGridLayout* fieldGrid(QDialog* dialog, QVBoxLayout*& layout) {
    layout = new QVBoxLayout(dialog);
    Theme::padDialog(layout);
    auto* grid = new QGridLayout;
    Theme::spaceFields(grid);
    layout->addLayout(grid);
    return grid;
}

void addField(QGridLayout* grid, const QString& name, QWidget* field) {
    const int row = grid->rowCount();
    grid->addWidget(components::mutedLabel(name), row, 0);
    grid->addWidget(field, row, 1, Qt::AlignLeft);
}

// Cancel, then the primary button named `go`, the default.
void addButtons(QDialog* dialog, QVBoxLayout* layout, const QString& go) {
    auto* buttons = new QDialogButtonBox(dialog);
    QPushButton* ok = buttons->addButton(go, QDialogButtonBox::AcceptRole);
    ok->setDefault(true);
    buttons->addButton(QDialogButtonBox::Cancel);
    QObject::connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    layout->addWidget(buttons);
    layout->setSizeConstraint(QLayout::SetFixedSize);  // as large as its contents, not to be stretched (as Add Video)
}

}

OnionSkinDialog::OnionSkinDialog(const TimelineView& view, QWidget* parent) : QDialog(parent), m_view(view) {
    setObjectName(QStringLiteral("onionSkinDialog"));
    setWindowTitle(tr("Onion Skin"));
    QVBoxLayout* layout = nullptr;
    QGridLayout* grid = fieldGrid(this, layout);
    const auto frames = [this](const char* name, int value) {
        auto* spin = new QSpinBox(this);
        spin->setObjectName(QString::fromLatin1(name));
        spin->setRange(0, kMostFrames);
        spin->setValue(value);
        return spin;
    };
    m_before = frames("onionBefore", view.onionBefore);
    m_after = frames("onionAfter", view.onionAfter);
    m_strength = new ValueBar(this);
    m_strength->setObjectName(QStringLiteral("onionStrength"));
    m_strength->setRange(TimelineView::kMinOnionOpacity, TimelineView::kMaxOnionOpacity);
    m_strength->setSuffix(QStringLiteral("%"));
    m_strength->setValue(view.onionOpacity);
    addField(grid, tr("Frames before"), m_before);
    addField(grid, tr("Frames after"), m_after);
    const int row = grid->rowCount();
    grid->addWidget(components::mutedLabel(tr("Strength")), row, 0);
    grid->addWidget(m_strength, row, 1);  // the bar takes the field column's width
    addButtons(this, layout, tr("OK"));
}

TimelineView OnionSkinDialog::view() const {
    TimelineView v = m_view;
    v.onionBefore = m_before->value();
    v.onionAfter = m_after->value();
    v.onionOpacity = static_cast<int>(std::lround(m_strength->value()));
    return v;
}

AddFramesDialog::AddFramesDialog(QWidget* parent) : QDialog(parent) {
    setObjectName(QStringLiteral("addFramesDialog"));
    setWindowTitle(tr("Add Multiple Frames"));
    QVBoxLayout* layout = nullptr;
    QGridLayout* grid = fieldGrid(this, layout);
    m_count = new QSpinBox(this);
    m_count->setObjectName(QStringLiteral("addFramesCount"));
    m_count->setRange(1, kMostCount);
    m_count->setValue(kDefaultCount);
    addField(grid, tr("Frames to add"), m_count);
    grid->addWidget(components::mutedLabel(tr("Empty frames, after the frame you're on.")), grid->rowCount(), 0, 1, 2);
    addButtons(this, layout, tr("Add"));
}

int AddFramesDialog::count() const {
    return m_count->value();
}

RepeatFramesDialog::RepeatFramesDialog(int frames, int tracks, QWidget* parent) : QDialog(parent), m_frames(frames), m_tracks(tracks) {
    setObjectName(QStringLiteral("repeatFramesDialog"));
    setWindowTitle(tr("Repeat Frames"));
    QVBoxLayout* layout = nullptr;
    QGridLayout* grid = fieldGrid(this, layout);
    m_times = new QSpinBox(this);
    m_times->setObjectName(QStringLiteral("repeatFramesTimes"));
    m_times->setRange(kFewestTimes, kMostTimes);
    m_times->setValue(kDefaultTimes);
    addField(grid, tr("Times to play:"), m_times);
    QLabel* added = components::mutedLabel(addedText(kMostTimes));
    added->setObjectName(QStringLiteral("repeatFramesAdded"));
    added->setWordWrap(false);  // one line, with room for the longest text, so the dialog keeps its size as the number grows
    added->setMinimumWidth(added->sizeHint().width());
    added->setText(addedText(kDefaultTimes));
    grid->addWidget(added, grid->rowCount(), 0, 1, 2);
    connect(m_times, &QSpinBox::valueChanged, added, [this, added](int times) { added->setText(addedText(times)); });
    addButtons(this, layout, tr("OK"));
}

int RepeatFramesDialog::times() const {
    return m_times->value();
}

// The frames added over all the tracks, which are named when there are several: the number is their sum, not each one's.
QString RepeatFramesDialog::addedText(int times) const {
    const int added = m_frames * (times - 1);
    if (m_tracks > 1)
        return tr("Adds %1 frames after the selection, over %2 tracks.").arg(added).arg(m_tracks);
    return added == 1 ? tr("Adds 1 frame after the selection.") : tr("Adds %1 frames after the selection.").arg(added);
}

RepeatCompositeDialog::RepeatCompositeDialog(int beats, int now, QWidget* parent) : QDialog(parent) {
    setObjectName(QStringLiteral("repeatCompositeDialog"));
    setWindowTitle(tr("Repeat Composite"));
    const int most = std::max(1, std::min(AnimationFrame::kMaxBlockBeats / beats, RepeatFramesDialog::kMostTimes));
    const auto plays = [beats](int times) {
        return times * beats == 1 ? tr("The composite plays for 1 frame.") : tr("The composite plays for %1 frames.").arg(times * beats);
    };
    QVBoxLayout* layout = nullptr;
    QGridLayout* grid = fieldGrid(this, layout);
    m_times = new QSpinBox(this);
    m_times->setObjectName(QStringLiteral("repeatCompositeTimes"));
    m_times->setRange(1, most);  // back to once, too
    m_times->setValue(now > 1 ? now : RepeatFramesDialog::kDefaultTimes);
    addField(grid, tr("Times to play:"), m_times);
    QLabel* length = components::mutedLabel(plays(most));
    length->setObjectName(QStringLiteral("repeatCompositeLength"));
    length->setWordWrap(false);  // one line, with room for the longest text, so the dialog keeps its size as the number grows
    length->setMinimumWidth(length->sizeHint().width());
    length->setText(plays(m_times->value()));
    grid->addWidget(length, grid->rowCount(), 0, 1, 2);
    connect(m_times, &QSpinBox::valueChanged, length, [length, plays](int times) { length->setText(plays(times)); });
    addButtons(this, layout, tr("OK"));
}

int RepeatCompositeDialog::times() const {
    return m_times->value();
}

namespace {

// The ground of the list of uses, as the approved mock's: a field's shape on the ground of rows.
class UsesFrame : public QFrame {
public:
    using QFrame::QFrame;

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(Theme::color(Theme::Token::Border), Theme::kBorder));
        p.setBrush(Theme::color(Theme::Token::AlternateBase));
        const double half = Theme::kBorder / 2.0;  // the line is crisp with its middle half its width in
        p.drawRoundedRect(QRectF(rect()).adjusted(half, half, -half, -half), Theme::kRadiusMd, Theme::kRadiusMd);
    }
};

}

DeleteCompositesDialog::DeleteCompositesDialog(const animation_ops::CompositeDeletion& deletion, const Animation& animation,
                                               QWidget* parent)
    : QDialog(parent) {
    const bool several = deletion.gone.size() > 1;
    setObjectName(QStringLiteral("deleteCompositesDialog"));
    setWindowTitle(several ? tr("Delete Composites") : tr("Delete Composite"));
    const auto line = [this](const QString& text) {
        auto* label = new QLabel(text, this);
        label->setTextFormat(Qt::PlainText);  // the composite's name may come from a file
        label->setWordWrap(true);
        return label;
    };
    const QString name = QFontMetrics(Theme::font(Theme::TextRole::Body))
                             .elidedText(animation.composite(deletion.gone.front())->name, Qt::ElideRight, composite_ink::kNameWidth);
    auto* layout = new QVBoxLayout(this);
    Theme::padDialog(layout, true);
    layout->setSpacing(Theme::kSpace2);
    layout->addWidget(
        line(several ? tr("These composites are used by the following tracks:") : tr("“%1” is used by the following tracks:").arg(name)));
    layout->addWidget(usesList(deletion, animation, several), 1);
    layout->addSpacing(Theme::kSpace3 - Theme::kSpace2);
    layout->addWidget(
        line(several ? tr("Do you still want to delete these composites?") : tr("Do you still want to delete this composite?")));
    layout->addWidget(components::mutedLabel(
        several ? tr("They are taken out of these tracks. A track left with nothing gets an empty frame. You can undo it in one step.")
                : tr("It is taken out of these tracks. A track left with nothing gets an empty frame. You can undo it in one step."),
        this));
    layout->addSpacing(Theme::kSpace4 - Theme::kSpace2);
    // Neither is the default, so Enter doesn't delete: the box makes a button that accepts the default as it shows, one that destroys not.
    auto* buttons = new QDialogButtonBox(this);
    QPushButton* go = buttons->addButton(tr("Delete"), QDialogButtonBox::DestructiveRole);
    go->setObjectName(QStringLiteral("deleteCompositesGo"));
    components::destructiveButton(go);
    QPushButton* cancel = buttons->addButton(QDialogButtonBox::Cancel);
    for (QPushButton* b : {go, cancel})
        b->setAutoDefault(false);
    cancel->setFocus();
    connect(go, &QPushButton::clicked, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
    setFixedWidth(kDeleteWidth);
    resize(kDeleteWidth, layout->totalHeightForWidth(kDeleteWidth));
}

// A row per track, "composite · track" where several go; it scrolls once there are more than the list or the screen has room for.
QWidget* DeleteCompositesDialog::usesList(const animation_ops::CompositeDeletion& deletion, const Animation& animation, bool several) {
    auto* rows = new QWidget;
    auto* grid = new QGridLayout(rows);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(Theme::comfortable::kLabelGap);
    grid->setVerticalSpacing(Theme::comfortable::kRowGap);
    grid->setColumnStretch(0, 1);
    const QFontMetrics metrics(Theme::font(Theme::TextRole::Body));
    for (const animation_ops::CompositeUse& use : deletion.uses) {
        const int row = grid->rowCount();
        const QString composite = metrics.elidedText(animation.composite(use.composite)->name, Qt::ElideRight, kDeleteWidth / kNameShare);
        const QString name = several ? QStringLiteral("%1 · %2").arg(composite, use.track) : use.track;
        QLabel* where = components::readoutLabel(QStringLiteral("compositeUseTrack"), rows);
        where->setText(name);
        const QString times = use.times == 1 ? tr("1 time") : tr("%1 times").arg(use.times);
        QLabel* count = components::mutedLabel(use.leftEmpty ? tr("%1, nothing else on it").arg(times) : times, rows);
        count->setObjectName(QStringLiteral("compositeUseTimes"));
        count->setWordWrap(false);
        grid->addWidget(where, row, 0);
        grid->addWidget(count, row, 1, Qt::AlignRight);
    }
    auto* scroll = new QScrollArea;
    scroll->setObjectName(QStringLiteral("compositeUses"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(rows);
    scroll->setMinimumHeight(rows->fontMetrics().height());  // one row, on a screen too low for more
    scroll->setMaximumHeight(rows->sizeHint().height());  // as tall as its rows, which else would stand apart in it
    scroll->viewport()->setAutoFillBackground(false);  // the frame is its ground
    rows->setAutoFillBackground(false);
    auto* frame = new UsesFrame(this);
    auto* inside = new QVBoxLayout(frame);
    inside->setContentsMargins(Theme::kSpace3, Theme::kSpace2, Theme::kSpace3, Theme::kSpace2);
    inside->addWidget(scroll);
    return frame;
}

QString keepOnlyQuestion(int frameCount, int currentFrame) {
    return QCoreApplication::translate("AnimationDialogs",
                                       "Delete the other %n frames and keep frame %1 as an ordinary picture?\n\n"
                                       "You can undo this.",
                                       nullptr, frameCount - 1)
        .arg(frameNumber(currentFrame));
}

QString keepOnlyButtonText(int currentFrame) {
    return QCoreApplication::translate("AnimationDialogs", "Keep Frame %1").arg(frameNumber(currentFrame));
}

namespace {

// Decimals a GIF dialog's rate takes: a video's 23.976 fps, as the timeline's rate field.
constexpr int kRateDecimals = 3;

// A rate field showing its rate as the timeline's does: "10 fps", "23.976 fps", no zeros after the point.
class RateField : public QDoubleSpinBox {
public:
    RateField(double most, double value, QWidget* parent) : QDoubleSpinBox(parent) {
        setDecimals(kRateDecimals);
        setRange(Animation::kMinFps, most);
        setSuffix(QCoreApplication::translate("AnimationDialogs", " fps"));
        setValue(value);
    }

protected:
    QString textFromValue(double fps) const override { return locale().toString(fps, 'f', QLocale::FloatingPointShortest); }
};

// A segmented choice: its buttons side by side, closer than separate controls, the first chosen; the group's ids are their order.
QButtonGroup* segmented(QDialog* dialog, QHBoxLayout* row, const std::vector<std::pair<QString, QString>>& textsAndNames) {
    row->setSpacing(Theme::kSpace1);
    auto* group = new QButtonGroup(dialog);
    int id = 0;
    for (const auto& [text, name] : textsAndNames) {
        QPushButton* b = choiceButton(text, name, dialog);
        group->addButton(b, id++);
        row->addWidget(b);
    }
    group->buttons().constFirst()->setChecked(true);
    return group;
}

// A check box with its note beside it, muted, as the mocks show "Dither (smoother gradients, larger file)".
QHBoxLayout* checkWithNote(QCheckBox* box, const QString& note) {
    auto* row = new QHBoxLayout;
    row->setSpacing(Theme::comfortable::kLabelGap);
    row->addWidget(box);
    QLabel* muted = components::mutedLabel(note);
    muted->setWordWrap(false);  // one line beside its box; the dialog is as wide as its widest row
    row->addWidget(muted);
    row->addStretch(1);
    return row;
}

// The dialog's title over its fields, as Add Video's.
void addTitle(QDialog* dialog, QVBoxLayout* layout, const QString& name) {
    auto* title = new QLabel(name, dialog);
    title->setFont(Theme::font(Theme::TextRole::Title));
    layout->insertWidget(0, title);
}

QString secondsText(double seconds) {
    return QString::number(seconds, 'f', 1);
}

}

ExportGifDialog::ExportGifDialog(const Animation& animation, const QSize& canvas, QWidget* parent)
    : QDialog(parent), m_animation(animation), m_canvas(canvas) {
    setObjectName(QStringLiteral("exportGifDialog"));
    setWindowTitle(tr("Export GIF"));
    QVBoxLayout* layout = nullptr;
    QGridLayout* grid = fieldGrid(this, layout);
    addTitle(this, layout, tr("Export GIF"));
    const auto addRow = [&](const QString& name, QLayout* content) {
        const int row = grid->rowCount();
        grid->addWidget(components::mutedLabel(name), row, 0);
        grid->addLayout(content, row, 1);
    };

    auto* frames = new QHBoxLayout;
    m_frames = segmented(this, frames, {{tr("Whole animation"), QStringLiteral("gifFramesWhole")},
                                        {tr("Play range"), QStringLiteral("gifFramesRange")}});
    frames->addStretch(1);
    addRow(tr("Frames"), frames);

    // The animation's own rate, as a GIF can show it (GifExportSettings::kMostFps).
    const double own = std::min(animation.fps, GifExportSettings::kMostFps);
    auto* rates = new QHBoxLayout;
    m_rates = segmented(this, rates, {{tr("Animation's %1").arg(rateText(own)), QStringLiteral("gifRateAnimation")},
                                      {rateText(GifExportSettings::kLighterFps), QStringLiteral("gifRateLighter")},
                                      {tr("Custom"), QStringLiteral("gifRateCustom")}});
    m_rates->button(0)->setProperty("fps", own);
    m_rates->button(1)->setProperty("fps", GifExportSettings::kLighterFps);
    m_customRateButton = static_cast<QPushButton*>(m_rates->button(2));
    m_customRate = new RateField(GifExportSettings::kMostFps, own, this);
    m_customRate->setObjectName(QStringLiteral("gifCustomRate"));
    m_customRate->setToolTip(components::tipHtml(
        tr("Custom"), {}, tr("At most %1 fps: a GIF counts its delays in hundredths of a second, and browsers slow shorter ones.")
                              .arg(rateText(GifExportSettings::kMostFps))));
    rates->addWidget(m_customRate);
    rates->addStretch(1);
    addRow(tr("Frame rate"), rates);

    auto* sizes = new QHBoxLayout;
    std::vector<std::pair<QString, QString>> scaleChoices;
    for (const int scale : GifExportSettings::kScales)
        scaleChoices.emplace_back(QStringLiteral("%1%").arg(scale), QStringLiteral("gifScale%1").arg(scale));
    m_scales = segmented(this, sizes, scaleChoices);
    sizes->addStretch(1);
    addRow(tr("Size"), sizes);

    auto* loops = new QHBoxLayout;
    m_loops = segmented(this, loops, {{tr("Forever"), QStringLiteral("gifLoopForever")},
                                      {tr("Once"), QStringLiteral("gifLoopOnce")},
                                      {tr("Times"), QStringLiteral("gifLoopTimes")}});
    m_times = new QSpinBox(this);
    m_times->setObjectName(QStringLiteral("gifLoopTimesCount"));
    m_times->setRange(GifExportSettings::kLeastTimes, GifExportSettings::kMostTimes);
    m_times->setValue(GifExportSettings::kLeastTimes);
    m_times->setToolTip(components::tipHtml(tr("Times"), {}, tr("How many times it plays in all.")));
    loops->addWidget(m_times);
    loops->addStretch(1);
    addRow(tr("Loop"), loops);

    m_dither = new QCheckBox(tr("Dither"), this);
    m_dither->setObjectName(QStringLiteral("gifDither"));
    m_dither->setChecked(true);
    addRow(tr("Colors"), checkWithNote(m_dither, tr("(smoother gradients, larger file)")));
    m_transparent = new QCheckBox(tr("Transparent"), this);
    m_transparent->setObjectName(QStringLiteral("gifTransparent"));
    addRow(tr("Background"), checkWithNote(m_transparent, tr("(GIF keeps only fully clear or solid pixels)")));

    m_summary = new QLabel(this);
    m_summary->setObjectName(QStringLiteral("gifSummary"));
    m_summary->setWordWrap(true);
    m_summary->setToolTip(components::tipHtml(
        tr("About"), {},
        tr("A rough figure: the first picture's pixels at a fraction of a byte, each later one's at less, as only what changes is "
           "written; held frames count once. How much changes from picture to picture decides the real size.")));
    layout->addWidget(m_summary);
    addButtons(this, layout, tr("Export"));

    for (QButtonGroup* group : {m_frames, m_rates, m_scales, m_loops})
        connect(group, &QButtonGroup::idClicked, this, &ExportGifDialog::update);
    connect(m_customRate, &QDoubleSpinBox::valueChanged, this, &ExportGifDialog::update);
    connect(m_times, &QSpinBox::valueChanged, this, &ExportGifDialog::update);
    for (QCheckBox* box : {m_dither, m_transparent})
        connect(box, &QCheckBox::toggled, this, &ExportGifDialog::update);
    update();
}

double ExportGifDialog::pickedRate() const {
    return m_customRateButton->isChecked() ? m_customRate->value() : m_rates->checkedButton()->property("fps").toDouble();
}

GifExportSettings ExportGifDialog::settings() const {
    GifExportSettings s;
    s.playRange = m_frames->checkedId() == 1;
    s.fps = pickedRate();
    s.scale = GifExportSettings::kScales[m_scales->checkedId()];
    s.loop = GifLoop(m_loops->checkedId());
    s.times = m_times->value();
    s.dither = m_dither->isChecked();
    s.transparent = m_transparent->isChecked();
    return s;
}

QString ExportGifDialog::summary() const {
    return m_summary->text();
}

void ExportGifDialog::update() {
    m_customRate->setEnabled(m_customRateButton->isChecked());
    m_times->setEnabled(m_loops->checkedId() == int(GifLoop::Times));
    const GifExportSettings s = settings();
    const GifExportPlan plan = planGifExport(m_animation, m_canvas, s);
    const int frames = std::max(1, static_cast<int>(std::lround(plan.seconds * s.fps)));
    m_summary->setText(tr("<b>%n frames</b> at %1 fps, %2 s. About %3.", nullptr, frames)
                           .arg(rateText(s.fps), secondsText(plan.seconds),
                                locale().formattedDataSize(qint64(estimateGifBytes(plan, s)), 1, QLocale::DataSizeSIFormat)));
}

}
