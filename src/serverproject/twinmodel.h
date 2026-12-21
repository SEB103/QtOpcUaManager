#ifndef TWINMODEL_H
#define TWINMODEL_H

#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVariant>

#include <utility>

/** The address space of a static twin, read from a snapshot file (Qt Core only). */
namespace Twin {

/** One node of the twin: a captured node or an ancestor of the snapshot root. */
struct TwinNode
{
    /** NodeId in Qt's string format, e.g. "ns=4;s=|var|PLC.App.X". */
    QString nodeId;
    /** Parent NodeId; empty for the snapshot root (and the first ancestor). */
    QString parentNodeId;
    /** Further parents that reference the node hierarchically. */
    QStringList additionalParentIds;
    /** BrowseName text. */
    QString browseName;
    /** Namespace index of the BrowseName. */
    quint16 browseNameNamespace = 0;
    /** DisplayName text. */
    QString displayName;
    /** NodeClass as its OPC UA value (1 Object, 2 Variable). */
    int nodeClass = 0;
    /** Reference type from the parent; empty when not captured. */
    QString referenceTypeId;
    /** TypeDefinition; empty when not captured. */
    QString typeDefinitionId;
    /** Position in the parent's Browse result; -1 when not captured. */
    int browseIndex = -1;
    /** Whether the node limit dropped children of this node. */
    bool childrenTruncated = false;
    /** Whether the node was browsed (not failed, skipped or cut by a limit). */
    bool browseComplete = true;
    /** DataType of a variable. */
    QString dataTypeId;
    /** Built-in base type of the DataType, e.g. "Int16", "String", "Structure"; empty when unknown. */
    QString builtInBase;
    /** ValueRank of a variable. */
    int valueRank = -1;
    /** ArrayDimensions of a variable. */
    QList<quint32> arrayDimensions;
    /** AccessLevel bit mask. */
    quint8 accessLevel = 1;
    /** UserAccessLevel bit mask. */
    quint8 userAccessLevel = 1;
    /** Whether a value was captured. */
    bool hasValue = false;
    /** Captured value (see valueFromJson()). */
    QVariant value;
    /** Attribute and Browse errors the snapshot's diagnostics list for the node. */
    QStringList attributeErrors;
    /** Built-in type of the captured value as received, e.g. "Int16"; "ExtensionObject" for bodies. */
    QString variantType;
};

/** A DataType used by captured variables, as the snapshot's \c dataTypes lists it. */
struct DataTypeInfo
{
    /** NodeId of the DataType. */
    QString nodeId;
    /** Name of the DataType. */
    QString name;
    /** Built-in base type, e.g. "Int32" or "Structure". */
    QString builtInBase;
    /** Supertype chain, nearest first. */
    QStringList superTypes;
    /** Variable whose value was read as the structure probe; empty when none. */
    QString probeNodeId;
    /** Encoding id of the probe's ExtensionObject; empty when none. */
    QString probeEncodingId;

    /** Returns whether the DataType is an enumeration (its chain reaches Enumeration, i=29). */
    bool isEnumeration() const;
};

/** One entry of the snapshot's type catalog. */
struct TypeEntry
{
    QString nodeId;              /**< NodeId of the type. */
    int nodeClass = 0;           /**< 8 ObjectType, 16 VariableType, 32 ReferenceType, 64 DataType. */
    QString browseName;          /**< BrowseName text. */
    quint16 browseNameNamespace = 0; /**< Namespace index of the BrowseName. */
    QString displayName;         /**< DisplayName text. */
    QString superTypeId;         /**< Supertype; empty when unknown. */
    bool isAbstract = false;     /**< IsAbstract attribute. */
    QString inverseName;         /**< InverseName of a ReferenceType. */
    bool symmetric = false;      /**< Symmetric attribute of a ReferenceType. */
    QString binaryEncodingId;    /**< Default Binary encoding of a DataType. */
    bool hasDefinition = false;  /**< Whether the server published a DataTypeDefinition. */
    QJsonObject definition;      /**< The published DataTypeDefinition as JSON; empty when none. */
};

/** The twin's view of a snapshot. */
struct TwinModel
{
    /** NamespaceArray of the source server; index i is namespace i. */
    QStringList namespaceUris;
    /** NodeId of the snapshot root. */
    QString rootNodeId;
    /** Browse path of the root as the snapshot's scope records it; empty when not recorded. */
    QString rootBrowsePath;
    /** Time the snapshot was taken; invalid when not recorded. */
    QDateTime created;
    /** The snapshot's \c completion member. */
    QJsonObject completion;
    /** Captured nodes, parents before children. */
    QList<TwinNode> nodes;
    /** Ancestors of the root, the Objects child first; the root's own entry last. */
    QList<TwinNode> ancestors;
    /** Described types outside namespace 0. */
    QList<TypeEntry> catalog;
    /** DataTypes used by the variables, by NodeId. */
    QHash<QString, DataTypeInfo> dataTypes;
    /** OperationLimits of the source server, by BrowseName. */
    QMap<QString, quint32> operationLimits;
    /** ServerCapabilities limits of the source server, by BrowseName. */
    QMap<QString, quint32> serverCapabilities;
    /** The snapshot's \c server object (BuildInfo, endpoint, authentication). */
    QJsonObject server;
    /** Whether the snapshot was complete. */
    bool complete = false;
    /** Completeness reasons of the snapshot. */
    QStringList reasons;
    /** Whether values were captured. */
    bool includeValues = false;
    /** Whether the snapshot carries browse order, ancestors or a type catalog. */
    bool hasTwinFacts = false;
    /** Types the snapshot names but could not describe (type catalog incomplete). */
    int typeCatalogMissing = 0;
    /** Whether the snapshot says which type dictionaries the server has. */
    bool hasTypeDictionaries = false;
    /** Nodes of the type dictionaries, parents before children; not part of nodes. */
    QList<TwinNode> dictionaryNodes;
    /** HasDescription references: encoding and the description node it names. */
    QList<std::pair<QString, QString>> descriptions;
    /** Nodes or references of the type dictionaries that could not be read. */
    int typeDictionaryErrors = 0;

    /** Returns the number of type dictionaries. */
    int dictionaryCount() const;
    /** Returns the number of type descriptions in the dictionaries. */
    int descriptionCount() const;

    /** Returns the index of \a nodeId in nodes, or -1. */
    qsizetype indexOf(const QString &nodeId) const;
    /** Returns the indices of the nodes whose parent is \a nodeId. */
    QList<qsizetype> childrenOf(const QString &nodeId) const;
    /**
     * Returns the children of \a nodeId in the server's browse order; children
     * without a browse index follow in the order of nodes.
     */
    QList<qsizetype> orderedChildren(const QString &nodeId) const;
    /** Returns whether every child of \a nodeId carries a browse index. */
    bool hasBrowseOrder(const QString &nodeId) const;

    /** Node id -> index, filled by parseModel(). */
    QHash<QString, qsizetype> index;
    /** Parent node id -> child indices, filled by parseModel(). */
    QHash<QString, QList<qsizetype>> children;
};

/** Reads the snapshot \a snapshotPath into \a model; on failure returns false with \a error. */
bool loadModel(const QString &snapshotPath, TwinModel *model, QString *error);

/** Builds \a model from the snapshot \a document; on failure returns false with \a error. */
bool parseModel(const QJsonObject &document, TwinModel *model, QString *error);

/**
 * Returns the value of the snapshot JSON \a data received as \a variantType.
 * Integers are qint64/quint64, floating values double, ByteString QByteArray,
 * ExtensionObject a QVariantMap {encodingTypeId, body (QByteArray)}, arrays
 * QVariantList, multi-dimensional arrays a QVariantMap {dimensions, elements}.
 */
QVariant valueFromJson(const QJsonValue &data, const QString &variantType);

} // namespace Twin

#endif // TWINMODEL_H
