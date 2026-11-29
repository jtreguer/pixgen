#pragma once

#include <QVariantList>
#include <memory>
#include <optional>

#include "desk.h"
#include "character.h"
#include "sheetjob.h"

// The Characters screen (docs/design.md section 7.3): the characters, the
// chosen one's kept sprites, sheets and cycles; four candidates of a pose
// in a direction, best first; or a walk sheet whose cells can each take
// another candidate of their run.
class CharacterDesk : public Desk {
    Q_OBJECT
    Q_PROPERTY(int characterIndex READ characterIndex WRITE setCharacterIndex NOTIFY characterChanged)
    // Backend::characters()'s entry for the chosen one, or empty.
    Q_PROPERTY(QVariantMap character READ character NOTIFY characterChanged)
    // The character's entries in the library, newest first, the sprite it
    // was made from last: [{id, kind, image, width, height, frames}], a
    // cycle's width and height being one frame's.
    Q_PROPERTY(QVariantList kept READ kept NOTIFY keptChanged)
    Q_PROPERTY(QStringList directions READ directions CONSTANT)
    Q_PROPERTY(int directionIndex READ directionIndex NOTIFY settingsChanged)
    // The poses the chosen direction has a template for.
    Q_PROPERTY(QStringList poses READ poses NOTIFY settingsChanged)
    Q_PROPERTY(int poseIndex READ poseIndex NOTIFY settingsChanged)
    // What the work area shows: "", "poses" or "sheet".
    Q_PROPERTY(QString mode READ mode NOTIFY draftsChanged)
    // As SpriteDesk's drafts, with distance, nearCopy and the pose.
    Q_PROPERTY(QVariantList candidates READ candidates NOTIFY draftsChanged)
    // {state ("drawing", "done", "failed"), run, runs, what, id, image,
    // kept, frameWidth, frameHeight, columns, rows, cells: [{name, spriteId,
    // choice, choices}]}.
    Q_PROPERTY(QVariantMap sheet READ sheet NOTIFY draftsChanged)
    Q_PROPERTY(QString sheetEstimate READ sheetEstimate NOTIFY readinessChanged)
    Q_PROPERTY(bool canRerun READ canRerun NOTIFY stateChanged)

public:
    static constexpr int count = 4;
    static constexpr int sheetCount = 2;

    explicit CharacterDesk(Backend *backend, QObject *parent = nullptr);
    ~CharacterDesk() override;

    int characterIndex() const { return m_characterIndex; }
    void setCharacterIndex(int index);
    QVariantMap character() const;
    QVariantList kept() const { return m_kept; }
    static QStringList directions();
    int directionIndex() const { return m_direction; }
    QStringList poses() const;
    int poseIndex() const { return m_pose; }
    QString mode() const { return m_mode; }
    QVariantList candidates() const { return m_candidates; }
    QVariantMap sheet() const { return m_sheet; }
    QString sheetEstimate() const { return m_sheetEstimate; }
    bool canRerun() const { return m_lastWasSheet.has_value() && !running(); }

    bool running() const override { return m_job != nullptr || m_sheetJob != nullptr; }
    int unkept() const override;

public slots:
    void select(const QString &id);
    void stepCharacter(int step);
    void stepDirection(int step);
    void stepPose(int step);
    // Space: four candidates of the pose.
    void drawPoses();
    // W: the walk sheet.
    void drawSheet();
    // R: the last job again, with new seeds.
    void rerun();
    void cancel() override;
    bool keep(int index);
    bool keepSheet();
    // [ and ]: the next or previous candidate of its run in a sheet's cell;
    // the sheet is assembled again from the cells.
    void swapCell(int cell, int step);
    // N: keeps the candidate; returns its sprite id for the Animation screen.
    QString keepForAnimation(int index);
    void reloadKept();

signals:
    void characterChanged();
    void keptChanged();
    void settingsChanged();
    void draftsChanged();

protected:
    QString nextJob(SpriteSettings &settings, std::optional<SpriteSettings> &sheet) const override;
    QString estimateText(double seconds) const override;
    void checked(const DeskCheck &check) override;

private:
    Character current() const;
    QString poseSettings(SpriteSettings &settings, bool sheet) const;
    void startPoses(SpriteSettings settings);
    void startSheet(SpriteSettings settings);
    void finishJob();
    void showCandidates(const QList<SpriteResult> &results);
    void showSheet(const LibraryEntry &sheet);
    void reassemble();

    int m_characterIndex = -1;
    QVariantList m_kept;
    int m_direction = 0;
    int m_pose = 0;
    QString m_mode;
    QVariantList m_candidates;
    QVariantMap m_sheet;
    QString m_sheetEstimate;
    std::unique_ptr<Job> m_job;
    std::unique_ptr<SheetJob> m_sheetJob;
    // The character the work area shows drafts of.
    QString m_draftsOf;
    std::optional<bool> m_lastWasSheet;
    std::optional<SpriteSettings> m_last;
    // A sheet's cells and the choice made for each.
    QList<SheetCell> m_cells;
    QList<int> m_choices;
};
