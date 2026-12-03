#ifndef AGENT_STDIOTRANSPORT_H
#define AGENT_STDIOTRANSPORT_H

#include <QByteArray>
#include <QObject>

#include <atomic>
#include <memory>
#include <thread>

namespace Agent {

/**
 * Line transport over the process's stdin and stdout for the MCP server.
 * stdin is read on a helper thread; lines arrive on the owner's thread.
 */
class StdioTransport : public QObject
{
    Q_OBJECT

public:
    /** Creates the transport; call start() to begin reading. */
    explicit StdioTransport(QObject *parent = nullptr);
    /** Leaves a reader still blocked on stdin to end with the process. */
    ~StdioTransport() override;

    /** Switches stdout to binary mode and starts reading stdin. */
    void start();
    /** Writes \a line and a newline to stdout and flushes. */
    void write(const QByteArray &line);

signals:
    /** Emitted with each line read from stdin, without the line break. */
    void lineReceived(const QByteArray &line);
    /** Emitted once when stdin is closed. */
    void endOfInput();

private:
    std::thread m_reader;                                         //!< Blocking stdin reader.
    std::shared_ptr<std::atomic_bool> m_alive =
        std::make_shared<std::atomic_bool>(true);                //!< Cleared on destruction.
};

} // namespace Agent

#endif // AGENT_STDIOTRANSPORT_H
