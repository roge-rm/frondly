#include <QListWidget>
#include "AppWindow.h"
#include "Recovery.h"
#include "NotePreview.h"
#include "PalmExtras.h"
#include "SyncWindow.h"

#include <QDialogButtonBox>
#include <QFileDialog>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

namespace {
bool palmViewer(const recovery::Item& item) {
    return item.label=="npadDB" || item.label=="ExpenseDB" ||
           (item.creator==frondSync::FourCc("Vpad") && item.type==frondSync::FourCc("strm"));
}
}

void AppWindow::browseBackup(QString folder, QString other) try {
    if (busy() || connected) return;
    if (folder.isEmpty()) folder = QFileDialog::getExistingDirectory(this, tr("Open dated backup"));
    if (folder.isEmpty()) return;
    const auto source = recovery::open(folder);
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Dated backups"));
    QVBoxLayout layout(&dialog);
    QLabel description;
    description.setTextFormat(Qt::PlainText);
    description.setWordWrap(true);
    layout.addWidget(&description);
    QLineEdit search;
    search.setPlaceholderText(tr("Search records and files"));
    layout.addWidget(&search);
    QTableWidget rows(0, 3);
    rows.setHorizontalHeaderLabels({tr("Change"), tr("Item type"), tr("Item")});
    rows.setEditTriggers(QAbstractItemView::NoEditTriggers);
    rows.setSelectionBehavior(QAbstractItemView::SelectRows);
    rows.horizontalHeader()->setStretchLastSection(true);
    layout.addWidget(&rows);
    QDialogButtonBox buttons(QDialogButtonBox::Close);
    layout.addWidget(&buttons);
    auto* preview = buttons.addButton(tr("View…"), QDialogButtonBox::ActionRole);
    auto* compare = buttons.addButton(tr("Compare date…"), QDialogButtonBox::ActionRole);
    auto* recover = buttons.addButton(tr("Recover to new profile…"), QDialogButtonBox::ActionRole);
    auto* live = buttons.addButton(tr("Compare device…"), QDialogButtonBox::ActionRole);
    auto* restore = buttons.addButton(tr("Restore to Palm…"), QDialogButtonBox::ActionRole);
    const auto* device = selectedDevice();
    live->setEnabled(device);
    restore->setVisible(device && !DeviceConnection::usesActiveSync(device->mode));
    auto selection = [&] {
        QStringList keys;
        for (const auto& index : rows.selectionModel()->selectedRows())
            if (!rows.isRowHidden(index.row())) keys << index.data(Qt::UserRole).toString();
        return keys;
    };
    auto update = [&] {
        const auto keys = selection();
        const auto selected = source.items.value(keys.value(0));
        preview->setEnabled(keys.size() == 1 && !selected.path.isEmpty() &&
            (palmViewer(selected) || selected.label.endsWith(".pwi", Qt::CaseInsensitive) || selected.label.endsWith(".wav", Qt::CaseInsensitive)));
        restore->setEnabled(source.omissions.empty() && keys.size() == 1 && source.items.value(keys.first()).palm);
        recover->setEnabled(source.omissions.empty() && !keys.empty() && std::all_of(keys.begin(), keys.end(), [&](const auto& key) {
            const auto item = source.items.value(key);
            return item.document || item.record.has_value();
        }));
    };
    auto filter = [&] {
        for (int i = 0; i < rows.rowCount(); ++i)
            rows.setRowHidden(i, !rows.item(i, 2)->text().contains(search.text(), Qt::CaseInsensitive));
        update();
    };
    auto show = [&](const QString& path) {
        const auto target = path.isEmpty() ? recovery::Copy{} : recovery::open(path);
        auto text = tr("Source   %1   %2   %3").arg(source.date, source.identity, source.os);
        if (!path.isEmpty()) text += tr("\nTarget   %1   %2   %3").arg(target.date, target.identity, target.os);
        if (!source.omissions.empty()) text += tr("\nPartial source, browsing only. Skipped %1").arg(source.omissions.join(", "));
        if (!target.omissions.empty()) text += tr("\nPartial target. Skipped %1").arg(target.omissions.join(", "));
        if (device) text += tr("\nSelected device   %1").arg(device->name);
        description.setText(text);
        rows.setColumnHidden(0, path.isEmpty());
        rows.setRowCount(0);
        auto append = [&](const QString& key, const recovery::Item* from, const recovery::Item* to) {
            const auto& item = from ? *from : *to;
            const int i = rows.rowCount();
            rows.insertRow(i);
            const bool unknown = (!from && !source.omissions.empty()) || (!to && !target.omissions.empty());
            auto* state = new QTableWidgetItem(path.isEmpty() ? QString{} : unknown ? tr("Unknown") : recovery::change(from, to));
            state->setData(Qt::UserRole, key);
            rows.setItem(i, 0, state);
            rows.setItem(i, 1, new QTableWidgetItem(item.unit));
            rows.setItem(i, 2, new QTableWidgetItem(item.label));
        };
        for (auto it = source.items.begin(); it != source.items.end(); ++it) {
            const auto found = target.items.find(it.key());
            append(it.key(), &it.value(), found == target.items.end() ? nullptr : &found.value());
        }
        for (auto it = target.items.begin(); it != target.items.end(); ++it)
            if (!source.items.contains(it.key())) append(it.key(), nullptr, &it.value());
        rows.resizeColumnToContents(0);
        rows.resizeColumnToContents(1);
        filter();
    };
    show(other);
    connect(&buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(&rows, &QTableWidget::itemSelectionChanged, &dialog, update);
    connect(&search, &QLineEdit::textChanged, &dialog, filter);
    connect(preview, &QPushButton::clicked, &dialog, [&] {
        const auto item = source.items.value(selection().value(0));
        try {
            const auto bytes = recovery::contents(folder, item);
            if (palmViewer(item)) palmExtras::show(&dialog, item.label, bytes);
            else notes::show(&dialog, item.label, bytes);
        }
        catch (const std::exception& e) { QMessageBox::warning(&dialog, dialog.windowTitle(), QString::fromUtf8(e.what())); }
    });
    connect(compare, &QPushButton::clicked, &dialog, [&] {
        const auto path = QFileDialog::getExistingDirectory(&dialog, tr("Compare with dated backup"));
        if (path.isEmpty()) return;
        try { show(path); }
        catch (const std::exception& e) { QMessageBox::warning(&dialog, dialog.windowTitle(), QString::fromUtf8(e.what())); }
    });
    connect(live, &QPushButton::clicked, &dialog, [&] {
        dialog.accept();
        navigation->setCurrentRow(devicesPage);
        startConnection(true, {}, folder);
    });
    connect(restore, &QPushButton::clicked, &dialog, [&] {
        const auto key = selection().value(0);
        dialog.accept();
        navigation->setCurrentRow(devicesPage);
        startConnection(true, {folder.toStdString(), key.toStdString(), source.items.value(key).hash.toStdString()});
    });
    connect(recover, &QPushButton::clicked, &dialog, [&] {
        const auto keys = selection();
        const auto name = QInputDialog::getText(&dialog, tr("Recover %1 items").arg(keys.size()), tr("New profile name")).trimmed();
        if (name.isEmpty()) return;
        qint64 id{};
        const auto error = portable::recover(root, name, source, keys, id);
        if (!error.isEmpty()) return void(QMessageBox::warning(&dialog, dialog.windowTitle(), error));
        dialog.accept();
        profiles->refresh();
        profiles->selectProfile(id);
        navigation->setCurrentRow(personalPage);
        updateSources();
        QMessageBox::information(this, tr("Recovery"), tr("Sync is paused. Check the records and Files folder, then choose "
            "Review imported profile. Assign the device separately. The original is in Offline/Original."));
    });
    dialog.resize(950, 540);
    dialog.exec();
} catch (const std::exception& e) {
    QMessageBox::warning(this, tr("Dated backups"), QString::fromUtf8(e.what()));
}
