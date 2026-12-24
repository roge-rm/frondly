#pragma once

#include <vector>

#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#include <QByteArray>
#include <QList>
#include <QString>

#include "PalmUsb.h"

// A Palm on a USB cable, with a pseudoterminal for each of its ports.
struct UsbCable {
    struct Port {
        int master{-1};
        QString path;
        QByteArray heard;
    };
    std::vector<Port> ports;
    QString device;

    explicit UsbCable(int count = 2, mode_t access = 0600) {
        static int connected = 0;
        device = QStringLiteral("palm#%1").arg(++connected);
        for (int i = 0; i < count; ++i) {
            const int master = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK);
            if (master < 0 || grantpt(master) || unlockpt(master)) qFatal("pseudoterminal");
            // What the Palm sends before the port is open stays as it is.
            termios settings{};
            tcgetattr(master, &settings);
            cfmakeraw(&settings);
            tcsetattr(master, TCSANOW, &settings);
            ports.push_back({master, QString::fromLocal8Bit(ptsname(master)), {}});
        }
        allow(access);
    }
    ~UsbCable() { unplug(); }
    UsbCable(const UsbCable&) = delete;
    UsbCable& operator=(const UsbCable&) = delete;
    void allow(mode_t access) {
        for (const auto& port : ports) chmod(port.path.toLocal8Bit().constData(), access);
    }
    void unplug() {
        for (const auto& port : ports) close(port.master);
        ports.clear();
    }
    QList<PalmUsbPort> list() const {
        QList<PalmUsbPort> found;
        for (size_t i = 0; i < ports.size(); ++i) found.append({device, int(i), ports[i].path});
        return found;
    }
    // Keeps what the desktop sends to each port.
    void listen() {
        for (auto& port : ports) {
            char chunk[256];
            const auto count = read(port.master, chunk, sizeof(chunk));
            if (count > 0) port.heard.append(chunk, count);
        }
    }
};
