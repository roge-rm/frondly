#include "AppWindow.h"
#include "LegacyImport.h"
#include "SyncWindow.h"

#include <QFileDialog>
#include <QCheckBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QWizard>

void AppWindow::importDesktop() {
    if (busy()) return;
    QList<legacy::Row> rows;
    QList<QTreeWidgetItem*> items;
    QWizard wizard(this);
    QWizardPage source, preview;
    wizard.setWindowTitle(tr("Recover desktop data"));
    wizard.resize(960, 600);
    source.setTitle(tr("Choose files or user folders"));
    preview.setTitle(tr("Choose what to copy into a new profile"));
    wizard.addPage(&source);
    wizard.addPage(&preview);
    auto* layout = new QVBoxLayout(&source);
    auto* list = new QListWidget;
    layout->addWidget(list);
    auto* buttons = new QHBoxLayout;
    layout->addLayout(buttons);
    auto add = [&](QString title, auto action) {
        auto* button = new QPushButton(title);
        buttons->addWidget(button);
        connect(button, &QPushButton::clicked, &wizard, action);
    };
    add(tr("Add files…"), [&] {
        list->addItems(QFileDialog::getOpenFileNames(&wizard, tr("Open desktop files")));
    });
    add(tr("Add folder…"), [&] {
        const auto path = QFileDialog::getExistingDirectory(&wizard, tr("Open a user folder or portable profile"));
        if (!path.isEmpty()) list->addItem(path);
    });
    add(tr("Remove from list"), [&] { delete list->takeItem(list->currentRow()); });

    auto* pst = new QCheckBox(tr("Preview the first selected PST file with readpst (no import)"));
    layout->addWidget(pst);
#ifndef Q_OS_LINUX
    pst->hide();
#endif
    auto* page = new QVBoxLayout(&preview);
    auto* name = new QLineEdit;
    name->setPlaceholderText(tr("New profile name"));
    page->addWidget(name);
    auto* tree = new QTreeWidget;
    tree->setHeaderLabels({tr("Source"), tr("Format"), tr("Result"), tr("Fields")});
    page->addWidget(tree);
    auto* summary = new QLabel;
    page->addWidget(summary);
    auto count = [&] {
        int checked = 0, available = 0, previews = 0;
        for (qsizetype i = 0; i < items.size(); ++i) {
            const auto& row = rows.at(i);
            if (row.record || row.document) {
                ++available;
                checked += items.at(i)->checkState(0) == Qt::Checked;
            } else if (row.preview) ++previews;
        }
        summary->setText(tr("%1 of %2 selected, %3 preview only, %4 skipped")
            .arg(checked).arg(available).arg(previews).arg(items.size() - available - previews));
        wizard.button(QWizard::FinishButton)->setEnabled(checked && !name->text().trimmed().isEmpty());
    };
    connect(name, &QLineEdit::textChanged, &wizard, count);
    connect(tree, &QTreeWidget::itemChanged, &wizard, count);
    connect(&wizard, &QWizard::currentIdChanged, &wizard, [&](int) {
        if (wizard.currentPage() != &preview) return;
        QSignalBlocker block(tree);
        tree->clear();
        items.clear();
        QStringList paths;
        for (int i = 0; i < list->count(); ++i) paths << list->item(i)->text();
        rows = legacy::scan(paths, pst->isChecked());
        QMap<QString,QTreeWidgetItem*> groups;
        for (const auto& row : rows) {
            auto*& group = groups[row.path];
            if (!group) {
                group = new QTreeWidgetItem(tree, {row.path,row.format});
                group->setToolTip(0,row.path);
                group->setToolTip(1,row.format);
                group->setExpanded(true);
            }
            QStringList fields;
            QString kind;
            if (row.record || row.preview) {
                const auto& r = row.record ? *row.record : *row.preview;
                kind = QString::fromLatin1(frondSync::PimKindName(r.kind));
                if (r.secret) fields << tr("Private");
                else {
                    if (!r.category.empty()) fields << "category = " + QString::fromStdString(r.category);
                    for (const auto& [key,value] : r.fields)
                        fields << QString::fromStdString(key + " = " + value);
                }
            }
            auto* item = new QTreeWidgetItem(group,{kind,{},row.status,fields.join(", ").simplified().left(500)});
            items << item;
            item->setToolTip(2,row.status.toHtmlEscaped());
            item->setToolTip(3,fields.join("\n").left(4000).toHtmlEscaped());
            if (row.record || row.document) {
                group->setFlags(group->flags() | Qt::ItemIsAutoTristate);
                item->setCheckState(0,row.selected ? Qt::Checked : Qt::Unchecked);
            } else item->setFlags(item->flags() & ~Qt::ItemIsUserCheckable);
        }
        tree->setColumnWidth(0,260);
        tree->setColumnWidth(1,180);
        tree->setColumnWidth(2,210);
        count();
    });
    wizard.setButtonText(QWizard::FinishButton, tr("Import"));
    const auto result = wizard.exec();
    QObject::disconnect(&wizard,nullptr,&wizard,nullptr);
    if (result != QDialog::Accepted || busy()) return;
    for (int i = 0; i < rows.size(); ++i) rows[i].selected = items[i]->checkState(0) == Qt::Checked;
    qint64 id{};
    const auto error = legacy::save(root,name->text(),rows,id);
    if (!error.isEmpty()) return void(QMessageBox::warning(this,tr("Recover desktop data"),error));
    profiles->refresh();
    profiles->selectProfile(id);
    updateSources();
    QMessageBox::information(this,tr("Recover desktop data"),
        tr("Sync is paused. Open the profile folder for DesktopImport.json. Delete the new profile to undo the import."));
}
