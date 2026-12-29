#pragma once
#include "Rescue.h"
#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QStringList>
#include <QIODevice>
#include <memory>

class QWidget;
namespace storage {
struct Entry {
    QString name;
    qint64 size = -1;
    bool folder = false, locked = false;
    QDateTime modified;
    QString description;
    bool resource=false;
};
using Progress = std::function<void(qint64,qint64)>;
using Sink = std::function<void(QByteArrayView)>;
struct Store {
    QString label;
    bool locked = false, databases = false;
    std::function<qint64()> available;
    std::function<QList<Entry>(QString)> list;
    std::function<void(QString,Sink)> read;
    std::function<void(QString,QIODevice&,QDateTime,const Progress&)> create;
    std::function<void(QString)> mkdir, remove;
    std::function<void(QString,QString)> rename;
    std::function<void(QString)> validate;
    std::function<QString(QByteArray)> install;
};
using Stores = QList<Store>;
using Alive = std::function<bool()>;
using Session = std::function<void(Stores,const Alive&,QString)>;
struct Browser { Session run; };
std::shared_ptr<Browser> window(QWidget*,QString,QString,QString);
using Install = std::function<bool(const frondSync::PalmDb&,std::string&)>;
Stores palm(frondSync::DlpClient&,frondSync::PacketLink&,const frondSync::SysInfo&,
            std::vector<frondSync::DbInfo>,frondSync::ReadPalm,Install);
Store mobile(FrondRapi*);
Store local(QString);
void require(bool,QString);
void validName(QString);
QString key(QString);
QString id();
QList<Entry> listing(Store&,QString);
QByteArray fetch(Store&,QString,QIODevice* = nullptr,qint64 expected = -1,const Progress& = {});
void send(Store&,QString,QString,const QByteArray& previous = {},QDateTime = {},const std::function<void()>& guard = {},QByteArray expected = {},const Progress& = {});
QString recover(Store&,QString,QString,QByteArray expected = {});
QString exportName(const Entry&,bool databases);
QByteArray download(Store&,QString,const Entry&,QString,bool replace,const Progress& = {});
QString snapshot(Store&,QString,QString,const std::function<void(QString)>&,const Progress& = {});
struct BackupFile { qint64 size; QByteArray digest; };
using BackupFiles = QMap<QString,BackupFile>;
BackupFiles backupFiles(QString);
QString restoreFiles(QString,const BackupFiles&,QString,const Progress& = {});
void restoreDialog(QWidget*,QString,QString folder = {});
struct EditMarker {
    QString path;
    QByteArray digest;
    void begin(Store&,QString);
    void check(Store&) const;
    void finish(Store&);
};
bool matches(const frondSync::PalmDb&,const frondSync::PalmDb&);
void checkPair(QString,QString,QString,QJsonArray);
QJsonObject pairFolders(Store&,QString,QString,QString,QString,QString,QJsonArray);
struct FolderPreview { QByteArray fingerprint; QStringList changes; int removed{}, linked{}; };
QString sync(Store&,QJsonObject,QString,FolderPreview* preview=nullptr,const FolderPreview* approved=nullptr);
}
