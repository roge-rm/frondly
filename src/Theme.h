#pragma once

class QApplication;
class QPushButton;
class QWidget;

namespace theme {

// Gives every page and dialog the light theme, and keeps it when the desktop's theme changes.
void apply(QApplication& app);

// Colours the main action of a page. Dialogs get theirs from their button roles.
void setMainAction(QPushButton* button);

// Puts a page in a scroll area for when the window is small.
QWidget* scrollable(QWidget* page);

// Scrolls to a widget once the layout has caught up with its new text.
void reveal(QWidget* widget);

}  // namespace theme
