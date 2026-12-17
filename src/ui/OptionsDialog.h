#pragma once

#include "core/io/PluginLoader.h"
#include "core/options/AppOptions.h"

#include <QDialog>

class QButtonGroup;
class QDoubleSpinBox;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class QVBoxLayout;

namespace doodlebold {

class BrushResourceLibrary;
class KeysPage;
class TabletStats;
class ToolBox;
namespace TabletInput {
struct DetectedTablet;
}

class OptionsDialog : public QDialog {
    Q_OBJECT
public:
    explicit OptionsDialog(const AppOptions::Values& initial, QWidget* parent = nullptr);

    AppOptions::Values values() const;
    // Options > Resources, before the Timelapse page. Its changes take effect at once, not on OK.
    void addResourcesPage(BrushResourceLibrary* library, ToolBox* tools = nullptr);
    // Options › Plugins, last: the plugins found at start, each switched on or off for the next start.
    void addPluginsPage(const std::vector<io::FoundPlugin>& found);
    // Options › Keys: the caller gives it the keys of the commands and the tray, and reads them back on OK.
    KeysPage* keysPage() const { return m_keys; }
    // What the graphics chose for the current canvas, shown while "Display when zoomed out" is left to them (Smooth if not told).
    void showGraphicsChoice(bool fast);
    // Opens on Options › Performance, scrolled to its Memory section (from the notice of a stroke too large).
    void showMemorySection();
    // Opens on Options › Keys at a row, its Key field listening (a tool's Key Shortcut…). The keys page's table is set first.
    void showKeysRow(const QString& id);
    // Options › Pen Tablet's Detected Tablet section shows again each time a pen comes near or leaves, and its button opens
    // Tablet Diagnostics on these readings; without them the button is off.
    void followTablet(TabletStats* stats);
    // What the Detected Tablet section shows: what Qt lists, worked out again as a pen comes near or leaves.
    void showTablet(const TabletInput::DetectedTablet& found);
    // The message after OK changed Options › View › UI size, which waits for the next start.
    static void tellUiSizeWaitsForARestart(QWidget* parent);

private:
    void addPage(const QString& name, QWidget* page);
    QWidget* penTabletPage();
    void buildDetectedTabletSection(QVBoxLayout* page);
    void buildTabletInputRows(QVBoxLayout* layout);
    void showDetectedTablet();
    void openTabletDiagnostics();
    QWidget* environmentPage();
    QWidget* preferencePage();
    QWidget* timelapsePage();
    QWidget* drawingPage();
    QWidget* recoveryPage();
    void enableRecoveryControls(bool on);
    void buildUndoPlaceRows(QVBoxLayout* layout);
    void showUndoDiskLimit();
    void buildUiSizeRow(QVBoxLayout* layout);
    void showUiSize();
    void buildMemorySection(QVBoxLayout* page);
    void showMemoryAmount();
    void buildFrameSection(QVBoxLayout* page);
    void showMemoryInUse();
    QWidget* buildKeysPage(const AppOptions::Values& v);

    QListWidget* m_pages = nullptr;
    QStackedWidget* m_stack = nullptr;
    QWidget* m_tabletRows = nullptr;  // Tablet, Pen and Connected through, hidden while no tablet is listed
    QLabel* m_tabletName = nullptr;
    QLabel* m_tabletPen = nullptr;
    QLabel* m_tabletConnection = nullptr;
    QPushButton* m_tabletDiagnostics = nullptr;
    TabletStats* m_tabletStats = nullptr;
    QWidget* m_tabletInputRow = nullptr;  // Windows only
    QButtonGroup* m_tabletInput = nullptr;  // ids are AppOptions::TabletInput
    QLabel* m_tabletInputHelp = nullptr;
    QSpinBox* m_minimumPressure = nullptr;
    QSpinBox* m_fullPressure = nullptr;
    QCheckBox* m_frostedMenus = nullptr;
    QComboBox* m_zoomedOut = nullptr;
    // Left to the graphics, the combo shows what they chose, and only a change of it is the user's pick.
    AppOptions::ZoomedOut m_zoomedOutGiven = AppOptions::ZoomedOut::ByGraphics;
    int m_zoomedOutShown = 0;
    QSpinBox* m_undoSteps = nullptr;
    QComboBox* m_undoPlace = nullptr;
    QWidget* m_undoDiskRow = nullptr;
    QLabel* m_undoDiskHelp = nullptr;
    QSpinBox* m_undoDiskGB = nullptr;
    QCheckBox* m_brushOutline = nullptr;
    QCheckBox* m_strokeTiming = nullptr;
    QWidget* m_memorySection = nullptr;
    QComboBox* m_memory = nullptr;
    QDoubleSpinBox* m_memoryGB = nullptr;
    double m_memoryGBGiven = 0.0;  // the custom amount it was given, kept while Automatic is picked
    double m_memoryGBCustom = 0.0;  // what the box shows for Custom
    QLabel* m_memoryInUse = nullptr;
    QCheckBox* m_keepBrushesInMemory = nullptr;
    QCheckBox* m_fitOnReset = nullptr;
    QCheckBox* m_swapWheel = nullptr;
    QCheckBox* m_wheelAtCentre = nullptr;
    QCheckBox* m_checkForUpdates = nullptr;
    QComboBox* m_uiSize = nullptr;  // Automatic, the sizes listed, then Custom
    int m_automaticUiSize = 0;      // %, what Automatic is on this screen
    QSpinBox* m_uiSizeCustom = nullptr;  // %, typed only with Custom; it shows the listed size otherwise
    QCheckBox* m_recordNewCanvases = nullptr;
    QCheckBox* m_quickShapes = nullptr;
    QDoubleSpinBox* m_quickShapeHold = nullptr;
    QCheckBox* m_saveRecoveryCopies = nullptr;
    QSpinBox* m_recoveryMinutes = nullptr;
    QSpinBox* m_recoveryCopiesKept = nullptr;
    QLabel* m_frameMemoryHelp = nullptr;
    QLineEdit* m_frameFolder = nullptr;
    QPushButton* m_frameFolderBrowse = nullptr;
    QLineEdit* m_recoveryFolder = nullptr;
    QPushButton* m_recoveryBrowse = nullptr;
    KeysPage* m_keys = nullptr;
};

}
