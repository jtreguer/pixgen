#pragma once

#include <QFutureWatcher>
#include <QVariantList>
#include <memory>
#include <optional>

#include "desk.h"

// The Sprites screen (docs/design.md section 7.2): a description, a size, a
// palette and a background; four drafts drawn at once, each a raw image
// and the sprite finished from it; a new size or palette finishes the raw
// images again without the GPU.
class SpriteDesk : public Desk {
    Q_OBJECT
    Q_PROPERTY(QString description READ description WRITE setDescription NOTIFY settingsChanged)
    Q_PROPERTY(QVariantList sizes READ sizes CONSTANT)
    Q_PROPERTY(int size READ size WRITE setSize NOTIFY settingsChanged)
    // Into Backend::palettes(); 0 extracts the palette from each sprite.
    Q_PROPERTY(int paletteIndex READ paletteIndex WRITE setPaletteIndex NOTIFY settingsChanged)
    // "magenta" or "green".
    Q_PROPERTY(QString background READ background NOTIFY settingsChanged)
    // One map per draft: state ("waiting", "sampling", "sampled", "done",
    // "failed"), step, steps, preview, and once done spriteId, sprite,
    // rawId, raw (file URLs), width, height, colors, seed, kept; error when
    // the finish failed (the raw image is still there).
    Q_PROPERTY(QVariantList drafts READ drafts NOTIFY draftsChanged)
    Q_PROPERTY(bool refinishing READ refinishing NOTIFY draftsChanged)
    Q_PROPERTY(bool canRerun READ canRerun NOTIFY stateChanged)

public:
    static constexpr int count = 4;

    explicit SpriteDesk(Backend *backend, QObject *parent = nullptr);
    ~SpriteDesk() override;

    QString description() const { return m_description; }
    void setDescription(const QString &description);
    static QVariantList sizes();
    int size() const { return m_size; }
    void setSize(int size);
    int paletteIndex() const { return m_paletteIndex; }
    void setPaletteIndex(int index);
    QString background() const { return Prompt::backgroundId(m_background); }
    QVariantList drafts() const { return m_drafts; }
    bool refinishing() const { return m_refinish.isRunning(); }
    bool canRerun() const { return m_last.has_value() && !running(); }

    bool running() const override { return m_job != nullptr; }
    int unkept() const override;

    // The finish recipe the fields ask for, and the palette file's path.
    FinishRecipe recipe() const;
    QString paletteFile() const;

public slots:
    // Space: four sprites of the description.
    void draw();
    // R: the last batch's settings, with new seeds.
    void rerun();
    void cancel() override;
    void stepSize(int step);
    void stepPalette(int step);
    void toggleBackground();
    // K: moves the draft into the library. False when it cannot.
    bool keep(int index);
    // C: keeps the draft and makes it a character; returns its id, or "".
    QString makeCharacter(int index, const QString &name);
    // N: keeps the draft; returns its sprite id for the Animation screen.
    QString keepForAnimation(int index);
    // A name to offer for a character made from the draft.
    QString suggestedName(int index) const;

signals:
    void settingsChanged();
    void draftsChanged();

protected:
    QString nextJob(SpriteSettings &settings, std::optional<SpriteSettings> &sheet) const override;
    QString estimateText(double seconds) const override;

private:
    SpriteSettings settings() const;
    void start(SpriteSettings settings);
    void setDraft(int index, const QVariantMap &changes);
    void showResult(int index, const SpriteResult &result);
    void refinishAll();
    LibraryEntry rawOf(int index) const;
    // Whether drafts can be kept now: not while they are finished again,
    // since keeping moves the raw images the finish reads.
    bool canKeep() const;

    QString m_description;
    int m_size = Job::defaultSpriteSize;
    int m_paletteIndex = 0;
    Prompt::Background m_background = Prompt::Background::Magenta;
    QVariantList m_drafts;
    std::unique_ptr<Job> m_job;
    std::optional<SpriteSettings> m_last;
    QFutureWatcher<QList<SpriteResult>> m_refinish;
    bool m_refinishAgain = false;
    // Counts batches, so a re-finish of an earlier batch's drafts that ends
    // after a new batch started is dropped.
    int m_batch = 0, m_refinishBatch = -1;
};
