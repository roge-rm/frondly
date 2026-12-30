#pragma once

// Included by DeviceConnectionTest.cpp after its handheld simulators.
bool slowRapiReply() {
    struct Stream final : frondSync::SyncStream {
        int reads{};
        long Read(uint8_t* out, size_t size, int timeoutMs) override {
            if (timeoutMs != 15000 || ++reads > 2) return 0;
            const size_t n = reads == 1 ? 14596 : 1804;
            if (n > size) return -1;
            std::fill_n(out,n,uint8_t(reads));
            return long(n);
        }
        bool Write(const uint8_t*, size_t) override { return false; }
        void Abort() override {}
    } stream;
    std::array<uint8_t,16400> data{};
    const auto rapi = frondSync::RapiByteStream(stream);
    CHECK(rapi.read(rapi.context,data.data(),data.size(),15000));
    CHECK(data[14595] == 1 && data[14596] == 2 && data.back() == 2);
    CHECK(!rapi.read(rapi.context,data.data(),data.size(),15000));
    return true;
}

bool slowPalmReply() {
    using namespace frondSync;
    auto pipe = std::make_shared<SyncPipe>();
    SyncPipe::End stream(pipe);
    auto send = [&](Bytes body) {
        auto packet = SlpPacket(3,3,2,7,body);
        pipe->DeviceToHost(packet.data(),packet.size());
    };
    send({1,0xc0,0,10,1,0,1,1,0,0,0,1,0xc2,0});
    send({2,0xc0,0,10});
    std::atomic<bool> stop{false};
    std::string error;
    auto link = AcceptHandheld(stream,Transport::infrared,stop,error);
    CHECK(link);
    // Each fragment arrives within the idle limit, the whole reply takes longer.
    std::thread palm([&] {
        for (uint8_t i = 0; i < 6; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            send({1,uint8_t(i == 0 ? 0x80 : i == 5 ? 0x40 : 0),0,uint8_t(i ? i : 6),i});
        }
    });
    Bytes reply;
    const bool received = link->Receive(reply,400);
    palm.join();
    CHECK(received && reply == Bytes({0,1,2,3,4,5}));
    send({1,0x80,0,6,0});
    CHECK(!link->Receive(reply,100));
    return true;
}

bool pollenFrames() {
    CHECK(slowRapiReply() && slowPalmReply());
    auto hello = QByteArray::fromHex("b70102000100");
    auto burst = QByteArray::fromHex("b7100d00010000008025000000c0ff3fc1");
    auto bytes = QByteArray::fromHex("50b7010110") + hello + burst;
    pollen::Decoder decoder;
    int bad = 0, seen = 0;
    for (auto b : bytes) {
        const auto byte = uint8_t(b);
        CHECK(decoder.feed(&byte,1,[&](uint8_t type, const uint8_t* data, size_t n) {
            auto result = pollen::frame(type,data,n);
            return QByteArray(reinterpret_cast<const char*>(result.data()),result.size()) == (++seen == 1 ? hello : burst);
        },[&] { ++bad; return true; }));
    }
    CHECK(seen == 2 && bad && pollen::frame(0x20,nullptr,4097).empty());
    return true;
}

struct PollenPeer {
    PalmSimulator palm{0x1234,"Dan",true};
    bool up{}, busy{}, key{}, hello{}, cut{}, valid{true}, ce{};
    bool reclaimed{}, earlyClose{};
    QByteArray input, output, fromPda, toPda;
    int allowance{4096};
    void emitFrame(int type, const QByteArray& payload) {
        output += char(0xb7);
        output += char(type);
        output += char(payload.size());
        output += char(payload.size() >> 8);
        output += payload;
    }
    PollenPeer() {
        palm.topRate = 115200;
        palm.send = [&](const QByteArray& data) { fromPda += data; };
    }
    bool step(QByteArray bytes) {
        input += bytes;
        while (input.size() >= 4) {
            CHECK(quint8(input[0]) == 0xb7);
            int n = quint8(input[2]) + 256 * quint8(input[3]);
            if (input.size() < n+4) break;
            auto payload = input.mid(4,n);
            auto type = quint8(input[1]);
            input.remove(0,n+4);
            if (type == 5) {
                CHECK(!hello && !key && payload == QByteArray("\x08K7QW3RMX",9));
                key = true;
                emitFrame(0x86,{});
            } else if (type == 1) {
                CHECK(payload == QByteArray::fromHex("0100"));
                hello = true;
                emitFrame(0x81,QByteArray::fromHex("01001f00806400070766613934643338"));
            } else if (type == 2) {
                CHECK(hello && payload == QByteArray::fromHex(ce ? "0300" : "0200"));
                if (busy) {
                    emitFrame(0x83,QByteArray::fromHex("01030462757379"));
                    continue;
                }
                up = true;
                emitFrame(0x82,QByteArray::fromHex(ce ? "0380000000" : "0211000000"));
                if (reclaimed) {
                    emitFrame(0x84,QByteArray(1,3));
                    continue;
                }
                emitFrame(0xa2,QByteArray(1,char(ce ? 2 : 1))+QByteArray::fromHex("0100000002842403546578"));
                if (earlyClose) {
                    emitFrame(0xa3,QByteArray(1,2));
                    continue;
                }
                if (!ce) palm.start();
            } else if (type == 0x20) {
                CHECK(up && n && n <= (ce ? 128 : 17));
                emitFrame(0xa1,QByteArray(1,char(n))+QByteArray(3,0));
                if (cut) {
                    emitFrame(0xa3,QByteArray(1,1));
                    cut = false;
                } else if (ce) toPda += payload;
                else palm.receive(payload);
            } else if (type == 0x21) {
                CHECK(n == 4);
                allowance += qFromLittleEndian<quint32>(payload.constData());
                CHECK(allowance <= 4096);
            } else if (type == 4) emitFrame(0x85,payload + QByteArray(8,0));
            else CHECK(type == 3);
        }
        while (!fromPda.isEmpty() && allowance > 0) {
            auto part = fromPda.first(std::min({qsizetype(allowance),fromPda.size(),qsizetype(41)}));
            emitFrame(0xa0,part);
            fromPda.remove(0,part.size());
            allowance -= part.size();
        }
        return true;
    }
};

#if defined(FRONDLY_SERIAL) && defined(Q_OS_LINUX)
bool pumpPollen(int master, PollenPeer& peer, Session& session, int fd = -1) {
    const bool done = until([&] {
        if (session.stopped) return true;
        char block[4096];
        if (fd >= 0 && peer.up) {
            auto n = ::read(fd,block,sizeof(block));
            if (n > 0) peer.fromPda.append(block,n);
            if (!peer.toPda.isEmpty()) {
                n = ::write(fd,peer.toPda.constData(),peer.toPda.size());
                if (n > 0) peer.toPda.remove(0,n);
            }
        }
        auto n = ::read(master,block,sizeof(block));
        peer.valid = peer.step(n > 0 ? QByteArray(block,n) : QByteArray{});
        if (!peer.output.isEmpty()) {
            n = ::write(master,peer.output.constData(),std::min(qsizetype(123),peer.output.size()));
            if (n > 0) peer.output.remove(0,n);
        }
        return !peer.valid;
    },15000);
    if (fd >= 0) ::close(fd);
    char discard[256];
    while (::read(master,discard,sizeof(discard)) > 0) {}
    return done && peer.valid && session.stopped;
}

bool pollenSync(int master, const QString& path) {
    using namespace frondSync;
    TestProfile profile("IR memos");
    SyncProfile store;
    std::string error;
    CHECK(store.Open(profile.folder.toStdString(),error));
    PimRecord memo;
    memo.kind = PimKind::memos;
    memo.fields["text"] = "Send";
    CHECK(store.SavePimRecord(memo,error));

    // Lose the first link, retry, then read the same ID edited to Keep.
    for (int pass : {0,1,2,3}) {
        Session session;
        PollenPeer peer;
        peer.cut = pass == 0;
        peer.palm.memo = true;
        peer.palm.databases = {"MemoDB"};
        peer.palm.recordCount = pass >= 2 ? 1 : 0;
        CHECK(session.connection.start(DeviceConnection::Mode::palmIr,profile.target(dan),path,{},{}).isEmpty());
        CHECK(pumpPollen(master,peer,session));
        CHECK(succeeded() == (pass != 0));
        CHECK(peer.palm.count(dlpWriteRecord) == (pass == 1 ? 1 : 0));
        if (pass == 1) CHECK(peer.palm.writtenMemo == QByteArray("Send",5));
        const auto saved = store.FindPimRecord(memo.id);
        CHECK(saved && !saved->deleted && saved->fields.at("text") == (pass >= 2 ? "Keep" : "Send"));
        CHECK(!peer.palm.count(dlpDeleteRecord) && store.PimRecords(PimKind::memos).size() == 1);
    }
#ifdef FRONDLY_POCKET_PC
    OutlookSession session("IR contacts");
    auto& device = session.device;
    device.addRecord(PocketPcSimulator::contacts, handheldContact({{"firstName","René"},{"lastName","Côté"},{"company","Garage"}}));
    session.save(PimKind::contacts, {{"firstName","Zoë"},{"lastName","Made"},{"company","Bakery"}});
    const QStringList both{"René Côté, Garage", "Zoë Made, Bakery"};
    for (int pass : {0,1}) {
        PollenPeer peer;
        peer.ce = true;
        session.stopped = false;
        CHECK(session.connection.start(DeviceConnection::Mode::pocketPcIr,session.profile.target(pocketPc),path,{},{}).isEmpty());
        int fd = device.open(PocketPcStop{}).port;
        CHECK(fd >= 0 && pumpPollen(master,peer,session,fd));
        if (!succeeded()) qWarning() << status().Describe().c_str();
        CHECK(succeeded() && session.partnerships == 1 && device.recordWrites == 1);
        CHECK(names(session.contacts()) == both && names(device) == both);
    }
#endif
    return true;
}

bool pollenUsb(int master, const QString& path) {
    using namespace frondSync;
    for (int pass : {0,1,5,6,2,3,4}) {
        PollenPeer peer;
        peer.busy = pass == 0;
        peer.cut = pass == 1;
        peer.ce = pass == 3 || pass == 4;
        peer.reclaimed = pass == 5;
        peer.earlyClose = pass == 6;
        Session session;
        QTemporaryDir parent;
        QString message;
        QObject::connect(&session.connection,&DeviceConnection::statusChanged,[&](const QString& m){ message = m; });
        QObject::connect(&session.connection,&DeviceConnection::rescuePreview,[&](quint64 id, const QString&) {
            session.connection.answerRescue(id,parent.path());
        });
        SyncTarget target{};
        target.readOnly = true;
        peer.palm.memo = true;
        peer.palm.databases = {"MemoDB"};
        peer.palm.recordCount = 2;
#ifdef FRONDLY_POCKET_PC
        PocketPcSimulator device;
        if (pass == 3) device.store("\\My Documents\\Sample.txt", QByteArray(4097,'x'));
        auto fd = peer.ce ? device.open(PocketPcStop{}).port : -1;
#else
        if (peer.ce) continue;
        int fd = -1;
#endif
        auto mode = pass == 4 ? DeviceConnection::Mode::windowsMobileIr : peer.ce ? DeviceConnection::Mode::pocketPcIr : DeviceConnection::Mode::palmIr;
        const auto problem = session.connection.start(mode,target,path,{},{});
        if (!problem.isEmpty()) qWarning() << problem;
        CHECK(problem.isEmpty());
        const bool done = pumpPollen(master,peer,session,fd);
        if (!done || !peer.valid) qWarning() << pass << message << peer.up << status().Describe().c_str();
        CHECK(done && peer.valid && session.stopped && peer.hello);
        if (pass == 0) CHECK(message.contains("network connection"));
        if (pass == 1) CHECK(!peer.palm.ended && !peer.cut);
        if (peer.reclaimed) CHECK(message.contains("took back"));
        if (peer.earlyClose) CHECK(message.contains("handheld disconnected"));
        if (pass == 2) {
            CHECK(peer.palm.ended && peer.palm.endStatus == dlpTermUserCancel && peer.palm.lineRate == 9600);
            QDir dir(parent.path());
            CHECK(dir.cd(dir.entryList({"Frondly-*"},QDir::Dirs).value(0)));
            CHECK(recovery::open(dir.path()).items.value("MemoDB #1").label.contains("Keep"));
        }
#ifdef FRONDLY_POCKET_PC
        if (pass == 4) CHECK(device.greetings && device.turnedAway && !device.changes && failed());
        if (pass == 3) {
            CHECK(device.versions && !device.changes && device.reads >= 6);
            QDir dir(parent.path());
            CHECK(dir.cd(dir.entryList({"Frondly-*"},QDir::Dirs).value(0)));
            CHECK(VerifyBackup(dir.path()));
        }
#endif
    }
    return pollenSync(master,path);
}
#endif

bool pollenTls() {
    QTemporaryDir folder;
    const auto cert = folder.filePath("test.crt"), key = folder.filePath("test.key");
    QProcess openssl;
    openssl.start("openssl",{"req","-x509","-newkey","ec","-pkeyopt","ec_paramgen_curve:prime256v1","-nodes",
        "-days","1","-subj","/CN=Pollen IR host","-keyout",key,"-out",cert});
    CHECK(openssl.waitForFinished() && openssl.exitCode() == 0);
    QFile privateKey(key);
    CHECK(privateKey.open(QIODevice::ReadOnly));
    auto config = QSslConfiguration::defaultConfiguration();
    config.setProtocol(QSsl::TlsV1_2);
    config.setCiphers(QStringLiteral("ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-ECDSA-AES256-GCM-SHA384"));
    config.setLocalCertificate(QSslCertificate::fromPath(cert).value(0));
    config.setPrivateKey(QSslKey(privateKey.readAll(),QSsl::Ec));
    config.setPeerVerifyMode(QSslSocket::VerifyNone);
    for (bool good : {false,true}) {
        PollenPeer peer;
        QSslServer server;
        server.setSslConfiguration(config);
        CHECK(server.listen(local,0));
        auto pin = config.localCertificate().digest(QCryptographicHash::Sha256);
        if (!good) pin[0] ^= 1;
        Session session;
        TestProfile profile(good ? "IR TLS" : "IR wrong certificate");
        CHECK(session.connection.start(DeviceConnection::Mode::palmIr,profile.target(dan),{},{},{},
            {"127.0.0.1",pin,"K7QW3RMX",server.serverPort()}).isEmpty());
        QTcpSocket* socket = nullptr;
        CHECK(until([&] {
            if (!socket && server.hasPendingConnections()) socket = server.nextPendingConnection();
            if (socket && socket->bytesAvailable()) {
                peer.valid = peer.step(socket->readAll());
                socket->write(peer.output);
                peer.output.clear();
            }
            return session.stopped || !peer.valid;
        },10000));
        CHECK(peer.valid && session.stopped && peer.key == good && peer.hello == good && peer.palm.ended == good);
        if (good) CHECK(succeeded() && peer.palm.lineRate == 9600 && status().transport == "infrared");
    }
    return true;
}
