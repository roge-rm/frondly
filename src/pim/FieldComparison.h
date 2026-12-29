#pragma once

#include <QHeaderView>
#include <QTableWidget>
#include <QHash>

inline void compareFields(QTableWidget* table, const QString& left, const QString& right) {
    table->setRowCount(0);
    // Memo lines can look like labels. Never reorder either version.
    bool reordered = false;
    QHash<QString, QList<int>> rows;
    for (int side : {1, 2}) {
        int previous = -1;
        QHash<QString, int> occurrence;
        const auto text = side == 1 ? left : right;
        if (text.isEmpty()) continue;
        for (const auto& line : text.split('\n')) {
            const int split = line.indexOf(": ");
            const auto field = split > 0 ? line.left(split) : QString{};
            const auto value = split > 0 ? line.mid(split + 2) : line;
            auto& matching = rows[field];
            const int index = occurrence[field]++;
            if (index == matching.size()) {
                matching.append(table->rowCount());
                table->insertRow(table->rowCount());
                table->setItem(matching.last(), 0, new QTableWidgetItem(field));
            }
            if (matching[index] <= previous) reordered = true;
            previous = matching[index];
            auto* cell = new QTableWidgetItem(value);
            cell->setToolTip(value.toHtmlEscaped());
            table->setItem(matching[index], side, cell);
        }
    }
    if (reordered) {
        const auto a = left.split('\n'), b = right.split('\n');
        table->clearContents();
        table->setRowCount(qMax(a.size(), b.size()));
        for (int i = 0; i < table->rowCount(); ++i) {
            table->setItem(i, 0, new QTableWidgetItem(QObject::tr("Line %1").arg(i+1)));
            if (i < a.size()) table->setItem(i, 1, new QTableWidgetItem(a[i]));
            if (i < b.size()) table->setItem(i, 2, new QTableWidgetItem(b[i]));
        }
    }
    for (int row = 0; row < table->rowCount(); ++row) {
        const auto* a = table->item(row, 1);
        const auto* b = table->item(row, 2);
        if (a && b && a->text() == b->text()) continue;
        auto tint = table->palette().color(QPalette::Highlight);
        tint.setAlpha(45);
        for (int col : {0, 1, 2}) {
            if (!table->item(row, col)) table->setItem(row, col, new QTableWidgetItem(QStringLiteral("—")));
            auto* cell = table->item(row, col);
            auto font = cell->font();
            font.setBold(true);
            cell->setFont(font);
            cell->setBackground(tint);
        }
    }
    table->resizeRowsToContents();
    table->scrollToTop();
}

inline QTableWidget* fieldComparison(QWidget* parent, const QString& leftTitle, const QString& rightTitle,
                                    const QString& leftText, const QString& rightText) {
    auto* table = new QTableWidget(0, 3, parent);
    table->setAccessibleName(QObject::tr("Field comparison"));
    table->setHorizontalHeaderLabels({QObject::tr("Field"), leftTitle, rightTitle});
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table->verticalHeader()->hide();
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    QObject::connect(table->horizontalHeader(), &QHeaderView::sectionResized, table, [table] { table->resizeRowsToContents(); });
    compareFields(table, leftText, rightText);
    return table;
}
