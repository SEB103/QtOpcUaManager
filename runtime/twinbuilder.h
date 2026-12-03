#ifndef TWINBUILDER_H
#define TWINBUILDER_H

#include <QHash>
#include <QMap>
#include <QString>
#include <QStringList>

#include <deque>

#include <open62541/server.h>

#include "serverproject/twinmodel.h"
#include "serverproject/twinstructure.h"

/** What a built twin serves and where it differs from its source. */
struct TwinReport
{
    /** Captured nodes built. */
    int nodes = 0;
    /** Structure types served whole: name -> "verified" or "unverified". */
    QMap<QString, QString> wholeTypes;
    /** Structure types served by field only: name -> reason. */
    QMap<QString, QString> byFieldTypes;
    /** Differences from the source server that the twin accepts. */
    QStringList simplifications;
    /** Whether the snapshot was complete. */
    bool snapshotComplete = false;
    /** Completeness reasons of the snapshot. */
    QStringList incompleteReasons;
};

/**
 * Builds the address space of a static twin from a snapshot model and serves
 * its values: every variable reads and writes an in-memory value; structure
 * variables of a whole-readable type are encoded from (and decoded into) their
 * members. Must outlive the server.
 */
class TwinRuntime
{
public:
    /** Applies the source's application URI, limits and BuildInfo to \a config. */
    static UA_StatusCode configure(UA_ServerConfig *config, const Twin::TwinModel &model);

    /** Builds \a model into \a server; fills \a report or returns false with \a error. */
    bool build(UA_Server *server, const Twin::TwinModel &model, TwinReport *report,
               QString *error);

    /** Applies the captured ServerCapabilities to \a server; call after UA_Server_run_startup(). */
    void applyCapabilities(UA_Server *server) const;

    /** Returns the report as lines for the runtime's stdout ("TWIN ..."). */
    static QStringList reportLines(const TwinReport &report);

    /** One served variable and, for structures, how it maps to its members. */
    struct Variable
    {
        UA_Variant value;                 //!< Current value (not used for whole structures).
        QString builtIn;                  //!< Built-in type of the value as a structure member.
        int valueRank = -1;               //!< ValueRank of the variable.
        QString structTypeId;             //!< Structure DataType, empty for other variables.
        bool whole = false;               //!< Served as one ExtensionObject.
        QList<Variable *> members;        //!< Members in layout order (whole structures).
        QList<Variable *> elements;       //!< Element variables (arrays of structures).
        TwinRuntime *runtime = nullptr;   //!< Owner, for the layouts.
    };

    ~TwinRuntime();

    /** Returns the body of the whole structure \a variable; \a ok false when a member is unusable. */
    QByteArray encodeStructure(const Variable *variable, bool *ok) const;
    /** Stores the members of \a variable from \a body; false when the body does not fit. */
    bool decodeStructure(Variable *variable, const QByteArray &body);
    /** Returns whether build() has finished; before that the data source serves no structures. */
    bool isReady() const { return m_ready; }

    /** Returns the encoding NodeId text of the structure type \a typeId. */
    QString encodingOf(const QString &typeId) const { return m_layouts.value(typeId).encodingId; }

private:
    QVariantList fieldValues(const Variable *variable, bool *ok) const;
    bool assignFields(Variable *variable, const QVariantList &values);

    QHash<QString, Twin::Layout> m_layouts; //!< Structure layouts by DataType.
    QMap<QString, quint32> m_capabilities;  //!< ServerCapabilities of the source.
    std::deque<Variable> m_variables;       //!< Served variables (stable addresses).
    bool m_ready = false;                   //!< build() finished; members are linked.
};

#endif // TWINBUILDER_H
