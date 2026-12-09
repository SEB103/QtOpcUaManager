#include "hostslot.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QThread>
#include <QUuid>

#include "serverproject/serverprojectserializer.h"
#include "serverproject/serverprojectvalidator.h"
#include "serverproject/twinmodel.h"

namespace ServerHost {

namespace {

/*!
 * \internal
 * \brief Returns the file name of the project inside a slot subdirectory.
 */
QString projectFileName()
{
    return QStringLiteral("project.uaserver");
}

/*!
 * \internal
 * \brief Returns the file name of the deployment sidecar inside a slot subdirectory.
 */
QString sidecarFileName()
{
    return QStringLiteral("deploy.json");
}

/*!
 * \internal
 * \brief Returns <slot>/\a name.
 *
 * \param slotDir The slot directory.
 * \param name The entry name inside the slot.
 */
QString slotSub(const QString &slotDir, const QString &name)
{
    return QDir(slotDir).filePath(name);
}

/*!
 * \internal
 * \brief Recursively deletes \a path if it exists; true when it is gone afterwards.
 *
 * \param path The file or directory to delete.
 */
bool removeTree(const QString &path)
{
    if (!QFileInfo::exists(path))
        return true;
    return QDir(path).removeRecursively() && !QFileInfo::exists(path);
}

/*!
 * \internal
 * \brief Renames directory \a from to \a to, retrying briefly on failure.
 *
 * On Windows a virus scanner or indexer can hold a freshly written file open for a few
 * milliseconds, which makes the directory rename fail transiently. The retries (up to
 * about one second) ride that out; a persistent failure (a file really in use) still returns false.
 *
 * \param from The existing directory.
 * \param to The new directory path.
 */
bool renameDir(const QString &from, const QString &to)
{
    for (int attempt = 0; attempt < 20; ++attempt) {
        if (QDir().rename(from, to))
            return true;
        QThread::msleep(50);
    }
    return false;
}

/*!
 * \internal
 * \brief Renames the slot subdirectory \a from to \a to (both relative to \a slotDir).
 *
 * \param slotDir The slot directory.
 * \param from The existing subdirectory name.
 * \param to The new subdirectory name.
 */
bool renameSub(const QString &slotDir, const QString &from, const QString &to)
{
    return renameDir(QDir(slotDir).filePath(from), QDir(slotDir).filePath(to));
}

/*!
 * \internal
 * \brief Writes the deployment sidecar (name, source, port, twin flag, stage time) into \a dir.
 *
 * provenReady is deliberately not stored; it only lives in state.json.
 *
 * \param dir The slot subdirectory to write into.
 * \param p The deployment metadata.
 * \param error Receives a description on failure.
 */
bool writeSidecar(const QString &dir, const DeployedProject &p, QString *error)
{
    QSaveFile file(QDir(dir).filePath(sidecarFileName()));
    if (!file.open(QIODevice::WriteOnly)) {
        *error = QStringLiteral("cannot write %1: %2").arg(file.fileName(), file.errorString());
        return false;
    }
    const QJsonObject o{
        {QStringLiteral("name"), p.name},
        {QStringLiteral("sourcePath"), p.sourcePath},
        {QStringLiteral("port"), int(p.port)},
        {QStringLiteral("isTwin"), p.isTwin},
        {QStringLiteral("deployedAt"), p.deployedAt.toString(Qt::ISODateWithMs)},
    };
    file.write(QJsonDocument(o).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        *error = QStringLiteral("cannot commit %1: %2").arg(file.fileName(), file.errorString());
        return false;
    }
    return true;
}

/*!
 * \internal
 * \brief Reads the deployment sidecar of \a dir; false if it is missing or unreadable.
 *
 * \param dir The slot subdirectory to read from.
 * \param p Receives the deployment metadata.
 */
bool readSidecar(const QString &dir, DeployedProject *p)
{
    QFile file(QDir(dir).filePath(sidecarFileName()));
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject())
        return false;
    const QJsonObject o = doc.object();
    p->name = o.value(QStringLiteral("name")).toString();
    p->sourcePath = o.value(QStringLiteral("sourcePath")).toString();
    p->port = quint16(o.value(QStringLiteral("port")).toInt());
    p->isTwin = o.value(QStringLiteral("isTwin")).toBool();
    p->deployedAt = QDateTime::fromString(o.value(QStringLiteral("deployedAt")).toString(),
                                          Qt::ISODateWithMs);
    return !p->name.isEmpty() && p->deployedAt.isValid();
}

/*!
 * \internal
 * \brief Loads, validates and (for a twin) parses the snapshot of the project in \a dir.
 *
 * On success fills \a project with name, port and twin flag; the source path and
 * timestamp are left to the caller. On failure fills \a error.
 *
 * \param dir The directory that contains project.uaserver.
 * \param project Receives name, port and twin flag.
 * \param error Receives the load, validation or snapshot error.
 */
bool verifyProjectDir(const QString &dir, DeployedProject *project, QString *error)
{
    const auto loaded = ServerProject::Serializer::load(QDir(dir).filePath(projectFileName()));
    if (!loaded.ok) {
        *error = loaded.errorString;
        return false;
    }
    const auto validation = ServerProject::Validator::validate(loaded.data);
    if (!validation.ok) {
        *error = validation.errors.join(QStringLiteral("; "));
        return false;
    }
    if (loaded.data.isTwin()) {
        Twin::TwinModel model;
        QString modelError;
        if (!Twin::loadModel(loaded.data.twin.snapshotPath, &model, &modelError)) {
            *error = modelError;
            return false;
        }
    }
    project->name = loaded.data.displayName;
    project->port = loaded.data.server.endpoint.port;
    project->isTwin = loaded.data.isTwin();
    return true;
}

/*!
 * \internal
 * \brief Returns true when \a dir is a direct child of <slot>/staging/.
 *
 * \a dir is cleaned first, so a trailing slash or "." and ".." segments cannot
 * escape the staging directory.
 *
 * \param slotDir The slot directory.
 * \param dir The directory to check.
 */
bool isStagingChild(const QString &slotDir, const QString &dir)
{
    const QFileInfo info(QDir::cleanPath(QFileInfo(dir).absoluteFilePath()));
    if (!info.isDir())
        return false;
    const QString parent = QFileInfo(info.absolutePath()).canonicalFilePath();
    const QString staging = QFileInfo(slotSub(slotDir, QStringLiteral("staging"))).canonicalFilePath();
    return !staging.isEmpty() && parent == staging;
}

/*!
 * \internal
 * \brief Describes the deployment stored in slot subdirectory \a dir, or nullopt if \a dir is absent or unusable.
 *
 * The sidecar is authoritative. Without one (a slot written by an older build) the
 * project file itself provides name, port and twin flag, with the file time as stage time.
 * provenReady is carried over from \a known when an entry with the same name, source
 * and stage time exists there; otherwise it is false.
 *
 * \param dir The slot subdirectory (current/ or previous/).
 * \param known The previously recorded slot state.
 */
std::optional<DeployedProject> describeDir(const QString &dir, const SlotState &known)
{
    if (!QFileInfo(dir).isDir())
        return std::nullopt;
    DeployedProject p;
    if (!readSidecar(dir, &p)) {
        QString error;
        if (!verifyProjectDir(dir, &p, &error))
            return std::nullopt;
        p.deployedAt = QFileInfo(QDir(dir).filePath(projectFileName())).lastModified();
    }
    const auto same = [&](const std::optional<DeployedProject> &k) {
        return k && k->name == p.name && k->sourcePath == p.sourcePath
               && k->deployedAt == p.deployedAt;
    };
    p.provenReady = (same(known.current) && known.current->provenReady)
                    || (same(known.previous) && known.previous->provenReady);
    return p;
}

/*!
 * \internal
 * \brief Compares two optional deployments field by field.
 *
 * \param a The first deployment.
 * \param b The second deployment.
 */
bool sameEntry(const std::optional<DeployedProject> &a, const std::optional<DeployedProject> &b)
{
    if (a.has_value() != b.has_value())
        return false;
    if (!a)
        return true;
    return a->name == b->name && a->sourcePath == b->sourcePath && a->deployedAt == b->deployedAt
           && a->port == b->port && a->isTwin == b->isTwin && a->provenReady == b->provenReady;
}

} // namespace

/*!
 * \brief Returns the path of the current deployment's project file.
 *
 * \param slotDir The slot directory.
 */
QString currentProjectFile(const QString &slotDir)
{
    return QDir(slotSub(slotDir, QStringLiteral("current"))).filePath(projectFileName());
}

/*!
 * \brief Stages \a project into a fresh staging directory.
 *
 * A twin snapshot is copied next to the project file so that the saved file refers to it
 * by a relative path and the staged directory is self-contained. The directory also gets a
 * deploy.json sidecar (name, source, port, twin flag, stage time) so that it stays
 * self-describing when it later becomes current/ or previous/. The saved file is reloaded
 * and validated; on any failure the staging directory is removed and the slot is untouched.
 *
 * \param slotDir The slot directory.
 * \param project The project to stage.
 * \param sourcePath Where the project was deployed from; recorded for warnings.
 */
StageResult stageProject(const QString &slotDir, const ServerProject::ProjectData &project,
                         const QString &sourcePath)
{
    StageResult result;
    if (project.isTwin()) {
        const QString name = QFileInfo(project.twin.snapshotPath).fileName();
        if (name.compare(projectFileName(), Qt::CaseInsensitive) == 0
            || name.compare(sidecarFileName(), Qt::CaseInsensitive) == 0) {
            result.error = QStringLiteral("the twin snapshot must not be named %1").arg(name);
            return result;
        }
    }

    const QString stagingDir = slotSub(slotDir, QStringLiteral("staging/")
                                                    + QUuid::createUuid().toString(QUuid::WithoutBraces));
    if (!QDir().mkpath(stagingDir)) {
        result.error = QStringLiteral("cannot create staging directory %1").arg(stagingDir);
        return result;
    }

    const auto fail = [&](const QString &error) {
        removeTree(stagingDir);
        result.ok = false;
        result.stagingDir.clear();
        result.error = error;
        return result;
    };

    ServerProject::ProjectData staged = project;
    if (staged.isTwin()) {
        const QFileInfo snapshot(staged.twin.snapshotPath);
        if (!snapshot.isFile())
            return fail(QStringLiteral("twin snapshot not found: %1").arg(staged.twin.snapshotPath));
        const QString copy = QDir(stagingDir).filePath(snapshot.fileName());
        if (!QFile::copy(snapshot.absoluteFilePath(), copy))
            return fail(QStringLiteral("cannot copy twin snapshot to %1").arg(copy));
        staged.twin.snapshotPath = copy;
    }

    const auto saved = ServerProject::Serializer::save(
        QDir(stagingDir).filePath(projectFileName()), staged);
    if (!saved.ok)
        return fail(saved.errorString);

    DeployedProject meta;
    QString error;
    if (!verifyProjectDir(stagingDir, &meta, &error))
        return fail(error.isEmpty() ? QStringLiteral("project verification failed") : error);

    meta.sourcePath = sourcePath;
    meta.deployedAt = QDateTime::currentDateTime();
    if (!writeSidecar(stagingDir, meta, &error))
        return fail(error);
    result.ok = true;
    result.stagingDir = stagingDir;
    result.project = meta;
    return result;
}

/*!
 * \brief Rebuilds a stage result from \a stagingDir, which must lie directly below <slot>/staging/.
 *
 * The deployment metadata comes from the deploy.json sidecar written by stageProject();
 * a directory without a readable sidecar is rejected.
 *
 * \param slotDir The slot directory.
 * \param stagingDir A staged directory; a trailing slash is accepted.
 */
StageResult loadStaged(const QString &slotDir, const QString &stagingDir)
{
    StageResult result;
    if (!isStagingChild(slotDir, stagingDir)) {
        result.error = QStringLiteral("not a staging directory of this slot: %1").arg(stagingDir);
        return result;
    }
    const QString dir = QDir::cleanPath(QFileInfo(stagingDir).absoluteFilePath());
    DeployedProject meta;
    if (!readSidecar(dir, &meta)) {
        result.error = QStringLiteral("missing or unreadable %1 in %2").arg(sidecarFileName(), dir);
        return result;
    }
    DeployedProject verified;
    QString error;
    if (!verifyProjectDir(dir, &verified, &error)) {
        result.error = error;
        return result;
    }
    result.ok = true;
    result.stagingDir = dir;
    result.project = meta;
    return result;
}

/*!
 * \brief Acquires the slot's deploy lock file, waiting up to \a timeoutMs.
 *
 * \param slotDir The slot directory; created if missing.
 * \param timeoutMs Maximum time to wait for the lock in milliseconds.
 */
std::unique_ptr<QLockFile> lockDeploy(const QString &slotDir, int timeoutMs)
{
    QDir().mkpath(slotDir);
    auto lock = std::make_unique<QLockFile>(slotSub(slotDir, QStringLiteral("deploy.lock")));
    lock->setStaleLockTime(60000);
    if (!lock->tryLock(timeoutMs))
        return nullptr;
    return lock;
}

/*!
 * \brief Returns the path of the slot's host.lock.
 *
 * \param slotDir The slot directory.
 */
QString hostLockPath(const QString &slotDir)
{
    return slotSub(slotDir, QStringLiteral("host.lock"));
}

/*!
 * \brief Returns true while a live host process holds the host.lock of \a slotDir.
 *
 * Probes the lock with a zero timeout and releases it at once when it could be taken. A lock
 * left by a dead process is broken by QLockFile and counts as free. Callers that commit into
 * the slot hold the deploy lock while asking, and the host repairs the slot only under the
 * same deploy lock, so a host that starts right after the answer waits for their commit.
 *
 * \param slotDir The slot directory.
 */
bool hostOwnsSlot(const QString &slotDir)
{
    // A running host keeps the file; without it nobody owns the slot.
    if (!QFileInfo::exists(hostLockPath(slotDir)))
        return false;
    QLockFile probe(hostLockPath(slotDir));
    if (!probe.tryLock(0))
        return true; // held by a live process (or unusable): do not commit behind its back
    probe.unlock();
    return false;
}

/*!
 * \brief Swaps \a staged into current/, moving the old current/ to previous/.
 *
 * The old previous/ is first renamed to previous.old and only deleted once the swap and
 * the state save succeeded, so every failing rename can be undone in reverse order.
 * If saving state.json fails after the swap the function returns false although the
 * directories are swapped; the next recoverSlot() re-derives the state from the directories.
 *
 * \param slotDir The slot directory.
 * \param staged A result of stageProject() or loadStaged().
 * \param error Receives a description on failure; may be null.
 */
bool commitStaged(const QString &slotDir, const StageResult &staged, QString *error)
{
    const auto fail = [&](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    if (!staged.ok || !isStagingChild(slotDir, staged.stagingDir))
        return fail(QStringLiteral("invalid staged deployment"));

    const QString current = slotSub(slotDir, QStringLiteral("current"));
    const QString previous = slotSub(slotDir, QStringLiteral("previous"));
    const QString previousOld = slotSub(slotDir, QStringLiteral("previous.old"));
    const QString stagingDir = QDir::cleanPath(QFileInfo(staged.stagingDir).absoluteFilePath());

    if (!removeTree(previousOld))
        return fail(QStringLiteral("cannot remove stale %1").arg(previousOld));
    const bool hadPrevious = QFileInfo::exists(previous);
    if (hadPrevious && !renameSub(slotDir, QStringLiteral("previous"), QStringLiteral("previous.old")))
        return fail(QStringLiteral("cannot move %1 aside (files in use?)").arg(previous));
    const auto undoPrevious = [&] {
        if (hadPrevious)
            renameSub(slotDir, QStringLiteral("previous.old"), QStringLiteral("previous"));
    };

    const bool hadCurrent = QFileInfo::exists(current);
    if (hadCurrent && !renameSub(slotDir, QStringLiteral("current"), QStringLiteral("previous"))) {
        undoPrevious();
        return fail(QStringLiteral("cannot move %1 to previous (files in use?)").arg(current));
    }
    if (!renameDir(stagingDir, current)) {
        if (hadCurrent)
            renameSub(slotDir, QStringLiteral("previous"), QStringLiteral("current"));
        undoPrevious();
        return fail(QStringLiteral("cannot move the staged project to %1").arg(current));
    }

    SlotState state = loadSlotState(slotDir);
    SlotState next;
    next.current = describeDir(current, state);
    if (next.current)
        next.current->provenReady = false;
    else
        next.current = staged.project;
    next.previous = describeDir(previous, state);
    QString saveError;
    if (!saveSlotState(slotDir, next, &saveError))
        return fail(QStringLiteral("deployment swapped but state.json not saved: %1").arg(saveError));
    removeTree(previousOld); // best effort; recoverSlot() clears leftovers
    return true;
}

/*!
 * \brief Commits \a staged and treats a swap whose state save failed as committed.
 *
 * commitStaged() can return false after the directories were already swapped (state.json
 * not saved). In that case recoverSlot() re-derives the state from the directories, and the
 * deployment counts as committed when current/ now carries the staged project's name, source
 * and stage time. Otherwise \a error keeps the commit failure.
 *
 * \param slotDir The slot directory.
 * \param staged A result of stageProject() or loadStaged().
 * \param error Receives the commit failure when false is returned; may be null.
 */
bool commitStagedOrRecover(const QString &slotDir, const StageResult &staged, QString *error)
{
    QString commitError;
    if (commitStaged(slotDir, staged, &commitError))
        return true;
    recoverSlot(slotDir);
    const SlotState state = loadSlotState(slotDir);
    const bool committed = staged.ok && state.current && state.current->name == staged.project.name
                           && state.current->sourcePath == staged.project.sourcePath
                           && state.current->deployedAt == staged.project.deployedAt;
    if (!committed && error)
        *error = commitError;
    return committed;
}

/*!
 * \brief Deletes the staging directory of \a staged, for a deploy the host did not take over.
 *
 * Nothing is deleted unless the directory is a direct child of <slot>/staging/.
 *
 * \param slotDir The slot directory the project was staged into.
 * \param staged The stage result.
 */
void discardStaged(const QString &slotDir, const StageResult &staged)
{
    if (!staged.stagingDir.isEmpty() && isStagingChild(slotDir, staged.stagingDir))
        removeTree(QDir::cleanPath(QFileInfo(staged.stagingDir).absoluteFilePath()));
}

/*!
 * \brief Discards current/ and restores previous/, recording \a error as a warning.
 *
 * The failed directory is first renamed to current.failed so that a failing restore can
 * be undone; recoverSlot() handles a leftover current.failed.
 *
 * \param slotDir The slot directory.
 * \param error The failure description stored in the warning.
 * \param errorOut Receives a description if the rollback itself fails; may be null.
 */
bool rollBackFailedDeploy(const QString &slotDir, const QString &error, QString *errorOut)
{
    const auto fail = [&](const QString &message) {
        if (errorOut)
            *errorOut = message;
        return false;
    };
    const QString previous = slotSub(slotDir, QStringLiteral("previous"));
    const QString current = slotSub(slotDir, QStringLiteral("current"));
    const QString failed = slotSub(slotDir, QStringLiteral("current.failed"));
    if (!QFileInfo::exists(previous))
        return fail(QStringLiteral("no previous deployment to roll back to"));
    if (!removeTree(failed))
        return fail(QStringLiteral("cannot remove %1").arg(failed));

    const bool hadCurrent = QFileInfo::exists(current);
    if (hadCurrent && !renameSub(slotDir, QStringLiteral("current"), QStringLiteral("current.failed")))
        return fail(QStringLiteral("cannot move %1 aside (files in use?)").arg(current));
    if (!renameSub(slotDir, QStringLiteral("previous"), QStringLiteral("current"))) {
        if (hadCurrent)
            renameSub(slotDir, QStringLiteral("current.failed"), QStringLiteral("current"));
        return fail(QStringLiteral("cannot restore the previous deployment"));
    }
    removeTree(failed); // best effort; recoverSlot() clears leftovers

    SlotState state = loadSlotState(slotDir);
    DeployWarning warning;
    if (state.current) {
        warning.failedProject = state.current->name;
        warning.sourcePath = state.current->sourcePath;
    }
    warning.error = error;
    warning.at = QDateTime::currentDateTime();
    SlotState next;
    next.current = describeDir(current, state);
    if (!next.current)
        next.current = state.previous;
    next.warning = warning;
    QString saveError;
    if (!saveSlotState(slotDir, next, &saveError))
        return fail(saveError);
    return true;
}

/*!
 * \brief Sets provenReady on the current deployment; false if there is none or saving fails.
 *
 * \param slotDir The slot directory.
 */
bool markProvenReady(const QString &slotDir)
{
    SlotState state = loadSlotState(slotDir);
    if (!state.current)
        return false;
    state.current->provenReady = true;
    QString error;
    return saveSlotState(slotDir, state, &error);
}

/*!
 * \brief Clears the stored deploy warning.
 *
 * \param slotDir The slot directory.
 */
bool clearWarning(const QString &slotDir)
{
    SlotState state = loadSlotState(slotDir);
    state.warning.reset();
    QString error;
    return saveSlotState(slotDir, state, &error);
}

/*!
 * \brief Repairs the slot after an interrupted deployment or rollback.
 *
 * Staging leftovers are deleted. A missing current/ is rebuilt from previous/ (or from
 * current.failed when there is nothing else); previous.old is dropped when previous/ exists
 * and restored as previous/ otherwise; a leftover current.failed is deleted. Afterwards the
 * current and previous entries of state.json are re-derived from the sidecars of current/ and
 * previous/ (an absent directory means an absent entry); provenReady survives only for an
 * entry whose name, source and stage time are unchanged. The warning is kept. state.json is
 * only written when something changed.
 *
 * \param slotDir The slot directory.
 * \param error Receives a description if a repair step or the save failed; may be null.
 * \return true if the slot is consistent afterwards.
 */
bool recoverSlot(const QString &slotDir, QString *error)
{
    bool ok = true;
    const auto note = [&](const QString &message) {
        ok = false;
        if (error && error->isEmpty())
            *error = message;
    };

    if (!removeTree(slotSub(slotDir, QStringLiteral("staging"))))
        note(QStringLiteral("cannot clear the staging directory"));
    QDir().mkpath(slotSub(slotDir, QStringLiteral("staging")));

    const QString current = slotSub(slotDir, QStringLiteral("current"));
    const QString previous = slotSub(slotDir, QStringLiteral("previous"));
    const QString previousOld = slotSub(slotDir, QStringLiteral("previous.old"));
    const QString failed = slotSub(slotDir, QStringLiteral("current.failed"));

    if (!QFileInfo::exists(current)) {
        if (QFileInfo::exists(previous)) {
            if (!renameSub(slotDir, QStringLiteral("previous"), QStringLiteral("current")))
                note(QStringLiteral("cannot promote previous to current"));
        } else if (QFileInfo::exists(failed)) {
            if (!renameSub(slotDir, QStringLiteral("current.failed"), QStringLiteral("current")))
                note(QStringLiteral("cannot restore current.failed"));
        }
    }
    if (QFileInfo::exists(previous)) {
        if (!removeTree(previousOld))
            note(QStringLiteral("cannot remove previous.old"));
    } else if (QFileInfo::exists(previousOld) && QFileInfo::exists(current)) {
        if (!renameSub(slotDir, QStringLiteral("previous.old"), QStringLiteral("previous")))
            note(QStringLiteral("cannot restore previous.old"));
    }
    if (QFileInfo::exists(current) && !removeTree(failed))
        note(QStringLiteral("cannot remove current.failed"));

    const SlotState state = loadSlotState(slotDir);
    SlotState next = state;
    next.current = describeDir(current, state);
    next.previous = describeDir(previous, state);
    if (!sameEntry(state.current, next.current) || !sameEntry(state.previous, next.previous)) {
        QString saveError;
        if (!saveSlotState(slotDir, next, &saveError))
            note(saveError);
    }
    return ok;
}

} // namespace ServerHost
