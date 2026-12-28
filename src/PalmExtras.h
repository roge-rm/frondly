#pragma once
#include "sync/PalmDb.h"
#include <QImage>
#include <QStringList>

namespace palmExtras {
struct Expenses {
    QList<QStringList> rows;
    int skipped{};
    QByteArray csv() const;
};
Expenses expenses(const frondSync::PalmDb& db);
QByteArray decodeImaWave(QByteArrayView stream);
QByteArray voice(const frondSync::PalmDb& db);
QImage drawing(const frondSync::Bytes& bytes, QString& title);
void show(QWidget* parent, const QString& name, const QByteArray& bytes);
}
