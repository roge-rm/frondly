#pragma once

// Only made-up records go into the optional guide screenshots.
void interfaceTest() {
    theme::apply(*qApp);
    theme::setPreference(1);
    Setup setup(Mode::activeSync);
    std::string error;
    for (const std::string name : {"Alana","Ben","Clare","Drew","Emily","Fred"}) {
        frondSync::PimRecord row;
        row.kind = frondSync::PimKind::contacts;
        row.fields = {{"firstName",name},{"lastName","Parker"},{"company","Lake Books"},
                      {"phone1","555-01"+std::to_string(10+int(name[0]-'A'))},{"phoneLabel1","0"},
                      {"phone2",name+"@example.org"},{"phoneLabel2","4"}};
        row.category = "Work";
        CHECK(setup.store.SavePimRecord(row,error));
    }
    for (int offset : {0,1,2}) {
        frondSync::PimRecord event;
        event.kind = frondSync::PimKind::calendar;
        event.fields = {{"summary",std::vector<std::string>{"Book club","Lunch with Kim","Music lesson"}[offset]},
                        {"date",QDate::currentDate().addDays(offset).toString(Qt::ISODate).toStdString()},
                        {"startTime","12:00"},{"endTime","13:00"}};
        CHECK(setup.store.SavePimRecord(event,error));
    }
    frondSync::InstallItem item;
    frondSync::Bytes cab(100);
    std::copy_n("MSCF",4,cab.begin());
    CHECK(setup.store.QueueInstall({},"BookReader.cab",cab,item,error,"cab"));
    QTemporaryDir backup;
    frondSync::backupDesktop(setup.store,backup.path(),"one");
    QSettings(setup.folder.filePath("SyncProgress.ini"),QSettings::IniFormat)
        .setValue("backupLocations",QStringList{backup.path()});
    setup.open();
    auto& window = *setup.window;
    auto capture = [&](const QString& name) {
        QApplication::processEvents();
        QApplication::processEvents();
        const auto dest = qEnvironmentVariable("FRONDLY_UI_CAPTURES");
        if (!dest.isEmpty()) CHECK(window.grab().save(dest+"/"+name+".png"));
    };
    auto tabs = [&](QString section) {
        for (auto* t : window.findChildren<QTabBar*>("sectionTabs"))
            if (t->accessibleName()==section) return t;
        return static_cast<QTabBar*>(nullptr);
    };
    CHECK(window.findChild<QListWidget*>("navigation")->count()==5);
    CHECK(shows(window,"Profile Home"));
    capture("devices");
#ifdef FRONDLY_SERIAL
    auto* psion = button(window, "Psion EPOC files…");
    CHECK(psion->isVisible());
    QTimer::singleShot(0, [&] {
        auto* dialog = QApplication::activeModalWidget();
        CHECK(dialog && !button(*dialog, "Back up drive…")->isEnabled());
        QComboBox* port = nullptr;
        for (auto* box : dialog->findChildren<QComboBox*>())
            if (box->isEditable()) port = box;
        CHECK(port);
        port->setEditText(backup.filePath("missing-serial-port"));
        auto* start = button(*dialog, "Connect read-only");
        for (int attempt = 0; attempt < 2; ++attempt) {
            start->click();
            CHECK(until([&] { return start->isEnabled(); }));
            CHECK(!button(*dialog, "Back up drive…")->isEnabled());
        }
        button(*dialog, "Disconnect and close")->click();
    });
    psion->click();
#endif
    auto* device = tabs("Device sections");
    CHECK(device);
    device->setCurrentIndex(2);
    capture("apps");
    device->setCurrentIndex(0);
    setup.showPage(1);
    auto* types = tabs("Personal data types");
    CHECK(types);
    for (auto* table : window.findChildren<QTableWidget*>())
        if (table->isVisible() && table->rowCount()) table->selectRow(0);
    capture("contacts");
    types->setCurrentIndex(1);
    for (auto* box : window.findChildren<QComboBox*>("calendarView"))
        if (box->isVisible()) box->setCurrentIndex(1);
    capture("calendar");
    setup.showPage(2);
    capture("accounts");
    if (auto* sources = tabs("Sync source sections"); sources && sources->count()>1) {
        sources->setCurrentIndex(1);
        capture("onenote");
    }
    setup.showPage(3);
    auto* backups = window.findChild<QTableWidget*>("backupLibrary");
    CHECK(backups && backups->rowCount()==1 && backups->item(0,0)->text()=="Handheld");
    capture("backups");
    setup.showPage(4);
    auto* themeBox = window.findChild<QComboBox*>("colourScheme");
    CHECK(themeBox);
    themeBox->setCurrentIndex(2);
    capture("settings");
    CHECK(qApp->palette().window().color().lightness()<128);
    setup.showPage(1);
    types->setCurrentIndex(0);
    capture("dark");
    window.resize(800,550);
    capture("small");
    CHECK(window.width()<=800 && window.height()<=550);
    theme::setPreference(0);
    CHECK(window.close());
}
