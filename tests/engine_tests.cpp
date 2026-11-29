// Tests for P2: the engine layer (argument building, progress parsing,
// runs through bin/fake-sd-cli), the catalogue, the model store with shared
// and derived files, memory reading, the LoRA rename, and pixgen doctor and
// pixgen models. Real engine output comes from tests/data; downloads go to
// a server inside the test, never to the internet.

#include "catalogue.h"
#include "config.h"
#include "hardware.h"
#include "lorafile.h"
#include "modelstore.h"
#include "progress.h"
#include "sdcppengine.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QProcess>
#include <QRandomGenerator>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

#include <memory>

namespace {

QString sourceRoot() { return QStringLiteral(SOURCE_ROOT); }
QString fakeEngine() { return sourceRoot() + "/bin/fake-sd-cli"; }

QByteArray readData(const QString &name) {
    QFile file(sourceRoot() + "/tests/data/" + name);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QByteArray readFile(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool writeFile(const QString &path, const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

// Sets environment variables for the length of a test and puts them back.
class EnvGuard {
public:
    void set(const char *name, const QByteArray &value) {
        remember(name);
        qputenv(name, value);
    }
    void unset(const char *name) {
        remember(name);
        qunsetenv(name);
    }
    ~EnvGuard() {
        for (auto it = m_saved.begin(); it != m_saved.end(); ++it) {
            if (it.value().isNull())
                qunsetenv(it.key().constData());
            else
                qputenv(it.key().constData(), it.value());
        }
    }

private:
    void remember(const char *name) {
        if (!m_saved.contains(name))
            m_saved.insert(name, qEnvironmentVariableIsSet(name) ? qgetenv(name) : QByteArray());
    }
    QMap<QByteArray, QByteArray> m_saved;
};

QList<ProgressEvent> parseAll(ProgressParser parser, const QByteArray &log, int chunk = 0) {
    QList<ProgressEvent> events;
    if (chunk <= 0)
        events << parser.feed(log);
    else
        for (qsizetype i = 0; i < log.size(); i += chunk)
            events << parser.feed(log.mid(i, chunk));
    events << parser.finish();
    return events;
}

QList<EngineStage> stagesOf(const QList<ProgressEvent> &events) {
    QList<EngineStage> stages;
    for (const ProgressEvent &e : events)
        if (e.kind == ProgressEvent::Stage)
            stages << e.stage;
    return stages;
}

int countOf(const QList<ProgressEvent> &events, ProgressEvent::Kind kind, EngineStage stage) {
    int n = 0;
    for (const ProgressEvent &e : events)
        n += e.kind == kind && e.stage == stage;
    return n;
}

int countOf(const QList<ProgressEvent> &events, ProgressEvent::Kind kind) {
    int n = 0;
    for (const ProgressEvent &e : events)
        n += e.kind == kind;
    return n;
}

// The options (words starting with "--") the pinned release's help lists.
QSet<QString> pinnedOptions() {
    QSet<QString> options;
    static const QRegularExpression option("(--[a-z0-9][a-z0-9-]*)");
    for (auto it = option.globalMatch(QString::fromUtf8(readData("sd-cli-help.txt"))); it.hasNext();)
        options.insert(it.next().captured(1));
    return options;
}

EngineRequest editRequest(const QString &dir) {
    EngineRequest r;
    r.files = {{"diffusion-model", dir + "/dm.gguf"}, {"llm", dir + "/llm.gguf"}, {"vae", dir + "/vae.safetensors"},
               {"tae", dir + "/tae.safetensors"}};
    r.prompt = "PXART4. The knight from image 1 in the pose of image 2";
    r.width = r.height = 64;
    r.steps = 4;
    r.cfg = 1;
    r.sampler = "euler";
    r.seed = 42;
    r.count = 2;
    r.outputDirectory = dir + "/out";
    r.references = {dir + "/ref1.png", dir + "/ref2.png"};
    r.increaseRefIndex = true;
    r.loraDirectory = dir + "/loras";
    r.loras = {{"pixel", 1.0, false}};
    return r;
}

EngineRequest videoRequest(const QString &dir) {
    EngineRequest r;
    r.mode = EngineRequest::Mode::Video;
    r.files = {{"diffusion-model", dir + "/low.gguf"}, {"high-noise-diffusion-model", dir + "/high.gguf"},
               {"t5xxl", dir + "/t5.gguf"}, {"vae", dir + "/wvae.safetensors"}};
    r.prompt = "a knight walking in place";
    r.width = r.height = 48;
    r.steps = 4;
    r.cfg = 1;
    r.sampler = "euler";
    r.seed = 7;
    r.frames = 9;
    r.highNoiseSteps = 4;
    r.highNoiseCfg = 1;
    r.highNoiseSampler = "euler";
    r.flowShift = 3;
    r.initImage = dir + "/start.png";
    r.endImage = dir + "/start.png";
    r.vaeTiling = r.temporalTiling = true;
    r.outputDirectory = dir + "/clip";
    r.loraDirectory = dir + "/loras";
    r.loras = {{"speed-low", 1.0, false}, {"speed-high", 1.0, true}};
    return r;
}

// The files a request names, made as small stand-ins: the fake engine
// checks they exist and that images are PNGs, nothing more.
void makeFiles(const EngineRequest &r) {
    for (const QString &path : r.files)
        writeFile(path, "model");
    QImage image(16, 16, QImage::Format_RGB32);
    image.fill(Qt::magenta);
    for (const QString &path : r.references)
        image.save(path);
    if (!r.initImage.isEmpty())
        image.save(r.initImage);
    for (const LoraUse &lora : r.loras)
        writeFile(r.loraDirectory + "/" + lora.name + ".safetensors", "lora");
}

struct RunResult {
    bool done = false;
    QStringList outputs;
    EngineError error;
    QList<EngineStage> stages;
    QList<QPair<int, QString>> previews; // image, path
    bool retried = false;
};

RunResult runFake(const EngineRequest &request, int timeoutMs = 30000, const QString &program = QString()) {
    RunResult result;
    SdCppEngine engine(program.isEmpty() ? fakeEngine() : program);
    QObject::connect(&engine, &Engine::stage, [&](EngineStage s) {
        if (result.stages.isEmpty() || result.stages.last() != s)
            result.stages << s;
    });
    QObject::connect(&engine, &Engine::preview, [&](int image, const QString &path) { result.previews << qMakePair(image, path); });
    QObject::connect(&engine, &Engine::finished, [&](const QStringList &outputs) {
        result.done = true;
        result.outputs = outputs;
    });
    QObject::connect(&engine, &Engine::failed, [&](const EngineError &error) {
        result.done = true;
        result.error = error;
    });
    engine.start(request);
    QTest::qWaitFor([&] { return result.done; }, timeoutMs);
    result.retried = engine.retried();
    return result;
}

// --- A small safetensors file, for the LoRA rename -------------------------

QByteArray safetensors(const QStringList &names) {
    QJsonObject header{{"__metadata__", QJsonObject{{"format", "pt"}}}};
    for (int i = 0; i < names.size(); ++i)
        header.insert(names[i], QJsonObject{{"dtype", "F32"}, {"shape", QJsonArray{1}}, {"data_offsets", QJsonArray{4 * i, 4 * i + 4}}});
    const QByteArray json = QJsonDocument(header).toJson(QJsonDocument::Compact);
    QByteArray out(8, '\0');
    qToLittleEndian<quint64>(quint64(json.size()), out.data());
    QByteArray data;
    for (int i = 0; i < names.size() * 4; ++i)
        data.append(char(i * 7 + 1));
    return out + json + data;
}

// The file ModelStore::derive must make from `source`.
QByteArray renamed(const QByteArray &source) {
    const LoraFile::Header header = LoraFile::readHeader(source);
    return LoraFile::renameFlux2(header.json) + source.mid(header.dataOffset);
}

QByteArray sha256(const QByteArray &data) { return QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex(); }

// How many times the fake engine was called, from its FAKE_SD_CLI_LOG.
int engineCalls(const QString &log) {
    const QByteArray text = readFile(log).trimmed();
    return text.isEmpty() ? 0 : int(text.split('\n').size());
}

void makeExecutable(const QString &path, const QByteArray &script) {
    writeFile(path, script);
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
}

// --- A local HTTP server, from limgen's tests -----------------------------

class HttpServer : public QObject {
public:
    struct Route {
        QByteArray body;
        int status = 0;         // answer with this status and an error page
        int dropAfterBytes = -1; // close after this many body bytes, on the first request only
        bool dropped = false;
    };

    HttpServer() {
        connect(&m_server, &QTcpServer::newConnection, this, [this] { accept(); });
        listening = m_server.listen(QHostAddress::LocalHost, 0);
    }
    quint16 port() const { return m_server.serverPort(); }
    Route &serve(const QString &path, const QByteArray &body) {
        Route &route = routes[path];
        route = Route();
        route.body = body;
        return route;
    }
    int count(const QString &path) const { return requests.count(path); }
    QList<QByteArray> ranges;

    bool listening = false;
    QMap<QString, Route> routes;
    QStringList requests;

private:
    void accept() {
        while (QTcpSocket *socket = m_server.nextPendingConnection()) {
            auto buffer = std::make_shared<QByteArray>();
            connect(socket, &QTcpSocket::readyRead, socket, [this, socket, buffer] {
                *buffer += socket->readAll();
                if (buffer->contains("\r\n\r\n")) {
                    const QByteArray request = *buffer;
                    buffer->clear();
                    handle(socket, request);
                }
            });
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        }
    }
    static void send(QTcpSocket *socket, int status, const QByteArray &headers, const QByteArray &body, qint64 declared = -1) {
        socket->write("HTTP/1.1 " + QByteArray::number(status) + " X\r\n" + headers + "Connection: close\r\nContent-Length: " +
                      QByteArray::number(declared < 0 ? body.size() : declared) + "\r\n\r\n" + body);
    }
    void handle(QTcpSocket *socket, const QByteArray &request) {
        const QList<QByteArray> lines = request.split('\n');
        const QString path = QString::fromLatin1(lines.value(0).trimmed().split(' ').value(1));
        QByteArray range;
        for (const QByteArray &line : lines)
            if (line.toLower().startsWith("range:"))
                range = line.mid(6).trimmed();
        requests << path;
        ranges << range;
        auto it = routes.find(path);
        if (it == routes.end() || it->status != 0) {
            send(socket, it == routes.end() ? 404 : it->status, "", "<html>error page</html>");
            socket->disconnectFromHost();
            return;
        }
        Route &route = *it;
        qint64 start = 0;
        QByteArray headers;
        int status = 200;
        if (range.startsWith("bytes=")) {
            start = range.mid(6).split('-').value(0).toLongLong();
            status = 206;
            headers = "Content-Range: bytes " + QByteArray::number(start) + "-" + QByteArray::number(route.body.size() - 1) +
                      "/" + QByteArray::number(route.body.size()) + "\r\n";
        }
        const QByteArray payload = route.body.mid(start);
        qint64 limit = payload.size();
        if (route.dropAfterBytes >= 0 && !route.dropped) {
            route.dropped = true;
            limit = qMin<qint64>(limit, route.dropAfterBytes);
        }
        send(socket, status, headers, payload.left(limit), payload.size());
        socket->disconnectFromHost();
    }
    QTcpServer m_server;
};

// Sends every https request to the local server and refuses anything else,
// so no test can reach the internet.
class RewritingNetwork : public QNetworkAccessManager {
public:
    explicit RewritingNetwork(quint16 port) : m_port(port) {}

protected:
    QNetworkReply *createRequest(Operation operation, const QNetworkRequest &request, QIODevice *outgoing = nullptr) override {
        QNetworkRequest local(request);
        QUrl target;
        target.setScheme("http");
        target.setHost("127.0.0.1");
        if (request.url().host() == "models.example.test") {
            target.setPort(m_port);
            target.setPath(request.url().path());
        } else {
            target.setPort(1);
            target.setPath("/refused");
        }
        local.setUrl(target);
        return QNetworkAccessManager::createRequest(operation, local, outgoing);
    }

private:
    quint16 m_port;
};

// A catalogue of small files with real checksums: an image model whose
// encoder is shared with limgen, a default LoRA derived from a downloaded
// file, and a video model with a LoRA pair.
struct World {
    struct Blob {
        QString folder, name;
        QByteArray data;
        bool shared = false;
        QString deriveFrom;
    };
    QMap<QString, Blob> blobs;

    World() {
        auto blob = [&](const QString &key, const QString &folder, const QString &name, int size, quint32 seed) {
            QRandomGenerator random(seed);
            QByteArray data(size, '\0');
            for (char &c : data)
                c = char(random.bounded(256));
            blobs.insert(key, {folder, name, data});
        };
        blob("dm", "img", "dm.gguf", 3000, 1);
        blob("llm", "enc", "llm.gguf", 2000, 2);
        blobs["llm"].shared = true;
        blob("vae", "img", "vae.safetensors", 1000, 3);
        blobs.insert("lora-src", {"loras", "pixel-src.safetensors",
                                  safetensors({"transformer_blocks.0.ff.linear_in.lora_A.weight",
                                               "transformer_blocks.0.attn.to_q.lora_A.weight",
                                               "single_transformer_blocks.3.attn.to_qkv_mlp_proj.lora_B.weight"})});
        blobs.insert("lora", {"loras", "pixel.safetensors", renamed(blobs["lora-src"].data), false, "lora-src"});
        blob("low", "vid", "low.gguf", 1500, 4);
        blob("high", "vid", "high.gguf", 1500, 5);
        blob("t5", "vid", "t5.gguf", 800, 6);
        blob("wvae", "vid", "wvae.safetensors", 700, 7);
        blob("light-low", "loras", "light-low.safetensors", 300, 8);
        blob("light-high", "loras", "light-high.safetensors", 300, 9);
    }

    QByteArray catalogue() const {
        QJsonObject files;
        for (auto it = blobs.begin(); it != blobs.end(); ++it) {
            QJsonObject o{{"folder", it->folder}, {"name", it->name}, {"bytes", it->data.size()},
                          {"sha256", QString::fromLatin1(sha256(it->data))}, {"licence", "Apache-2.0"},
                          {"source", "https://models.example.test/"}};
            if (it->deriveFrom.isEmpty())
                o["url"] = "https://models.example.test/files/" + it->name;
            else
                o["derive"] = QJsonObject{{"from", it->deriveFrom}, {"transform", "rename-flux2-lora"}};
            if (it->shared)
                o["shared"] = true;
            files.insert(it.key(), o);
        }
        const QJsonObject licence{{"id", "Apache-2.0"}, {"class", "sellable"}, {"summary", "Free for any use."}, {"url", "https://example.test/licence"}};
        return QJsonDocument(QJsonObject{
                                 {"engine", SdCppEngine::pinnedVersion},
                                 {"files", files},
                                 {"models", QJsonArray{
                                                QJsonObject{{"id", "img"}, {"name", "Image"}, {"publisher", "Test"}, {"kind", "image"},
                                                            {"default", true}, {"licence", licence}, {"native", QJsonArray{64, 64}},
                                                            {"steps", 4}, {"cfg", 1.0},
                                                            {"levels", QJsonArray{QJsonObject{{"id", "q8"}, {"minFreeMiB", 100}, {"minFreeRamMiB", 100},
                                                                                              {"files", QJsonObject{{"diffusion-model", "dm"}, {"llm", "llm"}, {"vae", "vae"}}}}}}},
                                                QJsonObject{{"id", "vid"}, {"name", "Video"}, {"publisher", "Test"}, {"kind", "video"},
                                                            {"default", true}, {"licence", licence}, {"native", QJsonArray{48, 48}},
                                                            {"steps", 4}, {"frames", 9}, {"highNoiseSteps", 4},
                                                            {"levels", QJsonArray{QJsonObject{{"id", "q3"}, {"minFreeMiB", 100}, {"minFreeRamMiB", 100000},
                                                                                              {"files", QJsonObject{{"diffusion-model", "low"}, {"high-noise-diffusion-model", "high"},
                                                                                                                    {"t5xxl", "t5"}, {"vae", "wvae"}}}}}}}}},
                                 {"loras", QJsonArray{
                                               QJsonObject{{"id", "pix"}, {"name", "Pixel"}, {"publisher", "Test"}, {"licence", licence},
                                                           {"bases", QJsonArray{"img"}}, {"files", QJsonObject{{"lora", "lora"}}}, {"default", true}},
                                               QJsonObject{{"id", "light"}, {"name", "Speed"}, {"publisher", "Test"}, {"licence", licence},
                                                           {"bases", QJsonArray{"vid"}}, {"files", QJsonObject{{"low", "light-low"}, {"high", "light-high"}}},
                                                           {"default", true}}}}})
            .toJson(QJsonDocument::Compact);
    }
    void serveAll(HttpServer &server) const {
        for (const Blob &b : blobs)
            if (b.deriveFrom.isEmpty())
                server.serve("/files/" + b.name, b.data);
    }
    QString path(const QString &root, const QString &key) const { return root + "/" + blobs[key].folder + "/" + blobs[key].name; }
};

// --- Editing a catalogue --------------------------------------------------

// Sets one value of a JSON document, addressed by a path such as
// "models/0/levels/0/minFreeMiB"; an undefined value removes it.
QJsonValue withValue(const QJsonValue &node, const QStringList &path, const QJsonValue &value) {
    if (path.isEmpty())
        return value;
    const QString key = path.first();
    const QStringList rest = path.mid(1);
    if (node.isArray()) {
        QJsonArray array = node.toArray();
        const int i = key.toInt();
        if (i >= array.size())
            array.append(withValue(QJsonValue(), rest, value)); // one past the end adds an element
        else
            array[i] = withValue(array.at(i), rest, value);
        return array;
    }
    QJsonObject object = node.toObject();
    if (rest.isEmpty() && value.isUndefined())
        object.remove(key);
    else
        object[key] = withValue(object.value(key), rest, value);
    return object;
}

// `valueJson` is JSON text; empty removes the value.
QByteArray edited(const QByteArray &json, const QString &path, const QString &valueJson) {
    const QJsonValue value = valueJson.isEmpty() ? QJsonValue(QJsonValue::Undefined)
                                                 : QJsonDocument::fromJson("[" + valueJson.toUtf8() + "]").array().first();
    return QJsonDocument(withValue(QJsonDocument::fromJson(json).object(), path.split('/'), value).toObject()).toJson(QJsonDocument::Compact);
}

// A file made from `from`, for catalogue tests.
QString derivedFile(const QString &from) {
    return QStringLiteral(R"({"folder":"loras","name":"made.safetensors","bytes":10,"sha256":"%1","licence":"Apache-2.0",)"
                          R"("derive":{"from":"%2","transform":"rename-flux2-lora"}})")
        .arg(QString(64, 'a'), from);
}

// Everything the catalogue lists, installed as the sandbox sees it.
void installEverything(const QTemporaryDir &dir, const World &world) {
    for (const QString key : {"dm", "vae", "low", "high", "t5", "wvae", "lora-src", "lora", "light-low", "light-high"})
        writeFile(world.path(dir.filePath("models"), key), world.blobs[key].data);
    writeFile(world.path(dir.filePath("limgen"), "llm"), world.blobs["llm"].data);
}


// The fake engine only runs out of memory without --vae-tiling, so for the
// cases with tiling already on, a stand-in that always does.
QString alwaysOutOfMemory(const QTemporaryDir &dir) {
    const QString script = dir.filePath("oom-engine");
    makeExecutable(script, "#!/bin/sh\necho \"$@\" >> \"" + dir.filePath("calls.log").toUtf8() +
                               "\"\necho '[E] execution engine cannot make enough memory available on Vulkan0 --- x.cpp:595'\nexit 1\n");
    return script;
}

} // namespace

class EngineTests : public QObject {
    Q_OBJECT

    struct Cli {
        int exit = -1;
        QByteArray out, err;
        QJsonObject json() const { return QJsonDocument::fromJson(out).object(); }
    };

    // Runs the built app without blocking the event loop, so a server in
    // this process can answer it.
    Cli pixgen(const QStringList &arguments, const QProcessEnvironment &env) {
        Cli run;
        const QString binary = qEnvironmentVariable("PIXGEN_BINARY");
        QProcess process;
        process.setProcessEnvironment(env);
        bool ended = false;
        connect(&process, &QProcess::finished, this, [&] { ended = true; });
        process.start(binary, arguments);
        QTest::qWaitFor([&] { return ended; }, 60000);
        run.exit = process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1;
        run.out = process.readAllStandardOutput();
        run.err = process.readAllStandardError();
        return run;
    }

    // A sandbox for the commands: every path pixgen reads or writes is in
    // a temporary folder, the engine is the fake, and no download can leave
    // the machine.
    QProcessEnvironment sandbox(const QTemporaryDir &dir, const QString &catalogue, quint16 port = 1) {
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert("PIXGEN_SD_CLI", fakeEngine());
        env.insert("PIXGEN_MODELS", dir.filePath("models"));
        env.insert("LIMGEN_MODELS", dir.filePath("limgen"));
        env.insert("PIXGEN_CATALOGUE", catalogue);
        env.insert("PIXGEN_DOWNLOAD_BASE", QStringLiteral("http://127.0.0.1:%1").arg(port));
        env.insert("PIXGEN_NVIDIA_SMI", dir.filePath("nvidia-smi"));
        env.insert("PIXGEN_DRM_ROOT", dir.filePath("drm"));
        env.insert("PIXGEN_MEMINFO", dir.filePath("meminfo"));
        env.insert("XDG_CONFIG_HOME", dir.filePath("config"));
        writeFile(dir.filePath("nvidia-smi"), "#!/bin/sh\necho 'Fake GPU, 8192, 1024'\n");
        QFile::setPermissions(dir.filePath("nvidia-smi"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        writeFile(dir.filePath("meminfo"), "MemTotal:       32768000 kB\nMemAvailable:   20480000 kB\n");
        return env;
    }

private slots:
    // --- Progress on real engine output ----------------------------------

    void videoLogGivesStagesInOrder() {
        const QList<ProgressEvent> events = parseAll(ProgressParser::forVideo(4, 4), readData("sd-cli-wan-a14b-i2v-33f.log"));
        QCOMPARE(stagesOf(events), (QList<EngineStage>{EngineStage::Encoding, EngineStage::HighNoise, EngineStage::Sampling,
                                                        EngineStage::Decoding, EngineStage::Saving}));
        QCOMPARE(countOf(events, ProgressEvent::Step, EngineStage::Encoding), 4);
        QCOMPARE(countOf(events, ProgressEvent::Step, EngineStage::HighNoise), 4);
        QCOMPARE(countOf(events, ProgressEvent::Step, EngineStage::Sampling), 4);
        QCOMPARE(countOf(events, ProgressEvent::Step, EngineStage::Decoding), 4);
        QCOMPARE(countOf(events, ProgressEvent::Saved), 33);
        QCOMPARE(countOf(events, ProgressEvent::Sampled), 1);
        QCOMPARE(countOf(events, ProgressEvent::Error), 0);
        QCOMPARE(countOf(events, ProgressEvent::LoraApplied), 2);
    }

    void videoLogTheSameInAnyChunks() {
        const QByteArray log = readData("sd-cli-wan-a14b-i2v-33f.log");
        const QList<ProgressEvent> whole = parseAll(ProgressParser::forVideo(4, 4), log);
        for (int chunk : {1, 7, 4096}) {
            const QList<ProgressEvent> pieces = parseAll(ProgressParser::forVideo(4, 4), log, chunk);
            QCOMPARE(pieces.size(), whole.size());
            QCOMPARE(stagesOf(pieces), stagesOf(whole));
        }
    }

    void generateVideoCompletedIsNotAStart() {
        // The run's closing line also begins "generate_video"; taking it for
        // the start sent the stage back to HighNoise after decoding (found
        // on the real engine in P2).
        ProgressParser parser = ProgressParser::forVideo(4, 4);
        parser.feed("[I] generate_video 48x48x9 --- video.cpp:1928\n[I] sampling(high noise) completed --- v\n"
                    "[I] sampling completed, taking 1s --- v\n[I] generate_video completed in 2.00s --- video.cpp:2283\n");
        QCOMPARE(parser.stage(), EngineStage::Decoding);
    }

    void kleinEditLogCountsOnlySamplingSteps() {
        const QList<ProgressEvent> events = parseAll(ProgressParser::forImages(4, 4), readData("sd-cli-klein-two-refs-batch4.log"));
        QCOMPARE(countOf(events, ProgressEvent::Step), 16);
        QCOMPARE(countOf(events, ProgressEvent::Sampled), 4);
        QCOMPARE(countOf(events, ProgressEvent::Saved), 4);
        QCOMPARE(countOf(events, ProgressEvent::LoraApplied), 1);
        for (const ProgressEvent &e : events)
            if (e.kind == ProgressEvent::LoraApplied)
                QCOMPARE(e.step, e.steps);
    }

    void imageStepsCountOnlyWhileGenerating() {
        // Tiles of the references' encoding come before "generating image"
        // and can have the same total as the steps.
        ProgressParser parser = ProgressParser::forImages(1, 4);
        QList<ProgressEvent> events = parser.feed("  |=====| 1/4 - 0.10s/it\n  |=====| 4/4 - 0.10s/it\n"
                                                  "[I] generating image: 1/1 - seed 42 --- image.cpp:1005\n"
                                                  "  |=====| 1/4 - 0.50s/it\n  |=====| 2/4 - 2.00it/s\n");
        QCOMPARE(countOf(events, ProgressEvent::Step), 2);
        QCOMPARE(events.last().secondsPerStep, 0.5);
    }

    void partialLoraLogIsReported() {
        const QList<ProgressEvent> events = parseAll(ProgressParser::forImages(1, 4), readData("sd-cli-klein-lora-partial.log"));
        bool found = false;
        for (const ProgressEvent &e : events)
            if (e.kind == ProgressEvent::LoraApplied) {
                found = true;
                QCOMPARE(e.step, 86);
                QCOMPARE(e.steps, 172);
                QVERIFY(e.text.endsWith("limbicnation-pixel-art.safetensors"));
            }
        QVERIFY(found);
    }

    void videoStepsMustMatchTheirStagesTotal() {
        // A line with another total inside a sampling stage (a file still
        // loading, say) is not a step of that stage.
        ProgressParser parser = ProgressParser::forVideo(6, 4);
        QList<ProgressEvent> events = parser.feed("[I] generate_video 48x48x9 --- v\n  |===| 1/27 - 0.10s/it\n  |===| 1/4 - 0.10s/it\n"
                                                  "[I] sampling(high noise) completed --- v\n  |===| 1/4 - 0.10s/it\n  |===| 1/6 - 0.10s/it\n");
        QCOMPARE(countOf(events, ProgressEvent::Step, EngineStage::HighNoise), 1);
        QCOMPARE(countOf(events, ProgressEvent::Step, EngineStage::Sampling), 1);
    }

    void barAndLogLineSharingALine() {
        ProgressParser parser = ProgressParser::forVideo(4, 0);
        parser.feed("[I] generate_video 48x48x9 --- v\n");
        const QList<ProgressEvent> events =
            parser.feed("  |====>   | 1/4 -   3.65s/it[E] something broke --- x.cpp:1\n");
        QCOMPARE(countOf(events, ProgressEvent::Step), 1);
        QCOMPARE(countOf(events, ProgressEvent::Error), 1);
    }

    // --- Arguments --------------------------------------------------------

    void editArguments() {
        const QStringList a = SdCppEngine::arguments(editRequest("/t"));
        QVERIFY(!a.contains("-M"));
        QCOMPARE(a.count("--ref-image"), 2);
        QVERIFY(a.contains("--increase-ref-index"));
        QCOMPARE(a.at(a.indexOf("--lora-model-dir") + 1), QStringLiteral("/t/loras"));
        QCOMPARE(a.at(a.indexOf("--prompt") + 1), QStringLiteral("PXART4. The knight from image 1 in the pose of image 2<lora:pixel:1>"));
        QCOMPARE(a.at(a.indexOf("--output") + 1), QStringLiteral("/t/out/image-%d.png"));
        QCOMPARE(a.at(a.indexOf("--batch-count") + 1), QStringLiteral("2"));
        QVERIFY(!a.contains("--negative-prompt"));
        // Temporal tiling is a video option only.
        EngineRequest tiled = editRequest("/t");
        tiled.temporalTiling = true;
        QVERIFY(!SdCppEngine::arguments(tiled).contains("--temporal-tiling"));
        // One reference has nothing to tell apart.
        EngineRequest one = editRequest("/t");
        one.references = {"/t/ref1.png"};
        QVERIFY(!SdCppEngine::arguments(one).contains("--increase-ref-index"));
    }

    void videoArguments() {
        const QStringList a = SdCppEngine::arguments(videoRequest("/t"));
        QCOMPARE(a.mid(0, 2), (QStringList{"-M", "vid_gen"}));
        QCOMPARE(a.at(a.indexOf("--high-noise-diffusion-model") + 1), QStringLiteral("/t/high.gguf"));
        QCOMPARE(a.at(a.indexOf("--t5xxl") + 1), QStringLiteral("/t/t5.gguf"));
        QCOMPARE(a.at(a.indexOf("--video-frames") + 1), QStringLiteral("9"));
        QCOMPARE(a.at(a.indexOf("--high-noise-steps") + 1), QStringLiteral("4"));
        QCOMPARE(a.at(a.indexOf("--flow-shift") + 1), QStringLiteral("3"));
        QCOMPARE(a.at(a.indexOf("--init-img") + 1), QStringLiteral("/t/start.png"));
        QCOMPARE(a.at(a.indexOf("--end-img") + 1), QStringLiteral("/t/start.png"));
        QCOMPARE(a.at(a.indexOf("--output") + 1), QStringLiteral("/t/clip/frame-%03d.png"));
        QVERIFY(a.contains("--vae-tiling") && a.contains("--temporal-tiling"));
        QCOMPARE(a.at(a.indexOf("--prompt") + 1),
                 QStringLiteral("a knight walking in place<lora:speed-low:1><lora:|high_noise|speed-high:1>"));
        QVERIFY(!a.contains("--batch-count") && !a.contains("--ref-image") && !a.contains("--strength"));
        // Without a high-noise expert, no high-noise options.
        EngineRequest single = videoRequest("/t");
        single.files.remove("high-noise-diffusion-model");
        QVERIFY(!SdCppEngine::arguments(single).contains("--high-noise-steps"));
    }

    void everyOptionIsInThePinnedHelp() {
        const QSet<QString> known = pinnedOptions();
        QVERIFY(known.size() > 100);
        EngineRequest edit = editRequest("/t");
        edit.previews = true;
        edit.vaeTiling = true;
        edit.negative = "blurry";
        edit.cfg = 4;
        EngineRequest variation = editRequest("/t");
        variation.initImage = "/t/source.png";
        for (const EngineRequest &r : {edit, variation, videoRequest("/t")})
            for (const QString &word : SdCppEngine::arguments(r))
                if (word.startsWith("--"))
                    QVERIFY2(known.contains(word), qPrintable(word));
    }

    void loraTagsAndNames() {
        EngineRequest r;
        r.prompt = "p";
        r.loras = {{"a", 0.85, false}, {"b.v1", 1.25, true}};
        QCOMPARE(SdCppEngine::promptWithLoras(r), QStringLiteral("p<lora:a:0.85><lora:|high_noise|b.v1:1.25>"));
        QVERIFY(SdCppEngine::isPlainLoraName("adirik-pxart4"));
        for (const char *bad : {"", "../x", "a:b", "a>b", "a/b", ".hidden", "a b"})
            QVERIFY2(!SdCppEngine::isPlainLoraName(bad), bad);
    }

    void outputPaths() {
        QCOMPARE(SdCppEngine::outputPaths(editRequest("/t")), (QStringList{"/t/out/image-0.png", "/t/out/image-1.png"}));
        const QStringList frames = SdCppEngine::outputPaths(videoRequest("/t"));
        QCOMPARE(frames.size(), 9);
        QCOMPARE(frames.first(), QStringLiteral("/t/clip/frame-000.png"));
        QCOMPARE(frames.last(), QStringLiteral("/t/clip/frame-008.png"));
    }

    void classifyRealFailures() {
        QCOMPARE(SdCppEngine::classify(1, QProcess::NormalExit, QString::fromUtf8(readData("sd-cli-wan-vae-oom-no-tiling.log"))).kind,
                 EngineError::OutOfMemory);
        QCOMPARE(SdCppEngine::classify(0, QProcess::NormalExit, QString::fromUtf8(readData("sd-cli-wan-a14b-i2v-33f.log"))).kind,
                 EngineError::None);
        QCOMPARE(SdCppEngine::checkLoras(QString::fromUtf8(readData("sd-cli-klein-lora-partial.log"))).kind, EngineError::LoraIncomplete);
        QCOMPARE(SdCppEngine::checkLoras(QString::fromUtf8(readData("sd-cli-klein-lora-batch4.log"))).kind, EngineError::None);
        QCOMPARE(SdCppEngine::checkLoras(QString::fromUtf8(readData("sd-cli-wan-a14b-i2v-33f.log"))).kind, EngineError::None);
    }

    void engineIsFoundWhereLimgenPutsIt() {
        QTemporaryDir dir;
        EnvGuard env;
        env.unset("PIXGEN_SD_CLI");
        env.set("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        for (const QString &relative : {"pix/cuda/sd-cli", "pix/vulkan/bin/sd-cli", "lim/rocm/sd-cli"}) {
            writeFile(dir.filePath(relative), "#!/bin/sh\n");
            QFile::setPermissions(dir.filePath(relative), QFile::ReadOwner | QFile::ExeOwner);
        }
        env.set("LIMGEN_ENGINE_DIR", dir.filePath("lim").toUtf8());
        env.unset("PIXGEN_ENGINE_DIR");
        QCOMPARE(SdCppEngine::installed().size(), 1);
        QCOMPARE(SdCppEngine::installed().first().backend, QStringLiteral("rocm"));
        env.set("PIXGEN_ENGINE_DIR", dir.filePath("pix").toUtf8()); // pixgen's own setting wins
        const QList<EngineInstall> found = SdCppEngine::installed();
        QCOMPARE(found.size(), 2);
        QCOMPARE(found.first().backend, QStringLiteral("vulkan")); // Vulkan first, as limgen orders them
        QCOMPARE(found.first().program, dir.filePath("pix/vulkan/bin/sd-cli"));
        QCOMPARE(SdCppEngine::programFor("cuda"), dir.filePath("pix/cuda/sd-cli"));
        env.set("PIXGEN_SD_CLI", "/somewhere/sd-cli");
        QCOMPARE(SdCppEngine::programFor("cuda"), QStringLiteral("/somewhere/sd-cli"));
    }

    // --- Runs through the fake engine ---------------------------------------

    void fakeEditRunFinishes() {
        QTemporaryDir dir;
        EngineRequest r = editRequest(dir.path());
        makeFiles(r);
        const RunResult result = runFake(r);
        QVERIFY2(result.error.kind == EngineError::None, qPrintable(result.error.message + "\n" + result.error.detail));
        QCOMPARE(result.outputs, SdCppEngine::outputPaths(r));
        QCOMPARE(QImage(result.outputs.first()).size(), QSize(64, 64));
    }

    void fakeVideoRunGoesThroughEveryStageOnce() {
        QTemporaryDir dir;
        EngineRequest r = videoRequest(dir.path());
        makeFiles(r);
        const RunResult result = runFake(r);
        QVERIFY2(result.error.kind == EngineError::None, qPrintable(result.error.message + "\n" + result.error.detail));
        QCOMPARE(result.outputs.size(), 9);
        QCOMPARE(QImage(result.outputs.last()).size(), QSize(48, 48));
        QCOMPARE(result.stages, (QList<EngineStage>{EngineStage::Loading, EngineStage::Encoding, EngineStage::HighNoise,
                                                     EngineStage::Sampling, EngineStage::Decoding, EngineStage::Saving}));
    }

    void partlyAppliedLoraFailsTheRun() {
        QTemporaryDir dir;
        EnvGuard env;
        env.set("FAKE_SD_CLI_MODE", "lora-partial");
        EngineRequest r = editRequest(dir.path());
        makeFiles(r);
        const RunResult result = runFake(r);
        QCOMPARE(result.error.kind, EngineError::LoraIncomplete);
        QVERIFY(result.error.message.contains("86 of 172"));
        QVERIFY(result.error.message.contains("pixel.safetensors"));
    }

    void missingLoraOrReferenceFails() {
        QTemporaryDir dir;
        EngineRequest r = editRequest(dir.path());
        makeFiles(r);
        QFile::remove(r.loraDirectory + "/pixel.safetensors");
        // The engine only warns about a missing LoRA and draws without it;
        // pixgen fails the run.
        const RunResult withoutLora = runFake(r);
        QCOMPARE(withoutLora.error.kind, EngineError::MissingFile);
        QVERIFY(withoutLora.error.message.contains("pixel.safetensors"));
        makeFiles(r);
        QFile::remove(r.references.last());
        QCOMPARE(runFake(r).error.kind, EngineError::MissingFile);
        EngineRequest bad = editRequest(dir.path());
        bad.loras = {{"../escape", 1.0, false}};
        QCOMPARE(runFake(bad).error.kind, EngineError::MissingFile);
    }

    void videoOutOfMemoryRetriesWithTiling() {
        QTemporaryDir dir;
        EnvGuard env;
        env.set("FAKE_SD_CLI_MODE", "oom-once");
        env.set("FAKE_SD_CLI_LOG", dir.filePath("calls.log").toUtf8());
        EngineRequest r = videoRequest(dir.path());
        r.vaeTiling = r.temporalTiling = false;
        makeFiles(r);
        SdCppEngine engine(fakeEngine());
        bool done = false;
        QStringList outputs;
        connect(&engine, &Engine::finished, this, [&](const QStringList &o) { done = true; outputs = o; });
        connect(&engine, &Engine::failed, this, [&](const EngineError &) { done = true; });
        engine.start(r);
        QTRY_VERIFY_WITH_TIMEOUT(done, 30000);
        QVERIFY(engine.retried());
        QCOMPARE(outputs.size(), 9);
        // The retry decodes in tiles in space and in time.
        const QList<QByteArray> calls = readFile(dir.filePath("calls.log")).trimmed().split('\n');
        QCOMPARE(calls.size(), 2);
        const QJsonArray retry = QJsonDocument::fromJson(calls.last()).array();
        QVERIFY(retry.contains(QJsonValue("--vae-tiling")) && retry.contains(QJsonValue("--temporal-tiling")));
    }

    void cancellingAVideoLeavesNoFrames() {
        QTemporaryDir dir;
        EnvGuard env;
        env.set("FAKE_SD_CLI_MODE", "hang");
        EngineRequest r = videoRequest(dir.path());
        makeFiles(r);
        SdCppEngine engine(fakeEngine());
        EngineError error;
        bool done = false, stepped = false;
        connect(&engine, &Engine::progress, this, [&] { stepped = true; });
        connect(&engine, &Engine::failed, this, [&](const EngineError &e) { done = true; error = e; });
        engine.start(r);
        QTRY_VERIFY_WITH_TIMEOUT(stepped, 15000);
        engine.cancel();
        QTRY_VERIFY_WITH_TIMEOUT(done, 15000);
        QCOMPARE(error.kind, EngineError::Cancelled);
        QVERIFY(QDir(r.outputDirectory).entryList({"frame-*.png"}).isEmpty());
    }

    // --- Catalogue -------------------------------------------------------------

    void builtInCatalogueIsSound() {
        QString error;
        const Catalogue catalogue = Catalogue::builtIn(&error);
        QVERIFY2(catalogue.isValid(), qPrintable(error));
        QCOMPARE(catalogue.engine(), QString::fromLatin1(SdCppEngine::pinnedVersion));
        QVERIFY(catalogue.defaultModel(CatalogueModel::Kind::Image));
        QVERIFY(catalogue.defaultModel(CatalogueModel::Kind::Video));
        // The default catalogue holds only what may go into a sold game.
        for (const CatalogueModel &model : catalogue.models())
            QCOMPARE(model.licence.type, LicenceClass::Sellable);
        for (const CatalogueLora &lora : catalogue.loras()) {
            QCOMPARE(lora.licence.type, LicenceClass::Sellable);
            for (const QString &key : lora.fileKeys())
                QVERIFY(catalogue.file(key));
        }
        // The default image model has a default pixel LoRA.
        bool pixel = false;
        for (const CatalogueLora *lora : catalogue.lorasFor(catalogue.defaultModel(CatalogueModel::Kind::Image)->id))
            pixel = pixel || lora->isDefault;
        QVERIFY(pixel);
        // The derived Limbicnation LoRA is made from a downloaded file.
        const CatalogueFile *flux2 = catalogue.file("limbicnation-pixel-art-flux2");
        QVERIFY(flux2 && flux2->isDerived() && catalogue.file(flux2->deriveFrom) && !catalogue.file(flux2->deriveFrom)->url.isEmpty());
    }

    void catalogueRejectsBrokenEntries_data() {
        QTest::addColumn<QString>("from");
        QTest::addColumn<QString>("to");
        QTest::newRow("unknown licence class") << R"("class":"sellable")" << R"("class":"free")";
        QTest::newRow("derived file with a url") << R"("derive":{)" << R"("url":"https://x.test/a","derive":{)";
        QTest::newRow("unknown transform") << "rename-flux2-lora" << "rename-something";
        QTest::newRow("two default image models") << R"("kind":"video")" << R"("kind":"image")";
        QTest::newRow("high-noise steps without an expert") << R"("highNoiseSteps":4)" << R"("highNoiseSteps":0)";
        QTest::newRow("lora for an unknown model") << R"("bases":["img"])" << R"("bases":["nope"])";
        QTest::newRow("lora pair for a model with one expert") << R"("bases":["vid"])" << R"("bases":["img"])";
        QTest::newRow("file name with a path") << R"("name":"dm.gguf")" << R"("name":"../dm.gguf")";
        QTest::newRow("unknown role") << R"("t5xxl":"t5")" << R"("clip":"t5")";
    }

    void catalogueRejectsBrokenEntries() {
        QFETCH(QString, from);
        QFETCH(QString, to);
        const QString json = QString::fromUtf8(World().catalogue());
        QString error;
        QVERIFY2(Catalogue::load(json.toUtf8(), &error).isValid(), qPrintable(error));
        QVERIFY2(json.contains(from), qPrintable(from));
        QString broken = json;
        broken.replace(broken.indexOf(from), from.size(), to);
        QVERIFY(!Catalogue::load(broken.toUtf8(), &error).isValid());
        QVERIFY(!error.isEmpty());
    }

    void sharedFileIsUsedFromLimgen() {
        QTemporaryDir dir;
        const World world;
        const Catalogue catalogue = Catalogue::load(world.catalogue(), nullptr);
        const ModelFolders folders{dir.filePath("own"), dir.filePath("limgen")};
        const CatalogueFile &llm = *catalogue.file("llm");
        QCOMPARE(Catalogue::path(llm, folders), world.path(folders.own, "llm"));
        // At the wrong size limgen's copy is not used...
        writeFile(world.path(folders.limgen, "llm"), "short");
        QCOMPARE(Catalogue::path(llm, folders), world.path(folders.own, "llm"));
        QCOMPARE(Catalogue::state(llm, folders), Catalogue::FileState::Missing);
        // ...at the right size it is, and a verify checks it.
        writeFile(world.path(folders.limgen, "llm"), world.blobs["llm"].data);
        QCOMPARE(Catalogue::path(llm, folders), world.path(folders.limgen, "llm"));
        QCOMPARE(Catalogue::state(llm, folders, true), Catalogue::FileState::Ok);
        // A file that is not shared is never taken from limgen's folder.
        writeFile(world.path(folders.limgen, "dm"), world.blobs["dm"].data);
        QCOMPARE(Catalogue::state(*catalogue.file("dm"), folders), Catalogue::FileState::Missing);
    }

    // --- Memory and the LoRA rename ------------------------------------------------

    void meminfoIsRead() {
        const Hardware::Memory m = Hardware::parseMeminfo("MemTotal:       32770048 kB\nMemFree:  100 kB\nMemAvailable:   17030292 kB\n");
        QCOMPARE(m.totalMiB, qint64(32002));
        QCOMPARE(m.availableMiB, qint64(16631));
        QCOMPARE(Hardware::parseMeminfo("nonsense").availableMiB, qint64(-1));
        QTemporaryDir dir;
        writeFile(dir.filePath("meminfo"), "MemAvailable: 2048 kB\n");
        Hardware::Sources sources;
        sources.meminfo = dir.filePath("meminfo");
        QCOMPARE(Hardware::memory(sources).availableMiB, qint64(2));
        sources.meminfo = dir.filePath("missing");
        QCOMPARE(Hardware::memory(sources).totalMiB, qint64(-1));
    }

    void loraRenameKeepsDataAndRenamesUnmappedTensors() {
        const QByteArray source = safetensors({"transformer_blocks.0.ff.linear_in.lora_A.weight",
                                               "transformer_blocks.2.ff_context.linear_out.lora_B.weight",
                                               "single_transformer_blocks.19.attn.to_qkv_mlp_proj.lora_A.weight",
                                               "single_stream_modulation.linear.lora_B.weight",
                                               "transformer_blocks.0.attn.to_q.lora_A.weight"});
        const LoraFile::Header header = LoraFile::readHeader(source);
        QVERIFY(header.isValid());
        int count = 0;
        const QByteArray head = LoraFile::renameFlux2(header.json, &count);
        QCOMPARE(count, 4);
        QCOMPARE(head.size() % 8, 0);
        const LoraFile::Header out = LoraFile::readHeader(head);
        QCOMPARE(out.dataOffset, qint64(head.size()));
        const QJsonObject tensors = QJsonDocument::fromJson(out.json.trimmed()).object();
        for (const char *name : {"diffusion_model.double_blocks.0.img_mlp.0.lora_A.weight",
                                 "diffusion_model.double_blocks.2.txt_mlp.2.lora_B.weight",
                                 "diffusion_model.single_blocks.19.linear1.lora_A.weight",
                                 "diffusion_model.single_stream_modulation.lin.lora_B.weight",
                                 "transformer_blocks.0.attn.to_q.lora_A.weight", "__metadata__"})
            QVERIFY2(tensors.contains(name), name);
        QCOMPARE(tensors.size(), 6);
        // The offsets still point at the same bytes.
        QCOMPARE(tensors["diffusion_model.single_blocks.19.linear1.lora_A.weight"].toObject()["data_offsets"].toArray(),
                 (QJsonArray{8, 12}));
    }

    void loraRenameRefusesBadInput() {
        QString error;
        QVERIFY(!LoraFile::readHeader("short", &error).isValid());
        QByteArray huge(8, '\0');
        qToLittleEndian<quint64>(quint64(1) << 40, huge.data());
        QVERIFY(!LoraFile::readHeader(huge, &error).isValid());
        QVERIFY(LoraFile::renameFlux2("[1, 2]", nullptr, &error).isEmpty());
        // Two names that become one would lose a tensor.
        const QByteArray clash = R"({"transformer_blocks.0.ff.linear_in.x": {}, "diffusion_model.double_blocks.0.img_mlp.0.x": {}})";
        QVERIFY(LoraFile::renameFlux2(clash, nullptr, &error).isEmpty());
        QVERIFY(error.contains("two tensors"));
    }

    // --- The model store ----------------------------------------------------------

    void storeDownloadsDerivesAndUsesLimgensCopy() {
        QTemporaryDir dir;
        HttpServer server;
        QVERIFY(server.listening);
        const World world;
        world.serveAll(server);
        RewritingNetwork network(server.port());
        const Catalogue catalogue = Catalogue::load(world.catalogue(), nullptr);
        const ModelFolders folders{dir.filePath("own"), dir.filePath("limgen")};
        // The shared encoder is already in limgen's folder.
        writeFile(world.path(folders.limgen, "llm"), world.blobs["llm"].data);
        ModelStore store(folders, &network);
        const QStringList keys{"dm", "llm", "vae", "lora"};
        ModelStore::Plan plan = store.plan(catalogue, keys);
        QStringList downloads;
        for (const CatalogueFile &f : plan.downloads)
            downloads << f.key;
        QCOMPARE(downloads, (QStringList{"dm", "vae", "lora-src"})); // the derived file brings its source
        QCOMPARE(plan.derived.size(), 1);
        QCOMPARE(plan.derived.first().key, QStringLiteral("lora"));
        QSignalSpy finished(&store, &ModelStore::finished);
        QSignalSpy failed(&store, &ModelStore::failed);
        QSignalSpy installed(&store, &ModelStore::fileInstalled);
        store.start(plan, catalogue);
        QTRY_VERIFY_WITH_TIMEOUT(!finished.isEmpty() || !failed.isEmpty(), 20000);
        QVERIFY2(failed.isEmpty(), failed.isEmpty() ? "" : qPrintable(failed.first().first().toString()));
        QCOMPARE(installed.size(), 4);
        QCOMPARE(installed.last().first().toString(), QStringLiteral("lora")); // made after the downloads
        QCOMPARE(readFile(world.path(folders.own, "lora")), world.blobs["lora"].data);
        QCOMPARE(server.count("/files/llm.gguf"), 0); // never downloaded twice
        QVERIFY(!QFile::exists(world.path(folders.own, "llm")));
        QVERIFY(store.plan(catalogue, keys).isEmpty());
    }

    void storeDerivesFromASourceAlreadyHere() {
        QTemporaryDir dir;
        const World world;
        const Catalogue catalogue = Catalogue::load(world.catalogue(), nullptr);
        const ModelFolders folders{dir.filePath("own"), dir.filePath("limgen")};
        writeFile(world.path(folders.own, "lora-src"), world.blobs["lora-src"].data);
        ModelStore store(folders);
        const ModelStore::Plan plan = store.plan(catalogue, {"lora"});
        QVERIFY(plan.downloads.isEmpty());
        QCOMPARE(plan.derived.size(), 1);
        QCOMPARE(ModelStore::derive(plan.derived.first(), catalogue, folders), QString());
        QCOMPARE(readFile(world.path(folders.own, "lora")), world.blobs["lora"].data);
        QVERIFY(!QFile::exists(world.path(folders.own, "lora") + ".part"));
    }

    void storeRefusesADerivedFileThatComesOutWrong() {
        QTemporaryDir dir;
        const World world;
        const Catalogue catalogue = Catalogue::load(world.catalogue(), nullptr);
        const ModelFolders folders{dir.filePath("own"), dir.filePath("limgen")};
        // A source that differs only in a tensor's bytes gives a result of
        // the right size and the wrong checksum.
        QByteArray changed = world.blobs["lora-src"].data;
        changed[changed.size() - 1] = char(changed.at(changed.size() - 1) + 1);
        writeFile(world.path(folders.own, "lora-src"), changed);
        const QString error = ModelStore::derive(*catalogue.file("lora"), catalogue, folders);
        QVERIFY(error.contains("checksum"));
        QVERIFY(!QFile::exists(world.path(folders.own, "lora")));
        QVERIFY(!QFile::exists(world.path(folders.own, "lora") + ".part"));
    }

    void storeResumesADroppedDownload() {
        QTemporaryDir dir;
        HttpServer server;
        const World world;
        world.serveAll(server);
        server.routes["/files/dm.gguf"].dropAfterBytes = 1000;
        RewritingNetwork network(server.port());
        const Catalogue catalogue = Catalogue::load(world.catalogue(), nullptr);
        ModelStore store({dir.filePath("own"), dir.filePath("limgen")}, &network);
        QSignalSpy finished(&store, &ModelStore::finished);
        QSignalSpy failed(&store, &ModelStore::failed);
        store.start(store.plan(catalogue, {"dm"}), catalogue);
        QTRY_VERIFY_WITH_TIMEOUT(!finished.isEmpty() || !failed.isEmpty(), 20000);
        QVERIFY(failed.isEmpty());
        QCOMPARE(server.count("/files/dm.gguf"), 2);
        QCOMPARE(server.ranges.last(), QByteArray("bytes=1000-"));
        QCOMPARE(readFile(world.path(dir.filePath("own"), "dm")), world.blobs["dm"].data);
    }

    // --- Commands ---------------------------------------------------------------

    void doctorSaysWhatIsMissing() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        const World world;
        writeFile(dir.filePath("catalogue.json"), world.catalogue());
        const QProcessEnvironment env = sandbox(dir, dir.filePath("catalogue.json"));
        Cli run = pixgen({"doctor", "--json"}, env);
        QCOMPARE(run.exit, 3);
        QJsonObject json = run.json();
        QVERIFY(!json["ok"].toBool());
        QCOMPARE(json["engine"].toObject()["version"].toString(), QString::fromLatin1(SdCppEngine::pinnedVersion));
        QCOMPARE(json["memory"].toObject()["availableMiB"].toInt(), 20000);
        QVERIFY(json["problems"].toArray().first().toString().contains("pixgen models pull img"));

        // Installed, with the shared encoder in limgen's folder: ready.
        for (const QString &key : {"dm", "vae"})
            writeFile(world.path(dir.filePath("models"), key), world.blobs[key].data);
        writeFile(world.path(dir.filePath("limgen"), "llm"), world.blobs["llm"].data);
        run = pixgen({"doctor", "--json"}, env);
        QCOMPARE(run.exit, 0);
        json = run.json();
        QVERIFY(json["ok"].toBool());
        const QJsonObject image = json["models"].toArray().at(0).toObject();
        QVERIFY(image["runnable"].toBool());
        // The video model, installed, needs more memory than the sandbox
        // has, and the doctor says so.
        for (const QString &key : {"low", "high", "t5", "wvae"})
            writeFile(world.path(dir.filePath("models"), key), world.blobs[key].data);
        run = pixgen({"doctor", "--json"}, env);
        json = run.json();
        const QJsonObject video = json["models"].toArray().at(1).toObject();
        QVERIFY(video["installed"].toBool());
        QVERIFY(!video["runnable"].toBool());
        QCOMPARE(video["minFreeRamMiB"].toInt(), 100000);
        QVERIFY(QJsonDocument(json["problems"].toArray()).toJson().contains("100000 MiB of available memory"));
        run = pixgen({"doctor"}, env);
        QVERIFY(run.out.contains("img q8 (default image)"));
    }

    void modelsPullFetchesTheModelAndItsDefaultLora() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        HttpServer server;
        const World world;
        world.serveAll(server);
        writeFile(dir.filePath("catalogue.json"), world.catalogue());
        const QProcessEnvironment env = sandbox(dir, dir.filePath("catalogue.json"), server.port());
        // Without --yes and without a terminal, nothing is downloaded.
        Cli run = pixgen({"models", "pull", "img"}, env);
        QCOMPARE(run.exit, 2);
        QVERIFY(run.err.contains("Apache-2.0 (sellable)"));
        QVERIFY(server.requests.isEmpty());

        run = pixgen({"models", "pull", "img", "--yes", "--json"}, env);
        QVERIFY2(run.exit == 0, run.err.constData());
        QStringList installed;
        for (const QJsonValue &v : run.json()["installed"].toArray())
            installed << QFileInfo(v.toString()).fileName();
        QCOMPARE(installed, (QStringList{"dm.gguf", "llm.gguf", "vae.safetensors", "pixel-src.safetensors", "pixel.safetensors"}));
        QCOMPARE(readFile(world.path(dir.filePath("models"), "lora")), world.blobs["lora"].data);
        run = pixgen({"models", "--json"}, env);
        QVERIFY(run.json()["models"].toArray().at(0).toObject()["levels"].toArray().at(0).toObject()["installed"].toBool());
        QVERIFY(run.json()["loras"].toArray().at(0).toObject()["installed"].toBool());
        QCOMPARE(run.json()["loras"].toArray().at(0).toObject()["licence"].toObject()["class"].toString(), QStringLiteral("sellable"));
        // Again: nothing to do.
        run = pixgen({"models", "pull", "img", "--yes", "--json"}, env);
        QCOMPARE(run.exit, 0);
        QVERIFY(run.json()["installed"].toArray().isEmpty());
    }

    void modelsRejectsBadUsage() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        writeFile(dir.filePath("catalogue.json"), World().catalogue());
        const QProcessEnvironment env = sandbox(dir, dir.filePath("catalogue.json"));
        QCOMPARE(pixgen({"models", "pull"}, env).exit, 2);
        QCOMPARE(pixgen({"models", "pull", "nope", "--yes"}, env).exit, 2);
        QCOMPARE(pixgen({"models", "pull", "pix", "--level", "q8", "--yes"}, env).exit, 2);
        QCOMPARE(pixgen({"models", "juggle"}, env).exit, 2);
        QCOMPARE(pixgen({"models", "list", "img"}, env).exit, 2);
        // PIXGEN_SD_CLI names the only engine, so --engine is not a usage
        // error; nothing is installed, so the doctor says it cannot run.
        QCOMPARE(pixgen({"doctor", "--engine", "metal"}, env).exit, 3);
        QProcessEnvironment broken = env;
        broken.insert("PIXGEN_CATALOGUE", dir.filePath("missing.json"));
        QCOMPARE(pixgen({"models"}, broken).exit, 1);
    }

    // ======================================================================
    // Audit of P2: failures, endings and settings the first pass left out.
    // ======================================================================

    // --- How a run is judged ------------------------------------------------

    void classifyTellsFailuresApart_data() {
        QTest::addColumn<int>("exit");
        QTest::addColumn<bool>("crashed");
        QTest::addColumn<QString>("output");
        QTest::addColumn<int>("kind");
        QTest::addColumn<QString>("detailHas");
        QTest::newRow("missing reference image") << 1 << false << "[I] loading\n[E] load image from '/t/ref2.png' failed --- main.cpp:880\n"
                                                 << int(EngineError::MissingFile) << "/t/ref2.png";
        QTest::newRow("missing model file")
            << 1 << false << "[E] cannot inspect model source '/t/dm.gguf': No such file or directory --- x.cpp:25\n"
            << int(EngineError::MissingFile) << "/t/dm.gguf";
        QTest::newRow("file the engine does not know") << 1 << false << "[E] get sd version from file failed: '/t/x.gguf'\n"
                                                       << int(EngineError::UnsupportedModel) << "/t/x.gguf";
        QTest::newRow("a LoRA the engine cannot find")
            << 1 << false << "[E] can not find lora file 'x' in '/t' --- diffusion_engine.cpp:1830\n" << int(EngineError::Failed) << "lora file 'x'";
        QTest::newRow("plain failure") << 1 << false << "[E] generate failed --- main.cpp:1001\n" << int(EngineError::Failed) << "generate failed";
        QTest::newRow("out of memory") << 1 << false << "[E] execution engine cannot make enough memory available on Vulkan0\n"
                                       << int(EngineError::OutOfMemory) << "memory";
        QTest::newRow("error line but exit 0") << 0 << false << "[I] 1/1 images saved --- main.cpp:534\n[E] fake error after saving\n"
                                               << int(EngineError::Failed) << "fake error after saving";
        QTest::newRow("memory warning, exit 0, no error line")
            << 0 << false << "[W] execution engine cannot make enough memory available on Vulkan0 --- x.cpp:944\n[I] 1/1 images saved\n"
            << int(EngineError::None) << "";
        QTest::newRow("died of a signal, nothing logged") << 6 << true << "corrupted double-linked list\n" << int(EngineError::Failed)
                                                          << "corrupted double-linked list";
        QTest::newRow("exit 1, nothing logged") << 1 << false << "" << int(EngineError::Failed) << "";
    }

    void classifyTellsFailuresApart() {
        QFETCH(int, exit);
        QFETCH(bool, crashed);
        QFETCH(QString, output);
        QFETCH(int, kind);
        QFETCH(QString, detailHas);
        const EngineError error = SdCppEngine::classify(exit, crashed ? QProcess::CrashExit : QProcess::NormalExit, output);
        QCOMPARE(int(error.kind), kind);
        if (kind != EngineError::None)
            QVERIFY(!error.message.isEmpty());
        QVERIFY2(error.detail.contains(detailHas), qPrintable(error.detail));
    }

    void checkLorasNamesTheFileThatFellShort() {
        // Two LoRAs on a run, the second one partly applied.
        const QString log = "[I] (160 / 160) LoRA tensors have been applied, lora_file_path = /m/loras/good.safetensors --- lora.hpp:1054\n"
                            "[W] Only (86 / 172) LoRA tensors have been applied, lora_file_path = /m/loras/bad.safetensors --- lora.hpp:1051\n";
        const EngineError error = SdCppEngine::checkLoras(log);
        QCOMPARE(error.kind, EngineError::LoraIncomplete);
        QVERIFY(error.message.contains("bad.safetensors"));
        QVERIFY(!error.message.contains("good.safetensors"));
        QVERIFY(error.message.contains("86") && error.message.contains("172"));
        // All applied, and a log without any LoRA line, are fine.
        QCOMPARE(SdCppEngine::checkLoras(log.left(log.indexOf("[W]"))).kind, EngineError::None);
        QCOMPARE(SdCppEngine::checkLoras("[I] nothing here\n").kind, EngineError::None);
    }

    void videoWithAPartlyAppliedLoraFails() {
        QTemporaryDir dir;
        EnvGuard env;
        env.set("FAKE_SD_CLI_MODE", "lora-partial");
        EngineRequest r = videoRequest(dir.path());
        makeFiles(r);
        const RunResult result = runFake(r);
        QCOMPARE(result.error.kind, EngineError::LoraIncomplete);
        QVERIFY(result.error.message.contains("speed-low.safetensors"));
        QVERIFY(result.outputs.isEmpty());
    }

    void missingStartOrEndImageOfAVideoFails() {
        QTemporaryDir dir;
        EngineRequest r = videoRequest(dir.path());
        r.endImage = dir.filePath("end.png"); // never made
        makeFiles(r);
        const RunResult noEnd = runFake(r);
        QCOMPARE(noEnd.error.kind, EngineError::MissingFile);
        QVERIFY(noEnd.error.detail.contains("end.png"));
        r.endImage = r.initImage;
        QFile::remove(r.initImage);
        const RunResult noStart = runFake(r);
        QCOMPARE(noStart.error.kind, EngineError::MissingFile);
        QVERIFY(noStart.error.detail.contains("start.png"));
        QVERIFY(noStart.outputs.isEmpty());
    }

    void errorLoggedWithExitZeroFailsImagesAndVideo() {
        // The pinned release can log an error and still exit 0.
        EnvGuard env;
        env.set("FAKE_SD_CLI_MODE", "error-exit0");
        for (const bool video : {false, true}) {
            QTemporaryDir dir;
            EngineRequest r = video ? videoRequest(dir.path()) : editRequest(dir.path());
            makeFiles(r);
            const RunResult result = runFake(r);
            QVERIFY(result.done);
            QCOMPARE(result.error.kind, EngineError::Failed);
            QVERIFY2(result.error.detail.contains("fake error after saving"), qPrintable(result.error.detail));
            QVERIFY2(result.outputs.isEmpty(), video ? "video" : "image");
        }
    }

    void wrongSizeOutputIsAFailureNotASuccess() {
        // The stand-in writes 64x64 files; the request asks for 48x48.
        EnvGuard env;
        env.set("FAKE_SD_CLI_MODE", "wrong-size");
        for (const bool video : {false, true}) {
            QTemporaryDir dir;
            EngineRequest r = video ? videoRequest(dir.path()) : editRequest(dir.path());
            r.width = r.height = 48;
            makeFiles(r);
            const RunResult result = runFake(r);
            QVERIFY(result.done);
            QCOMPARE(result.error.kind, EngineError::Failed);
            QVERIFY2(result.outputs.isEmpty(), video ? "video" : "image");
            QCOMPARE(QImage(SdCppEngine::outputPaths(r).first()).size(), QSize(64, 64)); // the files were written
        }
    }

    void crashAfterSavingEverythingIsNotAFailure_data() {
        QTest::addColumn<bool>("video");
        QTest::newRow("images") << false;
        QTest::newRow("video") << true;
    }

    void crashAfterSavingEverythingIsNotAFailure() {
        // The NVIDIA Vulkan driver can kill sd-cli as it exits; the work is done.
        QFETCH(bool, video);
        QTemporaryDir dir;
        EnvGuard env;
        env.set("FAKE_SD_CLI_MODE", "crash-at-exit");
        EngineRequest r = video ? videoRequest(dir.path()) : editRequest(dir.path());
        makeFiles(r);
        const RunResult result = runFake(r);
        QVERIFY2(result.error.kind == EngineError::None, qPrintable(result.error.message + "\n" + result.error.detail));
        QCOMPARE(result.outputs, SdCppEngine::outputPaths(r));
        for (const QString &path : result.outputs)
            QCOMPARE(QImage(path).size(), QSize(r.width, r.height));
    }

    void crashBeforeSavingIsAFailure() {
        QTemporaryDir dir;
        EnvGuard env;
        env.set("FAKE_SD_CLI_MODE", "crash-before-save");
        EngineRequest r = videoRequest(dir.path());
        makeFiles(r);
        const RunResult result = runFake(r);
        QCOMPARE(result.error.kind, EngineError::Failed);
        QVERIFY(result.outputs.isEmpty());
        QVERIFY(QDir(r.outputDirectory).entryList({"frame-*.png"}).isEmpty());
    }

    void crashIsForgivenOnlyWhenTheEngineSaidItSavedEveryImage() {
        // A stand-in that runs the fake engine, rewrites its "9/9 images saved" line
        // and then dies of SIGABRT itself, so every file is on disk and only the
        // engine's own count differs.
        QTemporaryDir dir;
        EngineRequest r = videoRequest(dir.path());
        makeFiles(r);
        const QString script = dir.filePath("wrapped-engine");
        makeExecutable(script, "#!/bin/bash\nFAKE_SD_CLI_MODE= \"" + fakeEngine().toUtf8() + "\" \"$@\" | sed \"s#] 9/9 images saved#] $SAVED_LINE images saved#\"\n"
                                "kill -ABRT $$\n");
        EnvGuard env;
        env.set("SAVED_LINE", "9/9");
        const RunResult all = runFake(r, 30000, script);
        QVERIFY2(all.error.kind == EngineError::None, qPrintable(all.error.message + "\n" + all.error.detail));
        QCOMPARE(all.outputs.size(), 9);

        for (const char *line : {"8/9", "9/8", "0/0"}) {
            env.set("SAVED_LINE", line);
            const RunResult some = runFake(r, 30000, script);
            QVERIFY2(some.done, line);
            QCOMPARE(some.error.kind, EngineError::Failed);
            QVERIFY2(some.outputs.isEmpty(), line);
        }
    }

    void outOfMemoryIsRetriedOnceAndThenReported() {
        QTemporaryDir dir;
        EnvGuard env;
        env.set("FAKE_SD_CLI_MODE", "oom");
        env.set("FAKE_SD_CLI_LOG", dir.filePath("calls.log").toUtf8());
        EngineRequest r = editRequest(dir.path());
        r.vaeTiling = false;
        makeFiles(r);
        const RunResult result = runFake(r);
        QCOMPARE(result.error.kind, EngineError::OutOfMemory);
        QVERIFY(result.retried);
        QCOMPARE(engineCalls(dir.filePath("calls.log")), 2);
        const QJsonArray retry = QJsonDocument::fromJson(readFile(dir.filePath("calls.log")).trimmed().split('\n').last()).array();
        QVERIFY(retry.contains(QJsonValue("--vae-tiling")));
        QVERIFY(!retry.contains(QJsonValue("--temporal-tiling"))); // a video option
    }

    void outOfMemoryWithTilingAlreadyOnIsNotRetried() {
        QTemporaryDir dir;
        EngineRequest r = videoRequest(dir.path()); // both tilings on
        makeFiles(r);
        const RunResult result = runFake(r, 30000, alwaysOutOfMemory(dir));
        QCOMPARE(result.error.kind, EngineError::OutOfMemory);
        QVERIFY(!result.retried);
        QCOMPARE(engineCalls(dir.filePath("calls.log")), 1);
        EngineRequest image = editRequest(dir.path() + "/image");
        image.vaeTiling = true;
        makeFiles(image);
        QCOMPARE(runFake(image, 30000, alwaysOutOfMemory(dir)).error.kind, EngineError::OutOfMemory);
        QCOMPARE(engineCalls(dir.filePath("calls.log")), 2); // one more call, not two
    }

    void videoWithSpaceTilingOnlyIsRetriedWithTimeTiling() {
        QTemporaryDir dir;
        EngineRequest r = videoRequest(dir.path());
        r.temporalTiling = false;
        makeFiles(r);
        const RunResult result = runFake(r, 30000, alwaysOutOfMemory(dir));
        QCOMPARE(result.error.kind, EngineError::OutOfMemory);
        QVERIFY(result.retried);
        const QList<QByteArray> calls = readFile(dir.filePath("calls.log")).trimmed().split('\n');
        QCOMPARE(calls.size(), 2);
        QVERIFY(!calls.first().contains("--temporal-tiling"));
        QVERIFY(calls.last().contains("--temporal-tiling"));
    }

    void engineThatIgnoresTermIsKilledAndCancelledOnce() {
        QTemporaryDir dir;
        EnvGuard env;
        env.set("FAKE_SD_CLI_MODE", "hang-ignore-term");
        EngineRequest r = videoRequest(dir.path());
        makeFiles(r);
        SdCppEngine engine(fakeEngine());
        QList<EngineError> errors;
        bool stepped = false;
        QStringList finishedOutputs;
        connect(&engine, &Engine::progress, this, [&] { stepped = true; });
        connect(&engine, &Engine::failed, this, [&](const EngineError &e) { errors << e; });
        connect(&engine, &Engine::finished, this, [&](const QStringList &o) { finishedOutputs = o; });
        engine.start(r);
        QTRY_VERIFY_WITH_TIMEOUT(stepped, 15000);
        QTest::qWait(500); // the stand-in stops listening to SIGTERM at its first sampling step
        engine.cancel();
        engine.cancel(); // asking again is harmless: one failure, not two
        QTRY_VERIFY_WITH_TIMEOUT(!errors.isEmpty(), 8000);
        QTest::qWait(300);
        QCOMPARE(errors.size(), 1);
        QCOMPARE(errors.first().kind, EngineError::Cancelled);
        QVERIFY(finishedOutputs.isEmpty());
        QVERIFY(!engine.isRunning());
        QVERIFY(QDir(r.outputDirectory).entryList({"frame-*.png"}).isEmpty());
    }

    // --- Previews ------------------------------------------------------------

    void imageRunsReportEachPreviewOnceUnderTheirImage() {
        QTemporaryDir dir;
        EngineRequest r = editRequest(dir.path());
        r.previews = true; // 4 steps, a preview every 2, 2 images: 4 previews
        r.previewInterval = 2;
        makeFiles(r);
        const RunResult result = runFake(r);
        QVERIFY2(result.error.kind == EngineError::None, qPrintable(result.error.message));
        QList<int> images;
        QStringList names;
        for (const auto &preview : result.previews) {
            images << preview.first;
            names << QFileInfo(preview.second).fileName();
            QVERIFY2(QImage(preview.second).width() > 0, qPrintable(preview.second)); // complete on disk
        }
        QCOMPARE(images, (QList<int>{0, 0, 1, 1}));
        QCOMPARE(names, (QStringList{"000.png", "001.png", "002.png", "003.png"}));
        // The engine is only asked for previews when the request wants them.
        EngineRequest quiet = editRequest(dir.path() + "/quiet");
        makeFiles(quiet);
        QVERIFY(runFake(quiet).previews.isEmpty());
        QVERIFY(!SdCppEngine::arguments(quiet).contains("--preview"));
    }

    void videoRunsNeverReportPreviews() {
        QTemporaryDir dir;
        EngineRequest r = videoRequest(dir.path());
        r.previews = true;
        makeFiles(r);
        QVERIFY(!SdCppEngine::arguments(r).contains("--preview"));
        QVERIFY(!SdCppEngine::arguments(r).contains("--taesd-preview-only"));
        const RunResult result = runFake(r);
        QVERIFY2(result.error.kind == EngineError::None, qPrintable(result.error.message));
        QCOMPARE(result.outputs.size(), 9);
        QVERIFY(result.previews.isEmpty());
    }

    void argumentsLeaveOutWhatIsNotSet() {
        // Guidance models get a negative prompt, distilled ones none.
        EngineRequest guided = editRequest("/t");
        guided.cfg = 4;
        guided.negative = "blurry";
        QCOMPARE(SdCppEngine::arguments(guided).at(SdCppEngine::arguments(guided).indexOf("--negative-prompt") + 1), QStringLiteral("blurry"));
        EngineRequest distilled = editRequest("/t");
        distilled.negative = "blurry"; // cfg 1
        QVERIFY(!SdCppEngine::arguments(distilled).contains("--negative-prompt"));
        EngineRequest videoGuided = videoRequest("/t");
        videoGuided.negative = "blurry";
        QVERIFY(!SdCppEngine::arguments(videoGuided).contains("--negative-prompt"));
        videoGuided.highNoiseCfg = 3.5;
        QVERIFY(SdCppEngine::arguments(videoGuided).contains("--negative-prompt"));
        // Video: no flow shift, end image or LoRA folder unless given.
        EngineRequest bare = videoRequest("/t");
        bare.flowShift = 0;
        bare.endImage.clear();
        bare.loras.clear();
        bare.temporalTiling = false;
        const QStringList a = SdCppEngine::arguments(bare);
        QVERIFY(!a.contains("--flow-shift") && !a.contains("--end-img") && !a.contains("--lora-model-dir"));
        QVERIFY(!a.contains("--temporal-tiling") && a.contains("--vae-tiling"));
        QCOMPARE(a.at(a.indexOf("--prompt") + 1), bare.prompt); // no tags
        // Images from a source image carry their strength; text to image does not.
        EngineRequest variation = editRequest("/t");
        variation.initImage = "/t/source.png";
        variation.strength = 0.25;
        QCOMPARE(SdCppEngine::arguments(variation).at(SdCppEngine::arguments(variation).indexOf("--strength") + 1), QStringLiteral("0.25"));
        QVERIFY(!SdCppEngine::arguments(editRequest("/t")).contains("--strength"));
        // Previews need the tiny decoder's file.
        EngineRequest noTae = editRequest("/t");
        noTae.previews = true;
        noTae.files.remove("tae");
        QVERIFY(!SdCppEngine::arguments(noTae).contains("--preview"));
    }

    // --- Progress parser: small rules -----------------------------------------

    void videoEndImageStageAndOddStepLines() {
        ProgressParser parser = ProgressParser::forVideo(4, 4);
        QList<ProgressEvent> events = parser.feed("[I] FLF2V --- video.cpp:1\n");
        QCOMPARE(stagesOf(events), (QList<EngineStage>{EngineStage::Encoding}));
        events = parser.feed("\x1b[2K  |===| 0/4 - 1.00s/it\n  |===| 5/4 - 1.00s/it\n  |===| 3/4 - 2.00it/s\n");
        // 0 of 4 and 5 of 4 are not steps; 3 of 4 is, and 2 it/s is half a second per step.
        QCOMPARE(countOf(events, ProgressEvent::Step), 1);
        QCOMPARE(events.last().step, 3);
        QCOMPARE(events.last().secondsPerStep, 0.5);
    }

    void loraLinesBecomeEventsWithTheirFile() {
        ProgressParser parser = ProgressParser::forImages(1, 4);
        const QList<ProgressEvent> events =
            parser.feed("[I] (160 / 160) LoRA tensors have been applied, lora_file_path = /m/loras/a b.safetensors --- lora.hpp:1054\n");
        QCOMPARE(events.size(), 1);
        QCOMPARE(events.first().kind, ProgressEvent::LoraApplied);
        QCOMPARE(events.first().step, 160);
        QCOMPARE(events.first().steps, 160);
        QCOMPARE(events.first().text, QStringLiteral("/m/loras/a b.safetensors"));
    }

    // --- Probing the engine and choosing one ------------------------------------

    void probeReadsVersionAndDevices() {
        const EngineProbe probe = SdCppEngine(fakeEngine()).probe();
        QCOMPARE(probe.error.kind, EngineError::None);
        QCOMPARE(probe.version, QString::fromLatin1(SdCppEngine::pinnedVersion));
        QCOMPARE(probe.devices.size(), 2);
        QCOMPARE(probe.gpu().name, QStringLiteral("Vulkan0"));
        QCOMPARE(probe.gpu().backend(), QStringLiteral("vulkan"));
        QCOMPARE(probe.gpu().description, QStringLiteral("Fake GPU"));
    }

    void probeSaysWhenThereIsNoGpu() {
        EnvGuard env;
        env.set("FAKE_SD_CLI_MODE", "no-gpu");
        const EngineProbe probe = SdCppEngine(fakeEngine()).probe();
        QCOMPARE(probe.error.kind, EngineError::NoGpu);
        QCOMPARE(probe.version, QString::fromLatin1(SdCppEngine::pinnedVersion));
        QCOMPARE(probe.devices.size(), 1); // the CPU is listed, and is not a GPU
        QVERIFY(probe.gpu().name.isEmpty());
    }

    void probeRefusesAnotherRelease() {
        EnvGuard env;
        env.set("FAKE_SD_CLI_MODE", "old-version");
        const EngineProbe probe = SdCppEngine(fakeEngine()).probe();
        QCOMPARE(probe.error.kind, EngineError::WrongVersion);
        QCOMPARE(probe.version, QStringLiteral("master-1000-0000000"));
        QVERIFY(probe.error.message.contains("master-1000-0000000"));
        QVERIFY(probe.error.message.contains(SdCppEngine::pinnedVersion));
        QVERIFY(probe.devices.isEmpty()); // not asked: the arguments are for one release only
    }

    void probeRefusesWhatIsNotAnEngine() {
        QTemporaryDir dir;
        EnvGuard env;
        QCOMPARE(SdCppEngine(dir.filePath("nope")).probe().error.kind, EngineError::EngineMissing);
        QCOMPARE(SdCppEngine(dir.path()).probe().error.kind, EngineError::EngineMissing); // a folder
        writeFile(dir.filePath("plain"), "#!/bin/sh\n"); // not executable
        QCOMPARE(SdCppEngine(dir.filePath("plain")).probe().error.kind, EngineError::EngineMissing);
        makeExecutable(dir.filePath("chatty"), "#!/bin/sh\necho hello\n"); // runs, but is not sd-cli
        const EngineProbe probe = SdCppEngine(dir.filePath("chatty")).probe();
        QCOMPARE(probe.error.kind, EngineError::WrongVersion);
        QVERIFY(probe.version.isEmpty());
        QVERIFY(probe.error.detail.contains("hello"));
    }

    void engineDirectoryOrder() {
        EnvGuard env;
        env.unset("PIXGEN_ENGINE_DIR");
        env.unset("LIMGEN_ENGINE_DIR");
        QCOMPARE(SdCppEngine::engineDirectory(), QStringLiteral("/usr/lib/limgen"));
        env.set("LIMGEN_ENGINE_DIR", "/from/limgen");
        QCOMPARE(SdCppEngine::engineDirectory(), QStringLiteral("/from/limgen"));
        env.set("PIXGEN_ENGINE_DIR", "");  // set but empty counts as not set
        QCOMPARE(SdCppEngine::engineDirectory(), QStringLiteral("/from/limgen"));
        env.set("PIXGEN_ENGINE_DIR", "/from/pixgen");
        QCOMPARE(SdCppEngine::engineDirectory(), QStringLiteral("/from/pixgen"));
    }

    void configChoosesTheEngine() {
        QTemporaryDir dir;
        EnvGuard env;
        env.unset("PIXGEN_SD_CLI");
        env.unset("LIMGEN_ENGINE_DIR");
        env.set("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        env.set("PIXGEN_ENGINE_DIR", dir.filePath("engines").toUtf8());
        for (const char *backend : {"vulkan", "cuda"})
            makeExecutable(dir.filePath(QStringLiteral("engines/%1/sd-cli").arg(backend)), "#!/bin/sh\n");
        const QString vulkan = dir.filePath("engines/vulkan/sd-cli"), cuda = dir.filePath("engines/cuda/sd-cli");
        const QString configFile = dir.filePath("config/pixgen/config.json");
        QCOMPARE(Config::defaultFile(), configFile);

        QCOMPARE(SdCppEngine::defaultProgram(), vulkan); // no settings: the first installed
        writeFile(configFile, R"({"engine":"cuda"})");
        QCOMPARE(SdCppEngine::defaultProgram(), cuda);
        writeFile(configFile, R"({"engine":"rocm"})"); // chosen, but not installed
        QCOMPARE(SdCppEngine::defaultProgram(), vulkan);
        writeFile(configFile, "{ not json");
        QCOMPARE(SdCppEngine::defaultProgram(), vulkan);
        writeFile(configFile, R"({"engine":"cuda"})");
        env.set("PIXGEN_SD_CLI", "/somewhere/sd-cli"); // wins over the settings
        QCOMPARE(SdCppEngine::defaultProgram(), QStringLiteral("/somewhere/sd-cli"));

        // A saved choice is read back, and keys of a newer pixgen survive.
        writeFile(configFile, R"({"engine":"cuda","newer":{"x":1}})");
        Config config;
        QCOMPARE(config.engine(), QStringLiteral("cuda"));
        config.setEngine("vulkan");
        QString error;
        QVERIFY2(config.save(&error), qPrintable(error));
        const QJsonObject saved = QJsonDocument::fromJson(readFile(configFile)).object();
        QCOMPARE(saved["engine"].toString(), QStringLiteral("vulkan"));
        QCOMPARE(saved["newer"].toObject()["x"].toInt(), 1);
        QCOMPARE(Config().engine(), QStringLiteral("vulkan"));
    }

    // --- Catalogue ----------------------------------------------------------------

    void catalogueRejectsMoreBrokenEntries_data() {
        QTest::addColumn<QString>("path");
        QTest::addColumn<QString>("value"); // JSON; empty removes the value
        QTest::addColumn<QString>("named");  // what the error must name
        const QString derived = derivedFile("lora");
        QTest::newRow("level needs no free video memory") << "models/0/levels/0/minFreeMiB" << "0" << "img";
        QTest::newRow("level with negative video memory") << "models/0/levels/0/minFreeMiB" << "-5" << "img";
        QTest::newRow("level with negative RAM") << "models/0/levels/0/minFreeRamMiB" << "-1" << "img";
        QTest::newRow("level without an id") << "models/0/levels/0/id" << "\"\"" << "img";
        QTest::newRow("lora strength zero") << "loras/0/strength" << "0" << "pix";
        QTest::newRow("lora strength negative") << "loras/0/strength" << "-1" << "pix";
        QTest::newRow("lora strength above four") << "loras/0/strength" << "4.01" << "pix";
        QTest::newRow("lora with the id of a model") << "loras/0/id" << "\"img\"" << "img";
        QTest::newRow("lora listed twice") << "loras/1/id" << "\"pix\"" << "pix";
        // A second copy of the image model, not a default, so only its id is wrong.
        QJsonObject copy = QJsonDocument::fromJson(World().catalogue()).object()["models"].toArray().at(0).toObject();
        copy["default"] = false;
        QTest::newRow("model listed twice") << "models/2" << QString::fromUtf8(QJsonDocument(copy).toJson(QJsonDocument::Compact)) << "img";
        QTest::newRow("lora without bases") << "loras/0/bases" << "[]" << "pix";
        QTest::newRow("lora with only a low file") << "loras/1/files" << R"({"low":"light-low"})" << "light";
        QTest::newRow("lora with a file role that is neither lora, low nor high") << "loras/0/files" << R"({"lora":"lora","extra":"dm"})" << "pix";
        QTest::newRow("lora with an unknown file") << "loras/0/files/lora" << "\"ghost\"" << "pix";
        QTest::newRow("file derived from a derived file") << "files/made" << derived << "made";
        QTest::newRow("file derived from nothing") << "files/made" << derivedFile("nope") << "made";
        QTest::newRow("model licence without a class") << "models/0/licence/class" << "" << "img";
        QTest::newRow("lora licence without a class") << "loras/0/licence/class" << "" << "pix";
        QTest::newRow("model licence without a summary") << "models/0/licence/summary" << "\"\"" << "img";
        QTest::newRow("file without bytes") << "files/dm/bytes" << "0" << "dm";
        QTest::newRow("file with a short checksum") << "files/dm/sha256" << "\"abc\"" << "dm";
        QTest::newRow("file over plain http") << "files/dm/url" << "\"http://x.test/a\"" << "dm";
        QTest::newRow("file without a licence") << "files/dm/licence" << "" << "dm";
        QTest::newRow("folder with a slash") << "files/dm/folder" << "\"a/b\"" << "dm";
        QTest::newRow("level naming an unknown file") << "models/0/levels/0/files/diffusion-model" << "\"ghost\"" << "img";
        QTest::newRow("split level without a vae") << "models/0/levels/0/files/vae" << "" << "img";
        QTest::newRow("whole and split together") << "models/0/levels/0/files/model" << "\"dm\"" << "img";
        QTest::newRow("video without frames") << "models/1/frames" << "0" << "vid";
        QTest::newRow("model without a native size") << "models/0/native" << "[0,64]" << "img";
        QTest::newRow("model without steps") << "models/0/steps" << "0" << "img";
        QTest::newRow("video missing its expert file") << "models/1/levels/0/files/high-noise-diffusion-model" << "" << "vid";
        QTest::newRow("no default image model") << "models/0/default" << "false" << "default";
    }

    void catalogueRejectsMoreBrokenEntries() {
        QFETCH(QString, path);
        QFETCH(QString, value);
        QFETCH(QString, named);
        const QByteArray good = World().catalogue();
        QString error;
        QVERIFY2(Catalogue::load(good, &error).isValid(), qPrintable(error));
        const QByteArray broken = edited(good, path, value);
        QVERIFY(broken != good);
        QString why;
        QVERIFY2(!Catalogue::load(broken, &why).isValid(), qPrintable(path));
        QVERIFY2(why.contains(named), qPrintable(why));
    }

    void catalogueAcceptsTheEdges() {
        // The same edits one step inside the rule: the rejections above are
        // about the rule, not about editing the catalogue at all.
        const QByteArray good = World().catalogue();
        QString error;
        QByteArray json = edited(good, "models/0/levels/0/minFreeRamMiB", "0"); // no RAM check
        json = edited(json, "loras/0/strength", "4");
        json = edited(json, "loras/1/strength", "0.01");
        json = edited(json, "files/made", derivedFile("lora-src")); // derived from a downloaded file
        const Catalogue catalogue = Catalogue::load(json, &error);
        QVERIFY2(catalogue.isValid(), qPrintable(error));
        QCOMPARE(catalogue.model("img")->levels.first().minFreeRamMiB, 0);
        QCOMPARE(catalogue.lora("pix")->strength, 4.0);
        QCOMPARE(catalogue.lora("light")->strength, 0.01);
        QVERIFY(catalogue.file("made")->isDerived());
        QCOMPARE(catalogue.file("made")->deriveFrom, QStringLiteral("lora-src"));
        // The three classes are all read; the default of a model that says no kind is image.
        for (const char *name : {"sellable", "restricted", "non-commercial"}) {
            const Catalogue c = Catalogue::load(edited(good, "loras/0/licence/class", QStringLiteral("\"%1\"").arg(name)), &error);
            QVERIFY2(c.isValid(), name);
            QCOMPARE(Licence::className(c.lora("pix")->licence.type), QString(name));
        }
        QCOMPARE(Catalogue::load(edited(good, "models/0/kind", ""), &error).model("img")->kind, CatalogueModel::Kind::Image);
    }

    // --- Memory -------------------------------------------------------------------

    void meminfoWithoutMemAvailableLeavesItUnknown() {
        const Hardware::Memory noAvailable = Hardware::parseMeminfo("MemTotal:  2048 kB\nMemFree:  1024 kB\n");
        QCOMPARE(noAvailable.totalMiB, qint64(2));
        QCOMPARE(noAvailable.availableMiB, qint64(-1)); // MemFree is not a stand-in
        const Hardware::Memory noTotal = Hardware::parseMeminfo("MemAvailable:  4096 kB\n");
        QCOMPARE(noTotal.totalMiB, qint64(-1));
        QCOMPARE(noTotal.availableMiB, qint64(4));
        // Lines that are not numbers, or are negative, are skipped.
        const Hardware::Memory odd = Hardware::parseMeminfo("MemTotal: lots kB\nMemAvailable: -5 kB\nMemAvailable\n\n");
        QCOMPARE(odd.totalMiB, qint64(-1));
        QCOMPARE(odd.availableMiB, qint64(-1));
        QCOMPARE(Hardware::parseMeminfo("MemAvailable: 0 kB\n").availableMiB, qint64(0)); // zero is a number
    }

    // --- Model store ---------------------------------------------------------------

    void storeRemovesADownloadThatFailsItsChecksum() {
        QTemporaryDir dir;
        HttpServer server;
        const World world;
        world.serveAll(server);
        QByteArray wrong = world.blobs["dm"].data; // the right size, one byte off
        wrong[wrong.size() / 2] = char(wrong.at(wrong.size() / 2) ^ 0x55);
        server.serve("/files/dm.gguf", wrong);
        RewritingNetwork network(server.port());
        const Catalogue catalogue = Catalogue::load(world.catalogue(), nullptr);
        const ModelFolders folders{dir.filePath("own"), dir.filePath("limgen")};
        const QString target = world.path(folders.own, "dm");
        {
            ModelStore store(folders, &network);
            QSignalSpy finished(&store, &ModelStore::finished);
            QSignalSpy failed(&store, &ModelStore::failed);
            QSignalSpy installed(&store, &ModelStore::fileInstalled);
            store.start(store.plan(catalogue, {"dm"}), catalogue);
            QTRY_VERIFY_WITH_TIMEOUT(!failed.isEmpty() || !finished.isEmpty(), 20000);
            QVERIFY(finished.isEmpty());
            QVERIFY(failed.first().first().toString().contains("dm.gguf"));
            QVERIFY(installed.isEmpty());
        }
        QVERIFY(!QFile::exists(target));
        QVERIFY2(!QFile::exists(target + ".part"), "a corrupt download must not stay for the next run to resume");
        QCOMPARE(server.count("/files/dm.gguf"), 1); // a bad checksum is not retried
        // The next run starts from nothing and installs the right bytes.
        server.serve("/files/dm.gguf", world.blobs["dm"].data);
        ModelStore again(folders, &network);
        QSignalSpy finished(&again, &ModelStore::finished);
        QSignalSpy failed(&again, &ModelStore::failed);
        again.start(again.plan(catalogue, {"dm"}), catalogue);
        QTRY_VERIFY_WITH_TIMEOUT(!failed.isEmpty() || !finished.isEmpty(), 20000);
        QVERIFY(failed.isEmpty());
        QCOMPARE(readFile(target), world.blobs["dm"].data);
    }

    void storeTreatsANotFoundAsFinal() {
        QTemporaryDir dir;
        HttpServer server;
        const World world;
        world.serveAll(server);
        server.routes["/files/dm.gguf"].status = 404;
        RewritingNetwork network(server.port());
        const Catalogue catalogue = Catalogue::load(world.catalogue(), nullptr);
        const ModelFolders folders{dir.filePath("own"), dir.filePath("limgen")};
        ModelStore store(folders, &network);
        QSignalSpy finished(&store, &ModelStore::finished);
        QSignalSpy failed(&store, &ModelStore::failed);
        store.start(store.plan(catalogue, {"dm"}), catalogue);
        // A retry waits two seconds, so an answer within one is a final one.
        QTRY_VERIFY_WITH_TIMEOUT(!failed.isEmpty(), 1000);
        QVERIFY(finished.isEmpty());
        QVERIFY(failed.first().first().toString().contains("dm.gguf"));
        QCOMPARE(server.count("/files/dm.gguf"), 1);
        const QString target = world.path(folders.own, "dm");
        QVERIFY(!QFile::exists(target));
        QCOMPARE(QFileInfo(target + ".part").size(), qint64(0)); // the error page was not written
    }

    void storeCancelDuringDeriveKeepsTheFinishedFileAndMakesNoMore() {
        QTemporaryDir dir;
        const World world;
        const QByteArray lora = world.blobs["lora"].data;
        const QString second = QStringLiteral(R"({"folder":"loras","name":"pixel2.safetensors","bytes":%1,"sha256":"%2","licence":"Apache-2.0",)"
                                              R"("derive":{"from":"lora-src","transform":"rename-flux2-lora"}})")
                                   .arg(lora.size())
                                   .arg(QString::fromLatin1(sha256(lora)));
        const Catalogue catalogue = Catalogue::load(edited(world.catalogue(), "files/lora2", second), nullptr);
        QVERIFY(catalogue.isValid());
        const ModelFolders folders{dir.filePath("own"), dir.filePath("limgen")};
        writeFile(world.path(folders.own, "lora-src"), world.blobs["lora-src"].data);
        ModelStore store(folders);
        const ModelStore::Plan plan = store.plan(catalogue, {"lora", "lora2"});
        QVERIFY(plan.downloads.isEmpty());
        QCOMPARE(plan.derived.size(), 2);
        QSignalSpy finished(&store, &ModelStore::finished);
        QSignalSpy failed(&store, &ModelStore::failed);
        QSignalSpy cancelled(&store, &ModelStore::cancelled);
        QSignalSpy installed(&store, &ModelStore::fileInstalled);
        // Cancelled as the first file starts to be made off the event loop.
        bool asked = false;
        connect(&store, &ModelStore::progress, this, [&] {
            if (!asked) {
                asked = true;
                store.cancel();
            }
        });
        store.start(plan, catalogue);
        QVERIFY(store.isRunning());
        QTRY_VERIFY_WITH_TIMEOUT(!cancelled.isEmpty(), 10000);
        QTest::qWait(300);
        QCOMPARE(cancelled.size(), 1);
        QVERIFY(finished.isEmpty() && failed.isEmpty());
        QVERIFY(!store.isRunning());
        QCOMPARE(installed.size(), 1);
        QCOMPARE(installed.first().first().toString(), QStringLiteral("lora"));
        QCOMPARE(readFile(world.path(folders.own, "lora")), lora); // what was begun is whole
        QVERIFY(!QFile::exists(dir.filePath("own/loras/pixel2.safetensors")));
        QVERIFY(!QFile::exists(dir.filePath("own/loras/pixel2.safetensors.part")));
        QVERIFY(!QFile::exists(world.path(folders.own, "lora") + ".part"));
    }

    // --- Found in review (P2) ------------------------------------------------

    void loraRenameOutputIsPinned() {
        // The catalogue records the SHA-256 of the renamed Limbicnation file
        // as this code writes it. If the header ever came out differently (a
        // Qt version that orders or spaces JSON otherwise), every install of
        // that LoRA would fail its checksum; this test says so first.
        const QByteArray json = R"({"__metadata__":{"format":"pt"},"transformer_blocks.0.ff.linear_in.lora_A.weight":{"dtype":"F32","shape":[1],"data_offsets":[0,4]},"single_transformer_blocks.3.attn.to_qkv_mlp_proj.lora_B.weight":{"dtype":"F32","shape":[1],"data_offsets":[4,8]},"transformer_blocks.0.attn.to_q.lora_A.weight":{"dtype":"F32","shape":[1],"data_offsets":[8,12]}})";
        const QByteArray head = LoraFile::renameFlux2(json);
        QCOMPARE(head.size(), 352);
        QCOMPARE(sha256(head), QByteArray("74728b17753c6c71a3e017275ebdbcf821a71cb6fb41b21afaea443b864fdac3"));
    }

    void aLoraTheEngineDidNotLoadFailsTheRun() {
        // The pinned release only warns about a missing LoRA file and draws
        // without it (captured in P2).
        EngineRequest missing;
        missing.loraDirectory = "/home/user/.local/share/pixgen/models/loras";
        missing.loras = {{"does-not-exist", 1.0, false}};
        const EngineError error = SdCppEngine::checkRequestedLoras(QString::fromUtf8(readData("sd-cli-klein-missing-lora.log")), missing);
        QCOMPARE(error.kind, EngineError::MissingFile);
        QVERIFY(error.message.contains("does-not-exist.safetensors"));
        QVERIFY(error.detail.contains("can not found lora"));
        // The real runs: every LoRA asked for was loaded and applied.
        EngineRequest edit;
        edit.loraDirectory = "/home/user/.local/share/pixgen/models/loras";
        edit.loras = {{"adirik-pxart4", 1.0, false}};
        QCOMPARE(SdCppEngine::checkRequestedLoras(QString::fromUtf8(readData("sd-cli-klein-two-refs-batch4.log")), edit).kind,
                 EngineError::None);
        EngineRequest wan;
        wan.loraDirectory = "/home/user/.local/share/pixgen/models/loras";
        wan.loras = {{"lightx2v-i2v-4step-low", 1.0, false}, {"lightx2v-i2v-4step-high", 1.0, true},
                     {"wan-pixel-walk-low", 0.8, false}, {"wan-pixel-walk-high", 0.8, true}};
        const QString wanLog = QString::fromUtf8(readData("sd-cli-wan-a14b-i2v-33f.log"));
        QCOMPARE(SdCppEngine::checkRequestedLoras(wanLog, wan).kind, EngineError::None);
        // A high-noise LoRA has no applied count; its load line is what shows
        // it was used.
        wan.loras << LoraUse{"other-high", 1.0, true};
        QCOMPARE(SdCppEngine::checkRequestedLoras(wanLog, wan).kind, EngineError::MissingFile);
        // A partly applied LoRA is still caught.
        EngineRequest partial;
        partial.loraDirectory = "/home/user/.local/share/pixgen/models/loras";
        partial.loras = {{"limbicnation-pixel-art", 1.0, false}};
        QCOMPARE(SdCppEngine::checkRequestedLoras(QString::fromUtf8(readData("sd-cli-klein-lora-partial.log")), partial).kind,
                 EngineError::LoraIncomplete);
    }

    void loraTagsInThePromptTextAreDropped() {
        EngineRequest r;
        r.prompt = "a knight<lora:unlisted:1> with a <LORA:other:0.5>lantern";
        r.loras = {{"chosen", 1.0, false}};
        QCOMPARE(SdCppEngine::promptWithLoras(r), QStringLiteral("a knight with a lantern<lora:chosen:1>"));
    }

    void catalogueRejectsWhatTheReviewFound_data() {
        QTest::addColumn<QString>("path");
        QTest::addColumn<QString>("value");
        QTest::newRow("checksum not hex") << "files/dm/sha256" << QStringLiteral("\"%1\"").arg(QString(64, 'Z'));
        QTest::newRow("LoRA file outside loras") << "files/light-low/folder" << "\"vid\"";
        QTest::newRow("LoRA file not safetensors") << "files/light-high/name" << "\"light-high.ckpt\"";
        QTest::newRow("video frames not 4k+1") << "models/1/frames" << "32";
        QTest::newRow("image level without its encoder") << "models/0/levels/0/files/llm" << "";
        QTest::newRow("video level without umt5") << "models/1/levels/0/files/t5xxl" << "";
        QTest::newRow("LoRA freer than its base") << "models/0/licence/class" << "\"non-commercial\"";
        QTest::newRow("two default LoRAs on one base") << "loras/2"
            << R"({"id":"pix2","name":"P2","publisher":"T","licence":{"id":"MIT","class":"sellable","summary":"s"},"bases":["img"],"files":{"lora":"lora"},"default":true})";
    }

    void catalogueRejectsWhatTheReviewFound() {
        QFETCH(QString, path);
        QFETCH(QString, value);
        QString error;
        QVERIFY2(Catalogue::load(World().catalogue(), &error).isValid(), qPrintable(error));
        QVERIFY(!Catalogue::load(edited(World().catalogue(), path, value), &error).isValid());
    }

    void pullFailsAtOnceInsteadOfHanging() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        HttpServer server;
        const World world;
        world.serveAll(server);
        writeFile(dir.filePath("catalogue.json"), world.catalogue());
        const QProcessEnvironment env = sandbox(dir, dir.filePath("catalogue.json"), server.port());
        // The model's folder is a file, so the first download cannot even
        // open its .part file: the failure comes before the event loop runs.
        writeFile(dir.filePath("models/img"), "in the way");
        QElapsedTimer timer;
        timer.start();
        const Cli run = pixgen({"models", "pull", "img", "--yes"}, env);
        QCOMPARE(run.exit, 1);
        QVERIFY(run.err.contains("Cannot write"));
        QVERIFY2(timer.elapsed() < 20000, "the pull hung instead of failing");
    }

    void pullWithVerifyReplacesCorruptFiles() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        HttpServer server;
        const World world;
        world.serveAll(server);
        writeFile(dir.filePath("catalogue.json"), world.catalogue());
        const QProcessEnvironment env = sandbox(dir, dir.filePath("catalogue.json"), server.port());
        QVERIFY(pixgen({"models", "pull", "img", "--yes"}, env).exit == 0);
        // pixgen's own diffusion model and limgen's copy of the shared
        // encoder, both of the right size, both corrupt.
        QByteArray bad = world.blobs["dm"].data;
        bad[0] = char(bad.at(0) + 1);
        writeFile(world.path(dir.filePath("models"), "dm"), bad);
        QFile::remove(world.path(dir.filePath("models"), "llm"));
        QByteArray badLlm = world.blobs["llm"].data;
        badLlm[5] = char(badLlm.at(5) + 1);
        writeFile(world.path(dir.filePath("limgen"), "llm"), badLlm);
        // Without --verify, sizes match: nothing to do.
        Cli run = pixgen({"models", "pull", "img", "--yes", "--json"}, env);
        QCOMPARE(run.exit, 0);
        QVERIFY(run.json()["installed"].toArray().isEmpty());
        // The doctor finds them with --verify and says how to recover.
        run = pixgen({"doctor", "--verify", "--json"}, env);
        QVERIFY(QJsonDocument(run.json()["problems"].toArray()).toJson().contains("--verify"));
        // With --verify, both are fetched again into pixgen's own folder.
        run = pixgen({"models", "pull", "img", "--yes", "--verify", "--json"}, env);
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(readFile(world.path(dir.filePath("models"), "dm")), world.blobs["dm"].data);
        QCOMPARE(readFile(world.path(dir.filePath("models"), "llm")), world.blobs["llm"].data);
        QCOMPARE(readFile(world.path(dir.filePath("limgen"), "llm")), badLlm); // limgen's folder is never written
        run = pixgen({"doctor", "--verify", "--json"}, env);
        QCOMPARE(run.exit, 0);
        QVERIFY(!QJsonDocument(run.json()["problems"].toArray()).toJson().contains("corrupt"));
    }

    void deriveNamesABadSourceAsTheCause() {
        QTemporaryDir dir;
        const World world;
        const Catalogue catalogue = Catalogue::load(world.catalogue(), nullptr);
        const ModelFolders folders{dir.filePath("own"), dir.filePath("limgen")};
        QByteArray changed = world.blobs["lora-src"].data;
        changed[changed.size() - 1] = char(changed.at(changed.size() - 1) + 1);
        writeFile(world.path(folders.own, "lora-src"), changed);
        const QString error = ModelStore::derive(*catalogue.file("lora"), catalogue, folders);
        QVERIFY2(error.contains("pixel-src.safetensors") && error.contains("--verify"), qPrintable(error));
        QVERIFY(!QFile::exists(world.path(folders.own, "lora")));
    }

    void doctorReportsEveryLevelAndWhetherEachLoraCanRun() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        const World world;
        // A second level for the image model, not installed.
        const QByteArray catalogue = edited(world.catalogue(), "models/0/levels/1",
                                            R"({"id":"q4","minFreeMiB":100,"minFreeRamMiB":100,"files":{"diffusion-model":"low","llm":"llm","vae":"vae"}})");
        writeFile(dir.filePath("catalogue.json"), catalogue);
        const QProcessEnvironment env = sandbox(dir, dir.filePath("catalogue.json"));
        for (const QString &key : {"dm", "llm", "vae", "lora", "light-low", "light-high"})
            writeFile(world.path(dir.filePath("models"), key), world.blobs[key].data);
        const Cli run = pixgen({"doctor", "--json"}, env);
        QCOMPARE(run.exit, 0);
        const QJsonObject image = run.json()["models"].toArray().at(0).toObject();
        const QJsonArray levels = image["levels"].toArray();
        QCOMPARE(levels.size(), 2);
        QVERIFY(levels.at(0).toObject()["runnable"].toBool());
        QVERIFY(!levels.at(1).toObject()["installed"].toBool());
        QCOMPARE(image["level"].toString(), QStringLiteral("q8")); // the installed one describes the model
        const QJsonArray loras = run.json()["loras"].toArray();
        QVERIFY(loras.at(0).toObject()["runnable"].toBool());  // its base runs here
        QVERIFY(!loras.at(1).toObject()["runnable"].toBool()); // installed, but the video model is not
        QVERIFY(loras.at(1).toObject()["installed"].toBool());
    }

    void storeCancelledBeforeItsFirstStepDoesNothing() {
        // start() takes its first step from the event loop; a cancel that
        // comes first wins, and nothing is downloaded or made.
        QTemporaryDir dir;
        const World world;
        const Catalogue catalogue = Catalogue::load(world.catalogue(), nullptr);
        const ModelFolders folders{dir.filePath("own"), dir.filePath("limgen")};
        writeFile(world.path(folders.own, "lora-src"), world.blobs["lora-src"].data);
        ModelStore store(folders);
        QSignalSpy cancelled(&store, &ModelStore::cancelled);
        QSignalSpy installed(&store, &ModelStore::fileInstalled);
        store.start(store.plan(catalogue, {"lora"}), catalogue);
        store.cancel();
        QTRY_COMPARE(cancelled.size(), 1);
        QTest::qWait(200);
        QCOMPARE(cancelled.size(), 1);
        QVERIFY(installed.isEmpty());
        QVERIFY(!QFile::exists(world.path(folders.own, "lora")));
    }

    void planKnowsWhenADerivedFileNeedsNoSource() {
        QTemporaryDir dir;
        const World world;
        const Catalogue catalogue = Catalogue::load(world.catalogue(), nullptr);
        const ModelFolders folders{dir.filePath("own"), dir.filePath("limgen")};
        const ModelStore store(folders);
        // Installed and whole: nothing to do, and the source is not fetched again.
        writeFile(world.path(folders.own, "lora"), world.blobs["lora"].data);
        QVERIFY2(store.plan(catalogue, {"lora"}).isEmpty(), "the source of an installed derived file is not needed");
        // Present at the wrong size: made again, and its source brought if missing.
        writeFile(world.path(folders.own, "lora"), "short");
        ModelStore::Plan plan = store.plan(catalogue, {"lora"});
        QCOMPARE(plan.derived.size(), 1);
        QCOMPARE(plan.downloads.size(), 1);
        QCOMPARE(plan.downloads.first().key, QStringLiteral("lora-src"));
        QCOMPARE(plan.downloadBytes(), qint64(world.blobs["lora-src"].data.size()));
        // The source here, a .part of it counts as already downloaded.
        writeFile(world.path(folders.own, "lora-src") + ".part", world.blobs["lora-src"].data.left(40));
        plan = store.plan(catalogue, {"lora"});
        QCOMPARE(plan.partBytes, qint64(40));
        // Asked for twice, listed once.
        plan = store.plan(catalogue, {"lora", "lora", "lora-src"});
        QCOMPARE(plan.derived.size(), 1);
        QCOMPARE(plan.downloads.size(), 1);
    }

    void deriveFailsCleanlyOnABadSource() {
        QTemporaryDir dir;
        const World world;
        const Catalogue catalogue = Catalogue::load(world.catalogue(), nullptr);
        const ModelFolders folders{dir.filePath("own"), dir.filePath("limgen")};
        const QString target = world.path(folders.own, "lora");
        QVERIFY(!ModelStore::derive(*catalogue.file("lora"), catalogue, folders).isEmpty()); // no source at all
        const QByteArray good = world.blobs["lora-src"].data;
        for (const QByteArray &bad : {QByteArray("this is not a safetensors file at all"), good.left(20), good.left(8), QByteArray()}) {
            writeFile(world.path(folders.own, "lora-src"), bad);
            QVERIFY2(!ModelStore::derive(*catalogue.file("lora"), catalogue, folders).isEmpty(), qPrintable(QString::number(bad.size())));
            QVERIFY(!QFile::exists(target));
            QVERIFY(!QFile::exists(target + ".part"));
        }
        // And a derived file does not overwrite what is installed when the
        // source turns out wrong.
        writeFile(target, "older but whole");
        writeFile(world.path(folders.own, "lora-src"), good.left(20));
        QVERIFY(!ModelStore::derive(*catalogue.file("lora"), catalogue, folders).isEmpty());
        QCOMPARE(readFile(target), QByteArray("older but whole"));
    }

    // --- Commands: engine, memory, verify ------------------------------------------

    void doctorBlamesTheEngineWhenItIsNotUsable() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        const World world;
        writeFile(dir.filePath("catalogue.json"), world.catalogue());
        installEverything(dir, world);
        QProcessEnvironment env = sandbox(dir, dir.filePath("catalogue.json"));
        writeFile(dir.filePath("meminfo"), "MemTotal: 209715200 kB\nMemAvailable: 204800000 kB\n"); // plenty: 200000 MiB
        Cli run = pixgen({"doctor", "--json"}, env);
        QCOMPARE(run.exit, 0);
        QVERIFY(run.json()["ok"].toBool());
        QVERIFY2(run.json()["problems"].toArray().isEmpty(), QJsonDocument(run.json()["problems"].toArray()).toJson().constData());
        QVERIFY(run.json()["models"].toArray().at(1).toObject()["runnable"].toBool());

        env.insert("FAKE_SD_CLI_MODE", "no-gpu");
        run = pixgen({"doctor", "--json"}, env);
        QCOMPARE(run.exit, 3);
        QVERIFY(!run.json()["ok"].toBool());
        QVERIFY(!run.json()["models"].toArray().at(0).toObject()["runnable"].toBool());
        QVERIFY(!run.json()["problems"].toArray().isEmpty());
        // The models are all there; it is the engine that is blamed.
        QVERIFY(run.json()["models"].toArray().at(0).toObject()["installed"].toBool());

        env.insert("FAKE_SD_CLI_MODE", "old-version");
        run = pixgen({"doctor", "--json"}, env);
        QCOMPARE(run.exit, 3);
        QCOMPARE(run.json()["engine"].toObject()["version"].toString(), QStringLiteral("master-1000-0000000"));
        QVERIFY(QJsonDocument(run.json()["problems"].toArray()).toJson().contains("master-1000-0000000"));
    }

    void doctorTakesUnknownMemoryAsFitting() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        const World world;
        writeFile(dir.filePath("catalogue.json"), world.catalogue());
        installEverything(dir, world);
        const QProcessEnvironment env = sandbox(dir, dir.filePath("catalogue.json"));
        // The video level asks for 100000 MiB of RAM; with MemAvailable missing
        // the doctor cannot say it does not fit.
        writeFile(dir.filePath("meminfo"), "MemTotal:       32768000 kB\n");
        Cli run = pixgen({"doctor", "--json"}, env);
        QCOMPARE(run.exit, 0);
        QCOMPARE(run.json()["memory"].toObject()["availableMiB"].toInt(), -1);
        QVERIFY(run.json()["models"].toArray().at(1).toObject()["runnable"].toBool());
        QVERIFY(run.json()["problems"].toArray().isEmpty());
        run = pixgen({"models", "--json"}, env);
        QVERIFY(run.json()["models"].toArray().at(1).toObject()["levels"].toArray().at(0).toObject()["runsHere"].toBool());
        // A meminfo that cannot be read at all is the same.
        QFile::remove(dir.filePath("meminfo"));
        run = pixgen({"doctor", "--json"}, env);
        QCOMPARE(run.exit, 0);
        QVERIFY(run.json()["models"].toArray().at(1).toObject()["runnable"].toBool());
        // Known and too small: it does not fit, and the model list says so.
        writeFile(dir.filePath("meminfo"), "MemTotal: 32768000 kB\nMemAvailable: 20480000 kB\n");
        run = pixgen({"models", "--json"}, env);
        const QJsonArray models = run.json()["models"].toArray();
        QVERIFY(models.at(0).toObject()["levels"].toArray().at(0).toObject()["runsHere"].toBool());
        QVERIFY(!models.at(1).toObject()["levels"].toArray().at(0).toObject()["runsHere"].toBool());
        QCOMPARE(models.at(1).toObject()["levels"].toArray().at(0).toObject()["minFreeRamMiB"].toInt(), 100000);
        run = pixgen({"models"}, env);
        QVERIFY(run.out.contains("100000 MiB"));
    }

    void doctorVerifyCatchesACorruptFileOfTheRightSize() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        const World world;
        writeFile(dir.filePath("catalogue.json"), world.catalogue());
        installEverything(dir, world);
        const QProcessEnvironment env = sandbox(dir, dir.filePath("catalogue.json"));
        QByteArray corrupt = world.blobs["dm"].data;
        corrupt[10] = char(corrupt.at(10) ^ 0x01);
        writeFile(world.path(dir.filePath("models"), "dm"), corrupt);
        QByteArray corruptLora = world.blobs["light-low"].data;
        corruptLora[0] = char(corruptLora.at(0) ^ 0x01);
        writeFile(world.path(dir.filePath("models"), "light-low"), corruptLora);

        Cli run = pixgen({"doctor", "--json"}, env); // sizes only: nothing wrong to see
        QCOMPARE(run.exit, 0);
        QVERIFY(run.json()["models"].toArray().at(0).toObject()["installed"].toBool());

        run = pixgen({"doctor", "--verify", "--json"}, env);
        QCOMPARE(run.exit, 3);
        const QJsonObject image = run.json()["models"].toArray().at(0).toObject();
        QVERIFY(!image["installed"].toBool());
        QVERIFY(!image["runnable"].toBool());
        QCOMPARE(image["missing"].toArray().size(), 1);
        QVERIFY(image["missing"].toArray().first().toString().endsWith("dm.gguf"));
        QVERIFY(run.json()["models"].toArray().at(1).toObject()["installed"].toBool()); // the video files are fine
        QCOMPARE(run.json()["loras"].toArray().at(0).toObject()["installed"].toBool(), true);  // pix
        QCOMPARE(run.json()["loras"].toArray().at(1).toObject()["installed"].toBool(), false); // light: one half is corrupt
        QVERIFY(QJsonDocument(run.json()["problems"].toArray()).toJson().contains("pixgen models pull img"));
    }

    void modelsListsALoraPairByWhatIsStillToDownload() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        const World world;
        QByteArray catalogue = edited(world.catalogue(), "loras/1/strength", "0.85");
        catalogue = edited(catalogue, "loras/1/trigger", "\"PXART4\"");
        writeFile(dir.filePath("catalogue.json"), catalogue);
        const QProcessEnvironment env = sandbox(dir, dir.filePath("catalogue.json"));
        auto lora = [&](const QString &id, QByteArray *text = nullptr) {
            const Cli run = pixgen({"models", "--json"}, env);
            if (text)
                *text = pixgen({"models"}, env).out;
            for (const QJsonValue &v : run.json()["loras"].toArray())
                if (v.toObject()["id"].toString() == id)
                    return v.toObject();
            return QJsonObject();
        };
        QByteArray text;
        QJsonObject light = lora("light", &text);
        QCOMPARE(light["bases"].toArray(), (QJsonArray{"vid"}));
        QVERIFY(light["default"].toBool());
        QCOMPARE(light["strength"].toDouble(), 0.85);
        QCOMPARE(light["trigger"].toString(), QStringLiteral("PXART4"));
        QCOMPARE(light["licence"].toObject()["class"].toString(), QStringLiteral("sellable"));
        QVERIFY(!light["installed"].toBool());
        QCOMPARE(light["downloadBytes"].toInt(), 600); // both halves
        QVERIFY(text.contains("light (default)"));
        QVERIFY(text.contains("Speed for vid"));
        QVERIFY(text.contains("Apache-2.0 (sellable)"));
        // One half installed: the other is what is left.
        writeFile(world.path(dir.filePath("models"), "light-low"), world.blobs["light-low"].data);
        light = lora("light");
        QVERIFY(!light["installed"].toBool());
        QCOMPARE(light["downloadBytes"].toInt(), 300);
        writeFile(world.path(dir.filePath("models"), "light-high"), world.blobs["light-high"].data);
        light = lora("light", &text);
        QVERIFY(light["installed"].toBool());
        QCOMPARE(light["downloadBytes"].toInt(), 0);
        // The derived LoRA with its source here costs nothing to fetch, but is not installed.
        writeFile(world.path(dir.filePath("models"), "lora-src"), world.blobs["lora-src"].data);
        const QJsonObject pix = lora("pix");
        QVERIFY(!pix["installed"].toBool());
        QCOMPARE(pix["downloadBytes"].toInt(), 0);
        QCOMPARE(pix["bases"].toArray(), (QJsonArray{"img"}));
    }

    void modelsPullFetchesOnlyTheLoraItIsAskedFor() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        HttpServer server;
        const World world;
        world.serveAll(server);
        // The pixel LoRA is made restricted so that its licence has to be shown as such.
        const QByteArray catalogue = edited(world.catalogue(), "loras/0/licence/class", "\"non-commercial\"");
        writeFile(dir.filePath("catalogue.json"), catalogue);
        const QProcessEnvironment env = sandbox(dir, dir.filePath("catalogue.json"), server.port());

        Cli run = pixgen({"models", "pull", "pix"}, env); // no --yes, no terminal
        QCOMPARE(run.exit, 2);
        QVERIFY(run.err.contains("non-commercial"));
        QVERIFY(server.requests.isEmpty());

        run = pixgen({"models", "pull", "pix", "--yes", "--json"}, env);
        QVERIFY2(run.exit == 0, run.err.constData());
        QStringList installed;
        for (const QJsonValue &v : run.json()["installed"].toArray())
            installed << QFileInfo(v.toString()).fileName();
        QCOMPARE(installed, (QStringList{"pixel-src.safetensors", "pixel.safetensors"}));
        QCOMPARE(server.requests, (QStringList{"/files/pixel-src.safetensors"})); // not the model, nor its encoder
        QCOMPARE(readFile(world.path(dir.filePath("models"), "lora")), world.blobs["lora"].data);
        QVERIFY(!QFile::exists(world.path(dir.filePath("models"), "dm")));

        // A pair is two files, and the model it is for stays where it is.
        server.requests.clear();
        run = pixgen({"models", "pull", "light", "--yes", "--json"}, env);
        QVERIFY2(run.exit == 0, run.err.constData());
        QVERIFY(run.err.isEmpty() || !run.err.contains("non-commercial"));
        installed.clear();
        for (const QJsonValue &v : run.json()["installed"].toArray())
            installed << QFileInfo(v.toString()).fileName();
        installed.sort();
        QCOMPARE(installed, (QStringList{"light-high.safetensors", "light-low.safetensors"}));
        QStringList asked = server.requests;
        asked.sort();
        QCOMPARE(asked, (QStringList{"/files/light-high.safetensors", "/files/light-low.safetensors"}));
        QVERIFY(!QFile::exists(world.path(dir.filePath("models"), "low")));
        // Again: nothing to do.
        server.requests.clear();
        run = pixgen({"models", "pull", "light", "--yes", "--json"}, env);
        QCOMPARE(run.exit, 0);
        QVERIFY(run.json()["installed"].toArray().isEmpty());
        QVERIFY(server.requests.isEmpty());
    }

    void modelsPullRefusesWhileAnotherPullHoldsTheLock() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        HttpServer server;
        const World world;
        world.serveAll(server);
        writeFile(dir.filePath("catalogue.json"), world.catalogue());
        const QProcessEnvironment env = sandbox(dir, dir.filePath("catalogue.json"), server.port());
        QDir().mkpath(dir.filePath("models"));
        QLockFile lock(dir.filePath("models/.download.lock"));
        QVERIFY(lock.tryLock(0));

        Cli run = pixgen({"models", "pull", "light", "--yes", "--json"}, env);
        QCOMPARE(run.exit, 1);
        QVERIFY(server.requests.isEmpty());
        QVERIFY(!QFile::exists(world.path(dir.filePath("models"), "light-low")));
        QVERIFY(!QFile::exists(world.path(dir.filePath("models"), "light-low") + ".part"));
        QVERIFY(run.out.isEmpty()); // nothing reported as installed

        lock.unlock();
        run = pixgen({"models", "pull", "light", "--yes", "--json"}, env);
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(run.json()["installed"].toArray().size(), 2);
        QVERIFY(QFile::exists(world.path(dir.filePath("models"), "light-low")));
    }
};

QObject *makeEngineTests() { return new EngineTests; }

#include "engine_tests.moc"
