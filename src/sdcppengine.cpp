#include "sdcppengine.h"

#include "config.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QRegularExpression>
#include <algorithm>
#include <sys/resource.h>

namespace {

// Runs the engine for a quick question and returns what it printed, or a
// null array when it could not start or took longer than the timeout.
QByteArray ask(const QString &program, const QStringList &arguments, int timeoutMs) {
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(program, arguments);
    if (!process.waitForFinished(timeoutMs)) {
        process.kill();
        process.waitForFinished(1000);
        return {};
    }
    QByteArray output = process.readAll();
    if (output.isNull())
        output = "";
    return output;
}

// Output is kept for error messages and the LoRA check; the end of it is
// what matters, and the LoRA lines come at the end of a run.
constexpr qsizetype outputLimit = 512 * 1024;

// Numbers as sd-cli reads them: no exponent, no locale.
QString number(double value) { return QString::number(value, 'g', 10); }

} // namespace

QString EngineDevice::backend() const {
    static const QRegularExpression digits("[0-9]+$");
    return QString(name).remove(digits).toLower();
}

EngineDevice EngineProbe::gpu() const {
    for (const auto &device : devices)
        if (device.isGpu())
            return device;
    return {};
}

SdCppEngine::SdCppEngine(const QString &program, QObject *parent) : Engine(parent), m_program(program) {
    m_process.setProcessChannelMode(QProcess::MergedChannels);
    // The engine's crashes are the GPU driver's as it exits (see ended()).
    // A core dump of one takes half a minute to write and fills the crash
    // store, for a run that saved its images; so the engine runs without.
    m_process.setChildProcessModifier([] {
        const rlimit none{0, 0};
        setrlimit(RLIMIT_CORE, &none);
    });
    connect(&m_process, &QProcess::readyRead, this, &SdCppEngine::readOutput);
    connect(&m_process, &QProcess::finished, this, &SdCppEngine::ended);
    connect(&m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            fail({EngineError::EngineMissing, tr("Cannot start the engine at %1.").arg(m_program),
                  m_process.errorString()});
    });
    m_killTimer.setSingleShot(true);
    m_killTimer.setInterval(2000);
    connect(&m_killTimer, &QTimer::timeout, &m_process, &QProcess::kill);
}

SdCppEngine::~SdCppEngine() {
    if (m_process.state() != QProcess::NotRunning) {
        m_process.kill();
        m_process.waitForFinished(2000);
    }
}

QString SdCppEngine::engineDirectory() {
    for (const char *variable : {"PIXGEN_ENGINE_DIR", "LIMGEN_ENGINE_DIR"}) {
        const QString overridden = qEnvironmentVariable(variable);
        if (!overridden.isEmpty())
            return overridden;
    }
    return QStringLiteral("/usr/lib/limgen");
}

QList<EngineInstall> SdCppEngine::installed() {
    const QString overridden = qEnvironmentVariable("PIXGEN_SD_CLI");
    if (!overridden.isEmpty())
        return {EngineInstall{QString(), overridden}};
    static const QStringList known{"vulkan", "cuda", "rocm"};
    const QDir directory(engineDirectory());
    QStringList backends = directory.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    std::stable_sort(backends.begin(), backends.end(), [](const QString &a, const QString &b) {
        const int i = int(known.indexOf(a)), j = int(known.indexOf(b));
        return (i < 0 ? known.size() : i) < (j < 0 ? known.size() : j);
    });
    QList<EngineInstall> list;
    for (const QString &backend : std::as_const(backends)) {
        for (const QString &relative : {backend + "/sd-cli", backend + "/bin/sd-cli"}) {
            const QFileInfo program(directory.filePath(relative));
            if (program.isFile() && program.isExecutable()) {
                list << EngineInstall{backend, program.absoluteFilePath()};
                break;
            }
        }
    }
    return list;
}

QString SdCppEngine::programFor(const QString &backend) {
    const QList<EngineInstall> engines = installed();
    for (const EngineInstall &engine : engines)
        if (engine.backend == backend)
            return engine.program;
    if (!engines.isEmpty())
        return engines.first().program;
    return engineDirectory() + "/vulkan/sd-cli";
}

QString SdCppEngine::defaultProgram() { return programFor(Config().engine()); }

QString SdCppEngine::parseVersion(const QByteArray &output) {
    static const QRegularExpression version(R"(stable-diffusion\.cpp version (\S+?),? commit)");
    return version.match(QString::fromUtf8(output)).captured(1);
}

QList<EngineDevice> SdCppEngine::parseDevices(const QByteArray &output) {
    QList<EngineDevice> devices;
    for (const QString &line : QString::fromUtf8(output).split('\n', Qt::SkipEmptyParts)) {
        const int tab = int(line.indexOf('\t'));
        if (tab <= 0)
            continue;
        devices << EngineDevice{line.left(tab).trimmed(), line.mid(tab + 1).trimmed()};
    }
    return devices;
}

EngineProbe SdCppEngine::probe() const {
    EngineProbe probe;
    const QFileInfo info(m_program);
    if (!info.isFile() || !info.isExecutable()) {
        probe.error = {EngineError::EngineMissing,
                       tr("No engine at %1. Install limgen's engine package (limgen-engine-vulkan), or set "
                          "PIXGEN_SD_CLI to an sd-cli built with limgen's bin/build-engine.")
                           .arg(m_program),
                       {}};
        return probe;
    }
    const QByteArray versionOutput = ask(m_program, {"--version"}, 5000);
    probe.version = parseVersion(versionOutput);
    if (probe.version != QLatin1String(pinnedVersion)) {
        probe.error = {EngineError::WrongVersion,
                       tr("The engine at %1 is %2, but this pixgen needs %3.")
                           .arg(m_program, probe.version.isEmpty() ? tr("unknown") : probe.version, pinnedVersion),
                       QString::fromUtf8(versionOutput).trimmed()};
        return probe;
    }
    // Listing devices initialises every backend, which can take a while on
    // the first run after boot.
    probe.devices = parseDevices(ask(m_program, {"--list-devices"}, 20000));
    if (probe.gpu().name.isEmpty())
        probe.error = {EngineError::NoGpu,
                       tr("The engine sees no GPU. Check the GPU driver and, for the Vulkan engine, the Vulkan "
                          "loader (vulkan-icd-loader) and your driver's Vulkan support."),
                       {}};
    return probe;
}

bool SdCppEngine::isPlainLoraName(const QString &name) {
    // The name sits inside a <lora:NAME:S> tag and names a file in the LoRA
    // folder, so it may hold neither the tag's separators nor a path.
    static const QRegularExpression valid(QRegularExpression::anchoredPattern("[A-Za-z0-9][A-Za-z0-9._-]*"));
    return valid.match(name).hasMatch() && !name.contains("..");
}

QString SdCppEngine::promptWithLoras(const EngineRequest &request) {
    // Only the request's own LoRAs are loaded: a tag inside the prompt text
    // (typed by a user, say) would load a file pixgen did not choose and
    // whose licence no sidecar would record.
    static const QRegularExpression tag("<lora:[^>]*>", QRegularExpression::CaseInsensitiveOption);
    QString prompt = QString(request.prompt).remove(tag);
    for (const LoraUse &lora : request.loras)
        prompt += QStringLiteral("<lora:%1%2:%3>")
                      .arg(lora.highNoise ? QStringLiteral("|high_noise|") : QString(), lora.name, number(lora.strength));
    return prompt;
}

QStringList SdCppEngine::arguments(const EngineRequest &request) {
    QStringList arguments;
    const bool video = request.mode == EngineRequest::Mode::Video;
    if (video)
        arguments << "-M" << "vid_gen";
    // Roles are named after the sd-cli options that take them.
    for (const char *role : {"model", "diffusion-model", "high-noise-diffusion-model", "llm", "t5xxl", "vae"})
        if (request.files.contains(role))
            arguments << QStringLiteral("--%1").arg(role) << request.files.value(role);
    arguments << "--prompt" << promptWithLoras(request);
    // Distilled models run without guidance (cfg 1) and ignore a negative prompt.
    if ((request.cfg > 1.0 || (video && request.highNoiseCfg > 1.0)) && !request.negative.isEmpty())
        arguments << "--negative-prompt" << request.negative;
    arguments << "--width" << QString::number(request.width) << "--height" << QString::number(request.height)
              << "--steps" << QString::number(request.steps) << "--cfg-scale" << number(request.cfg);
    if (!request.sampler.isEmpty())
        arguments << "--sampling-method" << request.sampler;
    arguments << "--seed" << QString::number(request.seed);
    if (video) {
        arguments << "--video-frames" << QString::number(request.frames);
        if (request.files.contains("high-noise-diffusion-model")) {
            arguments << "--high-noise-steps" << QString::number(request.highNoiseSteps) << "--high-noise-cfg-scale"
                      << number(request.highNoiseCfg);
            if (!request.highNoiseSampler.isEmpty())
                arguments << "--high-noise-sampling-method" << request.highNoiseSampler;
        }
        if (request.flowShift > 0)
            arguments << "--flow-shift" << number(request.flowShift);
        if (!request.initImage.isEmpty())
            arguments << "--init-img" << request.initImage;
        if (!request.endImage.isEmpty())
            arguments << "--end-img" << request.endImage;
        arguments << "--output" << request.outputDirectory + "/frame-%03d.png";
    } else {
        arguments << "--batch-count" << QString::number(request.count) << "--output"
                  << request.outputDirectory + "/image-%d.png";
        if (!request.initImage.isEmpty())
            arguments << "--init-img" << request.initImage << "--strength" << number(request.strength);
        for (const QString &reference : request.references)
            arguments << "--ref-image" << reference;
        if (request.increaseRefIndex && request.references.size() > 1)
            arguments << "--increase-ref-index";
        // The tiny decoder draws previews only; without --taesd-preview-only
        // the engine would also decode the images with it, at lower quality.
        if (request.previews && request.files.contains("tae"))
            arguments << "--preview" << "tae" << "--tae" << request.files.value("tae") << "--taesd-preview-only"
                      << "--preview-path" << request.outputDirectory + "/preview/%03d.png" << "--preview-interval"
                      << QString::number(request.previewInterval);
    }
    if (!request.loras.isEmpty())
        arguments << "--lora-model-dir" << request.loraDirectory;
    if (request.vaeTiling)
        arguments << "--vae-tiling";
    if (video && request.temporalTiling)
        arguments << "--temporal-tiling";
    return arguments;
}

QStringList SdCppEngine::outputPaths(const EngineRequest &request) {
    QStringList paths;
    if (request.mode == EngineRequest::Mode::Video) {
        for (int i = 0; i < request.frames; ++i)
            paths << QStringLiteral("%1/frame-%2.png").arg(request.outputDirectory).arg(i, 3, 10, QLatin1Char('0'));
        return paths;
    }
    for (int i = 0; i < request.count; ++i)
        paths << QStringLiteral("%1/image-%2.png").arg(request.outputDirectory).arg(i);
    return paths;
}

bool SdCppEngine::savedAll(const QString &output, int count) {
    static const QRegularExpression saved(R"(\[I\] (\d+)/(\d+) images saved)");
    QRegularExpressionMatch last;
    for (auto it = saved.globalMatch(output); it.hasNext();)
        last = it.next();
    return last.hasMatch() && last.captured(1).toInt() == count && last.captured(2).toInt() == count;
}

EngineError SdCppEngine::checkLoras(const QString &output) {
    static const QRegularExpression applied(R"(\((\d+) / (\d+)\) LoRA tensors have been applied, lora_file_path = (.*?)( ---|$))",
                                            QRegularExpression::MultilineOption);
    for (auto it = applied.globalMatch(output); it.hasNext();) {
        const auto m = it.next();
        const int done = m.captured(1).toInt(), total = m.captured(2).toInt();
        if (done < total) {
            const QString file = QFileInfo(m.captured(3).trimmed()).fileName();
            return {EngineError::LoraIncomplete,
                    tr("Only %1 of %2 tensors of the LoRA %3 were applied; it would only partly work.")
                        .arg(done)
                        .arg(total)
                        .arg(file),
                    m.captured(0)};
        }
    }
    return {};
}

EngineError SdCppEngine::checkRequestedLoras(const QString &output, const EngineRequest &request) {
    for (const LoraUse &lora : request.loras) {
        const QString file = lora.name + ".safetensors";
        // Matched by file name: the folder is printed as given, slashes and all.
        const QString loaded = QStringLiteral("/%1 using safetensors format").arg(file);
        if (!output.contains(loaded))
            return {EngineError::MissingFile,
                    tr("The engine did not load the LoRA %1, so the result would be drawn without it.").arg(file),
                    output.contains("can not found lora") ? QStringLiteral("can not found lora %1/%2").arg(request.loraDirectory, lora.name)
                                                          : QString()};
    }
    return checkLoras(output);
}

EngineError SdCppEngine::classify(int exitCode, QProcess::ExitStatus status, const QString &output) {
    // The engine retries some steps itself: a Wan VAE decode that runs out
    // of video memory logs its errors, then "retrying with spatial+temporal
    // tiling", and goes on to save every frame (P5,
    // tests/data/sd-cli-wan-decode-retry.log). Only what comes after the
    // last such retry counts.
    static const QRegularExpression retry("; retrying with ", QRegularExpression::CaseInsensitiveOption);
    const QStringList all = output.split(QRegularExpression("[\r\n]"), Qt::SkipEmptyParts);
    QStringList lines = all;
    for (qsizetype i = lines.size() - 1; i >= 0; --i)
        if (retry.match(lines[i]).hasMatch() && lines[i].contains("[W] ")) {
            lines = lines.mid(i + 1);
            break;
        }
    auto errorsIn = [](const QStringList &text) {
        QStringList found;
        for (const QString &line : text)
            if (line.contains("[E] "))
                found << line.mid(line.indexOf("[E] ") + 4).trimmed();
        return found;
    };
    QStringList errors = errorsIn(lines);
    // A run that failed after the retry without saying why (a non-zero exit
    // or a crash, no error line) is judged on everything it said: the retry
    // may have run out of memory again without saying so twice. An error
    // line after the retry speaks for itself, and so does a run that was
    // already saving its frames when it stopped: the retry had worked.
    const bool failed = status != QProcess::NormalExit || exitCode != 0;
    const bool saving = std::any_of(lines.begin(), lines.end(),
                                    [](const QString &line) { return line.contains("save result image"); });
    if (failed && errors.isEmpty() && !saving && lines.size() != all.size()) {
        lines = all;
        errors = errorsIn(all);
    }
    const QString detail = errors.isEmpty() ? output.right(2000).trimmed() : errors.join('\n');
    // A clean exit with no error line is a success, whatever the warnings
    // said: auto-fit can warn about memory and then manage.
    if (status == QProcess::NormalExit && exitCode == 0 && errors.isEmpty())
        return {};
    const QString lower = lines.join('\n').toLower();

    static const char *const memory[] = {"out of memory", "cudamalloc failed", "erroroutofdevicememory",
                                         "cannot make enough memory available", "failed to allocate"};
    for (const char *pattern : memory)
        if (lower.contains(QLatin1String(pattern)))
            return {EngineError::OutOfMemory, tr("The GPU ran out of video memory."), detail};
    if (lower.contains("cannot inspect model source") || lower.contains("failed to open") ||
        lower.contains("load image from"))
        return {EngineError::MissingFile, tr("The engine could not open a model or image file."), detail};
    if (lower.contains("get sd version from file failed"))
        return {EngineError::UnsupportedModel, tr("The engine does not recognise one of the model files."), detail};
    if (status != QProcess::NormalExit)
        return {EngineError::Failed, tr("The engine stopped unexpectedly."), detail};
    // The pinned release can log an error and still exit 0, so an error line
    // is a failure too.
    return {EngineError::Failed, tr("The engine failed."), detail};
}

void SdCppEngine::start(const EngineRequest &request) {
    if (isRunning())
        return;
    for (const LoraUse &lora : request.loras)
        if (!isPlainLoraName(lora.name)) {
            fail({EngineError::MissingFile, tr("Not a LoRA file name: %1").arg(lora.name), {}});
            return;
        }
    m_request = request;
    m_retried = false;
    m_cancelled = false;
    launch();
}

void SdCppEngine::launch() {
    QDir().mkpath(m_request.outputDirectory);
    // Previews of an earlier attempt (the run before an out-of-memory retry)
    // would otherwise be reported as this run's.
    QDir(m_request.outputDirectory + "/preview").removeRecursively();
    if (m_request.previews)
        QDir().mkpath(m_request.outputDirectory + "/preview");
    m_parser = std::make_unique<ProgressParser>(
        m_request.mode == EngineRequest::Mode::Video
            ? ProgressParser::forVideo(m_request.steps,
                                       m_request.files.contains("high-noise-diffusion-model") ? m_request.highNoiseSteps : 0)
            : ProgressParser::forImages(m_request.count, m_request.samplingSteps()));
    m_output.clear();
    m_previewsReported = 0;
    emit stage(EngineStage::Loading);
    m_process.start(m_program, arguments(m_request));
}

void SdCppEngine::cancel() {
    // Once only: a caller may ask again and again (a command polls for
    // Ctrl+C), and restarting the timer would put off the kill for ever
    // when the engine ignores SIGTERM.
    if (!isRunning() || m_cancelled)
        return;
    m_cancelled = true;
    m_process.terminate();
    m_killTimer.start();
}

void SdCppEngine::handle(const QList<ProgressEvent> &events) {
    for (const ProgressEvent &event : events) {
        if (event.kind == ProgressEvent::Stage) {
            emit stage(event.stage);
        } else if (event.kind == ProgressEvent::Step) {
            emit progress(event.image, event.step, event.steps, event.secondsPerStep);
            reportPreviews(false);
        } else if (event.kind == ProgressEvent::Sampled) {
            emit sampled(event.image);
        }
    }
}

void SdCppEngine::readOutput() {
    const QByteArray chunk = m_process.readAll();
    m_output += QString::fromUtf8(chunk);
    if (m_output.size() > outputLimit)
        m_output = m_output.right(outputLimit);
    if (m_parser)
        handle(m_parser->feed(chunk));
}

// Previews are written in place, not renamed into place, so the newest one
// may still be half written; a preview is reported once the next exists or
// the batch is over.
void SdCppEngine::reportPreviews(bool all) {
    if (!m_request.previews || m_request.mode != EngineRequest::Mode::Image)
        return;
    const QStringList files =
        QDir(m_request.outputDirectory + "/preview").entryList({"*.png"}, QDir::Files, QDir::Name);
    const int complete = int(all ? files.size() : files.size() - 1);
    const int steps = m_parser ? m_parser->steps() : m_request.samplingSteps();
    const int perImage = qMax(1, steps / qMax(1, m_request.previewInterval));
    for (int i = m_previewsReported; i < complete; ++i)
        emit preview(qMin(i / perImage, m_request.count - 1), m_request.outputDirectory + "/preview/" + files.at(i));
    m_previewsReported = qMax(m_previewsReported, complete);
}

void SdCppEngine::ended(int exitCode, QProcess::ExitStatus status) {
    m_killTimer.stop();
    if (m_parser)
        handle(m_parser->finish());

    const QStringList outputs = outputPaths(m_request);
    if (m_cancelled) {
        // Partial files of a cancelled run are of no use to anyone.
        for (const QString &output : outputs)
            QFile::remove(output);
        QDir(m_request.outputDirectory + "/preview").removeRecursively();
        fail({EngineError::Cancelled, tr("Cancelled."), {}});
        return;
    }

    EngineError error = classify(exitCode, status, m_output);
    // The NVIDIA Vulkan driver can kill the engine as it exits (limgen's
    // docs/technical.md section 4). A crash of any kind after the engine said
    // it saved every image is taken as that one; the files are still checked
    // below, like any others.
    if (error.kind != EngineError::None && status == QProcess::CrashExit && savedAll(m_output, int(outputs.size())))
        error = EngineError{};
    // Decoding is the peak of a run, so the one retry decodes in tiles,
    // which needs much less video memory.
    if (error.kind == EngineError::OutOfMemory && !m_retried &&
        (!m_request.vaeTiling || (m_request.mode == EngineRequest::Mode::Video && !m_request.temporalTiling))) {
        m_request.vaeTiling = true;
        if (m_request.mode == EngineRequest::Mode::Video)
            m_request.temporalTiling = true;
        m_retried = true;
        for (const QString &output : outputs)
            QFile::remove(output);
        launch();
        return;
    }
    if (error.kind == EngineError::None)
        error = checkRequestedLoras(m_output, m_request);
    if (error.kind != EngineError::None) {
        fail(error);
        return;
    }
    for (int i = 0; i < outputs.size(); ++i) {
        if (QImageReader(outputs.at(i)).size() != QSize(m_request.width, m_request.height)) {
            const QString message = m_request.mode == EngineRequest::Mode::Video
                                        ? tr("The engine reported success, but frame %1 is missing or the wrong size.").arg(i)
                                        : tr("The engine reported success, but image %1 is missing or the wrong size.").arg(i + 1);
            fail({EngineError::Failed, message, m_output.right(2000).trimmed()});
            return;
        }
    }
    reportPreviews(true);
    emit finished(outputs);
}

void SdCppEngine::fail(const EngineError &error) {
    m_killTimer.stop();
    emit failed(error);
}
