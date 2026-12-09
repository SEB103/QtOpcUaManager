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

/** Rebuilds a StageResult from a staged directory using its deploy.json sidecar; !ok if it is not a direct child of <slot>/staging/, lacks the sidecar or does not load. */
StageResult loadStaged(const QString &slotDir, const QString &stagingDir);

/** Takes the per-slot deploy lock; returns null if it was not acquired within \a timeoutMs. */
std::unique_ptr<QLockFile> lockDeploy(const QString &slotDir, int timeoutMs);

/** Returns <slot>/host.lock, the lock file a running host holds for its whole lifetime. */
QString hostLockPath(const QString &slotDir);

/** Returns true while a live host process holds the host.lock of \a slotDir; such a slot must not be committed offline. */
bool hostOwnsSlot(const QString &slotDir);

/** Makes \a staged the current deployment and the old current the previous one; the runtime must not hold files open. */
bool commitStaged(const QString &slotDir, const StageResult &staged, QString *error);

/** commitStaged(), and on failure recoverSlot(): true if current/ then holds the staged project (same name, source and stage time). */
bool commitStagedOrRecover(const QString &slotDir, const StageResult &staged, QString *error);

/** Deletes the staging directory of \a staged (only below <slot>/staging/), for a deploy the host never took over. */
void discardStaged(const QString &slotDir, const StageResult &staged);

/** Discards the failed current deployment, restores previous as current and records a warning with \a error. */
bool rollBackFailedDeploy(const QString &slotDir, const QString &error, QString *errorOut);

/** Marks the current deployment as having reported READY. */
bool markProvenReady(const QString &slotDir);

/** Removes the recorded deploy warning. */
bool clearWarning(const QString &slotDir);

/** Deletes staging leftovers, repairs an interrupted swap or rollback and re-derives state.json from the slot directories; false if a repair step or the save failed (details in \a error). */
bool recoverSlot(const QString &slotDir, QString *error = nullptr);

} // namespace ServerHost

#endif // HOSTSLOT_H
