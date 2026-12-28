#pragma once

#include <QLabel>
#include <QPlainTextEdit>
#include <QVBoxLayout>

inline QPlainTextEdit* previewColumn(QHBoxLayout* columns, const QString& title) {
    auto* editor = new QPlainTextEdit;
    editor->setReadOnly(true);
    editor->setAccessibleName(title);
    auto* column = new QVBoxLayout;
    column->addWidget(new QLabel(title));
    column->addWidget(editor);
    columns->addLayout(column);
    return editor;
}
