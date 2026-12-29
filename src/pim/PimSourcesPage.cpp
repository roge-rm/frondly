#include "FieldComparison.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QSettings>
#include <QLocale>
#include <QButtonGroup>
#include <QRadioButton>
#include "PimSourcesPage.h"

#include <QCheckBox>
#include <QDesktopServices>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QThread>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <atomic>
#include <memory>

#include "Theme.h"
#include "native/NativeProvider.h"
#include "native/Graph.h"
#include <QUuid>

#ifdef FRONDLY_PIM_EVOLUTION
#include "evolution/EvolutionProvider.h"
#endif
#ifdef FRONDLY_PIM_DAV
#include "dav/DavProvider.h"
#endif
#ifdef FRONDLY_PIM_GOOGLE
#include "google/GoogleProvider.h"
#endif

namespace frondly::pim {
namespace {

using frondSync::PimKind;

QString tr(const char* message) {
    return QCoreApplication::translate("PimSourcesPage", message);
}

QLabel* label(const QString& text = {}, QWidget* parent = nullptr) {
    auto* widget = new QLabel(text, parent);
    widget->setTextFormat(Qt::PlainText);
    widget->setWordWrap(true);
    return widget;
}

QString providerName(const QString& id) {
    if (id == "outlook") return tr("Classic Outlook");
    if (id == "apple") return tr("Apple Contacts and Calendar");
    if (id == "evolution") return tr("Evolution and GNOME");
    if (id == "dav") return tr("CardDAV and CalDAV");
    if (id == "graph") return tr("Microsoft 365");
    if (id == "google") return tr("Google");
    return id == "local" ? tr("Frondly local profile") : tr("Unknown source");
}

std::unique_ptr<Provider> makeProvider(const QString& id, const QJsonObject& settings, const QString& secret, PimKind kind) {
    if (id == "graph") return native::graph(kind, secret);
#ifdef FRONDLY_PIM_EVOLUTION
    if (id == "evolution") return makeEvolutionProvider();
#elif defined(Q_OS_WIN)
    if (id == "outlook") return native::provider(kind, native::openStore());
#elif defined(Q_OS_MACOS)
    if (id == "apple") return native::provider(kind, native::openStore());
#endif
#ifdef FRONDLY_PIM_DAV
    if (id == "dav") return makeDavProvider(QUrl(settings.value("endpoint").toString()),
                                             settings.value("username").toString(), secret);
#else
    Q_UNUSED(settings);
#endif
#ifdef FRONDLY_PIM_GOOGLE
    if (id == "google") return makeGoogleProvider(secret, kind);
#else
    Q_UNUSED(kind);
#ifndef FRONDLY_PIM_DAV
    Q_UNUSED(secret);
#endif
#endif
    return {};
}

Error unavailable() {
    return {Status::unsupported, tr("This desktop source is unavailable in this build.")};
}

QString passwordKey(const QJsonObject& settings) {
    return QUrl(settings.value("endpoint").toString()).toString(QUrl::FullyEncoded) + '\n' + settings.value("username").toString();
}

enum class DeletionAnswer { cancel, keep, remove };

DeletionAnswer askLargeDeletion(QWidget* parent, const LargeDeletion& large, const Preview& changes) {
    QString text;
    if (changes.sourceEmpty) text = tr("The desktop list is empty.") + ' ';
    text += !large.desktop ? tr("Delete %1 of %2 linked records in Frondly?").arg(large.local).arg(changes.linked)
        : !large.local ? tr("Delete %1 of %2 linked records on the desktop?").arg(large.desktop).arg(changes.linked)
        : tr("Delete %1 records in Frondly and %2 on the desktop?").arg(large.local).arg(large.desktop);
    QMessageBox question(QMessageBox::Warning, tr("Delete records"), text, QMessageBox::Cancel, parent);
    question.setObjectName("pimLargeDeletion");
    question.setTextFormat(Qt::PlainText);
    auto* remove = question.addButton(tr("Delete records"), QMessageBox::DestructiveRole);
    auto* keep = question.addButton(tr("Sync without deleting"), QMessageBox::AcceptRole);
    question.setDefaultButton(keep);
    question.setEscapeButton(QMessageBox::Cancel);
    question.exec();
    return question.clickedButton() == remove ? DeletionAnswer::remove
        : question.clickedButton() == keep ? DeletionAnswer::keep : DeletionAnswer::cancel;
}

QString summary(const Preview& changes) {
    QString text = tr("To Frondly %1  ·  To desktop %2  ·  Link %3  ·  Delete %4  ·  Conflicts %5  ·  Skipped %6")
        .arg(changes.toFrondly).arg(changes.toDesktop).arg(changes.links).arg(changes.deletions)
        .arg(changes.conflicts.size()).arg(changes.skipped);
    if (changes.otherSource)
        text += '\n' + tr("Records linked to another source %1  ·  Matching ones to link again %2")
            .arg(changes.otherSource).arg(changes.relinked);
    return text;
}

QString actionText(const Item& item) {
    switch (item.action) {
        case Item::Action::addLocal: return tr("Add to Frondly");
        case Item::Action::changeLocal: return tr("Change in Frondly");
        case Item::Action::deleteLocal: return tr("Delete in Frondly");
        case Item::Action::addDesktop: return tr("Add to desktop");
        case Item::Action::changeDesktop: return tr("Change on desktop");
        case Item::Action::deleteDesktop: return tr("Delete on desktop");
        case Item::Action::link: return tr("Link");
        case Item::Action::conflict: return tr("Conflict");
        case Item::Action::skip: return tr("Skip");
    }
    return {};
}

// Scrolling the list must not change a choice under the pointer.
class ChoiceBox : public QComboBox {
 public:
    using QComboBox::QComboBox;

 protected:
    void wheelEvent(QWheelEvent* event) override { event->ignore(); }
};

}  // namespace

SourcesPage::SourcesPage(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 12, 0, 0);
    layout->setSpacing(10);
    profileLabel = label({}, this);
    profileLabel->setObjectName("muted");
    layout->addWidget(profileLabel);
    profileButton = new QPushButton(tr("Choose or create a profile…"), this);
    connect(profileButton, &QPushButton::clicked, this, [this] { if (chooseProfile) chooseProfile(); });
    layout->addWidget(profileButton, 0, Qt::AlignLeft);
    settingsPane = new QWidget(this);
    layout->addWidget(settingsPane);
    layout->addStretch();
    layout = new QVBoxLayout(settingsPane);
    layout->setContentsMargins(0, 0, 0, 0);
    accounts = new QTableWidget(4, 5);
    accounts->setObjectName("pimAccounts");
    accounts->setAccessibleName(tr("Accounts by record type"));
    accounts->setHorizontalHeaderLabels({tr("Records"), tr("Account"), tr("Collection"), tr("Last sync"), tr("Status")});
    accounts->verticalHeader()->hide();
    accounts->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    for (int col : {0, 3, 4}) accounts->horizontalHeader()->setSectionResizeMode(col, QHeaderView::ResizeToContents);
    accounts->setSelectionBehavior(QAbstractItemView::SelectRows);
    accounts->setSelectionMode(QAbstractItemView::SingleSelection);
    accounts->setEditTriggers(QAbstractItemView::NoEditTriggers);
    accounts->setWordWrap(false);
    accounts->setFixedHeight(accounts->horizontalHeader()->sizeHint().height() +
        4 * accounts->verticalHeader()->defaultSectionSize() + 2 * accounts->frameWidth() + 4);
    layout->addWidget(accounts);
    form = new QFormLayout;
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    kindBox = new QComboBox(this);
    kindBox->setObjectName("pimKind");
    kindBox->addItem(tr("Contacts"), static_cast<int>(PimKind::contacts));
    kindBox->addItem(tr("Calendar"), static_cast<int>(PimKind::calendar));
    kindBox->addItem(tr("Tasks"), static_cast<int>(PimKind::tasks));
    kindBox->addItem(tr("Memos"), static_cast<int>(PimKind::memos));
    kindBox->hide();
    connect(accounts, &QTableWidget::currentCellChanged, this, [this](int row) {
        if (row >= 0) kindBox->setCurrentIndex(row);
    });
    selectedLabel = label({}, this);
    // Long names wrap over the full width.
    auto selectedPolicy = selectedLabel->sizePolicy();
    selectedPolicy.setHorizontalPolicy(QSizePolicy::Expanding);
    selectedLabel->setSizePolicy(selectedPolicy);
    form->addRow(tr("Current source"), selectedLabel);
    providerBox = new QComboBox(this);
    providerBox->setObjectName("pimProvider");
    providerBox->addItem(providerName("local"), "local");
#ifdef FRONDLY_PIM_EVOLUTION
    providerBox->addItem(providerName("evolution"), "evolution");
#elif defined(Q_OS_WIN)
    providerBox->addItem(providerName("outlook"), "outlook");
#endif
#ifdef FRONDLY_PIM_DAV
    providerBox->addItem(providerName("dav"), "dav");
#endif
    form->addRow(tr("Choose a source"), providerBox);

    endpointLabel = label(tr("DAV server URL"), this);
    endpointBox = new QLineEdit(this);
    endpointBox->setObjectName("pimEndpoint");
    endpointBox->setPlaceholderText("https://example.org/dav/");
    endpointLabel->setBuddy(endpointBox);
    form->addRow(endpointLabel, endpointBox);
    usernameLabel = label(tr("Username"), this);
    usernameBox = new QLineEdit(this);
    usernameBox->setObjectName("pimUsername");
    usernameLabel->setBuddy(usernameBox);
    form->addRow(usernameLabel, usernameBox);

    accountButton = new QPushButton(tr("Change account…"), this);
    accountButton->setObjectName("pimGoogleAccount");
    form->addRow(accountButton);
    connect(accountButton, &QPushButton::clicked, this, [this] {
        cloudSessions.remove(static_cast<int>(currentKind()) + (providerBox->currentData() == "graph" ? 4 : 0));
        discovered = {};
        collectionBox->clear();
        discover();
    });

    auto* collections = new QHBoxLayout;
    collectionBox = new QComboBox(this);
    collectionBox->setObjectName("pimCollection");
    collectionBox->setAccessibleName(tr("Collection"));
    collections->addWidget(collectionBox, 1);
    findButton = new QPushButton(tr("Test and load collections"), this);
    collections->addWidget(findButton);
    collectionRow = new QWidget(this);
    collections->setContentsMargins(0, 0, 0, 0);
    collectionRow->setLayout(collections);
    form->addRow(tr("Collection"), collectionRow);
    findButton->setToolTip(tr("Test the connection and list available collections"));
    layout->addLayout(form);
    selectButton = new QPushButton(tr("Save source"), this);
    auto* selection = new QHBoxLayout;
    selection->addWidget(selectButton);
    reconnectButton = new QPushButton(tr("Reconnect saved source…"), this);
    selection->addWidget(reconnectButton);
    selection->addStretch();
    layout->addLayout(selection);
    connect(reconnectButton, &QPushButton::clicked, this, [this] {
        if (!activeSource || worker) return;
        forget({activeSource->provider, activeSource->settings, {}, currentKind()});
        deletionsBox->setChecked(false);
        preview();
    });

    evolutionNotice = label(tr("Finish editing in Evolution before syncing."), this);
    layout->addWidget(evolutionNotice);

    auto* actions = new QHBoxLayout;
    previewButton = new QPushButton(tr("Preview desktop sync…"), this);
    theme::setMainAction(previewButton);
    actions->addWidget(previewButton);
    deletionsBox = new QCheckBox(tr("Include deletions"), this);
    actions->addWidget(deletionsBox);
    actions->addStretch();
    layout->addLayout(actions);

    statusLabel = label({}, this);
    statusLabel->setObjectName("pimStatus");
    layout->addWidget(statusLabel);
    layout->addStretch();

    connect(kindBox, &QComboBox::currentIndexChanged, this, [this] { refresh(); });
    connect(providerBox, &QComboBox::currentIndexChanged, this, [this] {
        discovered = {};
        collectionBox->clear();
        refreshControls();
    });
    for (auto* input : {endpointBox, usernameBox}) {
        connect(input, &QLineEdit::textChanged, this, [this] {
            discovered = {};
            collectionBox->clear();
            refreshControls();
        });
    }
    connect(collectionBox, &QComboBox::currentIndexChanged, this, [this] { refreshControls(); });
    connect(findButton, &QPushButton::clicked, this, [this] { discover(); });
    connect(selectButton, &QPushButton::clicked, this, [this] { selectSource(); });
    connect(previewButton, &QPushButton::clicked, this, [this] { preview(); });
    refreshControls();
}

SourcesPage::~SourcesPage() {
    if (worker) {
        disconnect(worker, nullptr, this, nullptr);
        worker->requestInterruption();
        worker->wait();
        delete worker;
    }
}

void SourcesPage::stop() {
    closing = true;
    if (worker) worker->requestInterruption();
}

PimKind SourcesPage::currentKind() const {
    return static_cast<PimKind>(kindBox->currentData().toInt());
}

void SourcesPage::setProfile(const Profile& selected, const QString& name) {
    profileLabel->setText(selected.id ? tr("Sync profile: %1").arg(name) : tr("Choose a sync profile in Personal data."));
    if (profile.root == selected.root && profile.id == selected.id && (sourceRead || worker)) return;
    profile = selected;
    refresh();
}

static QString syncTimeKey(const Profile& profile, const Source& source) {
    const QStringList parts{profile.root, QString::number(profile.id), QString::number(int(source.collection.kind)),
                            source.provider, source.account, source.collection.id};
    return "desktopSync/" + QCryptographicHash::hash(parts.join(QChar::Null).toUtf8(), QCryptographicHash::Sha256).toHex();
}

void SourcesPage::recordSync(const Profile& selected, const Source& source, bool complete) {
    const auto key = syncTimeKey(selected, source);
    if (complete) {
        sourceProblems.remove(key);
        QSettings().setValue(key, QDateTime::currentDateTimeUtc());
    } else {
        sourceProblems.insert(key, tr("Check sync"));
    }
    if (selected.id == profile.id && selected.root == profile.root) updateAccounts();
}

void SourcesPage::updateAccounts() {
    const QSignalBlocker block(accounts);
    accounts->clearContents();
    if (!profile.id) return;
    QSettings settings;
    for (int row = 0; row < kindBox->count(); ++row) {
        const auto kind = static_cast<PimKind>(kindBox->itemData(row).toInt());
        std::optional<Source> source;
        const auto result = readSource(profile, kind, source);
        QStringList cells{kindBox->itemText(row), providerName("local"), "—", "—", tr("Local")};
        if (result.status != Status::ok) {
            cells[1].clear();
            cells[4] = tr("Unavailable");
        } else if (source) {
            const auto user = source->settings.value("username").toString();
            cells[1] = providerName(source->provider);
            const auto host = QUrl(source->settings.value("endpoint").toString()).host();
            if (!host.isEmpty()) cells[1] = user.isEmpty() ? host : user + " @ " + host;
            cells[2] = source->collection.label;
            auto last = settings.value(syncTimeKey(profile, *source)).toDateTime();
            if (last.isValid()) cells[3] = QLocale().toString(last.toLocalTime(), QLocale::ShortFormat);
            cells[4] = source->collection.writable ? tr("Configured") : tr("Read-only");
            const bool cloudKind = kind == PimKind::contacts || kind == PimKind::calendar;
            bool supported = providerBox->findData(source->provider) >= 0;
            if (source->provider == "graph") supported = cloudKind;
#ifdef FRONDLY_PIM_GOOGLE
            if (source->provider == "google") supported = cloudKind;
#endif
#ifdef Q_OS_MACOS
            if (source->provider == "apple") supported = cloudKind;
#endif
            if (!supported) cells[4] = tr("Unavailable");
            else if (const auto problem = sourceProblems.value(syncTimeKey(profile, *source)); !problem.isEmpty())
                cells[4] = problem;
        }
        for (int c = 0; c < cells.size(); ++c) {
            auto* cell = new QTableWidgetItem(cells.at(c));
            cell->setToolTip(cells.at(c).toHtmlEscaped());
            accounts->setItem(row, c, cell);
        }
    }
    accounts->setCurrentCell(kindBox->currentIndex(), 0);
}

void SourcesPage::refresh() {
    activeSource.reset();
    discovered = {};
    collectionBox->clear();
    statusLabel->clear();
    updateAccounts();
    const QSignalBlocker blockProvider(providerBox);
    const QSignalBlocker blockEndpoint(endpointBox);
    const QSignalBlocker blockUsername(usernameBox);
    endpointBox->clear();
    usernameBox->clear();
    deletionsBox->setChecked(false);
    providerBox->setCurrentIndex(0);
    const int graph = providerBox->findData("graph");
    const bool cloud = currentKind() == PimKind::contacts || currentKind() == PimKind::calendar;
    if (cloud && graph < 0) providerBox->addItem(providerName("graph"), "graph");
    if (!cloud && graph >= 0) providerBox->removeItem(graph);
#ifdef Q_OS_MACOS
    const int apple = providerBox->findData("apple");
    const bool supported = currentKind() == PimKind::contacts || currentKind() == PimKind::calendar;
    if (supported && apple < 0) providerBox->addItem(providerName("apple"), "apple");
    if (!supported && apple >= 0) providerBox->removeItem(apple);
#endif
#ifdef FRONDLY_PIM_GOOGLE
    const auto kind = currentKind();
    const auto googleIndex = providerBox->findData("google");
    if ((kind == PimKind::contacts || kind == PimKind::calendar) && googleIndex < 0)
        providerBox->addItem(providerName("google"), "google");
    else if (kind != PimKind::contacts && kind != PimKind::calendar && googleIndex >= 0)
        providerBox->removeItem(googleIndex);
#endif
    sourceRead = !profile.id;
    selectedLabel->setText(profile.id ? tr("Unavailable") : providerName("local"));
    if (profile.id && !worker) {
        const auto error = readSource(profile, currentKind(), activeSource);
        sourceRead = error.status != Status::unavailable;
        if (error.status != Status::ok) {
            report(error);
        } else if (!activeSource) {
            selectedLabel->setText(providerName("local"));
        } else {
            const auto& selected = *activeSource;
            selectedLabel->setText(tr("%1 / %2").arg(providerName(selected.provider), selected.collection.label));
            const int index = providerBox->findData(selected.provider);
            if (index >= 0) providerBox->setCurrentIndex(index);
            endpointBox->setText(selected.settings.value("endpoint").toString());
            usernameBox->setText(selected.settings.value("username").toString());
        }
    }
    refreshControls();
}

void SourcesPage::refreshControls() {
    const auto id = providerBox->currentData().toString();
    const bool idle = profile.id > 0 && !worker;
    const bool ready = idle && sourceRead;
    const bool local = id == "local";
    const bool dav = id == "dav";
    settingsPane->setVisible(profile.id > 0);
    profileButton->setVisible(!profile.id);
    accounts->setEnabled(idle);
    form->setRowVisible(collectionRow, !local);
    form->setRowVisible(selectedLabel, activeSource.has_value() || !sourceRead);
    selectButton->setVisible(!local || activeSource.has_value());
    previewButton->setVisible(activeSource.has_value());
    deletionsBox->setVisible(activeSource.has_value());
    endpointLabel->setVisible(dav);
    endpointBox->setVisible(dav);
    usernameLabel->setVisible(dav);
    usernameBox->setVisible(dav);
    kindBox->setEnabled(idle);
    providerBox->setEnabled(ready);
    endpointBox->setEnabled(ready);
    usernameBox->setEnabled(ready);
    findButton->setEnabled(ready && !local);
    collectionBox->setEnabled(ready && !local && collectionBox->count());
    selectButton->setEnabled(ready && (local ? activeSource.has_value() : collectionBox->currentIndex() >= 0));
    const bool active = activeSource && providerBox->findData(activeSource->provider) >= 0;
    evolutionNotice->setVisible(active && activeSource->provider == "evolution");
    accountButton->setVisible((id == "google" || id == "graph") &&
        cloudSessions.contains(static_cast<int>(currentKind()) + (id == "graph" ? 4 : 0)));
    accountButton->setEnabled(ready);
    reconnectButton->setVisible(active);
    reconnectButton->setEnabled(ready && active);
    previewButton->setEnabled(ready && active);
    deletionsBox->setEnabled(ready && active);
}

std::optional<SourcesPage::Credentials> SourcesPage::credentials(const QString& provider, const QJsonObject& settings, PimKind kind) {
    Credentials result{provider, settings, {}, kind};
    if (provider == "google" || provider == "graph") {
        result.secret = authorizeCloud(result.kind, provider == "graph");
        if (result.secret.isEmpty()) return std::nullopt;
        return result;
    }
    if (provider != "dav") return result;
    const auto endpoint = QUrl(settings.value("endpoint").toString());
    const auto username = settings.value("username").toString();
    const auto host = endpoint.host().toLower();
    const bool local = host == "localhost" || host == "127.0.0.1" || host == "::1";
    if (!endpoint.isValid() || host.isEmpty() || !endpoint.userInfo().isEmpty() || endpoint.hasFragment() ||
        endpoint.hasQuery() || (endpoint.scheme() != "https" && !(local && endpoint.scheme() == "http"))) {
        report({Status::failed, tr("Enter a DAV URL without credentials. Use HTTPS for a remote server.")});
        return std::nullopt;
    }
    if (username.isEmpty()) return result;
    const auto key = passwordKey(settings);
    if (!passwords.contains(key)) {
        bool accepted = false;
        const auto password = QInputDialog::getText(this, tr("DAV password"), tr("Password for %1 on %2").arg(username, host),
                                                    QLineEdit::Password, {}, &accepted);
        if (!accepted) return std::nullopt;
        passwords.insert(key, password);
    }
    result.secret = passwords.value(key);
    return result;
}

QString SourcesPage::authorizeCloud(PimKind kind, bool microsoft) {
    const int cacheKey = static_cast<int>(kind) + (microsoft ? 4 : 0);
    const auto saved = cloudSessions.value(cacheKey);
    if (saved.expires > QDateTime::currentDateTimeUtc()) return saved.token;
    google::OAuthClient client;
    if (microsoft) {
        bool ok = false;
        const auto id = QInputDialog::getText(this, tr("Microsoft 365"), tr("Application (client) ID"),
                                               QLineEdit::Normal, microsoftClient, &ok);
        if (!ok) return {};
        if (QUuid(id.trimmed()).isNull()) {
            report({Status::failed, tr("Enter the application ID from Microsoft Entra.")});
            return {};
        }
        microsoftClient = QUuid(id.trimmed()).toString(QUuid::WithoutBraces);
        client = {microsoftClient, {}, true};
    } else {
        if (googleClientFile.isEmpty()) {
            googleClientFile = QFileDialog::getOpenFileName(this, tr("Choose Google desktop OAuth client"),
                                                           {}, tr("JSON files (*.json)"));
            if (googleClientFile.isEmpty()) return {};
        }
        if (const auto error = google::readDesktopClient(googleClientFile, client); error.status != Status::ok) {
            googleClientFile.clear();
            report(error);
            return {};
        }
    }
    QDialog signIn(this);
    signIn.setWindowTitle(microsoft ? tr("Sign in to Microsoft 365") : tr("Sign in to Google"));
    auto* layout = new QVBoxLayout(&signIn);
    layout->addWidget(label(tr("Finish sign-in in your browser."), &signIn));
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &signIn);
    connect(buttons, &QDialogButtonBox::rejected, &signIn, &QDialog::reject);
    layout->addWidget(buttons);

    Error error;
    google::Session session;
    const QPointer<QDialog> visibleDialog(&signIn);
    const auto browserFailed = std::make_shared<std::atomic<bool>>(false);
    std::unique_ptr<QThread> thread(QThread::create([&, client, kind] {
        error = google::authorize(client, kind, [&](const QUrl& url) {
            const QPointer<QThread> authThread(QThread::currentThread());
            return QMetaObject::invokeMethod(&signIn, [url, authThread, visibleDialog, browserFailed] {
                if (!visibleDialog || !visibleDialog->isVisible() || !QDesktopServices::openUrl(url)) {
                    browserFailed->store(true);
                    if (authThread) authThread->requestInterruption();
                }
            }, Qt::QueuedConnection);
        }, session);
    }));
    connect(thread.get(), &QThread::finished, &signIn, &QDialog::accept);
    thread->start();
    if (signIn.exec() != QDialog::Accepted) {
        thread->requestInterruption();
        thread->wait();
        return {};
    }
    thread->wait();
    if (error.status != Status::ok) {
        if (browserFailed->load()) error.message = tr("Could not open the browser for sign-in.");
        report(error);
        return {};
    }
    cloudSessions.insert(cacheKey, session);
    return session.token;
}

void SourcesPage::discover() {
    QJsonObject settings;
    const auto provider = providerBox->currentData().toString();
    if (provider == "dav") {
        settings.insert("endpoint", endpointBox->text().trimmed());
        settings.insert("username", usernameBox->text().trimmed());
    }
    const auto auth = credentials(provider, settings, currentKind());
    if (!auth) return;
    const auto profileId = profile.id;
    const auto root = profile.root;
    const auto requestedKind = currentKind();
    const auto result = std::make_shared<Discovery>();
    auto* thread = QThread::create([auth, result] {
        auto client = makeProvider(auth->provider, auth->settings, auth->secret, auth->kind);
        result->error = client ? client->collections(result->account, result->collections) : unavailable();
    });
    connect(thread, &QThread::finished, this, [this, result, auth, profileId, root, requestedKind] {
        if (result->error.status == Status::unauthorized) forget(*auth);
        if (profile.id != profileId || profile.root != root || currentKind() != requestedKind) return;
        discovered = *result;
        discoveredWith = *auth;
        discoveredWith.secret.clear();
        collectionBox->clear();
        if (result->error.status != Status::ok) {
            report(result->error);
            return;
        }
        QHash<QString, int> labels;
        for (const auto& item : discovered.collections)
            if (item.kind == requestedKind) ++labels[item.label];
        for (qsizetype index = 0; index < discovered.collections.size(); ++index) {
            const auto& item = discovered.collections.at(index);
            if (item.kind != requestedKind) continue;
            const auto label = labels[item.label] > 1 ? tr("%1 (%2)").arg(item.label, item.id) : item.label;
            collectionBox->addItem(item.writable ? label : tr("%1 (read-only)").arg(label), index);
            if (activeSource && item.id == activeSource->collection.id) collectionBox->setCurrentIndex(collectionBox->count() - 1);
        }
        QStringList kinds;
        for (const auto& item : discovered.collections) {
            const auto name = kindBox->itemText(kindBox->findData(int(item.kind)));
            if (!name.isEmpty() && !kinds.contains(name)) kinds.append(name);
        }
        showStatus(collectionBox->count() ? tr("Connection verified. Collections found for %1.").arg(kinds.join(", "))
                                          : tr("No collections of this type were found."));
    });
    setBusy(thread, tr("Loading collections…"));
}

void SourcesPage::selectSource() {
    std::optional<Source> source;
    if (providerBox->currentData().toString() != "local") {
        if (collectionBox->currentIndex() < 0 || discovered.account.isEmpty()) return;
        const auto i = collectionBox->currentData().toLongLong();
        source = Source{discoveredWith.provider, discovered.account, discovered.collections.at(i), discoveredWith.settings};
    }
    const auto error = storeSource(profile, currentKind(), source);
    if (error.status != Status::ok) report(error);
    else refresh();
}

void SourcesPage::preview() {
    if (!activeSource) return;
    const auto source = *activeSource;
    const auto auth = credentials(source.provider, source.settings, currentKind());
    if (!auth) return;
    const bool deletions = deletionsBox->isChecked();
    const auto selected = profile;
    const auto result = std::make_shared<Preview>();
    const auto error = std::make_shared<Error>();
    auto* thread = QThread::create([auth, selected, source, deletions, result, error] {
        auto client = makeProvider(auth->provider, auth->settings, auth->secret, auth->kind);
        *error = client ? previewSync(selected, source, *client, deletions, *result) : unavailable();
    });
    setBusy(thread, tr("Reading desktop records…"));
    connect(thread, &QThread::finished, this, [this, selected, result, error, source, auth, deletions] {
        if (error->status == Status::unauthorized) forget(*auth);
        if (closing || profile.id != selected.id || profile.root != selected.root) return;
        if (error->status != Status::ok) {
            sourceProblems.insert(syncTimeKey(selected, source), error->status == Status::unauthorized ?
                tr("Sign in again") : tr("Check sync"));
            updateAccounts();
            report(*error);
        } else {
            sourceProblems.remove(syncTimeKey(selected, source));
            updateAccounts();
            showPreview(*result, source, *auth, deletions);
        }
    });
}

void SourcesPage::showPreview(const Preview& changes, const Source& source, const Credentials& auth, bool deletions) {
    showStatus(summary(changes));
    const auto items = changes.conflicts + changes.items;
    if (!changes.hasChanges() && items.isEmpty()) return;
    Choices choices;
    bool allowLargeDeletion = false;
    if (confirm(source, changes, choices, allowLargeDeletion)) apply(changes, source, auth, deletions, choices, allowLargeDeletion);
}

bool SourcesPage::confirm(const Source& source, const Preview& changes, Choices& choices, bool& allowLargeDeletion) {
    const auto items = changes.conflicts + changes.items;
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Preview desktop sync"));
    auto* layout = new QVBoxLayout(&dialog);
    const auto title = providerName(source.provider) + " · " + source.collection.label;
    layout->addWidget(label(title, &dialog));
    layout->addWidget(label(summary(changes), &dialog));
    auto* pending = label({}, &dialog);
    layout->addWidget(pending);
    auto* filters = new QHBoxLayout;
    auto* group = new QButtonGroup(&dialog);
    for (auto name : {tr("All"), tr("Additions"), tr("Changes"), tr("Deletions"), tr("Conflicts"), tr("Skipped")}) {
        auto* filter = new QRadioButton(name, &dialog);
        group->addButton(filter, group->buttons().size());
        filters->addWidget(filter);
    }
    group->button(0)->setChecked(true);
    filters->addStretch();
    layout->addLayout(filters);
    auto* removes = label(tr("This sync will remove records."), &dialog);
    removes->setObjectName("warning");
    layout->addWidget(removes);

    auto* records = new QTreeWidget(&dialog);
    records->setObjectName("pimPreview");
    records->setAccessibleName(tr("Records"));
    records->setHeaderLabels({tr("Record"), tr("What happens"), tr("Choice")});
    records->setRootIsDecorated(false);
    records->setWordWrap(true);
    records->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    records->header()->setSectionsMovable(false);
    records->header()->setStretchLastSection(false);
    records->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    records->setColumnWidth(0, 170);
    records->setColumnWidth(2, 265);
    records->setMinimumWidth(520);
    layout->addWidget(records, 3);

    const auto fromOther = addOtherSource(changes);
    auto* addAll = new QPushButton(&dialog);
    addAll->setObjectName("pimAddAll");
    addAll->setAutoDefault(false);
    addAll->setVisible(fromOther.size() > 1);
    layout->addWidget(addAll, 0, Qt::AlignLeft);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto* sync = buttons->addButton(tr("Sync desktop changes"), QDialogButtonBox::AcceptRole);

    connect(sync, &QPushButton::clicked, &dialog, [&] {
        if (const auto large = largeDeletion(changes, choices)) {
            const auto answer = askLargeDeletion(&dialog, large, changes);
            if (answer == DeletionAnswer::cancel) return;
            allowLargeDeletion = answer == DeletionAnswer::remove;
        }
        dialog.accept();
    });
    QHash<QString, QComboBox*> otherBoxes;
    bool settingAll = false;
    const auto allAdded = [&] {
        return std::all_of(fromOther.keyBegin(), fromOther.keyEnd(), [&](const QString& key) { return choices.contains(key); });
    };
    const auto update = [&] {
        if (settingAll) return;
        addAll->setText((allAdded() ? tr("Leave all %1 for now") : tr("Add all %1 to this source")).arg(fromOther.size()));
        bool deletes = changes.deletions > 0;
        for (const auto& item : items) {
            const auto chosen = choices.constFind(item.key);
            if (chosen == choices.cend()) continue;
            for (const auto& option : item.options) deletes |= option.choice == *chosen && option.deletes;
        }
        int outstanding = 0;
        for (const auto& item : changes.conflicts)
            if (!choices.contains(item.key)) ++outstanding;
        pending->setVisible(outstanding > 0);
        pending->setText(tr("Unresolved conflicts: %1").arg(outstanding));
        removes->setVisible(deletes);
        sync->setEnabled(changes.hasChanges() || !choices.isEmpty());
    };
    for (const auto& item : items) {
        const auto action = actionText(item);
        auto* row = new QTreeWidgetItem(records, {item.name, item.reason.isEmpty() ? action : tr("%1: %2").arg(action, item.reason)});
        for (int column = 0; column < 2; ++column) {
            row->setToolTip(column, row->text(column).toHtmlEscaped());
            row->setTextAlignment(column, Qt::AlignLeft | Qt::AlignVCenter);
            // The tree leaves wrapped lines out of its row heights.
            const QRect space(0, 0, column ? 280 : 155, 10000);
            row->setSizeHint(column, records->fontMetrics().boundingRect(space, Qt::TextWordWrap, row->text(column)).size() + QSize(10, 6));
        }
        if (item.options.isEmpty()) continue;
        auto* box = new ChoiceBox(records);
        box->setFocusPolicy(Qt::StrongFocus);
        box->setAccessibleName(tr("Choice for %1").arg(item.name));
        const bool waits = item.action == Item::Action::conflict || item.action == Item::Action::skip;
        box->addItem(waits ? tr("Leave for now") : tr("Try again"));
        for (const auto& option : item.options) box->addItem(option.label, static_cast<int>(option.choice));
        connect(box, &QComboBox::activated, records, [records, row] { records->setCurrentItem(row); });
        connect(box, &QComboBox::currentIndexChanged, &dialog, [&choices, &update, box, key = item.key](int index) {
            if (index > 0) choices.insert(key, static_cast<Choice>(box->currentData().toInt()));
            else choices.remove(key);
            update();
        });
        row->setSizeHint(2, box->sizeHint());
        records->setItemWidget(row, 2, box);
        if (fromOther.contains(item.key)) otherBoxes.insert(item.key, box);
    }
    update();
    connect(addAll, &QPushButton::clicked, &dialog, [&] {
        const bool add = !allAdded();
        settingAll = true;
        for (const auto& [key, box] : otherBoxes.asKeyValueRange())
            box->setCurrentIndex(add ? box->findData(static_cast<int>(fromOther.value(key))) : 0);
        settingAll = false;
        update();
    });

    auto* differences = fieldComparison(&dialog, tr("Frondly"), title, {}, {});
    differences->horizontalHeaderItem(2)->setToolTip(title.toHtmlEscaped());
    connect(records, &QTreeWidget::currentItemChanged, &dialog, [&items, records, differences](QTreeWidgetItem* row) {
        if (!row) return compareFields(differences, {}, {});
        const auto& item = items.at(records->indexOfTopLevelItem(row));
        compareFields(differences, item.local, item.external);
    });
    connect(group, &QButtonGroup::idClicked, &dialog, [&, records, addAll](int filter) {
        QTreeWidgetItem* first = nullptr;
        using A = Item::Action;
        for (int i = 0; i < items.size(); ++i) {
            const auto action = items[i].action;
            const int category = action == A::addDesktop || action == A::addLocal ? 1 :
                action == A::changeDesktop || action == A::changeLocal || action == A::link ? 2 :
                action == A::deleteDesktop || action == A::deleteLocal ? 3 : action == A::conflict ? 4 : 5;
            auto* row = records->topLevelItem(i);
            row->setHidden(filter && filter != category);
            if (!first && !row->isHidden()) first = row;
        }
        records->setCurrentItem(first);
        addAll->setVisible(!filter && fromOther.size() > 1);
        sync->setText(filter ? tr("Sync all desktop changes") : tr("Sync desktop changes"));
    });
    records->setCurrentItem(records->topLevelItem(0));
    layout->addWidget(differences, 2);
    layout->addWidget(buttons);
    dialog.resize(850, 610);
    if (previewReady) previewReady();
    return dialog.exec() == QDialog::Accepted;
}

void SourcesPage::apply(const Preview& changes, const Source& source, const Credentials& auth, bool deletions,
                        const Choices& choices, bool allowLargeDeletion) {
    const auto selected = profile;
    const auto ticket = changes.ticket;
    const auto result = std::make_shared<Outcome>();
    const auto error = std::make_shared<Error>();
    auto* thread = QThread::create([auth, selected, source, deletions, ticket, choices, allowLargeDeletion, result, error] {
        auto client = makeProvider(auth.provider, auth.settings, auth.secret, auth.kind);
        *error = client ? applySync(selected, source, *client, deletions, ticket, *result, choices, allowLargeDeletion)
                        : unavailable();
    });
    connect(thread, &QThread::finished, this, [this, selected, result, error, auth, source] {
        recordSync(selected, source, error->status == Status::ok && result->skipped.isEmpty() && !result->kept);
        if (error->status == Status::unauthorized) forget(auth);
        if (result->completed && recordsChanged) recordsChanged();
        if (profile.id != selected.id || profile.root != selected.root) return;
        QString message = tr("Completed %1 changes.").arg(result->completed);
        if (!result->skipped.isEmpty()) {
            constexpr qsizetype shown = 6;
            message += '\n' + result->skipped.mid(0, shown).join('\n');
            if (result->skipped.size() > shown) message += '\n' + tr("%1 more weren't synced.").arg(result->skipped.size() - shown);
        }
        if (result->kept)
            message += '\n' + tr("Records kept instead of deleted: %1.").arg(result->kept);
        if (error->status != Status::ok) message += '\n' + error->message;
        showStatus(message);
    });
    setBusy(thread, tr("Syncing desktop changes…"));
}

// Use the same tickets and write receipts as a manual desktop sync.
void SourcesPage::syncKind(PimKind kind, const QString& stamp, bool before, bool previewFirst, Finished done) {
    const auto selected = profile;
    std::optional<Source> saved;
    const auto name = kindBox->itemText(kindBox->findData(int(kind)));
    if (auto error = readSource(selected, kind, saved, stamp); error.status != Status::ok)
        return done({name, 0, 0, error.message.isEmpty() ? tr("Could not open the source.") : error.message});
    if (!saved) return done({{}, 0, 0, {}});
    const auto source = *saved;
    const auto auth = credentials(source.provider, source.settings, kind);
    if (!auth || closing) return done({name, 0, 0, tr("Sign in to continue.")});
    auto changes = std::make_shared<Preview>();
    auto error = std::make_shared<Error>();
    auto* reader = QThread::create([=] {
        auto client = makeProvider(auth->provider, auth->settings, auth->secret, kind);
        *error = client ? previewSync(selected, source, *client, true, *changes) : unavailable();
    });
    setBusy(reader, tr("Reading desktop records…"));
    connect(reader, &QThread::finished, this, [=, this] {
        if (error->status == Status::unauthorized) forget(*auth);
        if (closing || profile.id != selected.id || profile.root != selected.root)
            return done({name, 0, 0, tr("Stopped.")});
        if (error->status != Status::ok) return done({name, 0, 0, error->message.isEmpty() ? tr("Could not read the source.") : error->message});
        const int skipped = changes->skipped;
        if (!changes->hasChanges() && changes->conflicts.isEmpty()) {
            recordSync(selected, source, !skipped);
            return done({name, 0, skipped, {}});
        }
        if (!before && (changes->toFrondly || !changes->conflicts.isEmpty() ||
                        std::any_of(changes->items.begin(), changes->items.end(), [](const Item& item) {
                            return item.action == Item::Action::deleteLocal;
                        })))
            return done({name, 0, skipped, tr("New desktop edits arrived. Sync everything again."), true});
        Choices choices;
        bool large = false;
        const bool review = previewFirst || changes->deletions || !changes->conflicts.isEmpty();
        if (review && !confirm(source, *changes, choices, large))
            return done({name, 0, skipped, tr("Preview cancelled.")});
        for (const auto& item : changes->conflicts)
            if (!choices.contains(item.key)) return done({name, 0, skipped, tr("Choose what to keep first.")});
        if (closing) return done({name, 0, skipped, tr("Stopped.")});
        auto outcome = std::make_shared<Outcome>();
        auto* writer = QThread::create([=] {
            auto client = makeProvider(auth->provider, auth->settings, auth->secret, kind);
            *error = client ? applySync(selected, source, *client, true, changes->ticket, *outcome,
                                        choices, large, before && !review) : unavailable();
        });
        setBusy(writer, tr("Syncing desktop changes…"));
        connect(writer, &QThread::finished, this, [=, this] {
            if (error->status == Status::unauthorized) forget(*auth);
            QString problem;
            if (error->status != Status::ok) problem = error->message.isEmpty() ? tr("Could not sync the source.") : error->message;
            else if (outcome->kept || !outcome->skipped.isEmpty()) problem = tr("Some changes are still waiting.");
            recordSync(selected, source, !skipped && problem.isEmpty());
            done({name, outcome->completed, skipped + outcome->kept + outcome->skipped.size(), problem});
        });
    });
}

void SourcesPage::forget(const Credentials& refused) {
    if (refused.provider == "graph") cloudSessions.remove(static_cast<int>(refused.kind) + 4);
    if (refused.provider == "google") cloudSessions.remove(static_cast<int>(refused.kind));
    if (refused.provider == "dav") passwords.remove(passwordKey(refused.settings));
}

void SourcesPage::setBusy(QThread* thread, const QString& text) {
    Q_ASSERT(!worker);
    worker = thread;
    const auto selected = profile;
    connect(worker, &QThread::finished, this, [this, thread, selected] {
        worker = nullptr;
        if (!sourceRead || profile.id != selected.id || profile.root != selected.root) refresh();
        else refreshControls();
        thread->deleteLater();
    });
    showStatus(text);
    refreshControls();
    QMetaObject::invokeMethod(thread, [thread] { thread->start(); }, Qt::QueuedConnection);
}

void SourcesPage::showStatus(const QString& text) {
    statusLabel->setText(text);
    if (!text.isEmpty()) theme::reveal(statusLabel);
}

void SourcesPage::report(const Error& error) {
    showStatus(error.message.isEmpty() ? tr("Desktop sync could not finish.") : error.message);
}

}  // namespace frondly::pim
