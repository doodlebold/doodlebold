#pragma once

#include <QObject>
#include <QSettings>

#include <cstdint>
#include <optional>

namespace doodlebold {

// The keys held on the canvas (Options › Keys). Zoom and Rotate are held with the pan key. Zoom and Rotate never share a
// modifier, nor do Pick and Move: choosing one for both swaps them (swappedHeldKey).
struct HeldKeys {
    int pan = Qt::Key_Space;  // a key without modifiers
    Qt::KeyboardModifier zoom = Qt::ControlModifier;
    Qt::KeyboardModifier rotate = Qt::AltModifier;
    Qt::KeyboardModifier pick = Qt::AltModifier;
    Qt::KeyboardModifier move = Qt::ControlModifier;
    bool operator==(const HeldKeys&) const = default;

    // The modifiers a held key may be: Ctrl, Alt and Shift.
    static bool isChoice(Qt::KeyboardModifier m);
    // The key that holds modifier `m` (Qt::Key_Control for Ctrl …).
    static int keyOf(Qt::KeyboardModifier m);
    // Every modifier used here.
    Qt::KeyboardModifiers modifiers() const { return zoom | rotate | pick | move; }
};

// `keys` with `member` set to `m`: the other of its pair (Zoom and Rotate, Pick and Move) takes the old one if it had `m`.
HeldKeys swappedHeldKey(HeldKeys keys, Qt::KeyboardModifier HeldKeys::* member, Qt::KeyboardModifier m);

// The options Doodlebold honours; the code an option steers listens to changed().
class AppOptions : public QObject {
    Q_OBJECT
public:
    // How the canvas is drawn zoomed out: Smooth or Fast as the user picked, or, until they pick, by the graphics: Fast on
    // software graphics, which have no card to smooth it quickly, Smooth on a graphics card.
    enum class ZoomedOut {
        ByGraphics,
        Smooth,
        Fast
    };
    // Where undo steps keep their pixels (Options › Performance › Undo). Automatic: in RAM up to the undo's share of the memory
    // (Document::kUndoMemoryShare), the oldest past it written to disk; RamOnly: the oldest past it let go; DiskOnly: every step
    // but the newest written to disk.
    enum class UndoPlace {
        Automatic,
        RamOnly,
        DiskOnly
    };

    // How a pen reaches Doodlebold on Windows (Options › Pen Tablet › Tablet input), from the next start: Wintab, the tablet
    // driver's own and the usual way for painting programs, or Windows Ink, the system's and Qt's default. Wintab is the default:
    // where it can't start (no driver's wintab32.dll, as with most built-in pens), Doodlebold stays on Windows Ink by itself
    // (platform::turnOnWintab). A choice already saved is kept. Elsewhere it is kept and does nothing.
    enum class TabletInput {
        WindowsInk,
        Wintab
    };

    struct Values {
        int minimumPressure = 0;  // %, 0 … 100: pen pressure below it is ignored
        // %, 1 … 100: pen pressure at it and above counts as full. It starts at 100, a straight response, as the reference's pen does:
        // at 80 the Brush on the recorded C laid 543,132 px through the window against 491,883 at 100 and the reference's
        // 493,787, since every pressure past 0.8 counted as full and the rest a quarter firmer.
        int fullPressure = 100;
        bool fitOnResetPosition = false;
        bool swapWheelZoom = false;
        bool wheelZoomAtCentre = false;
        bool quickShapes = true;  // a stroke held still turns into a shape
        int quickShapeHoldMs = 1000;  // how long it is held, 300 … 3000
        bool altPicksColour = true;  // held.pick is the eyedropper while held; off, it's nothing
        bool ctrlMovesLayers = true;  // held.move moves the selected layers while held; off, it's nothing
        HeldKeys held;
        bool recordNewCanvases = false;  // every new or opened picture starts a timelapse recording
        // Options > Performance. None of them changes how a stroke looks.
        bool frostedMenus = true;  // menus and popups blur what's behind them, where the desktop can
        ZoomedOut zoomedOut = ZoomedOut::ByGraphics;  // Fast: zoomed out, without the smoothing that weak graphics find slow
        int undoSteps = kDefaultUndoSteps;  // how many steps Undo keeps, kLeastUndoSteps … kMostUndoSteps
        UndoPlace undoPlace = UndoPlace::Automatic;
        int undoDiskGB = kDefaultUndoDiskGB;  // the most the undo files of all canvases may take, kLeastUndoDiskGB … kMostUndoDiskGB
        bool brushOutline = true;  // the brush's outline is drawn under the pen
        bool strokeTiming = false;  // the canvas shows how long the pen events of a stroke took to paint
        // Options › Performance › Memory: what Doodlebold may use, the machine's amount (Automatic) or the user's own, and
        // whether a brush too large for it is kept to the largest size that fits.
        bool customMemory = false;
        double customMemoryGB = 0.0;  // 0 until one is set: the dialog starts it at Automatic's amount
        bool keepBrushesInMemory = true;
        // Options › Performance › Animation frames: the folder the files of animation frames go to past their memory
        // (kFrameMemoryShare), from the next start. Empty until clamped, which gives defaultFrameFolder().
        QString frameFolder;
        bool checkForUpdatesAtStart = true;  // at most once a day, Doodlebold asks GitHub whether a newer release exists
        // Options › View: the interface's size, %, kLeastUiSize … kMostUiSize: Doodlebold draws its interface at it from the next
        // start (Theme::setUiSize). Automatic (the default) picks it from the screen at each start instead (ui_size::automatic),
        // and uiSize is then the size the list showed, for Custom to start from.
        bool automaticUiSize = true;
        int uiSize = kDefaultUiSize;
        // Options › Recovery: copies of the canvases with unsaved changes, kept so a crash loses little work.
        bool saveRecoveryCopies = true;
        int recoveryMinutes = kDefaultRecoveryMinutes;  // how often, kLeastRecoveryMinutes … kMostRecoveryMinutes
        int recoveryCopiesKept = kDefaultRecoveryCopiesKept;  // of each canvas, kLeastRecoveryCopiesKept … kMostRecoveryCopiesKept
        // Empty until clamped, which gives defaultRecoveryFolder(); so does the undo folder or a folder inside it.
        QString recoveryFolder;
        TabletInput tabletInput = TabletInput::Wintab;
        bool operator==(const Values&) const = default;
    };

    // The interface's size, %. Feedback: on a laptop's 1920 × 1080 screen at 150 % (1280 × 720 to Qt, 649 px left under the
    // taskbar) the 849 px window ran off the screen, the brush settings with it; and then: "allow sizes down to 25 % and up to
    // 300 %, plus Custom". 100 draws the interface as the desktop's scaling has it. 300 is the most asked for, for screens the
    // desktop doesn't scale up enough.
    static constexpr int kDefaultUiSize = 100;
    // The sizes Options › View lists, besides Custom. 75 stays: measured offscreen on that laptop, with the interface drawn at
    // 75 %, the window fits whole (its least height 637 px of the 649 left). 90 is the step under 100; 50 and 125 … 300 are the
    // halves and the steps of desktop scaling (125, 150, 200), then the most.
    static constexpr int kUiSizes[] = {50, 75, 90, 100, 125, 150, 200, 300};
    // Custom's limits; a saved size outside them is clamped to them. The least is the smallest listed size (feedback,
    // 2026-12-12): below it the interface is too small to show properly or to set the size back, so 25 %, asked for first, was
    // taken out.
    static constexpr int kLeastUiSize = kUiSizes[0];
    static constexpr int kMostUiSize = 300;

    static constexpr int kLeastUndoSteps = 10;
    static constexpr int kMostUndoSteps = 1000;
    static constexpr int kDefaultUndoSteps = 25;
    // GB (of 2^30 bytes) the undo files of all open canvases may take on disk, with Automatic or Disk only; past it the oldest
    // steps on disk are let go. A step's file holds the tiles it changed, before and after, packed to about 36 % (undo_codec).
    // Measured with doodlebold_undo_disk_bench: a step over every tile of an 8000 × 8000 canvas of brush strokes, to one colour,
    // took 179 MB, and one painted after as well would take about twice that; 300 px Brush, Marker and Water Color strokes
    // took about 10 MB each (239 MB for 24). A 1000 px brush over paint (47 MB of tiles before it, see
    // Document::kUndoMemoryShare) would take about 35 MB. 10 holds the default 25 steps of whole-canvas edits, some 290 strokes
    // of the 1000 px brush or 1000 of the 300 px ones, and is room most drives have to spare. 1 still holds some 30 strokes of
    // the 1000 px brush; past 1000, a terabyte, few drives have the room, and a disk that fills lets steps go anyway. 2 and 5
    // were thought too few for the 8000 px canvases this is for.
    static constexpr int kDefaultUndoDiskGB = 10;
    static constexpr int kLeastUndoDiskGB = 1;
    static constexpr int kMostUndoDiskGB = 1000;
    // Minutes between recovery copies. 5 loses at most five minutes of painting to a crash while writing a large canvas (a few
    // hundred MB) seldom enough not to be felt. The setting is in whole minutes, so 1 is its least; past 60 a crash could lose
    // a whole session's painting.
    static constexpr int kDefaultRecoveryMinutes = 5;
    static constexpr int kLeastRecoveryMinutes = 1;
    static constexpr int kMostRecoveryMinutes = 60;
    // Copies kept of each canvas. 3 leaves two older ones if the newest can't be read, for three times the canvas's size on the
    // drive; 20 reaches back 100 minutes at the default interval, and more would mostly fill the drive.
    static constexpr int kDefaultRecoveryCopiesKept = 3;
    // The share of the memory Doodlebold may use (stroke_memory::allowedBytes: the Memory setting, or its Automatic) that the
    // frames of animations away from the playhead keep whole: the frame store's budget. A quarter, as undo takes
    // (Document::kUndoMemoryShare), so brushes keep the rest (decided 2026-12-15; until then it was a quarter of the machine's
    // memory, or an amount of the user's own, which went past what they let Doodlebold use). With Automatic on a 16 GB
    // machine, 14 GB, it is 3.5 GB: some 220 frames of 1080p video, or 900 drawn frames.
    static constexpr double kFrameMemoryShare = 0.25;
    static constexpr int kLeastRecoveryCopiesKept = 1;
    static constexpr int kMostRecoveryCopiesKept = 20;

    explicit AppOptions(QObject* parent = nullptr);

    const Values& values() const { return m_values; }
    void setValues(const Values& values);

    static QSettings settings();
    static Values clamped(Values values);
    // The saved interface size alone, read at start before the theme is applied and any widget is made: none when it is
    // Automatic.
    static std::optional<int> savedFixedUiSize();
    // The saved tablet input alone, read at start before the pen's events are set up.
    static TabletInput savedTabletInput();
    // The machine's memory and what Automatic allows, in GB (of 2^30 bytes), and the amount `values` lets painting use, in bytes.
    static double machineMemoryGB();
    static double automaticMemoryGB();
    static std::int64_t memoryBytes(const Values& values);
    // A "recovery" folder in the app's local data folder.
    static QString defaultRecoveryFolder();
    // The "undo" folder beside it, where the undo steps kept on disk go. Fixed, so it is never a slow or backed-up drive the
    // recovery copies were sent to. The recovery folder is never it or inside it (clamped): the start deletes what crashed runs
    // left there.
    static QString undoFolder();
    static std::int64_t undoDiskBytes(const Values& values);
    // Where the frame files go unless a folder is chosen (Options › Performance › Animation frames): a "frames" folder beside
    // the undo folder.
    static QString defaultFrameFolder();
    // The folder the frame store keeps its runs in: the default folder itself, or one of its own inside a chosen folder, so its
    // start's cleanup of crashed runs (FrameStore::removeLeftovers) never reaches anything else's runs there. The recovery folder
    // is never it or inside it (clamped).
    static QString frameStoreRoot(const Values& values);

signals:
    void changed();

private:
    Values m_values;
};

}
