#pragma once

#include <QFutureWatcher>
#include <QVariantList>
#include <memory>
#include <optional>

#include "desk.h"

// The Animation screen (docs/design.md section 7.4): a kept sprite, a
// motion and a clip length; the clip the video model draws, shown as a
// strip of frames; and the cycle made from it, playing, which a new first
// frame, loop length, number of frames or playing order makes again
// without the GPU.
class AnimationDesk : public Desk {
    Q_OBJECT
    // The library's sprites a clip can start from, newest first: [{id,
    // image, width, height, character, label}].
    Q_PROPERTY(QVariantList sprites READ sprites NOTIFY spritesChanged)
    Q_PROPERTY(int spriteIndex READ spriteIndex WRITE setSpriteIndex NOTIFY settingsChanged)
    Q_PROPERTY(QVariantMap sprite READ sprite NOTIFY settingsChanged)
    Q_PROPERTY(QStringList motions READ motions CONSTANT)
    Q_PROPERTY(int motionIndex READ motionIndex NOTIFY settingsChanged)
    Q_PROPERTY(QVariantList frameCounts READ frameCounts CONSTANT)
    Q_PROPERTY(int frames READ frames WRITE setFrames NOTIFY settingsChanged)
    // What the next clip needs and what this machine has, and a note on the
    // motion (a walk from a standing sprite).
    Q_PROPERTY(QString memoryText READ memoryText NOTIFY readinessChanged)
    Q_PROPERTY(QString note READ note NOTIFY readinessChanged)
    // The engine's stage while a clip is drawn.
    Q_PROPERTY(QString stageText READ stageText NOTIFY stateChanged)
    // {id, image, frames, columns, frameWidth, frameHeight, kept}, or empty.
    Q_PROPERTY(QVariantMap clip READ clip NOTIFY clipChanged)
    // {id, image, frames (clip frame numbers), count, frameWidth,
    // frameHeight, duration (ms a frame), pingpong, start, period, found,
    // flickerBefore, flicker, kept}, or {error}.
    Q_PROPERTY(QVariantMap cycle READ cycle NOTIFY clipChanged)
    Q_PROPERTY(bool remaking READ remaking NOTIFY clipChanged)
    Q_PROPERTY(bool canRerun READ canRerun NOTIFY stateChanged)

public:
    explicit AnimationDesk(Backend *backend, QObject *parent = nullptr);
    ~AnimationDesk() override;

    QVariantList sprites() const { return m_sprites; }
    int spriteIndex() const { return m_spriteIndex; }
    void setSpriteIndex(int index);
    QVariantMap sprite() const { return m_sprites.value(m_spriteIndex).toMap(); }
    static QStringList motions();
    int motionIndex() const { return m_motion; }
    static QVariantList frameCounts();
    int frames() const { return m_frames; }
    void setFrames(int frames);
    QString memoryText() const { return m_memoryText; }
    QString note() const { return m_note; }
    QString stageText() const { return m_stageText; }
    QVariantMap clip() const { return m_clipMap; }
    QVariantMap cycle() const { return m_cycleMap; }
    bool remaking() const { return m_remake.isRunning(); }
    bool canRerun() const { return m_last.has_value() && !running(); }

    bool running() const override { return m_job != nullptr; }
    int unkept() const override;

public slots:
    // Chooses a sprite of the library by id (N on another screen).
    void select(const QString &id);
    void stepSprite(int step);
    void stepMotion(int step);
    // Space: a clip and its cycle.
    void animate();
    // R: the last clip's settings, with a new seed.
    void rerun();
    void cancel() override;
    // [ ], - =, , . and B: the cycle made again from the clip.
    void moveStart(int step);
    void stepPeriod(int step);
    void stepPick(int step);
    void togglePingpong();
    // K: keeps the cycle, and the clip it was made from.
    bool keep();
    void reloadSprites();

signals:
    void spritesChanged();
    void settingsChanged();
    void clipChanged();

protected:
    QString nextJob(SpriteSettings &settings, std::optional<SpriteSettings> &sheet) const override;
    QString estimateText(double seconds) const override;
    void checked(const DeskCheck &check) override;

private:
    QString clipSettings(SpriteSettings &settings) const;
    void start(SpriteSettings settings);
    void showClip(const LibraryEntry &clip);
    void showCycle(const CycleResult &cycle);
    void remake();
    LibraryEntry clipEntry() const;

    QVariantList m_sprites;
    int m_spriteIndex = -1;
    int m_motion = 0;
    int m_frames = 33;
    QString m_memoryText, m_note, m_stageText;
    QString m_stage; // the engine's stage alone, without the step
    std::unique_ptr<Job> m_job;
    std::optional<SpriteSettings> m_last;
    QVariantMap m_clipMap, m_cycleMap;
    QString m_clipId;
    CycleChoice m_choice;
    int m_foundPeriod = 0;
    QFutureWatcher<CycleResult> m_remake;
    bool m_remakeAgain = false;
};
