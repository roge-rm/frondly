#include "Theme.h"

#include <QApplication>
#include <QDialogButtonBox>
#include <QEvent>
#include <QMessageBox>
#include <QPalette>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QStyle>
#include <QStyleFactory>
#include <QStyleHints>
#include <QTimer>
#include <QSettings>

namespace theme {
namespace {

constexpr char mainAction[] = "mainAction";

constexpr char styleSheet[] = R"(
    QDialog, QMessageBox { background: #f5f7f3; }
    QWidget#appWindow { background: #f5f7f3; }
    QDialog#syncManager { background: transparent; }
    QScrollArea#pageScroll { background: transparent; border: none; }

    QFrame#appSidebar { background: #18342b; }
    QFrame#card { background: white; border: 1px solid #dae3d9; border-radius: 13px; }
    QLabel#pageTitle { font-size: 33px; font-weight: 700; }
    QLabel#deviceTitle { font-size: 23px; font-weight: 650; }
    QLabel#deviceStatus { color: #253e32; font-size: 14px; }
    QLabel#resultHeading { color: #244f3b; font-size: 17px; font-weight: 600; }
    QLabel#resultHeading[state="error"] { color: #97331f; }
    QLabel#resultHeading[state="partial"] { color: #845510; }
    QProgressBar { border: 1px solid #b4c4b8; border-radius: 5px; text-align: center; }
    QProgressBar::chunk { background: #9ad9af; border-radius: 4px; }
    QLabel#muted, QLabel#installerMissing { color: #4b6357; }
    QLabel#warning, QLabel#deviceSetupError { color: #97331f; }

    QPushButton, QToolButton { background: white; color: #253e32; border: 1px solid #b4c4b8; border-radius: 6px; padding: 5px 10px; }
    QDialogButtonBox QPushButton { min-width: 60px; }
    QPushButton:hover, QToolButton:hover { background: #eaf2e9; }
    QPushButton:pressed, QToolButton:pressed { background: #dcece0; }
    QPushButton:focus, QToolButton:focus { border: 2px solid #32704f; padding: 4px 9px; }
    QPushButton:disabled, QToolButton:disabled { background: #eef2ec; color: #728176; border-color: #d6dfd6; }
    QPushButton[mainAction="true"] { background: #266445; color: white; border-color: #266445; font-weight: 600; }
    QPushButton[mainAction="true"]:hover { background: #1d5036; }
    QPushButton[mainAction="true"]:pressed { background: #173f2b; }
    QPushButton[mainAction="true"]:focus { border: 2px solid #0f2a1e; background: #32805a; }
    QPushButton[mainAction="true"]:disabled { background: #dce5dc; color: #5d6d62; border-color: #dce5dc; }
    QToolButton::menu-indicator { image: url(:/theme/arrow.png); subcontrol-origin: padding; subcontrol-position: center right; right: 8px; }
    QToolButton#menuButton { padding-right: 26px; }
    QToolButton#menuButton:focus { padding-right: 25px; }
    QToolButton::menu-indicator:disabled { image: url(:/theme/arrow-disabled.png); }

    QLineEdit, QComboBox { background: white; color: #172c24; border: 1px solid #8fa396; border-radius: 6px; padding: 5px 8px; }
    QLineEdit:focus, QComboBox:focus { border: 2px solid #32704f; padding: 4px 7px; }
    QLineEdit:disabled, QComboBox:disabled { background: #eef2ec; color: #728176; border-color: #d6dfd6; }
    QComboBox QLineEdit, QComboBox QLineEdit:focus { background: transparent; border: none; border-radius: 0; padding: 0; }
    QComboBox { combobox-popup: 0; }
    QComboBox::drop-down { border: none; width: 26px; }
    QComboBox::down-arrow { image: url(:/theme/arrow.png); width: 12px; height: 12px; }
    QComboBox::down-arrow:disabled { image: url(:/theme/arrow-disabled.png); }
    QComboBox QAbstractItemView { border: 1px solid #8fa396; border-radius: 0; padding: 2px; }
    QComboBox QAbstractItemView::item, QComboBox QAbstractItemView::item:selected { min-height: 24px; border: 1px solid transparent; padding: 1px 6px; }

    QCheckBox { spacing: 7px; }
    QCheckBox:disabled { color: #728176; }
    QCheckBox::indicator { width: 14px; height: 14px; background: white; border: 1px solid #6f8578; border-radius: 4px; }
    QCheckBox::indicator:hover { background: #eaf2e9; }
    QCheckBox::indicator:checked { background: #266445; border-color: #266445; image: url(:/theme/check.png); }
    QCheckBox::indicator:focus { width: 12px; height: 12px; border: 2px solid #32704f; }
    QCheckBox::indicator:checked:focus { border-color: #0f2a1e; background: #32805a; }
    QCheckBox::indicator:disabled { background: #eef2ec; border-color: #c5d0c6; }
    QCheckBox::indicator:checked:disabled { image: url(:/theme/check-disabled.png); }

    QAbstractItemView, QPlainTextEdit, QTextEdit { background: white; color: #172c24; border: 1px solid #b4c4b8; border-radius: 6px; }
    QPlainTextEdit, QTextEdit { padding: 2px 4px; }
    QAbstractItemView:focus, QPlainTextEdit:focus, QTextEdit:focus { border-color: #32704f; }
    QAbstractItemView:disabled, QPlainTextEdit:disabled { background: #f7f9f6; color: #728176; border-color: #d6dfd6; }
    QAbstractItemView { selection-background-color: #dcece0; selection-color: #172c24; outline: 0; }
    QTableView { gridline-color: #e4ebe3; }
    QTableView::item, QTreeView::item { border: 1px solid transparent; padding: 3px 6px; }
    QCalendarWidget QTableView::item { padding: 0; border: none; }
    QCalendarWidget QToolButton { padding: 2px; }
    QCalendarWidget QToolButton::menu-indicator { image: none; }
    QAbstractItemView::item:hover { background: #f1f6f0; }
    QAbstractItemView::item:selected { background: #dcece0; color: #172c24; }
    QTableView::item:focus, QTreeView::item:focus { border-color: #32704f; }
    QHeaderView { background: #f5f7f3; border: none; border-radius: 0; }
    QHeaderView::section { background: #f5f7f3; color: #4b6357; border: none; border-right: 1px solid #dae3d9;
                           border-bottom: 1px solid #cbd8cd; padding: 5px 8px; text-align: left; }
    QHeaderView::section:last { border-right: none; }

    QListWidget#navigation { background: #18342b; color: #d3e4d8; border: none; }
    QListWidget#navigation::item { padding-left: 12px; border-radius: 6px; }
    QListWidget#navigation::item:hover { background: #26493c; }
    QListWidget#navigation::item:selected { background: #355746; color: white; font-weight: 600; }
    QListWidget#navigation::item:focus { border: 1px solid #9ad9af; }
    QListWidget#deviceList { border: 1px solid #dae3d9; border-radius: 13px; padding: 7px; }
    QListWidget#deviceList:disabled { background: white; }
    QListWidget#deviceList::item { padding-left: 9px; border-radius: 7px; }
    QListWidget#deviceList::item:focus { border: 1px solid #32704f; }

    QTabWidget::pane { border: none; }
    QTabBar::tab { background: transparent; color: #4b6357; padding: 8px 12px; border: none; border-bottom: 2px solid transparent; }
    QTabBar::tab:hover { background: #eaf2e9; }
    QTabBar::tab:selected { color: #172c24; font-weight: 600; border-bottom-color: #266445; }
    QTabBar::tab:focus { background: #dcece0; }
    QTabBar::tab:disabled { color: #8b988e; }

    QMenu { background: white; color: #172c24; border: 1px solid #b4c4b8; padding: 4px; }
    QMenu::item { padding: 6px 22px 6px 12px; border-radius: 4px; }
    QMenu::item:selected { background: #dcece0; }
    QMenu::item:disabled { color: #728176; }
    QMenu::separator { background: #dae3d9; height: 1px; margin: 4px 6px; }
    QToolTip { background: white; color: #172c24; border: 1px solid #8fa396; padding: 3px; }

    QScrollBar { background: transparent; border: none; margin: 0; }
    QScrollBar:vertical { width: 12px; }
    QScrollBar:horizontal { height: 12px; }
    QScrollBar::handle { background: #a3b5a8; border-radius: 4px; margin: 2px; }
    QScrollBar::handle:vertical { min-height: 28px; }
    QScrollBar::handle:horizontal { min-width: 28px; }
    QScrollBar::handle:hover, QScrollBar::handle:pressed { background: #7d9385; }
    QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
    QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }

    QDialogButtonBox, QMessageBox { dialogbuttonbox-buttons-have-icons: 0; }
)";

QPalette lightPalette() {
    QPalette palette;
    const auto set = [&](QPalette::ColorRole role, const char* normal, const char* disabled) {
        palette.setColor(QPalette::Active, role, QColor(normal));
        palette.setColor(QPalette::Inactive, role, QColor(normal));
        palette.setColor(QPalette::Disabled, role, QColor(disabled));
    };
    set(QPalette::Window, "#f5f7f3", "#f5f7f3");
    set(QPalette::WindowText, "#172c24", "#728176");
    set(QPalette::Base, "#ffffff", "#eef2ec");
    set(QPalette::AlternateBase, "#f1f6f0", "#eef2ec");
    set(QPalette::Text, "#172c24", "#728176");
    set(QPalette::PlaceholderText, "#6b7f73", "#8b988e");
    set(QPalette::Button, "#ffffff", "#eef2ec");
    set(QPalette::ButtonText, "#253e32", "#728176");
    set(QPalette::BrightText, "#ffffff", "#ffffff");
    set(QPalette::Light, "#ffffff", "#ffffff");
    set(QPalette::Midlight, "#eef2ec", "#eef2ec");
    set(QPalette::Mid, "#b4c4b8", "#d6dfd6");
    set(QPalette::Dark, "#8fa396", "#b4c4b8");
    set(QPalette::Shadow, "#4b6357", "#8fa396");
    set(QPalette::Highlight, "#266445", "#c5d0c6");
    set(QPalette::HighlightedText, "#ffffff", "#172c24");
    set(QPalette::Link, "#266445", "#728176");
    set(QPalette::LinkVisited, "#4b6357", "#728176");
    set(QPalette::ToolTipBase, "#ffffff", "#ffffff");
    set(QPalette::ToolTipText, "#172c24", "#172c24");
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    set(QPalette::Accent, "#266445", "#c5d0c6");
#endif
    return palette;
}

void colourMain(QPushButton* button, bool main) {
    if (button->property(mainAction).toBool() == main) return;
    button->setProperty(mainAction, main);
    button->style()->unpolish(button);
    button->style()->polish(button);
    button->updateGeometry();
}

bool accepts(QDialogButtonBox::ButtonRole role) {
    return role == QDialogButtonBox::AcceptRole || role == QDialogButtonBox::YesRole || role == QDialogButtonBox::ApplyRole;
}

// A question that defaults to Cancel or No gets no main action.
void colourDialog(QDialog* dialog) {
    if (auto* message = qobject_cast<QMessageBox*>(dialog)) {
        auto* chosen = message->defaultButton();
        for (auto* button : message->buttons()) {
            const auto role = QDialogButtonBox::ButtonRole(message->buttonRole(button));
            if (auto* push = qobject_cast<QPushButton*>(button)) colourMain(push, accepts(role) && (!chosen || chosen == push));
        }
        return;
    }
    bool found = false;
    for (auto* box : dialog->findChildren<QDialogButtonBox*>()) {
        if (box->window() != dialog) continue;
        for (auto* button : box->buttons()) {
            auto* push = qobject_cast<QPushButton*>(button);
            const bool main = push && !found && accepts(box->buttonRole(button));
            if (push) colourMain(push, main);
            found |= main;
        }
    }
}

// Keep custom controls and native Qt popups on the same palette.
QString darkColours(QString sheet) {
    static const std::pair<const char*, const char*> colours[] = {
        {"#f5f7f3","#151e1b"}, {"#172c24","#edf6f1"}, {"#253e32","#e3f1e9"},
        {"#244f3b","#a1e8be"}, {"#4b6357","#b5c9bf"}, {"#97331f","#ffaf9e"},
        {"#845510","#ffcf85"}, {"#eef2ec","#26342e"}, {"#f7f9f6","#202c26"},
        {"#eaf2e9","#324d40"}, {"#f1f6f0","#2e423a"}, {"#dcece0","#365b48"},
        {"#dce5dc","#31433a"}, {"#b4c4b8","#536f62"}, {"#dae3d9","#394e44"},
        {"#d6dfd6","#405448"}, {"#e4ebe3","#36483e"}, {"#cbd8cd","#51685c"},
        {"#c5d0c6","#465d50"}, {"#728176","#97a99f"}, {"#5d6d62","#9eb3a8"},
        {"#6b7f73","#a5baaf"}, {"#32704f","#9ad9af"}, {"#9ad9af","#659d7c"},
        {"#266445","#276c4b"}, {"#18342b","#10251e"}
    };
    sheet.replace("background: white", "background: #202e28");
    for (auto [from,to] : colours) sheet.replace(from,to);
    return sheet;
}

class Keeper : public QObject {
 public:
    explicit Keeper(QApplication& app) : QObject(&app), fallbackDark(app.palette().window().color().lightness()<128) {
        connect(app.styleHints(), &QStyleHints::colorSchemeChanged, this, [this]{ refresh(); });
        refresh();
        app.installEventFilter(this);
    }

    void refresh() {
        const auto scheme = qApp->styleHints()->colorScheme();
        const int choice = preference();
        dark = choice==2 || (!choice && (scheme==Qt::ColorScheme::Dark ||
                                         (scheme==Qt::ColorScheme::Unknown && fallbackDark)));
        palette = lightPalette();
        if (dark) {
            for (const auto group : {QPalette::Active,QPalette::Inactive,QPalette::Disabled}) {
                for (int i=0;i<QPalette::NColorRoles;++i) {
                    const auto role=QPalette::ColorRole(i);
                    auto name = palette.color(group,role).name();
                    if (name=="#ffffff" && role!=QPalette::HighlightedText && role!=QPalette::BrightText) name="#202e28";
                    palette.setColor(group,role,QColor(darkColours(name)));
                }
                palette.setColor(group,QPalette::Link,QColor("#a1e8be"));
            }
        }
        restore();
    }

 protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        const auto type = event->type();
        if (type == QEvent::Show) {
            if (auto* dialog = qobject_cast<QDialog*>(watched); dialog && dialog->isWindow()) colourDialog(dialog);
        } else if ((type == QEvent::ApplicationPaletteChange || type == QEvent::StyleChange || type == QEvent::ThemeChange) &&
                   !waiting && changed()) {
            waiting = true;
            QTimer::singleShot(0, this, [this] {
                waiting = false;
                if (changed()) restore();
            });
        }
        return false;
    }

 private:
    bool changed() const { return !style || QApplication::palette() != palette; }

    void restore() {
        if (!style) {
            style = QStyleFactory::create(QStringLiteral("Fusion"));
            QApplication::setStyle(style);
        }
        QApplication::setPalette(palette);
        const auto sheet = QString::fromLatin1(styleSheet);
        qApp->setStyleSheet(dark ? darkColours(sheet) : sheet);
    }

    QPalette palette;
    bool fallbackDark, dark{};
    QPointer<QStyle> style;
    bool waiting{};
};

QPointer<Keeper> keeper;
}  // namespace

int preference() {
    return qBound(0,QSettings().value("ui/appearance",0).toInt(),2);
}

void setPreference(int value) {
    QSettings().setValue("ui/appearance",value);
    if (keeper) keeper->refresh();
}

void apply(QApplication& app) {
    keeper = new Keeper(app);
}

void setMainAction(QPushButton* button) {
    colourMain(button, true);
}

QWidget* scrollable(QWidget* page) {
    auto* area = new QScrollArea;
    area->setObjectName("pageScroll");
    area->setFrameShape(QFrame::NoFrame);
    area->setWidgetResizable(true);
    area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    area->setWidget(page);
    area->viewport()->setAutoFillBackground(false);
    page->setAutoFillBackground(false);
    return area;
}

void reveal(QWidget* widget) {
    QTimer::singleShot(0, widget, [widget] {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        for (auto* parent = widget->parentWidget(); parent; parent = parent->parentWidget())
            if (auto* area = qobject_cast<QScrollArea*>(parent)) area->ensureWidgetVisible(widget, 0, 0);
    });
}

}  // namespace theme
