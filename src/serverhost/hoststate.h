#ifndef HOSTSTATE_H
#define HOSTSTATE_H

#include <QDateTime>
#include <QJsonObject>
#include <QString>
#include <QtGlobal>

#include <optional>

namespace ServerHost {

/** A project deployed into the host slot. */
struct DeployedProject
{
    QString name;
    QString sourcePath;
    QDateTime deployedAt;
    quint16 port = 0;
    bool isTwin = false;
    bool provenReady = false; /**< Set once the runtime reported READY for this deployment. */
};

/** Describes the last deployment that failed and was rolled back. */
struct DeployWarning
{
    QString failedProject;
    QString sourcePath;
    QString error;
    QDateTime at;
};

/** Persistent content of the host slot: current and previous deployment plus a warning. */
struct SlotState
{
    std::optional<DeployedProject> current;
    std::optional<DeployedProject> previous;
    std::optional<DeployWarning> warning;
};

/** Reads state.json from the slot directory; a missing or unreadable file yields an empty state. */
SlotState loadSlotState(const QString &slotDir);

/** Atomically writes state.json into the slot directory; fills \a error on failure. */
bool saveSlotState(const QString &slotDir, const SlotState &state, QString *error);

/** Serialises the state; absent members are omitted. */
QJsonObject toJson(const SlotState &state);

} // namespace ServerHost

#endif // HOSTSTATE_H
