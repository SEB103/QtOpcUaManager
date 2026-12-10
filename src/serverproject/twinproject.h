#ifndef TWINPROJECT_H
#define TWINPROJECT_H

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include "serverprojectdata.h"
#include "twinmodel.h"
#include "twinstructure.h"

namespace Twin {

/** Returns a twin project serving \a snapshotPath (absolute) of \a model on \a port; anonymous login. */
ServerProject::ProjectData makeTwinProject(const QString &snapshotPath, const TwinModel &model,
                                           quint16 port);

/** Returns the differences from the source that every twin of \a model has. */
QStringList knownSimplifications(const TwinModel &model);

/**
 * Returns how sure \a layout is: "verified", "verified, N value(s) changed
 * while capturing" or "unverified".
 */
QString verificationText(const Layout &layout);

/**
 * Returns what a twin of \a model serves: nodes, structure types served whole
 * (with verificationText()) and by field (with the reason), completeness
 * and the simplifications.
 */
QJsonObject twinReport(const TwinModel &model, const QHash<QString, Layout> &layouts);

} // namespace Twin

#endif // TWINPROJECT_H
