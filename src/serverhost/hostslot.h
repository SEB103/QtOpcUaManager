#ifndef HOSTSLOT_H
#define HOSTSLOT_H

#include <QLockFile>
#include <QString>

#include <memory>

#include "hoststate.h"
#include "serverproject/serverprojectdata.h"

namespace ServerHost {

/** Outcome of staging a project: the staging directory plus the deployment metadata. */
struct StageResult
{
    bool ok = false;
    QString stagingDir;
    QString error;
    DeployedProject project;
};

/** Returns <slot>/current/project.uaserver. */
QString currentProjectFile(const QString &slotDir);

/** Validates \a project and copies it (and a twin snapshot) into a new <slot>/staging/<uuid>/ directory; the slot is untouched on failure. */
StageResult stageProject(const QString &slotDir, const ServerProject::ProjectData &project,
                         const QString &sourcePath);

/** Rebuilds a StageResult from an already staged directory; !ok if it is outside <slot>/staging/ or does not load. */
StageResult loadStaged(const QString &slotDir, const QString &stagingDir);

/** Takes the per-slot deploy lock; returns null if it was not acquired within \a timeoutMs. */
std::unique_ptr<QLockFile> lockDeploy(const QString &slotDir, int timeoutMs);

/** Makes \a staged the current deployment and the old current the previous one; the runtime must not hold files open. */
bool commitStaged(const QString &slotDir, const StageResult &staged, QString *error);

/** Discards the failed current deployment, restores previous as current and records a warning with \a error. */
bool rollBackFailedDeploy(const QString &slotDir, const QString &error, QString *errorOut);

/** Marks the current deployment as having reported READY. */
bool markProvenReady(const QString &slotDir);

/** Removes the recorded deploy warning. */
bool clearWarning(const QString &slotDir);

/** Deletes stale staging directories and repairs an interrupted current/previous swap. */
void recoverSlot(const QString &slotDir);

} // namespace ServerHost

#endif // HOSTSLOT_H
