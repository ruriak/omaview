#pragma once

#include <QSize>
#include <QString>
#include <QStringList>

namespace hyprland {

// Asks Hyprland to resize this process's window and center it again. A
// floating window there keeps the size it opened at when the app resizes
// itself, showing what's drawn at the new size clipped to the old one; the
// compositor has to do it. False when this isn't Hyprland.
bool reshape(QSize size);

// Brings the window of a program omaview just started to the front and gives
// it the keyboard. A Wayland client can't raise its own window, so omaview
// asks the compositor once it opens, matching the child's pid or one of the
// window classes the program may announce. Does nothing outside Hyprland;
// tests pass a fake hyprctl and their own event socket.
void focusWhenOpened(const QStringList &classes, qint64 pid, const QString &hyprctl = {},
                     const QString &events = {});

}  // namespace hyprland
