#include "agenttools.h"

#include "livesource.h"
#include "mcpserver.h"
#include "snapshotsource.h"
#include "core/apppaths.h"
#include "core/iprange.h"
#include "core/networkscanner.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QTimer>

Q_LOGGING_CATEGORY(lcAgent, "opcua.agent")

namespace Agent {

namespace {

/*!
 * \internal
 * \brief Most nodes one read call may name (hard cap).
 */
constexpr int kMaxReadNodes = 100;

/*!
 * \internal
 * \brief Deepest browse one call may ask for (hard cap).
 */
constexpr int kMaxBrowseDepth = 3;

/*!
 * \internal
 * \brief Most entries one browse answer may hold (hard cap).
 */
constexpr int kMaxBrowseLimit = 5000;

/*!
 * \internal
 * \brief Most matches one find answer may hold (hard cap).
 */
constexpr int kMaxFindLimit = 2000;

/*!
 * \internal
 * \brief Most address/port pairs one discover call may probe (hard cap).
 */
constexpr qsizetype kMaxDiscoveryTargets = 4096;

/*!
 * \internal
 * \brief How often a running discover call reports progress and checks for a cancel.
 */
constexpr int kDiscoveryPollMs = 100;

/*!
 * \internal
 * \brief A limit with its default (overridable per profile) and hard cap.
 */
struct Limit
{
    const char *key;  //!< Name in the profile's \c limits object.
    int defaultValue; //!< Value when the profile sets none.
    int hardCap;      //!< Value no profile can lift.
};

/*!
 * \internal
 * \brief Nodes one find call may browse on a live server.
 */
constexpr Limit kFindBudget{"findBudget", 20000, 200000};

/*!
 * \internal
 * \brief Nodes one index call may traverse.
 */
constexpr Limit kIndexNodes{"indexNodes", 200000, 1000000};

/*!
 * \internal
 * \brief Nodes one export call may write.
 */
constexpr Limit kExportNodes{"exportNodes", 200000, 1000000};

/*!
 * \internal
 * \brief Returns a JSON Schema property of \a type described by \a description.
 * \param type JSON Schema type name.
 * \param description What the argument means.
 */
QJsonObject property(const QString &type, const QString &description)
{
    return {{QStringLiteral("type"), type}, {QStringLiteral("description"), description}};
}

/*!
 * \internal
 * \brief Returns an object schema with \a properties, \a required naming the mandatory ones.
 * \param properties Property schemas by name.
 * \param required Names of required properties.
 */
QJsonObject schema(const QJsonObject &properties, const QStringList &required = {})
{
    QJsonObject object{{QStringLiteral("type"), QStringLiteral("object")},
                       {QStringLiteral("properties"), properties}};
    if (!required.isEmpty())
        object.insert(QStringLiteral("required"), QJsonArray::fromStringList(required));
    return object;
}

/*!
 * \internal
 * \brief Returns the schema of the optional \c source argument.
 */
QJsonObject sourceProperty()
{
    return property(QStringLiteral("string"),
                    QStringLiteral("Name of an open source (a connected server or an opened "
                                   "snapshot). May be omitted when exactly one source is open."));
}

/*!
 * \internal
 * \brief Reads the integer argument \a key of \a arguments.
 * \param arguments Tool arguments.
 * \param key Argument name.
 * \param fallback Value when the argument is absent.
 * \param value Receives the value.
 * \param detail Receives why the argument is invalid.
 */
bool intArgument(const QJsonObject &arguments, const QString &key, int fallback, int *value,
                 QString *detail)
{
    const QJsonValue raw = arguments.value(key);
    if (raw.isUndefined() || raw.isNull()) {
        *value = fallback;
        return true;
    }
    const double number = raw.toDouble(qQNaN());
    if (!raw.isDouble() || number != std::floor(number) || number < 0 || number > 2147483647.0) {
        *detail = QStringLiteral("%1 must be a non-negative integer").arg(key);
        return false;
    }
    *value = int(number);
    return true;
}

/*!
 * \internal
 * \brief Reads the string argument \a key of \a arguments.
 * \param arguments Tool arguments.
 * \param key Argument name.
 * \param value Receives the value; empty when absent.
 * \param detail Receives why the argument is invalid.
 */
bool stringArgument(const QJsonObject &arguments, const QString &key, QString *value, QString *detail)
{
    const QJsonValue raw = arguments.value(key);
    if (raw.isUndefined() || raw.isNull()) {
        value->clear();
        return true;
    }
    if (!raw.isString()) {
        *detail = QStringLiteral("%1 must be a string").arg(key);
        return false;
    }
    *value = raw.toString();
    return true;
}

/*!
 * \internal
 * \brief Reads the boolean argument \a key of \a arguments.
 * \param arguments Tool arguments.
 * \param key Argument name.
 * \param fallback Value when the argument is absent.
 * \param value Receives the value.
 * \param detail Receives why the argument is invalid.
 */
bool boolArgument(const QJsonObject &arguments, const QString &key, bool fallback, bool *value,
                  QString *detail)
{
    const QJsonValue raw = arguments.value(key);
    if (raw.isUndefined() || raw.isNull()) {
        *value = fallback;
        return true;
    }
    if (!raw.isBool()) {
        *detail = QStringLiteral("%1 must be true or false").arg(key);
        return false;
    }
    *value = raw.toBool();
    return true;
}

/*!
 * \internal
 * \brief Returns whether \a path lies below the directory \a directory.
 * \param path Clean absolute path.
 * \param directory Clean absolute directory.
 */
bool isInside(const QString &path, const QString &directory)
{
#ifdef Q_OS_WIN
    const Qt::CaseSensitivity cs = Qt::CaseInsensitive;
#else
    const Qt::CaseSensitivity cs = Qt::CaseSensitive;
#endif
    const QString prefix = directory.endsWith(QLatin1Char('/')) ? directory : directory + QLatin1Char('/');
    return path.startsWith(prefix, cs);
}

/*!
 * \internal
 * \brief Returns the tool definitions, in the order clients list them.
 */
QList<ToolDefinition> definitions()
{
    const QJsonObject node = property(
        QStringLiteral("string"),
        QStringLiteral("Node reference: a NodeId (ns=4;s=...), an nsu=<namespace uri>;<id> form, or "
                       "a browse path relative to the source root such as /V_HMI/stButton. "
                       "Brackets, dots and spaces in CODESYS names need no escaping."));
    QJsonObject depth = property(QStringLiteral("integer"), QStringLiteral("Levels to list (default 1, at most 3)."));
    depth.insert(QStringLiteral("minimum"), 1);
    depth.insert(QStringLiteral("maximum"), kMaxBrowseDepth);
    QJsonObject nodes{{QStringLiteral("type"), QStringLiteral("array")},
                      {QStringLiteral("items"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                      {QStringLiteral("minItems"), 1},
                      {QStringLiteral("maxItems"), kMaxReadNodes},
                      {QStringLiteral("description"),
                       QStringLiteral("Node references (at most 100 per call).")}};

    return {
        {QStringLiteral("servers"), QStringLiteral("Servers and sources"),
         QStringLiteral("Lists the OPC UA servers the user allowed in the server profiles file "
                        "(no passwords), the sources open now and the servers found by the "
                        "latest discover call."),
         schema({})},
        {QStringLiteral("discover"), QStringLiteral("Find OPC UA servers"),
         QStringLiteral("Scans the network for OPC UA servers and lists them as numbered candidates "
                        "for connect. Run it only when the user asks to find servers. Without "
                        "arguments it scans the local subnets of this PC on port 4840. A new "
                        "discovery renumbers the candidates."),
         schema({{QStringLiteral("range"),
                  property(QStringLiteral("string"),
                           QStringLiteral("IPv4 addresses to scan: 10.10.1.0/24, 10.10.1.1-254 or a "
                                          "single address. Default: the local subnets."))},
                 {QStringLiteral("ports"),
                  property(QStringLiteral("string"),
                           QStringLiteral("Ports to scan, e.g. 4840,48010-48012. Default: 4840."))}})},
        {QStringLiteral("connect"), QStringLiteral("Connect to a server"),
         QStringLiteral("Opens a read-only session to a server of the profiles file; the session "
                        "becomes a source named like the profile."),
         schema({{QStringLiteral("server"),
                  property(QStringLiteral("string"), QStringLiteral("Profile name from the servers tool."))}},
                {QStringLiteral("server")})},
        {QStringLiteral("disconnect"), QStringLiteral("Close a source"),
         QStringLiteral("Closes a server session or an opened snapshot."),
         schema({{QStringLiteral("source"), sourceProperty()}})},
        {QStringLiteral("snapshot_open"), QStringLiteral("Open a snapshot"),
         QStringLiteral("Loads an address-space snapshot file (*.uasnapshot.json) as a source. "
                        "Reads only the file; large files take seconds."),
         schema({{QStringLiteral("path"), property(QStringLiteral("string"), QStringLiteral("Snapshot file."))},
                 {QStringLiteral("name"),
                  property(QStringLiteral("string"),
                           QStringLiteral("Source name (default: the file name without .uasnapshot.json)."))}},
                {QStringLiteral("path")})},
        {QStringLiteral("server_info"), QStringLiteral("Server facts"),
         QStringLiteral("Namespaces, build info, operation limits and capabilities of the source's server."),
         schema({{QStringLiteral("source"), sourceProperty()}})},
        {QStringLiteral("browse"), QStringLiteral("Browse children"),
         QStringLiteral("Children of a node in browse order with class, NodeId, DataType, type "
                        "definition, access and array shape."),
         schema({{QStringLiteral("source"), sourceProperty()},
                 {QStringLiteral("node"), node},
                 {QStringLiteral("depth"), depth},
                 {QStringLiteral("limit"),
                  property(QStringLiteral("integer"), QStringLiteral("Most entries (default 500, at most 5000)."))}})},
        {QStringLiteral("find"), QStringLiteral("Find nodes"),
         QStringLiteral("Finds nodes below a root whose BrowseName or path (relative to the root) "
                        "matches a glob. Only * and ? are wildcards; brackets match literally. "
                        "Case-insensitive. The result's coverage tells how much was searched."),
         schema({{QStringLiteral("source"), sourceProperty()},
                 {QStringLiteral("pattern"),
                  property(QStringLiteral("string"),
                           QStringLiteral("Glob, e.g. *Button*, or *afb[1]/* for the members of array "
                                          "element afb[1] at any depth."))},
                 {QStringLiteral("root"), node},
                 {QStringLiteral("nodeClass"),
                  property(QStringLiteral("string"), QStringLiteral("Variable, Object, Method, ..."))},
                 {QStringLiteral("dataType"),
                  property(QStringLiteral("string"), QStringLiteral("DataType NodeId or name of variables."))},
                 {QStringLiteral("typeDefinition"),
                  property(QStringLiteral("string"),
                           QStringLiteral("TypeDefinition NodeId or type name, e.g. FB_Axis: finds the "
                                          "instances of a function block or ObjectType."))},
                 {QStringLiteral("writable"),
                  property(QStringLiteral("boolean"),
                           QStringLiteral("Only variables this session's user may (true) or may not "
                                          "(false) write."))},
                 {QStringLiteral("limit"),
                  property(QStringLiteral("integer"), QStringLiteral("Most matches (default 200, at most 2000)."))},
                 {QStringLiteral("budget"),
                  property(QStringLiteral("integer"),
                           QStringLiteral("Nodes a live search may browse (default 20000)."))}},
                {QStringLiteral("pattern")})},
        {QStringLiteral("index"), QStringLiteral("Index a subtree"),
         QStringLiteral("Traverses a subtree completely so later questions about it are answered "
                        "from memory."),
         schema({{QStringLiteral("source"), sourceProperty()},
                 {QStringLiteral("root"), node},
                 {QStringLiteral("maxNodes"),
                  property(QStringLiteral("integer"), QStringLiteral("Most nodes (default 200000)."))}})},
        {QStringLiteral("describe_node"), QStringLiteral("Describe a node"),
         QStringLiteral("Everything known about a node: attributes and their errors, path, type, "
                        "access in words, members of structures and function blocks, value."),
         schema({{QStringLiteral("source"), sourceProperty()}, {QStringLiteral("node"), node}},
                {QStringLiteral("node")})},
        {QStringLiteral("describe_type"), QStringLiteral("Describe a type"),
         QStringLiteral("Supertypes, structure fields in declaration order with built-in types and "
                        "widths, enumeration values, binary layout (verified or not) and instances."),
         schema({{QStringLiteral("source"), sourceProperty()},
                 {QStringLiteral("type"),
                  property(QStringLiteral("string"),
                           QStringLiteral("Type NodeId or name, e.g. ST_HMI_Button or "
                                          "Application.ST_HMI_Button."))}},
                {QStringLiteral("type")})},
        {QStringLiteral("read"), QStringLiteral("Read values"),
         QStringLiteral("Values of up to 100 nodes with status and timestamps; structures are "
                        "decoded by field. Snapshot sources return the captured values."),
         schema({{QStringLiteral("source"), sourceProperty()},
                 {QStringLiteral("nodes"), nodes},
                 {QStringLiteral("decode"),
                  property(QStringLiteral("boolean"),
                           QStringLiteral("Decode structure bodies by field (default true)."))}},
                {QStringLiteral("nodes")})},
        {QStringLiteral("export"), QStringLiteral("Export a subtree"),
         QStringLiteral("Writes a subtree of a live server as a snapshot file below the data "
                        "directory (exports/) or a writeDirs directory of the profiles file."),
         schema({{QStringLiteral("source"), sourceProperty()},
                 {QStringLiteral("root"), node},
                 {QStringLiteral("path"),
                  property(QStringLiteral("string"), QStringLiteral("File name or path inside an allowed directory."))},
                 {QStringLiteral("values"),
                  property(QStringLiteral("boolean"), QStringLiteral("Include values (default true)."))},
                 {QStringLiteral("maxNodes"),
                  property(QStringLiteral("integer"), QStringLiteral("Most nodes (default 200000)."))},
                 {QStringLiteral("overwrite"),
                  property(QStringLiteral("boolean"), QStringLiteral("Replace an existing file."))}},
                {QStringLiteral("path")})},
    };
}

} // namespace

/*!
    \brief Resolves the file a tool may write.
    \param profiles Supplies the \c writeDirs.
    \param requested File name or path the agent asked for.
    \param overwrite Whether an existing file may be replaced.
    \param absolute Receives the clean absolute path.
    \param error Receives why the path is refused.

    A relative path lands below \c{<data dir>/exports} and may not leave it.
    An absolute path must lie inside that exports directory or a \c writeDirs
    entry; the rest of the data directory (PKI, database, profiles) is never
    written. Nothing is created here.
*/
bool resolveWritePath(const ProfileSet &profiles, const QString &requested, bool overwrite,
                      QString *absolute, QString *error)
{
    const QString text = requested.trimmed();
    if (text.isEmpty()) {
        *error = QStringLiteral("the path is empty");
        return false;
    }
    const QString dataDir = QDir::cleanPath(QDir(AppPaths::instance().dataDir()).absolutePath());
    const QString exports = dataDir + QStringLiteral("/exports");
    QString candidate;
    if (QDir::isAbsolutePath(text)) {
        candidate = QDir::cleanPath(text);
    } else {
        candidate = QDir::cleanPath(exports + QLatin1Char('/') + text);
        if (!isInside(candidate, exports)) {
            *error = QStringLiteral("the relative path %1 leaves the exports directory %2")
                         .arg(text, QDir::toNativeSeparators(exports));
            return false;
        }
    }
    bool allowed = isInside(candidate, exports);
    for (const QString &directory : profiles.writeDirs) {
        allowed = allowed || isInside(candidate, QDir::cleanPath(QDir(directory).absolutePath()));
    }
    if (!allowed) {
        *error = QStringLiteral("%1 is outside the exports directory %2 and the writeDirs of the "
                                "server profiles file")
                     .arg(QDir::toNativeSeparators(candidate), QDir::toNativeSeparators(exports));
        return false;
    }
    const QFileInfo info(candidate);
    if (info.isDir()) {
        *error = QStringLiteral("%1 is a directory").arg(QDir::toNativeSeparators(candidate));
        return false;
    }
    if (info.exists() && !overwrite) {
        *error = QStringLiteral("%1 exists; pass overwrite: true to replace it")
                     .arg(QDir::toNativeSeparators(candidate));
        return false;
    }
    *absolute = candidate;
    return true;
}

/*!
    \class Agent::AgentTools
    \inmodule OpcUaManager
    \brief The agent's read-only tools over named sources.

    AgentTools keeps the open sources by name and turns each tool call into
    an operation of one source, after checking the arguments and the load
    limits. The same calls serve the MCP server (registerTools()) and the
    one-shot CLI commands (call()). Every call is logged under the category
    \c opcua.agent with its arguments, duration and result size or error;
    tool arguments carry no secrets (passwords stay in environment variables
    named by the profiles).
*/

/*!
    \brief Creates the tool set over the server \a profiles.
    \param profiles Servers the agent may connect to and the extra write directories.
    \param parent The QObject parent.
*/
AgentTools::AgentTools(ProfileSet profiles, QObject *parent)
    : QObject(parent), m_profiles(std::move(profiles))
{
}

/*!
    \brief Registers every tool with \a server.
    \param server The MCP server.

    Each call gets its own cancel token, set when the client cancels the
    request; progress goes to the client when the request carried a token.
*/
void AgentTools::registerTools(McpServer *server)
{
    for (const ToolDefinition &definition : definitions()) {
        const QString name = definition.name;
        server->addTool(definition, [this, name](std::shared_ptr<ToolCall> toolCall) {
            auto cancel = std::make_shared<std::atomic_bool>(false);
            toolCall->setCancelHandler([cancel]() { cancel->store(true); });
            const std::weak_ptr<ToolCall> weak = toolCall;
            call(
                name, toolCall->arguments(), cancel,
                [weak](double done, double total, const QString &message) {
                    if (const auto alive = weak.lock())
                        alive->progress(done, total, message);
                },
                [toolCall](const QJsonObject &result, const QString &error, const QString &detail) {
                    if (error.isEmpty())
                        toolCall->finish(result);
                    else
                        toolCall->fail(error, detail);
                });
        });
    }
}

/*!
    \brief Runs \a tool with \a arguments, without cancellation or progress.
    \param tool Tool name.
    \param arguments Tool arguments.
    \param reply Receives the result or the error.
*/
void AgentTools::call(const QString &tool, const QJsonObject &arguments, Reply reply)
{
    call(tool, arguments, std::make_shared<std::atomic_bool>(false),
         [](double, double, const QString &) {}, std::move(reply));
}

/*!
    \brief Runs \a tool with \a arguments.
    \param tool Tool name.
    \param arguments Tool arguments.
    \param cancel Set when the caller gives up; long operations stop.
    \param progress Receives progress of long operations.
    \param reply Receives the result or the error, exactly once.
*/
void AgentTools::call(const QString &tool, const QJsonObject &arguments, CancelToken cancel,
                      Progress progress, Reply reply)
{
    QElapsedTimer timer;
    timer.start();
    const QString argumentText =
        QString::fromUtf8(QJsonDocument(arguments).toJson(QJsonDocument::Compact));
    qCInfo(lcAgent).noquote() << "call" << tool << argumentText;
    const Reply answer = [tool, timer, reply](const QJsonObject &result, const QString &error,
                                              const QString &detail) {
        if (error.isEmpty()) {
            qCInfo(lcAgent).noquote()
                << "done" << tool << timer.elapsed() << "ms,"
                << QJsonDocument(result).toJson(QJsonDocument::Compact).size() << "bytes";
        } else {
            qCInfo(lcAgent).noquote() << "error" << tool << timer.elapsed() << "ms:" << error << "-" << detail;
        }
        reply(result, error, detail);
    };
    const auto invalid = [&answer](const QString &detail) {
        answer({}, QStringLiteral("invalid arguments"), detail);
    };
    const auto overLimit = [&answer](const QString &detail) {
        answer({}, QStringLiteral("limit exceeded"), detail);
    };

    if (tool == QLatin1String("servers")) {
        answer(servers(), {}, {});
        return;
    }
    if (tool == QLatin1String("discover")) {
        discover(arguments, cancel, progress, answer);
        return;
    }
    if (tool == QLatin1String("connect")) {
        connectSource(arguments, answer);
        return;
    }
    if (tool == QLatin1String("snapshot_open")) {
        snapshotOpen(arguments, answer);
        return;
    }

    QString error;
    AgentSource *src = sourceFor(arguments, &error);
    if (!src) {
        answer({}, QStringLiteral("no such source"), error);
        return;
    }
    // Profile overrides apply to live sources, which are named like their profile.
    const ServerProfile *profile = m_profiles.find(src->name());
    const auto limitOf = [profile](const Limit &limit) {
        const int configured = profile ? profile->limits.value(QLatin1String(limit.key)).toInt(limit.defaultValue)
                                       : limit.defaultValue;
        return std::min(configured, limit.hardCap);
    };
    const auto checkLimit = [&](const Limit &limit, const QString &what, int requested) {
        const int allowed = limitOf(limit);
        if (requested <= allowed)
            return true;
        if (requested > limit.hardCap) {
            overLimit(QStringLiteral("%1 is at most %2 (hard cap); asked for %3")
                          .arg(what).arg(limit.hardCap).arg(requested));
        } else {
            overLimit(QStringLiteral("%1 is at most %2 for source %3; raise limits.%4 in its server "
                                     "profile (hard cap %5); asked for %6")
                          .arg(what).arg(allowed).arg(src->name(), QLatin1String(limit.key))
                          .arg(limit.hardCap).arg(requested));
        }
        return false;
    };

    QString detail;
    if (tool == QLatin1String("disconnect")) {
        const QString name = src->name();
        m_sources.remove(name);
        if (auto *live = qobject_cast<LiveSource *>(src)) {
            live->disconnectFromServer([live, answer](const QJsonObject &result, const QString &error,
                                                      const QString &detail) {
                live->deleteLater();
                answer(result, error, detail);
            });
            return;
        }
        src->deleteLater();
        answer({{QStringLiteral("source"), name}, {QStringLiteral("closed"), true}}, {}, {});
        return;
    }
    if (tool == QLatin1String("server_info")) {
        src->serverInfo(cancel, answer);
        return;
    }
    if (tool == QLatin1String("browse")) {
        QString node;
        int depth = 1;
        int limit = 500;
        if (!stringArgument(arguments, QStringLiteral("node"), &node, &detail)
            || !intArgument(arguments, QStringLiteral("depth"), 1, &depth, &detail)
            || !intArgument(arguments, QStringLiteral("limit"), 500, &limit, &detail)) {
            invalid(detail);
            return;
        }
        if (depth < 1 || depth > kMaxBrowseDepth) {
            overLimit(QStringLiteral("browse depth is 1 to %1 (hard cap); asked for %2")
                          .arg(kMaxBrowseDepth).arg(depth));
            return;
        }
        if (limit > kMaxBrowseLimit) {
            overLimit(QStringLiteral("browse limit is at most %1 (hard cap); asked for %2")
                          .arg(kMaxBrowseLimit).arg(limit));
            return;
        }
        src->browse(node, depth, limit, cancel, answer);
        return;
    }
    if (tool == QLatin1String("find")) {
        FindFilter filter;
        QString root;
        QString type;
        int budget = 0;
        bool writableSet = arguments.contains(QStringLiteral("writable"))
                           && !arguments.value(QStringLiteral("writable")).isNull();
        bool writable = false;
        if (!stringArgument(arguments, QStringLiteral("pattern"), &filter.pattern, &detail)
            || !stringArgument(arguments, QStringLiteral("root"), &root, &detail)
            || !stringArgument(arguments, QStringLiteral("nodeClass"), &filter.nodeClass, &detail)
            || !stringArgument(arguments, QStringLiteral("dataType"), &filter.dataType, &detail)
            || !stringArgument(arguments, QStringLiteral("typeDefinition"), &filter.typeDefinition, &detail)
            || !stringArgument(arguments, QStringLiteral("type"), &type, &detail)
            || !boolArgument(arguments, QStringLiteral("writable"), false, &writable, &detail)
            || !intArgument(arguments, QStringLiteral("limit"), 200, &filter.limit, &detail)
            || !intArgument(arguments, QStringLiteral("budget"), limitOf(kFindBudget), &budget, &detail)) {
            invalid(detail);
            return;
        }
        if (filter.pattern.isEmpty())
            filter.pattern = QStringLiteral("*");
        if (filter.dataType.isEmpty())
            filter.dataType = type;
        if (writableSet)
            filter.writable = writable;
        if (filter.limit > kMaxFindLimit) {
            overLimit(QStringLiteral("find limit is at most %1 matches (hard cap); asked for %2")
                          .arg(kMaxFindLimit).arg(filter.limit));
            return;
        }
        if (!checkLimit(kFindBudget, QStringLiteral("find budget"), budget))
            return;
        src->find(filter, root, budget, cancel, progress, answer);
        return;
    }
    if (tool == QLatin1String("index")) {
        QString root;
        int maxNodes = 0;
        if (!stringArgument(arguments, QStringLiteral("root"), &root, &detail)
            || !intArgument(arguments, QStringLiteral("maxNodes"), limitOf(kIndexNodes), &maxNodes, &detail)) {
            invalid(detail);
            return;
        }
        if (!checkLimit(kIndexNodes, QStringLiteral("index maxNodes"), maxNodes))
            return;
        src->index(root, maxNodes, cancel, progress, answer);
        return;
    }
    if (tool == QLatin1String("describe_node")) {
        QString node;
        if (!stringArgument(arguments, QStringLiteral("node"), &node, &detail) || node.isEmpty()) {
            invalid(detail.isEmpty() ? QStringLiteral("node is required") : detail);
            return;
        }
        src->describeNode(node, cancel, answer);
        return;
    }
    if (tool == QLatin1String("describe_type")) {
        QString type;
        if (!stringArgument(arguments, QStringLiteral("type"), &type, &detail) || type.isEmpty()) {
            invalid(detail.isEmpty() ? QStringLiteral("type is required") : detail);
            return;
        }
        src->describeType(type, cancel, answer);
        return;
    }
    if (tool == QLatin1String("read")) {
        const QJsonValue raw = arguments.value(QStringLiteral("nodes"));
        bool decode = true;
        if (!raw.isArray() || raw.toArray().isEmpty()) {
            invalid(QStringLiteral("nodes must be a non-empty array of node references"));
            return;
        }
        if (!boolArgument(arguments, QStringLiteral("decode"), true, &decode, &detail)) {
            invalid(detail);
            return;
        }
        const QJsonArray array = raw.toArray();
        if (array.size() > kMaxReadNodes) {
            overLimit(QStringLiteral("read takes at most %1 nodes per call (hard cap); asked for %2")
                          .arg(kMaxReadNodes).arg(array.size()));
            return;
        }
        QStringList refs;
        for (const QJsonValue &entry : array) {
            if (!entry.isString()) {
                invalid(QStringLiteral("nodes must contain strings only"));
                return;
            }
            refs.append(entry.toString());
        }
        src->read(refs, decode, cancel, answer);
        return;
    }
    if (tool == QLatin1String("export")) {
        QString root;
        QString path;
        bool values = true;
        bool overwrite = false;
        int maxNodes = 0;
        if (!stringArgument(arguments, QStringLiteral("root"), &root, &detail)
            || !stringArgument(arguments, QStringLiteral("path"), &path, &detail)
            || !boolArgument(arguments, QStringLiteral("values"), true, &values, &detail)
            || !boolArgument(arguments, QStringLiteral("overwrite"), false, &overwrite, &detail)
            || !intArgument(arguments, QStringLiteral("maxNodes"), limitOf(kExportNodes), &maxNodes, &detail)) {
            invalid(detail);
            return;
        }
        if (!checkLimit(kExportNodes, QStringLiteral("export maxNodes"), maxNodes))
            return;
        QString absolute;
        if (!resolveWritePath(m_profiles, path, overwrite, &absolute, &detail)) {
            answer({}, QStringLiteral("path refused"), detail);
            return;
        }
        src->exportSubtree(root, absolute, values, maxNodes, cancel, progress, answer);
        return;
    }
    answer({}, QStringLiteral("unknown tool"), tool);
}

/*!
    \brief Returns the open source called \a name, or nullptr.
    \param name Source name.
*/
AgentSource *AgentTools::source(const QString &name) const
{
    return m_sources.value(name).data();
}

/*!
    \brief Returns the source named by \a arguments, or the only open source.
    \param arguments Tool arguments with an optional \c source.
    \param error Receives why no source was chosen, naming the open ones.
*/
AgentSource *AgentTools::sourceFor(const QJsonObject &arguments, QString *error) const
{
    const QStringList names = m_sources.keys();
    const QString requested = arguments.value(QStringLiteral("source")).toString();
    if (!requested.isEmpty()) {
        if (AgentSource *found = source(requested))
            return found;
        *error = names.isEmpty()
                     ? QStringLiteral("no open source named %1; none is open").arg(requested)
                     : QStringLiteral("no open source named %1; open: %2")
                           .arg(requested, names.join(QStringLiteral(", ")));
        return nullptr;
    }
    if (names.size() == 1)
        return source(names.first());
    *error = names.isEmpty()
                 ? QStringLiteral("no source is open; use connect or snapshot_open first")
                 : QStringLiteral("%1 sources are open (%2); pass source")
                       .arg(names.size()).arg(names.join(QStringLiteral(", ")));
    return nullptr;
}

/*!
    \brief Opens the snapshot named by \a arguments as a source.
    \param arguments \c path and optional \c name.
    \param reply Receives the snapshot's summary once it is loaded.

    The name is reserved while the file loads, so a second open with the
    same name fails at once instead of racing the first.
*/
void AgentTools::snapshotOpen(const QJsonObject &arguments, Reply reply)
{
    QString path;
    QString name;
    QString detail;
    if (!stringArgument(arguments, QStringLiteral("path"), &path, &detail)
        || !stringArgument(arguments, QStringLiteral("name"), &name, &detail) || path.isEmpty()) {
        reply({}, QStringLiteral("invalid arguments"), detail.isEmpty() ? QStringLiteral("path is required") : detail);
        return;
    }
    const QFileInfo info(path);
    if (!info.isFile()) {
        reply({}, QStringLiteral("file not found"), QDir::toNativeSeparators(info.absoluteFilePath()));
        return;
    }
    if (name.isEmpty()) {
        name = info.fileName();
        for (const QLatin1String suffix : {QLatin1String(".json"), QLatin1String(".uasnapshot")}) {
            if (name.endsWith(suffix, Qt::CaseInsensitive))
                name.chop(suffix.size());
        }
    }
    if (m_sources.contains(name) || m_pending.contains(name)) {
        reply({}, QStringLiteral("name in use"),
              QStringLiteral("a source named %1 is open; pass another name or disconnect it").arg(name));
        return;
    }
    m_pending.insert(name);
    const QPointer<AgentTools> self(this);
    SnapshotSource::open(info.absoluteFilePath(), name,
                         [self, name, reply](SnapshotSource *opened, const QString &error) {
                             if (!self) {
                                 delete opened;
                                 return;
                             }
                             self->m_pending.remove(name);
                             if (!opened) {
                                 reply({}, QStringLiteral("snapshot not loaded"), error);
                                 return;
                             }
                             self->adopt(opened);
                             reply(opened->openSummary(), {}, {});
                         });
}

/*!
    \brief Connects to the server profile named by \a arguments.
    \param arguments \c server: a profile name.
    \param reply Receives the server facts or the reason of a failure.

    Only servers of the profiles file can be reached. A connected source
    answers with its facts again; a lost or failed one is replaced by a new
    session. A source that fails to connect is removed again.
*/
void AgentTools::connectSource(const QJsonObject &arguments, Reply reply)
{
    QString server;
    QString detail;
    if (!stringArgument(arguments, QStringLiteral("server"), &server, &detail) || server.isEmpty()) {
        reply({}, QStringLiteral("invalid arguments"),
              detail.isEmpty() ? QStringLiteral("server is required") : detail);
        return;
    }
    const ServerProfile *profile = m_profiles.find(server);
    if (!profile) {
        QStringList known;
        for (const ServerProfile &entry : m_profiles.profiles)
            known.append(entry.name);
        reply({}, QStringLiteral("unknown server"),
              QStringLiteral("no profile named %1 in the server profiles file; known: %2")
                  .arg(server, known.isEmpty() ? QStringLiteral("none") : known.join(QStringLiteral(", "))));
        return;
    }
    if (AgentSource *existing = source(server)) {
        auto *live = qobject_cast<LiveSource *>(existing);
        if (!live) {
            reply({}, QStringLiteral("name in use"),
                  QStringLiteral("a snapshot source is named %1; disconnect it first").arg(server));
            return;
        }
        if (live->state() == LiveSource::State::Connected || live->state() == LiveSource::State::Connecting) {
            live->connectToServer(reply);
            return;
        }
        m_sources.remove(server);
        live->deleteLater();
    }
    if (m_pending.contains(server)) {
        reply({}, QStringLiteral("name in use"), QStringLiteral("a source named %1 is being opened").arg(server));
        return;
    }
    auto *live = new LiveSource(*profile, this);
    m_sources.insert(server, live);
    const QPointer<AgentTools> self(this);
    const QPointer<LiveSource> guarded(live);
    live->connectToServer([self, guarded, server, reply](const QJsonObject &result, const QString &error,
                                                         const QString &detail) {
        if (!error.isEmpty() && self && guarded && guarded->state() != LiveSource::State::Connected) {
            if (self->m_sources.value(server) == guarded)
                self->m_sources.remove(server);
            guarded->deleteLater();
        }
        reply(result, error, detail);
    });
}

/*!
    \brief Scans the network for OPC UA servers.
    \param arguments \c range (default: the local subnets) and \c ports (default 4840).
    \param cancel Set when the caller gives up; the scan stops.
    \param progress Receives the number of probed address/port pairs.
    \param reply Receives the servers found, or why the scan was refused.

    The scan only connects to TCP ports and sends the unauthenticated
    FindServers and GetEndpoints requests; it opens no session. One scan runs
    at a time. A complete scan replaces the numbered candidates of connect. A
    cancelled one answers with what it found so far but leaves the candidates
    alone: an MCP client gets no answer to a call it cancelled, so renumbering
    would make connect reach a server nobody was shown.
*/
void AgentTools::discover(const QJsonObject &arguments, CancelToken cancel, Progress progress, Reply reply)
{
    QString range;
    QString ports;
    QString detail;
    if (!stringArgument(arguments, QStringLiteral("range"), &range, &detail)
        || !stringArgument(arguments, QStringLiteral("ports"), &ports, &detail)) {
        reply({}, QStringLiteral("invalid arguments"), detail);
        return;
    }
    if (m_discovering) {
        reply({}, QStringLiteral("busy"), QStringLiteral("a discovery is running"));
        return;
    }
    if (ports.trimmed().isEmpty())
        ports = QStringLiteral("4840");
    const IpRange::PortList portList = IpRange::parsePorts(ports);
    if (!portList.error.isEmpty()) {
        reply({}, QStringLiteral("invalid arguments"), portList.error);
        return;
    }

    QStringList ranges;
    if (!range.trimmed().isEmpty()) {
        ranges.append(range.trimmed());
    } else {
        const QList<IpRange::Subnet> subnets = IpRange::localSubnets();
        for (const IpRange::Subnet &subnet : subnets)
            ranges.append(subnet.cidr);
        if (ranges.isEmpty()) {
            reply({}, QStringLiteral("invalid arguments"), QStringLiteral("no local IPv4 subnet; pass range"));
            return;
        }
    }
    QList<QHostAddress> addresses;
    for (const QString &part : std::as_const(ranges)) {
        const IpRange::AddressList list = IpRange::parseRange(part);
        if (!list.error.isEmpty()) {
            reply({}, QStringLiteral("invalid arguments"), list.error);
            return;
        }
        addresses.append(list.addresses);
    }
    const qsizetype targets = addresses.size() * portList.ports.size();
    if (targets > kMaxDiscoveryTargets) {
        reply({}, QStringLiteral("limit exceeded"),
              QStringLiteral("%1 targets; at most %2 per call").arg(targets).arg(kMaxDiscoveryTargets));
        return;
    }

    // Kept for later calls: destroying a scanner can wait seconds for its client.
    if (!m_scanner)
        m_scanner = new NetworkScanner(this);
    m_discovering = true;

    // Everything of this call hangs on one context object, deleted with the answer.
    auto *scan = new QObject(this);
    auto *poll = new QTimer(scan);
    const auto rows = std::make_shared<QList<NetworkScanResult>>();
    connect(m_scanner, &NetworkScanner::resultChanged, scan, [rows](const NetworkScanResult &row) {
        for (NetworkScanResult &known : *rows) {
            if (known.address == row.address && known.port == row.port) {
                known = row;
                return;
            }
        }
        rows->append(row);
    });
    connect(m_scanner, &NetworkScanner::stateChanged, scan,
            [this, scan, poll, rows, reply, range = ranges.join(QStringLiteral(", ")),
             ports = ports.trimmed()](NetworkScanner::State state) {
                if (state != NetworkScanner::State::Finished && state != NetworkScanner::State::Cancelled)
                    return;
                const bool complete = state == NetworkScanner::State::Finished;
                DiscoveryRegistry partial;
                DiscoveryRegistry &registry = complete ? m_discovery : partial;
                registry.replace(*rows);
                m_discovering = false;
                poll->stop();
                m_scanner->disconnect(scan);
                scan->deleteLater();
                reply({{QStringLiteral("complete"), complete},
                       {QStringLiteral("elapsedMs"), m_scanner->elapsedMs()},
                       {QStringLiteral("range"), range},
                       {QStringLiteral("ports"), ports},
                       {QStringLiteral("probed"), m_scanner->probedTargets()},
                       {QStringLiteral("openPorts"), m_scanner->openPorts()},
                       {QStringLiteral("servers"), registry.candidatesJson(m_profiles)},
                       {QStringLiteral("otherOpenPorts"), DiscoveryRegistry::otherOpenPortsJson(*rows)}},
                      {}, {});
            });
    poll->setInterval(kDiscoveryPollMs);
    connect(poll, &QTimer::timeout, scan, [this, cancel, progress]() {
        if (cancel->load())
            m_scanner->cancel();
        else
            progress(m_scanner->probedTargets(), m_scanner->totalTargets(), QStringLiteral("probing"));
    });
    poll->start();
    m_scanner->start(addresses, portList.ports);
}

/*!
    \brief Returns the profiles (without secrets), the open sources, the write
    directories and the candidates of the latest discovery.
*/
QJsonObject AgentTools::servers() const
{
    QJsonArray profiles;
    for (const ServerProfile &profile : m_profiles.profiles)
        profiles.append(profileJson(profile));
    QJsonArray sources;
    for (const QPointer<AgentSource> &open : m_sources) {
        if (open)
            sources.append(open->status());
    }
    return {{QStringLiteral("profiles"), profiles},
            {QStringLiteral("sources"), sources},
            {QStringLiteral("discovered"), m_discovery.candidatesJson(m_profiles)},
            {QStringLiteral("writeDirs"), QJsonArray::fromStringList(m_profiles.writeDirs)}};
}

/*!
    \brief Takes ownership of \a opened and makes it addressable by its name.
    \param opened A newly opened source.
*/
void AgentTools::adopt(AgentSource *opened)
{
    opened->setParent(this);
    m_sources.insert(opened->name(), opened);
}

} // namespace Agent
