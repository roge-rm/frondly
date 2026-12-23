#pragma once

// Only for the file that owns the port, as the Linux header clashes with termios.h.

#include <cmath>

#include <QSerialPort>
#ifdef Q_OS_LINUX
#include <asm/termbits.h>
#include <sys/ioctl.h>
#endif

#include "PalmEndpoint.h"

inline bool setSerialRate(QSerialPort& port, uint32_t rate) {
    if (!port.setBaudRate(qint32(rate))) return false;
#if defined(Q_OS_LINUX) && defined(TCGETS2)
    // Linux takes a rate the port doesn't have and uses another one.
    termios2 used{};
    if (!ioctl(int(port.handle()), TCGETS2, &used) && std::abs(double(used.c_ospeed) - rate) > rate * 0.03) return false;
#endif
    return true;
}

// The highest rate up to 115200 an open port takes, or zero if it can't go back to the start rate.
inline uint32_t highestSerialRate(QSerialPort& port) {
    uint32_t highest = frondSync::SerialRate::startRate;
    for (const uint32_t rate : {115200, 57600, 38400, 19200}) {
        if (!setSerialRate(port, rate)) continue;
        highest = rate;
        break;
    }
    return setSerialRate(port, frondSync::SerialRate::startRate) ? highest : 0;
}

inline bool PalmEndpoint::sent(QSerialPort& port) const {
    if (pipe->PendingToDevice() || port.bytesToWrite()) return false;
#ifdef Q_OS_LINUX
    int queued = 0;
    if (!ioctl(int(port.handle()), TIOCOUTQ, &queued) && queued) return false;
#endif
    return true;
}

inline void PalmEndpoint::FollowRate(QSerialPort& port) {
    uint32_t next;
    {
        std::lock_guard lock(mutex);
        next = wanted;
    }
    if (!next) return;
    const auto now = Clock::now();
    if (step == Step::idle) {
        step = Step::draining;
        started = since = now;
    }
    if (step == Step::draining) {
        if (now - started < drainLimit && !sent(port)) since = now;
        // The port can still be sending from its own buffer.
        if (now - since < drainTime) return;
        if (!setSerialRate(port, next)) return answer(false);
        step = Step::settling;
        since = now;
    }
    if (now - since >= settleTime) answer(true);
}
