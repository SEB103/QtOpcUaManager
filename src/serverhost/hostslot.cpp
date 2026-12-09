#include "hostslot.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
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
 * \brief Returns <slot>/\a name.
 */
QString slotSub(const QString &slotDir, const QString &name)
{
    return QDir(slotDir).filePath(name);
}

/*!
 * \internal
 * \brief Recursively deletes \a path if it exists; true when it is gone afterwards.
 */
bool removeTree(const QString &path)
{
    if (!QFileInfo::exists(path))
        return true;
    return QDir(path).removeRecursively() && !QFileInfo::exists(path);
}

/*!
 * \internal
 * \brief Loads, validates and (for a twin) parses the snapshot of the project in \a dir.
 *
 * On success fills \a project with the deployment metadata (name, port, twin flag);
 * the source path and timestamp are left to the caller. On failure fills \a error.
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
 */
bool isStagingChild(const QString &slotDir, const QString &dir)
{
    const QFileInfo info(dir);
    if (!info.isDir())
        return false;
    const QString parent = QFileInfo(info.absolutePath()).canonicalFilePath();
    const QString staging = QFileInfo(slotSub(slotDir, QStringLiteral("staging"))).canonicalFilePath();
    return !staging.isEmpty() && parent == staging;
}

} // namespace

/*!
 * \brief Returns the path of the current deployment's project file.
 */
QString currentProjectFile(const QString &slotDir)
{
    return QDir(slotSub(slotDir, QStringLiteral("current"))).filePath(projectFileName());
}

/*!
 * \brief Stages \a project into a fresh staging directory.
 *
 * A twin snapshot is copied next to the project file so that the saved file refers to it
 * by a relative path and the staged directory is self-contained. The saved file is reloaded
 * and validated; on any failure the staging directory is removed and the slot is untouched.
 */
StageResult stageProject(const QString &slotDir, const ServerProject::ProjectData &project,
                         const QString &sourcePath)
{
    StageResult result;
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
    result.ok = true;
    result.stagingDir = stagingDir;
    result.project = meta;
    return result;
}

/*!
 * \brief Rebuilds a stage result from \a stagingDir, which must lie directly below <slot>/staging/.
 *
 * The original source path is not known here and stays empty.
 */
StageResult loadStaged(const QString &slotDir, const QString &stagingDir)
{
    StageResult result;
    if (!isStagingChild(slotDir, stagingDir)) {
        result.error = QStringLiteral("not a staging directory of this slot: %1").arg(stagingDir);
        return result;
    }
    DeployedProject meta;
    QString error;
    if (!verifyProjectDir(stagingDir, &meta, &error)) {
        result.error = error;
        return result;
    }
    meta.deployedAt = QDateTime::currentDateTime();
    result.ok = true;
    result.stagingDir = QFileInfo(stagingDir).absoluteFilePath();
    result.project = meta;
    return result;
}

/*!
 * \brief Acquires the slot's deploy lock file, waiting up to \a timeoutMs.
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
 * \brief Swaps \a staged into current/, moving the old current/ to previous/.
 *
 * If the final rename fails, the old current/ is moved back so the slot keeps a runnable
 * deployment; the discarded previous/ cannot be restored.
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

    QDir slot(slotDir);
    const QString current = slotSub(slotDir, QStringLiteral("current"));
    const QString previous = slotSub(slotDir, QStringLiteral("previous"));

    if (!removeTree(previous))
        return fail(QStringLiteral("cannot remove %1 (files in use?)").arg(previous));
    const bool hadCurrent = QFileInfo::exists(current);
    if (hadCurrent && !slot.rename(QStringLiteral("current"), QStringLiteral("previous")))
        return fail(QStringLiteral("cannot move %1 to previous (files in use?)").arg(current));
    if (!QDir().rename(staged.stagingDir, current)) {
        if (hadCurrent)
            slot.rename(QStringLiteral("previous"), QStringLiteral("current"));
        return fail(QStringLiteral("cannot move the staged project to %1").arg(current));
    }

    SlotState state = loadSlotState(slotDir);
    state.previous = hadCurrent ? state.current : std::nullopt;
    DeployedProject now = staged.project;
    now.provenReady = false;
    now.deployedAt = QDateTime::currentDateTime();
    state.current = now;
    state.warning.reset();
    QString saveError;
    if (!saveSlotState(slotDir, state, &saveError))
        return fail(saveError);
    return true;
}

/*!
 * \brief Discards current/ and restores previous/, recording \a error as a warning.
 *
 * The failed directory is first renamed aside so that a failing restore can be undone.
 */
bool rollBackFailedDeploy(const QString &slotDir, const QString &error, QString *errorOut)
{
    const auto fail = [&](const QString &message) {
        if (errorOut)
            *errorOut = message;
        return false;
    };
    QDir slot(slotDir);
    const QString previous = slotSub(slotDir, QStringLiteral("previous"));
    const QString current = slotSub(slotDir, QStringLiteral("current"));
    const QString failed = slotSub(slotDir, QStringLiteral("current.failed"));
    if (!QFileInfo::exists(previous))
        return fail(QStringLiteral("no previous deployment to roll back to"));
    if (!removeTree(failed))
        return fail(QStringLiteral("cannot remove %1").arg(failed));

    const bool hadCurrent = QFileInfo::exists(current);
    if (hadCurrent && !slot.rename(QStringLiteral("current"), QStringLiteral("current.failed")))
        return fail(QStringLiteral("cannot move %1 aside (files in use?)").arg(current));
    if (!slot.rename(QStringLiteral("previous"), QStringLiteral("current"))) {
        if (hadCurrent)
            slot.rename(QStringLiteral("current.failed"), QStringLiteral("current"));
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
    state.current = state.previous;
    state.previous.reset();
    state.warning = warning;
    QString saveError;
    if (!saveSlotState(slotDir, state, &saveError))
        return fail(saveError);
    return true;
}

/*!
 * \brief Sets provenReady on the current deployment; false if there is none or saving fails.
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
 */
bool clearWarning(const QString &slotDir)
{
    SlotState state = loadSlotState(slotDir);
    state.warning.reset();
    QString error;
    return saveSlotState(slotDir, state, &error);
}

/*!
 * \brief Repairs the slot after an interrupted deployment.
 *
 * Staging leftovers are deleted. If current/ is missing but previous/ exists (a crash
 * between the two renames of a swap), previous/ becomes current/ and the state follows.
 */
void recoverSlot(const QString &slotDir)
{
    removeTree(slotSub(slotDir, QStringLiteral("staging")));
    QDir().mkpath(slotSub(slotDir, QStringLiteral("staging")));

    QDir slot(slotDir);
    const QString current = slotSub(slotDir, QStringLiteral("current"));
    const QString failed = slotSub(slotDir, QStringLiteral("current.failed"));
    if (QFileInfo::exists(current)) {
        removeTree(failed);
        return;
    }
    if (!QFileInfo::exists(slotSub(slotDir, QStringLiteral("previous"))))
        return;
    if (!slot.rename(QStringLiteral("previous"), QStringLiteral("current")))
        return;
    SlotState state = loadSlotState(slotDir);
    state.current = state.previous;
    state.previous.reset();
    QString error;
    saveSlotState(slotDir, state, &error);
}

} // namespace ServerHost
