#include "desk.h"

#include "backend.h"
#include "sheetjob.h"

#include <QtConcurrent/QtConcurrentRun>

Desk::Desk(Backend *backend, const QString &name, QObject *parent)
    : QObject(parent), m_backend(backend), m_name(name) {
    // Settings change a key press at a time; the check, which asks the GPU
    // for its free memory, runs once they settle.
    m_checkTimer.setSingleShot(true);
    m_checkTimer.setInterval(250);
    connect(&m_checkTimer, &QTimer::timeout, this, [this] {
        if (!running())
            check();
    });
    m_clockTimer.setInterval(1000);
    connect(&m_clockTimer, &QTimer::timeout, this, &Desk::tick);
    connect(backend, &Backend::engineChanged, this, &Desk::refresh);
    connect(backend, &Backend::modelsChanged, this, &Desk::refresh);
    connect(backend, &Backend::gpuJobChanged, this, &Desk::refresh);
    connect(backend, &Backend::stopRequested, this, &Desk::cancel);
    connect(&m_checking, &QFutureWatcher<DeskCheck>::finished, this, [this] {
        m_inFlight = false;
        if (m_checkAgain) {
            m_checkAgain = false;
            check();
            return;
        }
        // A job started meanwhile; its own clock and outcome speak now.
        if (running())
            return;
        if (const QString why = blocked(); !why.isEmpty()) {
            refuse(why);
            return;
        }
        const DeskCheck result = m_checking.result();
        if (!m_holdResult)
            setEstimate(result.ok ? estimateText(result.estimate) : QString());
        setReadiness(result.ok, result.ok ? QString() : result.message);
        checked(result);
        emit readinessChanged();
    });
}

Desk::~Desk() { m_checking.waitForFinished(); }

void Desk::check() {
    if (m_inFlight) {
        m_checkAgain = true;
        return;
    }
    if (const QString why = blocked(); !why.isEmpty()) {
        refuse(why);
        return;
    }
    SpriteSettings settings;
    std::optional<SpriteSettings> sheet;
    if (const QString why = nextJob(settings, sheet); !why.isEmpty()) {
        refuse(why);
        return;
    }
    m_inFlight = true;
    // Everything the worker uses is copied: the catalogue, folders and
    // library are values, the probe a struct.
    m_checking.setFuture(QtConcurrent::run([catalogue = m_backend->catalogue(), folders = m_backend->folders(),
                                            library = m_backend->drafts().library(),
                                            program = m_backend->engineProgram(), probe = m_backend->probe(),
                                            settings, sheet] {
        DeskCheck result;
        Job job(catalogue, folders, library, program);
        result.ok = job.prepare(settings, probe, &result.message) == Job::Outcome::Ok;
        result.memoryNeeded = job.memoryNeeded();
        result.memoryAvailable = job.memoryAvailable();
        if (result.ok)
            result.estimate = job.estimate();
        if (result.ok && sheet) {
            SheetJob sheetJob(catalogue, folders, library, program);
            QString message;
            if (sheetJob.prepare(*sheet, probe, &message) == Job::Outcome::Ok)
                result.sheetEstimate = sheetJob.estimate();
        }
        return result;
    }));
}

void Desk::refresh() {
    // What was shown of the last job no longer applies once anything changed.
    m_holdResult = false;
    // A check under way was for the settings as they were.
    if (m_inFlight)
        m_checkAgain = true;
    m_checkTimer.start();
}

void Desk::refuse(const QString &why) {
    if (!m_holdResult)
        setEstimate(QString());
    setReadiness(false, why);
    checked(DeskCheck{false, why});
    emit readinessChanged();
}

void Desk::setResult(const QString &text) {
    setEstimate(text);
    m_holdResult = true;
}

QString Desk::blocked() const {
    if (m_backend->engineChecking())
        return tr("Checking the engine and the GPU...");
    if (!m_backend->engineReady())
        return m_backend->engineProblem();
    if (!m_backend->gpuJob().isEmpty() && m_backend->gpuJob() != m_name)
        return m_backend->gpuWaitText();
    return {};
}

void Desk::setReadiness(bool canRun, const QString &text) {
    if (canRun == m_canRun && text == m_readiness)
        return;
    m_canRun = canRun;
    m_readiness = text;
    emit readinessChanged();
}

void Desk::setEstimate(const QString &text) {
    if (text == m_estimate)
        return;
    m_estimate = text;
    emit estimateChanged();
}

void Desk::startClock(double seconds) {
    m_holdResult = false;
    m_jobSeconds = seconds;
    m_clock.start();
    m_clockTimer.start();
    tick();
}

void Desk::stopClock() {
    m_clockTimer.stop();
    m_clock.invalidate();
}

void Desk::tick() {
    if (m_jobSeconds <= 0) {
        setEstimate(tr("The first run measures this machine; %1 so far").arg(Backend::durationText(elapsed())));
        return;
    }
    const double left = m_jobSeconds - elapsed();
    setEstimate(left > 1 ? tr("About %1 left").arg(Backend::durationText(left)) : tr("Almost done"));
}
