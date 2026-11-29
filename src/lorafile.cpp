#include "lorafile.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QtEndian>

namespace LoraFile {

namespace {

QString tr(const char *text) { return QCoreApplication::translate("LoraFile", text); }

// The renames bench/rename-lora made in P0, which took Limbicnation's LoRA
// from 86 of 172 tensors applied to all of them.
struct Rule {
    QRegularExpression pattern;
    QString replacement;
};

const QList<Rule> &flux2Rules() {
    static const QList<Rule> rules = {
        {QRegularExpression(R"(^transformer_blocks\.(\d+)\.ff\.linear_in\.)"), "diffusion_model.double_blocks.\\1.img_mlp.0."},
        {QRegularExpression(R"(^transformer_blocks\.(\d+)\.ff\.linear_out\.)"), "diffusion_model.double_blocks.\\1.img_mlp.2."},
        {QRegularExpression(R"(^transformer_blocks\.(\d+)\.ff_context\.linear_in\.)"), "diffusion_model.double_blocks.\\1.txt_mlp.0."},
        {QRegularExpression(R"(^transformer_blocks\.(\d+)\.ff_context\.linear_out\.)"), "diffusion_model.double_blocks.\\1.txt_mlp.2."},
        {QRegularExpression(R"(^single_transformer_blocks\.(\d+)\.attn\.to_qkv_mlp_proj\.)"), "diffusion_model.single_blocks.\\1.linear1."},
        {QRegularExpression(R"(^single_transformer_blocks\.(\d+)\.attn\.to_out\.)"), "diffusion_model.single_blocks.\\1.linear2."},
        {QRegularExpression(R"(^double_stream_modulation_img\.linear\.)"), "diffusion_model.double_stream_modulation_img.lin."},
        {QRegularExpression(R"(^double_stream_modulation_txt\.linear\.)"), "diffusion_model.double_stream_modulation_txt.lin."},
        {QRegularExpression(R"(^single_stream_modulation\.linear\.)"), "diffusion_model.single_stream_modulation.lin."},
    };
    return rules;
}

} // namespace

Header readHeader(const QByteArray &start, QString *error) {
    Header header;
    if (start.size() < 8) {
        if (error)
            *error = tr("Not a safetensors file: too short.");
        return header;
    }
    const quint64 length = qFromLittleEndian<quint64>(start.constData());
    // 100 MB of header would be absurd; it guards the size arithmetic.
    if (length == 0 || length > 100u * 1024 * 1024 || qint64(8 + length) > start.size()) {
        if (error)
            *error = tr("Not a safetensors file, or its header is cut off.");
        return header;
    }
    header.json = start.mid(8, qsizetype(length));
    header.dataOffset = qint64(8 + length);
    return header;
}

QByteArray renameFlux2(const QByteArray &json, int *renamed, QString *error) {
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(json.trimmed(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        if (error)
            *error = tr("The safetensors header is not a JSON object.");
        return {};
    }
    const QJsonObject in = document.object();
    QJsonObject out;
    int count = 0;
    for (auto it = in.begin(); it != in.end(); ++it) {
        QString key = it.key();
        if (key != QLatin1String("__metadata__"))
            for (const Rule &rule : flux2Rules()) {
                if (rule.pattern.match(key).hasMatch()) {
                    key.replace(rule.pattern, rule.replacement);
                    ++count;
                    break;
                }
            }
        if (out.contains(key)) {
            if (error)
                *error = tr("Renaming would give two tensors the name %1.").arg(key);
            return {};
        }
        out.insert(key, it.value());
    }
    if (renamed)
        *renamed = count;
    QByteArray text = QJsonDocument(out).toJson(QJsonDocument::Compact);
    // Tensor data offsets are relative to the end of the header, so they
    // stay right whatever the header's new length; padding keeps the data
    // 8-byte aligned, as writers do.
    text.append(QByteArray((8 - text.size() % 8) % 8, ' '));
    QByteArray result(8, '\0');
    qToLittleEndian<quint64>(quint64(text.size()), result.data());
    return result + text;
}

} // namespace LoraFile
