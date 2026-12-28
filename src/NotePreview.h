#pragma once
#include <QImage>
#include <QPolygon>
#include <QString>

namespace notes {
struct Part {
    int paragraph{}, id{};
    QList<QPolygon> strokes;
    QByteArray wave;
    QImage image() const;
};
struct Preview {
    QString text;
    QList<Part> parts;
    bool incomplete{};
};
struct Export {
    QString folder;
    int skipped{};
};
Export exportFolder(const QString& parent, const QString& name, const QByteArray& original, const Preview& note);
struct Audio {
    int rate{}, channels{}, bits{};
    QByteArray samples;
    qint64 milliseconds() const;
};
Audio audio(QByteArrayView data);
Preview read(const QByteArray& data);
bool outsideBackup(const QString& path);
void saveCopy(QWidget& dialog, const QString& name, const QString& fileName, const QByteArray& data);
void show(QWidget* parent, const QString& name, const QByteArray& original, const QByteArray& decoded = {});
}
