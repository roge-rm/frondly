#include "OneNotePage.h"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QPlainTextEdit>
#include <QSettings>
#include <QThread>
#include <QVBoxLayout>

#include <memory>

#include "Theme.h"

OneNotePage::OneNotePage(QWidget* parent) : QWidget(parent) {
    setObjectName("oneNotePage");
    auto* content = new QVBoxLayout(this);
    content->setContentsMargins(0, 12, 0, 0);
    content->setSpacing(14);
    auto* scope = new QLabel(tr("Plain-text notes from a Frond Windows Mobile emulator."));
    scope->setWordWrap(true);
    content->addWidget(scope);

    auto* form = new QFormLayout;
    prefix = new QLineEdit;
    prefix->setObjectName("oneNotePrefix");
    socket = new QLineEdit;
    socket->setObjectName("oneNoteSocket");
    auto* prefixRow = new QHBoxLayout;
    prefixRow->addWidget(prefix);
    browsePrefix = new QPushButton(tr("Browse…"));
    prefixRow->addWidget(browsePrefix);
    form->addRow(tr("Wine prefix"), prefixRow);
    auto* socketRow = new QHBoxLayout;
    socketRow->addWidget(socket);
    browseSocket = new QPushButton(tr("Browse…"));
    socketRow->addWidget(browseSocket);
    form->addRow(tr("Frond RAPI socket"), socketRow);
    section = new QComboBox;
    section->setObjectName("oneNoteSection");
    auto* sectionRow = new QHBoxLayout;
    sectionRow->addWidget(section, 1);
    refresh = new QPushButton(tr("Load sections"));
    refresh->setObjectName("oneNoteLoad");
    sectionRow->addWidget(refresh);
    form->addRow(tr("Local notebook section"), sectionRow);
    content->addLayout(form);

    sync = new QPushButton(tr("Sync notes"));
    theme::setMainAction(sync);
    sync->setAccessibleName(tr("Sync OneNote notes"));
    auto* buttons = new QHBoxLayout;
    buttons->addWidget(sync);
    conflicts = new QPushButton(tr("View conflicts…"));
    conflicts->hide();
    buttons->addWidget(conflicts);
    interrupted = new QPushButton(tr("Interrupted notes…"));
    interrupted->setObjectName("oneNoteInterrupted");
    interrupted->hide();
    buttons->addWidget(interrupted);
    auto* editWarning = new QLabel(tr("Finish editing on both sides before syncing."));
    editWarning->setObjectName("muted");
    editWarning->setWordWrap(true);
    buttons->addWidget(editWarning, 1);
    content->addLayout(buttons);
    status = new QLabel;
    status->setObjectName("oneNoteStatus");
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    content->addWidget(status);
    content->addStretch();

    QSettings settings;
    prefix->setText(settings.value("onenote/prefix").toString());
    socket->setText(settings.value("onenote/socket").toString());
    connect(browsePrefix, &QPushButton::clicked, this, [this] {
        const auto selected = QFileDialog::getExistingDirectory(this, tr("Choose a Wine prefix"), prefix->text());
        if (!selected.isEmpty()) prefix->setText(selected);
    });
    connect(browseSocket, &QPushButton::clicked, this, [this] {
        // Native file pickers can hide sockets, so a path can also be entered directly.
        const auto selected = QFileDialog::getOpenFileName(this, tr("Choose a Frond RAPI socket"),
            socket->text(), {}, nullptr, QFileDialog::DontUseNativeDialog);
        if (!selected.isEmpty()) socket->setText(selected);
    });
    connect(refresh, &QPushButton::clicked, this, &OneNotePage::refreshSections);
    connect(sync, &QPushButton::clicked, this, [this] { syncNotes(); });
    connect(conflicts, &QPushButton::clicked, this, &OneNotePage::showConflicts);
    connect(interrupted, &QPushButton::clicked, this, &OneNotePage::showInterrupted);
    connect(prefix, &QLineEdit::textChanged, this, [this] {
        choices.clear();
        section->clear();
        conflicts->hide();
        interrupted->hide();
        updateSection();
    });
    connect(socket, &QLineEdit::textChanged, this, &OneNotePage::updateSection);
    connect(section, &QComboBox::currentIndexChanged, this, [this] {
        interrupted->hide();
        updateSection();
    });
    if (!oneNote::available()) status->setText(tr("This build has no Linux OneNote helpers."));
    setBusy(false);
}

OneNotePage::~OneNotePage() {
    if (worker) {
        worker->requestInterruption();
        worker->wait();
        delete worker;
    }
}

void OneNotePage::stop() {
    if (worker) worker->requestInterruption();
}

void OneNotePage::setBusy(bool busy) {
    const bool enabled = oneNote::available() && !busy;
    for (QWidget* control : {static_cast<QWidget*>(prefix), static_cast<QWidget*>(socket),
        static_cast<QWidget*>(section), static_cast<QWidget*>(browsePrefix), static_cast<QWidget*>(browseSocket)})
        control->setEnabled(enabled);
    updateSection();
}

void OneNotePage::updateSection() {
    const bool ready = oneNote::available() && !worker && QDir::isAbsolutePath(prefix->text());
    refresh->setEnabled(ready);
    sync->setEnabled(ready && QDir::isAbsolutePath(socket->text()) && section->currentIndex() >= 0);
}

void OneNotePage::saveSettings() {
    QSettings settings;
    settings.setValue("onenote/prefix", prefix->text());
    settings.setValue("onenote/socket", socket->text());
    if (section->currentIndex() >= 0)
        settings.setValue("onenote/section", choices[section->currentIndex()].id);
}

void OneNotePage::refreshSections() {
    if (worker) return;
    struct Loaded { QList<oneNote::Section> sections; QString error; };
    const auto state = std::make_shared<Loaded>();
    const auto selected = prefix->text();
    worker = QThread::create([state, selected] { state->sections = oneNote::sections(selected, state->error); });
    connect(worker, &QThread::finished, this, [this, state] {
        worker->deleteLater();
        worker = nullptr;
        choices = state->sections;
        section->clear();
        QSettings settings;
        const auto saved = settings.value("onenote/section").toString();
        int previous = -1;
        for (int index = 0; index < choices.size(); ++index) {
            section->addItem(choices[index].name);
            if (choices[index].id == saved) previous = index;
        }
        if (previous >= 0) section->setCurrentIndex(previous);
        status->setText(!state->error.isEmpty() ? state->error :
            choices.isEmpty() ? tr("Open a local notebook in OneNote, then load its sections.") : QString{});
        theme::reveal(status);
        setBusy(false);
    });
    status->setText(tr("Opening OneNote…"));
    setBusy(true);
    worker->start();
}

void OneNotePage::syncNotes(const oneNote::Choices& picked) {
    const auto index = section->currentIndex();
    if (worker || index < 0 || index >= choices.size()) return;
    saveSettings();
    const oneNote::Target target{prefix->text(), socket->text(), choices[index]};
    const auto result = std::make_shared<oneNote::Result>();
    worker = QThread::create([target, picked, result] { *result = oneNote::sync(target, picked); });
    connect(worker, &QThread::finished, this, [this, result] {
        worker->deleteLater();
        worker = nullptr;
        QStringList lines;
        if (!result->error.isEmpty()) lines.append(result->error);
        lines.append(tr("To desktop %1 · To mobile %2 · Unchanged %3 · Conflicts %4 · Skipped %5")
            .arg(result->desktop).arg(result->mobile).arg(result->unchanged).arg(result->conflicts).arg(result->skipped));
        lines += result->notices;
        if (result->usedDesktopPreflight)
            lines.append(tr("Wine returned no page timestamp."));
        status->setText(lines.join(u'\n'));
        theme::reveal(status);
        versions = result->versions;
        conflicts->setVisible(!versions.isEmpty());
        undecided = result->interrupted;
        interrupted->setVisible(!undecided.isEmpty());
        setBusy(false);
    });
    status->setText(tr("Syncing OneNote notes…"));
    conflicts->hide();
    interrupted->hide();
    setBusy(true);
    worker->start();
}

void OneNotePage::showConflicts() {
    QDialog dialog(this);
    dialog.setWindowTitle(tr("OneNote sync conflicts"));
    dialog.resize(760, 390);
    auto* layout = new QVBoxLayout(&dialog);
    auto* notes = new QComboBox;
    for (const auto& version : versions) notes->addItem(tr("Mobile note %1").arg(version.oid));
    layout->addWidget(notes);
    auto* columns = new QHBoxLayout;
    const auto addVersion = [columns](const QString& label) {
        auto* layout = new QVBoxLayout;
        layout->addWidget(new QLabel(label));
        auto* text = new QPlainTextEdit;
        text->setReadOnly(true);
        text->setAccessibleName(label);
        layout->addWidget(text);
        columns->addLayout(layout, 1);
        return text;
    };
    auto* mobile = addVersion(tr("OneNote Mobile"));
    auto* desktop = addVersion(tr("Desktop OneNote"));
    layout->addLayout(columns, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    const auto show = [this, mobile, desktop](int index) {
        const auto& version = versions[index];
        mobile->setPlainText(version.mobile.title + "\n\n" + version.mobile.body);
        desktop->setPlainText(version.desktop.title + "\n\n" + version.desktop.body);
    };
    connect(notes, &QComboBox::currentIndexChanged, &dialog, show);
    if (!versions.isEmpty()) show(0);
    dialog.exec();
}

void OneNotePage::showInterrupted() {
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Interrupted OneNote notes"));
    dialog.resize(560, 360);
    auto* layout = new QVBoxLayout(&dialog);
    auto* notes = new QComboBox;
    for (const auto& note : undecided)
        notes->addItem(note.leftOut ? tr("%1 (left out)").arg(note.text.title) : note.text.title);
    layout->addWidget(notes);
    auto* text = new QPlainTextEdit;
    text->setReadOnly(true);
    text->setAccessibleName(tr("OneNote Mobile"));
    layout->addWidget(text, 1);
    auto* warning = new QLabel(tr("OneNote may already have an empty page for this note."));
    warning->setWordWrap(true);
    layout->addWidget(warning);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    auto* again = buttons->addButton(tr("Try again"), QDialogButtonBox::AcceptRole);
    auto* leave = buttons->addButton(tr("Leave out"), QDialogButtonBox::ActionRole);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    oneNote::Choices picked;
    const auto pick = [this, notes, &dialog, &picked](oneNote::Choice choice) {
        picked.insert(undecided[notes->currentIndex()].oid, choice);
        dialog.accept();
    };
    connect(again, &QPushButton::clicked, &dialog, [pick] { pick(oneNote::Choice::tryAgain); });
    connect(leave, &QPushButton::clicked, &dialog, [pick] { pick(oneNote::Choice::leaveOut); });
    const auto show = [this, text, leave](int index) {
        const auto& note = undecided[index];
        text->setPlainText(note.text.title + "\n\n" + note.text.body);
        leave->setEnabled(!note.leftOut);
    };
    connect(notes, &QComboBox::currentIndexChanged, &dialog, show);
    show(0);
    if (dialog.exec() == QDialog::Accepted) syncNotes(picked);
}
