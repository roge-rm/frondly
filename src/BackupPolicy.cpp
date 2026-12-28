#include "BackupPolicy.h"
#include "Rescue.h"
#include <QLocale>
#include <QSet>

#include <algorithm>
#include <stdexcept>

#include <QCryptographicHash>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonDocument>
#include <QLabel>
#include <QListWidget>
#include <QLockFile>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSpinBox>

namespace BackupPolicy {
namespace {
QString key(const QString& id) {
    return "Frondly-" + QString::fromLatin1(QCryptographicHash::hash(id.toUtf8(), QCryptographicHash::Sha256).toHex().left(24));
}

QString path(const QString& root, const QString& id) {
    return QDir(root).filePath(key(id) + ".json");
}

QJsonObject read(const QString& fileName) {
    QFile file(fileName);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

QJsonObject settings(const QString& root, const QString& id) {
    const auto name = path(root, id);
    if (!QFileInfo::exists(name)) return {};
    const auto data = read(name);
    if (data.value("version").toInt() != 1 || data.value("deviceId").toString() != id ||
        data.value("every").toInt(-1) < 0 || data.value("days").toInt(-1) < 0)
        throw std::runtime_error("Cannot read the backup schedule.");
    return data;
}

template<class Change>
void update(const QString& root, const QString& id, Change change) {
    const auto name = path(root, id);
    QLockFile lock(name + ".lock");
    if (!lock.tryLock(100)) throw std::runtime_error("Backup settings are in use.");
    auto data = settings(root, id);
    if (!change(data)) return;
    data["version"] = 1;
    data["deviceId"] = id;
    QSaveFile file(name);
    const auto bytes = QJsonDocument(data).toJson();
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        throw std::runtime_error("Cannot save the backup schedule.");
}

struct Copy {
    QString name, identity;
    QDateTime date;
    qint64 size{};
    bool pinned{};
};

QList<Copy> copies(const QString& folder, const QString& id) {
    QList<Copy> result;
    if (folder.isEmpty() || QFileInfo(folder).isSymLink()) return result;
    static const QRegularExpression format("^Frondly-[0-9]{8}-[0-9]{6}-[a-zA-Z0-9]{6}$");
    for (const auto& dir : QDir(folder).entryInfoList(QDir::Dirs | QDir::NoSymLinks | QDir::NoDotAndDotDot)) {
        if (!format.match(dir.fileName()).hasMatch()) continue;
        const QDir tree(dir.filePath());
        const auto json = read(tree.filePath("Inventory.json"));
        const auto date = QDateTime::fromString(json.value("created").toString(), Qt::ISODate);
        if (!date.isValid() || json.value("deviceId").toString() != id || json.value("version").toInt() != 1 ||
            json.value("state").toString() != "complete" || !json.value("files").isArray()) continue;
        Copy item{dir.fileName(), json.value("identity").toString(), date};
        for (const auto& file : tree.entryInfoList(QDir::Files | QDir::Hidden | QDir::NoSymLinks))
            item.size += file.size();
        item.pinned = tree.exists(".keep");
        result.append(item);
    }
    std::sort(result.begin(), result.end(), [](const Copy& a, const Copy& b) {
        return a.date == b.date ? a.name > b.name : a.date > b.date;
    });
    return result;
}

QString folderFor(const QString& parent, const QString& id) {
    return parent.isEmpty() ? QString{} : QDir(parent).filePath(key(id));
}
}

void save(const QString& root, const QString& id, const Settings& values) {
    if (values.every || values.days) {
        const auto dest = QDir(values.parent).canonicalPath();
        const auto relative = QDir(QDir(root).canonicalPath()).relativeFilePath(dest);
        if (values.parent.isEmpty() || dest.isEmpty() ||
            (QDir::isRelativePath(relative) && relative != ".." && !relative.startsWith("../")))
            throw std::runtime_error("Choose an existing folder outside the sync profiles.");
    }
    update(root, id, [&](QJsonObject& data) {
        if (data.value("parent").toString() != values.parent) data = {};
        data["parent"] = values.parent;
        data["every"] = values.every;
        data["days"] = values.days;
        data["keep"] = values.keep;
        data["expire"] = values.expire;
        return true;
    });
}

bool enabled(const QString& root, const QString& id) {
    const auto data = settings(root, id);
    return data.value("every").toInt() || data.value("days").toInt();
}

QString due(const QString& root, const QString& id, const QString& identity) {
    const auto data = settings(root, id);
    const int every = data.value("every").toInt(), days = data.value("days").toInt();
    if (!every && !days) return {};
    const auto parent = data.value("parent").toString();
    const auto folder = folderFor(parent, id);
    if (parent.isEmpty() || !QDir(parent).exists() || QFileInfo(folder).isSymLink() || !QDir().mkpath(folder))
        throw std::runtime_error("The backup folder is unavailable.");
    const auto last = data.value("last").toString();
    const auto date = QDateTime::fromString(data.value("date").toString(), Qt::ISODate);
    if (!date.isValid() || last.isEmpty() || data.value("identity").toString() != identity ||
        !frondSync::VerifyBackup(QDir(folder).filePath(last)) ||
        (every && data.value("count").toInt() >= every) ||
        (days && date.addDays(days) <= QDateTime::currentDateTimeUtc())) return folder;
    return {};
}

void completed(const QString& root, const QString& id, const QString& identity) {
    update(root, id, [&](QJsonObject& data) {
        if (data.isEmpty()) return false;
        const auto dir = folderFor(data.value("parent").toString(), id);
        auto list = copies(dir, id);
        list.removeIf([&](const auto& copy) { return copy.identity != identity; });
        if (!list.empty() && !frondSync::VerifyBackup(QDir(dir).filePath(list.first().name)))
            throw std::runtime_error("The latest backup could not be verified.");
        data["identity"] = identity;
        if (list.isEmpty()) throw std::runtime_error("No complete backup was found.");
        data["last"] = list.first().name;
        data["date"] = list.first().date.toUTC().toString(Qt::ISODateWithMs);
        data["count"] = 0;
        return true;
    });
}

void synced(const QString& root, const QString& id) {
    update(root, id, [](QJsonObject& data) {
        if (!data.value("every").toInt()) return false;
        data["count"] = data.value("count").toInteger() + 1;
        return true;
    });
}

QStringList candidates(const QString& folder, const QString& id, int keep, int expire) {
    const auto list = copies(folder, id);
    QStringList result;
    const auto cutoff = QDateTime::currentDateTimeUtc().addDays(-expire);
    QHash<QString, int> counts;
    for (const auto& item : list) {
        if (item.identity.isEmpty()) continue;
        const int i = counts[item.identity]++;
        if (!i) continue;
        if (!item.pinned && ((keep && i >= keep) || (expire && item.date < cutoff))) result << item.name;
    }
    return result;
}

QString folder(const QString& root, const QString& id) {
    return folderFor(settings(root, id).value("parent").toString(), id);
}

namespace {
bool removeCopy(const QString& folder, const QString& name) {
    const QDir dir(QDir(folder).filePath(name));
    if (QFileInfo(dir.path()).isSymLink() || dir.exists(".keep") || !frondSync::VerifyBackup(dir.path())) return false;
    QSet<QString> expected{"Inventory.json", "Inventory.txt"};
    for (const auto value : read(dir.filePath("Inventory.json")).value("files").toArray())
        expected.insert(value.toObject().value("path").toString());
    const auto entries = dir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
    for (const auto& file : entries)
        if (file.isSymLink() || !file.isFile() || !expected.contains(file.fileName())) return false;
    for (const auto& file : entries)
        if (!QFile::remove(file.filePath())) return false;
    return QDir(folder).rmdir(name);
}

}

bool pruneConfirmed(const QString& folder, const QString& id, int keep, int expire, const QStringList& names) {
    const auto all = copies(folder, id);
    if (all.empty() || candidates(folder, id, keep, expire) != names) return false;
    QSet<QString> checked;
    for (const auto& copy : all) {
        if (checked.contains(copy.identity)) continue;
        if (!frondSync::VerifyBackup(QDir(folder).filePath(copy.name))) return false;
        checked.insert(copy.identity);
    }
    for (const auto& name : names)
        if (!removeCopy(folder, name)) return false;
    return true;
}

namespace {
void showDialog(QWidget* parent, const QString& root, const QString& id) {
    const auto data = settings(root, id);
    QDialog dialog(parent);
    dialog.setWindowTitle(QObject::tr("Backups before sync"));
    QFormLayout form(&dialog);
    auto location = data.value("parent").toString();
    QPushButton choose(QObject::tr("Choose folder…"));
    QLabel pathLabel(location);
    pathLabel.setTextFormat(Qt::PlainText);
    pathLabel.setWordWrap(true);
    form.addRow(&choose, &pathLabel);
    auto number = [&](const QString& label, const char* field, const QString& suffix) {
        auto* spin = new QSpinBox(&dialog);
        spin->setRange(0, 100000);
        spin->setSuffix(suffix);
        spin->setSpecialValueText(QObject::tr("Off"));
        spin->setValue(data.value(field).toInt());
        form.addRow(label, spin);
        return spin;
    };
    auto* every = number(QObject::tr("Require a backup every"), "every", QObject::tr(" syncs"));
    auto* days = number(QObject::tr("Or every"), "days", QObject::tr(" days"));
    auto* keep = number(QObject::tr("Keep the latest"), "keep", QObject::tr(" copies"));
    auto* expire = number(QObject::tr("Suggest removing copies older than"), "expire", QObject::tr(" days"));
    QPushButton pin(QObject::tr("Keep indefinitely"));
    QListWidget list;
    list.setMinimumSize(460, 180);
    QLabel usage;
    form.addRow(&list);
    form.addRow(&usage);
    QPushButton prune(QObject::tr("Remove listed copies…"));
    form.addRow(&pin, &prune);
    QDialogButtonBox buttons(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    form.addRow(&buttons);
    QStringList proposal;
    const auto refresh = [&] {
        const auto dir = folderFor(location, id);
        proposal = candidates(dir, id, keep->value(), expire->value());
        list.clear();
        qint64 total{}, removed{};
        for (const auto& copy : copies(dir, id)) {
            const bool drop = proposal.contains(copy.name);
            total += copy.size;
            if (drop) removed += copy.size;
            const auto state = copy.pinned ? QObject::tr("Pinned") : drop ? QObject::tr("Remove") : QObject::tr("Keep");
            auto* row = new QListWidgetItem(QString("%1   %2   %3").arg(copy.name, QLocale().formattedDataSize(copy.size), state), &list);
            row->setData(Qt::UserRole, copy.name);
            row->setData(Qt::UserRole + 1, copy.pinned);
        }
        usage.setText(QObject::tr("Complete copies use %1. Removing %2 would free %3.")
            .arg(QLocale().formattedDataSize(total)).arg(proposal.size()).arg(QLocale().formattedDataSize(removed)));
        prune.setEnabled(!proposal.isEmpty());
        pin.setEnabled(false);
    };
    QObject::connect(&choose, &QPushButton::clicked, [&] {
        const auto selected = QFileDialog::getExistingDirectory(&dialog, QObject::tr("Backup folder"), location);
        if (selected.isEmpty()) return;
        location = selected;
        pathLabel.setText(location);
        refresh();
    });
    for (auto* spin : {keep, expire}) QObject::connect(spin, &QSpinBox::valueChanged, refresh);
    QObject::connect(&list, &QListWidget::currentItemChanged, [&](QListWidgetItem* item) {
        pin.setEnabled(item);
        pin.setText(item && item->data(Qt::UserRole + 1).toBool() ? QObject::tr("Unpin") : QObject::tr("Keep indefinitely"));
    });
    QObject::connect(&pin, &QPushButton::clicked, [&] {
        const auto* row = list.currentItem();
        if (!row) return;
        const auto dir = folderFor(location, id);
        const auto path = QDir(dir).filePath(row->data(Qt::UserRole).toString());
        QFile mark(QDir(path).filePath(".keep"));
        if (QFileInfo(dir).isSymLink() || QFileInfo(path).isSymLink() ||
            !(row->data(Qt::UserRole + 1).toBool() ? mark.remove() : mark.open(QIODevice::WriteOnly | QIODevice::NewOnly)))
            QMessageBox::warning(&dialog, dialog.windowTitle(), QObject::tr("Could not change the pin."));
        refresh();
    });
    QObject::connect(&prune, &QPushButton::clicked, [&] {
        const auto dir = folderFor(location, id);
        const auto names = proposal;
        if (QMessageBox::question(&dialog, dialog.windowTitle(),
            QObject::tr("Permanently remove these copies now?\n%1").arg(names.join('\n')),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
        if (!pruneConfirmed(dir, id, keep->value(), expire->value(), names))
            QMessageBox::warning(&dialog, dialog.windowTitle(),
            QObject::tr("Removal stopped. Check the copies and the latest backup."));
        refresh();
    });
    QObject::connect(&buttons, &QDialogButtonBox::accepted, [&] {
        try {
            save(root, id, {location, every->value(), days->value(), keep->value(), expire->value()});
            dialog.accept();
        } catch (const std::exception& error) {
            QMessageBox::warning(&dialog, dialog.windowTitle(), QString::fromUtf8(error.what()));
        }
    });
    QObject::connect(&buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    refresh();
    dialog.exec();
}
}

void configure(QWidget* parent, const QString& root, const QString& id) {
    try {
        showDialog(parent, root, id);
    } catch (const std::exception& error) {
        QMessageBox::warning(parent, QObject::tr("Backups"), QString::fromUtf8(error.what()));
    }
}
}
