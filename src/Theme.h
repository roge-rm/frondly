#pragma once

class QApplication;
class QPushButton;
class QWidget;

namespace theme {

// 0 follows the system, 1 is light and 2 is dark.
int preference();
void setPreference(int value);
void apply(QApplication& app);

// Colours the main action of a page. Dialogs get theirs from their button roles.
void setMainAction(QPushButton* button);

// Puts a page in a scroll area for when the window is small.
QWidget* scrollable(QWidget* page);

// Scrolls to a widget once the layout has caught up with its new text.
void reveal(QWidget* widget);

}  // namespace theme
