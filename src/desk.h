#pragma once

#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QObject>
#include <QTimer>
#include <optional>

#include "job.h"

class Backend;

// What a check found about the next job: whether it would run, why not,
// how long it would take, and the memory it needs.
struct DeskCheck {
    bool ok = false;
    QString message;
    double estimate = -1;
    double sheetEstimate = -1; // the walk sheet's, when one was checked
    int memoryNeeded = -1;     // MiB
    qint64 memoryAvailable = -1;
};

// What the three screens' desks share (docs/technical.md section 3):
// whether a job runs, the estimate before and during it, whether the next
// job can run here and why not, and how many of the screen's drafts were
// not kept.
class Desk : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool running READ running NOTIFY stateChanged)
    // Before a job: how long it will take; during it: how long is left;
    // after it: how long it took.
    Q_PROPERTY(QString estimate READ estimate NOTIFY estimateChanged)
    // Whether Space would start a job now; when not, `readiness` says why.
    Q_PROPERTY(bool canRun READ canRun NOTIFY readinessChanged)
    Q_PROPERTY(QString readiness READ readiness NOTIFY readinessChanged)
    Q_PROPERTY(int unkept READ unkept NOTIFY unkeptChanged)

public:
    // `name` is the screen's, as Backend::claimGpu takes it.
    Desk(Backend *backend, const QString &name, QObject *parent = nullptr);
    ~Desk() override;

    virtual bool running() const = 0;
    QString estimate() const { return m_estimate; }
    bool canRun() const { return m_canRun; }
    QString readiness() const { return m_readiness; }
    virtual int unkept() const = 0;
    QString name() const { return m_name; }
    // Whether a check is due or under way, so its result is not in yet.
    bool checking() const { return m_checkTimer.isActive() || m_inFlight; }

public slots:
    virtual void cancel() = 0;
    // Checks again, a moment later, whether the next job can run.
    void refresh();

signals:
    void stateChanged();
    void estimateChanged();
    void readinessChanged();
    void unkeptChanged();

protected:
    // What the next job would be, for the check: its settings, and for the
    // Characters screen the walk sheet's too. Returns why no job can be
    // built, or "".
    virtual QString nextJob(SpriteSettings &settings, std::optional<SpriteSettings> &sheet) const = 0;
    // The check's result, on the UI thread, after the readiness and the
    // estimate are set; for what a screen shows beyond them.
    virtual void checked(const DeskCheck &check) { Q_UNUSED(check) }
    // Why no job can start at all now (the engine, the GPU), or "".
    QString blocked() const;
    void setReadiness(bool canRun, const QString &text);
    void setEstimate(const QString &text);
    // "Made in 42 s": stays until the settings change or another job runs,
    // over the estimate the next check would show.
    void setResult(const QString &text);
    // The estimate before a job, from the check: "About 45 s for four
    // sprites".
    virtual QString estimateText(double seconds) const = 0;
    // The clock of a running job: the estimate counts down each second.
    void startClock(double seconds);
    void stopClock();
    double elapsed() const { return m_clock.isValid() ? m_clock.elapsed() / 1000.0 : 0; }

    Backend *m_backend;
    QString m_name;

private:
    void check();
    void refuse(const QString &why);
    void tick();

    QString m_estimate, m_readiness;
    bool m_canRun = false;
    QTimer m_checkTimer, m_clockTimer;
    // A check prepares a job, which asks nvidia-smi for the free video
    // memory: it runs off the UI thread, one at a time, and one asked for
    // meanwhile runs after it with the settings as they are then.
    QFutureWatcher<DeskCheck> m_checking;
    bool m_inFlight = false; // from the start of a check until its result is applied
    bool m_checkAgain = false;
    bool m_holdResult = false;
    QElapsedTimer m_clock;
    double m_jobSeconds = -1;
};
