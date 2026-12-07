#include "stdiotransport.h"

#include <QCoreApplication>
#include <QMetaObject>
#include <QPointer>

#include <cstdio>
#include <iostream>
#include <string>

#ifdef Q_OS_WIN
#include <fcntl.h>
#include <io.h>
#endif

namespace Agent {

/*!
    \class Agent::StdioTransport
    \inmodule OpcUaManager
    \brief Line transport over stdin and stdout for the MCP server.

    The MCP stdio transport sends one JSON-RPC message per line. stdin is read
    with a blocking reader on a helper thread; each line is posted to the
    transport's thread as lineReceived(), so the Qt event loop stays free for
    OPC UA work. stdout is switched to binary mode on Windows, so a line ends
    with a bare newline and nothing but write() puts bytes there; log output
    goes to stderr through the CLI's message handler.
*/

/*!
    \brief Creates the transport.
    \param parent The QObject parent.
*/
StdioTransport::StdioTransport(QObject *parent)
    : QObject(parent)
{
}

/*!
    \brief Detaches a reader that is still blocked on stdin.

    The reader cannot be interrupted portably; it ends with the process and
    posts nothing once the transport is gone.
*/
StdioTransport::~StdioTransport()
{
    m_alive->store(false);
    if (m_reader.joinable())
        m_reader.detach();
}

/*!
    \brief Switches stdout to binary mode and starts reading stdin.
*/
void StdioTransport::start()
{
#ifdef Q_OS_WIN
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    QPointer<StdioTransport> self(this);
    const std::shared_ptr<std::atomic_bool> alive = m_alive;
    m_reader = std::thread([self, alive]() {
        std::string line;
        while (std::getline(std::cin, line)) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            const QByteArray bytes = QByteArray::fromStdString(line);
            if (!alive->load())
                return;
            // The application object outlives the transport; the QPointer is
            // read only on the main thread, never on this one.
            QMetaObject::invokeMethod(
                QCoreApplication::instance(),
                [self, bytes]() {
                    if (self)
                        emit self->lineReceived(bytes);
                },
                Qt::QueuedConnection);
        }
        if (!alive->load())
            return;
        QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [self]() {
                if (self)
                    emit self->endOfInput();
            },
            Qt::QueuedConnection);
    });
}

/*!
    \brief Writes \a line and a newline to stdout and flushes.
    \param line One message without a line break.
*/
void StdioTransport::write(const QByteArray &line)
{
    std::fwrite(line.constData(), 1, size_t(line.size()), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

} // namespace Agent
