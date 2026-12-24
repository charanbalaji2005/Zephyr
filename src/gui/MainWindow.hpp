#pragma once
// src/gui/MainWindow.hpp
//
// A Zephyr window: header (tabs + tool buttons), sidebar, the tab pages,
// the command palette overlay, and every keyboard-bindable action.

#include <QHash>
#include <QMainWindow>
#include <QPointer>

#include "../config/session_state.hpp"
#include "PtyBridge.hpp"

class QAction;
class QMenu;
class QStackedWidget;
class QTabBar;

namespace zephyr::gui {

class CommandPalette;
class KittyTabBar;
class SettingsDialog;
class TabPage;
class TerminalPane;
class WindowFrame;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    // Opens `initial` if given; else restores `session` if given and
    // non-empty; else opens one tab with the default profile.
    explicit MainWindow(const config::SessionState* session = nullptr, const LaunchSpec* initial = nullptr,
                        QWidget* parent = nullptr);
    ~MainWindow() override;

    void openTab(const LaunchSpec& spec);
    void openProfile(const QString& name);
    void openSsh(const QString& name);
    config::SessionState sessionState() const;

    static int windowCount();

protected:
    void closeEvent(QCloseEvent* e) override;

private:
    void buildUi();
    void createActions();
    void applyKeybindings();
    void applySettings();
    void refreshIcons();
    void rebuildPalette();
    void rebuildNewTabMenu();

    int addPage(TabPage* page);
    void closeTab(int index);
    TabPage* pageAt(int index) const;
    TabPage* currentPage() const;
    TerminalPane* currentPane() const;
    void onCurrentTabChanged(int index);
    void updateTabTitle(TabPage* page);
    void updateWindowTitle();
    void showPaneMenu(TerminalPane* pane, const QPoint& global_pos);
    void openSettings(const QString& page = QString());
    void showAbout();
    bool confirmClose(const QString& what);
    LaunchSpec resolveSpec(const std::string& profile, const std::string& cwd) const;
    LaunchSpec defaultSpec() const;

    QTabBar* tabs_ = nullptr;          // hidden model
    KittyTabBar* kitty_tabs_ = nullptr; // what is painted
    QStackedWidget* pages_ = nullptr;
    CommandPalette* palette_ = nullptr;
    QMenu* new_tab_menu_ = nullptr;
    QHash<QString, QAction*> actions_;
    QList<QAction*> dynamic_actions_; // profiles / hosts / themes for the palette
    QPointer<SettingsDialog> settings_;
    WindowFrame* frame_ = nullptr;
    bool frameless_ = false;
    bool closing_ = false;
};

} // namespace zephyr::gui
