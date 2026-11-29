#pragma once

// What the commands that run a job share (sprite, pose, sheet): their
// options, the run with Ctrl+C handling, and the report. Defined in
// clisprite.cpp. Internal to the cli*.cpp files.

#include "clisupport.h"
#include "job.h"

#include <functional>

namespace Cli::Support {

// --count (from 1 to `maxCount`, default `defaultCount`; none when
// `maxCount` is 0, and the count is then 1), --seed, --model, --lora and
// --engine.
// `video` words the help for a video model and a clip's seed.
void addJobOptions(Command &command, int defaultCount, int maxCount, const QString &loraDefault, bool video = false);
// Reads --count, --seed (random when not given), --model and --lora into
// `settings`; returns a usage message, or "". `images` says how many images
// (and so seeds) a count draws, when that is not the count itself: a sheet
// draws many runs.
QString readJobOptions(const Command &command, SpriteSettings &settings, int maxCount,
                       const std::function<int(int)> &images = {});

// The exit code for a job that could not be prepared: Usage for what the
// user named wrongly, NotRunnable for this machine.
int preparedStatus(Job::Outcome outcome);

// Runs a prepared job to its end in an event loop, printing each image as
// it is drawn unless `json`. Ctrl+C or SIGTERM cancels it. Returns Ok with
// the results, or the exit code after printing why.
int runJob(Job &job, int count, bool json, QList<SpriteResult> *results);

// The job's model, level, LoRAs, prompt, first seed and licences, for
// --json.
QJsonObject jobJson(const Job &job, quint32 seed, double estimate);
// One image of a job, or a refinished sprite, as --json reports it.
QJsonObject resultJson(const SpriteResult &result);
// Prints what was made and returns the exit code: Error when a sprite could
// not be finished (its raw image is still in the library).
int report(const QList<SpriteResult> &results, QJsonObject json, bool asJson);
// Names each licence that is not sellable on stderr.
void warnLicences(const QJsonArray &licences);

} // namespace Cli::Support
