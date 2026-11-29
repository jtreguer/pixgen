#include "progress.h"

#include <QRegularExpression>

QList<ProgressEvent> ProgressParser::feed(const QByteArray &chunk) {
    m_pending += chunk;
    QList<ProgressEvent> events;
    // A line ends at a newline or at a carriage return (a progress redraw).
    // The last piece may be unfinished, so it waits for the next chunk.
    qsizetype start = 0;
    for (qsizetype i = 0; i < m_pending.size(); ++i) {
        const char c = m_pending.at(i);
        if (c == '\n' || c == '\r') {
            parseLine(QString::fromUtf8(m_pending.mid(start, i - start)), events);
            start = i + 1;
        }
    }
    m_pending.remove(0, start);
    return events;
}

QList<ProgressEvent> ProgressParser::finish() {
    QList<ProgressEvent> events;
    if (!m_pending.isEmpty())
        parseLine(QString::fromUtf8(m_pending), events);
    m_pending.clear();
    return events;
}

void ProgressParser::enter(EngineStage stage, QList<ProgressEvent> &events) {
    if (m_stage == stage)
        return;
    m_stage = stage;
    ProgressEvent event;
    event.kind = ProgressEvent::Stage;
    event.stage = stage;
    events << event;
}

void ProgressParser::parseLine(const QString &raw, QList<ProgressEvent> &events) {
    static const QRegularExpression ansi("\x1b\\[[0-9;]*[A-Za-z]");
    QString line = QString(raw).remove(ansi).trimmed();
    if (line.isEmpty())
        return;

    // A progress bar and a log line can share a line when the log line was
    // printed before the bar's newline: "| 1/4 - 3.65s/it[V] Wan VAE ...".
    // The bar is read first, then the rest as a line of its own.
    static const QRegularExpression step(R"(\|\s*(\d+)/(\d+)\s*-\s*([0-9.]+)\s*(s/it|it/s))");
    static const QRegularExpression decoded(R"(\[I\] latent (\d+) decoded)");
    static const QRegularExpression saved(R"(\[I\] save result image (\d+) to '(.*)' \(success\))");
    static const QRegularExpression target(R"(\[I\] target t_enc is (\d+) steps)");
    static const QRegularExpression lora(R"(\((\d+) / (\d+)\) LoRA tensors have been applied, lora_file_path = (.*?)( ---|$))");

    if (const auto m = step.match(line); m.hasMatch()) {
        const int n = m.captured(1).toInt(), total = m.captured(2).toInt();
        double seconds = m.captured(3).toDouble();
        if (m.captured(4) == "it/s" && seconds > 0)
            seconds = 1.0 / seconds;
        const QString rest = line.mid(m.capturedEnd()).trimmed();
        bool counts = n >= 1 && n <= total;
        if (m_video) {
            // Every stage of a video counts its own steps or tiles; only the
            // sampling stages are held to their expected totals.
            if (m_stage == EngineStage::HighNoise && m_highNoiseSteps > 0 && total != m_highNoiseSteps)
                counts = false;
            if (m_stage == EngineStage::Sampling && m_steps > 0 && total != m_steps)
                counts = false;
            if (m_stage == EngineStage::Loading || m_stage == EngineStage::Saving)
                counts = false;
        } else if (!m_generating || m_encoding || m_sampled >= m_images || (m_steps > 0 && total != m_steps)) {
            counts = false;
        }
        if (counts) {
            if (!m_video)
                enter(EngineStage::Sampling, events);
            ProgressEvent event;
            event.kind = ProgressEvent::Step;
            event.stage = m_stage;
            event.image = m_video ? 0 : m_sampled;
            event.step = n;
            event.steps = total;
            event.secondsPerStep = seconds;
            events << event;
        }
        if (!rest.isEmpty())
            parseLine(rest, events);
        return;
    }

    if (const auto m = lora.match(line); m.hasMatch()) {
        ProgressEvent event;
        event.kind = ProgressEvent::LoraApplied;
        event.stage = m_stage;
        event.step = m.captured(1).toInt();
        event.steps = m.captured(2).toInt();
        event.text = m.captured(3).trimmed();
        events << event;
        return;
    }

    if (m_video) {
        // The pinned release prints IMG2VID for an image-to-video model given
        // a start (and end) image, FLF2V for the first-last-frame model
        // (src/pipeline/video.cpp).
        if (line.startsWith("[I] IMG2VID") || line.startsWith("[I] FLF2V")) {
            enter(EngineStage::Encoding, events);
            return;
        }
        // "[I] generate_video 384x384x33" starts sampling; the closing
        // "[I] generate_video completed in 128.08s" does not.
        static const QRegularExpression generate(R"(^\[I\] generate_video \d+x\d+x\d+)");
        if (generate.match(line).hasMatch()) {
            enter(m_highNoiseSteps > 0 ? EngineStage::HighNoise : EngineStage::Sampling, events);
            return;
        }
        if (line.startsWith("[I] sampling(high noise) completed")) {
            enter(EngineStage::Sampling, events);
            return;
        }
        if (line.startsWith("[I] sampling completed")) {
            if (m_sampled < m_images) {
                ProgressEvent event;
                event.kind = ProgressEvent::Sampled;
                event.stage = m_stage;
                event.image = m_sampled++;
                events << event;
            }
            enter(EngineStage::Decoding, events);
            return;
        }
    } else {
        // Image to image runs t_enc + 1 sampling steps; the engine's own count
        // wins over the one worked out beforehand.
        if (const auto m = target.match(line); m.hasMatch()) {
            if (m_steps > 0) {
                m_steps = m.captured(1).toInt() + 1;
                m_encoding = true;
            }
            return;
        }
        if (line.startsWith("[I] encode_first_stage completed")) {
            m_encoding = false;
            return;
        }
        if (line.startsWith("[I] generating image: ")) {
            m_generating = true;
            return;
        }
        if (line.startsWith("[I] sampling completed")) {
            m_generating = false;
            if (m_sampled < m_images) {
                ProgressEvent event;
                event.kind = ProgressEvent::Sampled;
                event.stage = m_stage;
                event.image = m_sampled++;
                events << event;
            }
            return;
        }
        if (const auto m = decoded.match(line); m.hasMatch()) {
            enter(EngineStage::Decoding, events);
            ProgressEvent event;
            event.kind = ProgressEvent::Decoded;
            event.stage = m_stage;
            event.image = m.captured(1).toInt() - 1;
            events << event;
            return;
        }
    }
    if (const auto m = saved.match(line); m.hasMatch()) {
        enter(EngineStage::Saving, events);
        ProgressEvent event;
        event.kind = ProgressEvent::Saved;
        event.stage = m_stage;
        event.image = m.captured(1).toInt();
        event.text = m.captured(2);
        events << event;
        return;
    }
    if (line.contains("[E] ")) {
        ProgressEvent event;
        event.kind = ProgressEvent::Error;
        event.stage = m_stage;
        event.text = line.mid(line.indexOf("[E] ") + 4);
        events << event;
    }
}
