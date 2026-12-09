#include "hoststate.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QSaveFile>

namespace ServerHost {

namespace {

/*!
 * \internal
 * \brief Serialises a deployed project; the timestamp is ISO-8601 with milliseconds.
 */
QJsonObject projectToJson(const DeployedProject &p)
{
    return QJsonObject{
        {QStringLiteral("name"), p.name},
        {QStringLiteral("sourcePath"), p.sourcePath},
        {QStringLiteral("deployedAt"), p.deployedAt.toString(Qt::ISODateWithMs)},
        {QStringLiteral("port"), int(p.port)},
        {QStringLiteral("isTwin"), p.isTwin},
        {QStringLiteral("provenReady"), p.provenReady},
    };
}

/*!
 * \internal
 * \brief Reads a deployed project back from JSON; missing members keep defaults.
 */
DeployedProject projectFromJson(const QJsonObject &o)
{
    DeployedProject p;
    p.name = o.value(QStringLiteral("name")).toString();
    p.sourcePath = o.value(QStringLiteral("sourcePath")).toString();
    p.deployedAt = QDateTime::fromString(o.value(QStringLiteral("deployedAt")).toString(),
                                         Qt::ISODateWithMs);
    p.port = quint16(o.value(QStringLiteral("port")).toInt());
    p.isTwin = o.value(QStringLiteral("isTwin")).toBool();
    p.provenReady = o.value(QStringLiteral("provenReady")).toBool();
    return p;
}

} // namespace

/*!
 * \brief Builds the JSON form of \a state.
 */
QJsonObject toJson(const SlotState &state)
{
    QJsonObject root;
    if (state.current)
        root.insert(QStringLiteral("current"), projectToJson(*state.current));
    if (state.previous)
        root.insert(QStringLiteral("previous"), projectToJson(*state.previous));
    if (state.warning) {
        const DeployWarning &w = *state.warning;
        root.insert(QStringLiteral("warning"), QJsonObject{
            {QStringLiteral("failedProject"), w.failedProject},
            {QStringLiteral("sourcePath"), w.sourcePath},
            {QStringLiteral("error"), w.error},
            {QStringLiteral("at"), w.at.toString(Qt::ISODateWithMs)},
        });
    }
    return root;
}

/*!
 * \brief Loads \a slotDir/state.json; returns an empty state if absent or malformed.
 */
SlotState loadSlotState(const QString &slotDir)
{
    SlotState state;
    QFile file(QDir(slotDir).filePath(QStringLiteral("state.json")));
    if (!file.open(QIODevice::ReadOnly))
        return state;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject())
        return state;

    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("current")).isObject())
        state.current = projectFromJson(root.value(QStringLiteral("current")).toObject());
    if (root.value(QStringLiteral("previous")).isObject())
        state.previous = projectFromJson(root.value(QStringLiteral("previous")).toObject());
    if (root.value(QStringLiteral("warning")).isObject()) {
        const QJsonObject w = root.value(QStringLiteral("warning")).toObject();
        DeployWarning warning;
        warning.failedProject = w.value(QStringLiteral("failedProject")).toString();
        warning.sourcePath = w.value(QStringLiteral("sourcePath")).toString();
        warning.error = w.value(QStringLiteral("error")).toString();
        warning.at = QDateTime::fromString(w.value(QStringLiteral("at")).toString(),
                                           Qt::ISODateWithMs);
        state.warning = warning;
    }
    return state;
}

/*!
 * \brief Writes \a state to \a slotDir/state.json through a QSaveFile (atomic replace).
 *
 * Creates the slot directory when needed. On failure returns false and stores
 * a message in \a error when it is not null.
 */
bool saveSlotState(const QString &slotDir, const SlotState &state, QString *error)
{
    if (!QDir().mkpath(slotDir)) {
        if (error)
            *error = QStringLiteral("Cannot create directory %1").arg(slotDir);
        return false;
    }
    QSaveFile file(QDir(slotDir).filePath(QStringLiteral("state.json")));
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = file.errorString();
        return false;
    }
    file.write(QJsonDocument(toJson(state)).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        if (error)
            *error = file.errorString();
        return false;
    }
    return true;
}

} // namespace ServerHost
