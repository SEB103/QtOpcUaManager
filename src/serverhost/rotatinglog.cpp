#include "rotatinglog.h"

#include <QDir>
#include <QFileInfo>

namespace ServerHost {

/*!
 * \brief Creates a log for \a path.
 *
 * \param path The active log file; rotated files are named path.1 ... path.<keep>.
 * \param maxBytes Size limit of the active file; a single append larger than the limit is still written whole.
 * \param keep Number of rotated files to retain (at least 1).
 */
RotatingLog::RotatingLog(const QString &path, qint64 maxBytes, int keep)
    : m_path(path)
    , m_maxBytes(maxBytes)
    , m_keep(keep < 1 ? 1 : keep)
    , m_file(path)
{
}

/*!
 * \brief Appends \a data to the log and flushes it.
 *
 * The file stays open between appends (opened lazily, shared for reading on Windows) and is
 * flushed after every write so that a reader sees the data at once. When the existing content
 * plus \a data would exceed the limit, the files are rotated first: the oldest rotated file is
 * dropped, path.N becomes path.N+1 and the active file becomes path.1. Failures to write are
 * ignored; logging must never disturb the supervised process.
 *
 * \param data The bytes to append.
 */
void RotatingLog::append(const QByteArray &data)
{
    if (data.isEmpty())
        return;
    if (!m_file.isOpen()) {
        QDir().mkpath(QFileInfo(m_path).absolutePath());
        if (!m_file.open(QIODevice::WriteOnly | QIODevice::Append))
            return;
    }
    if (m_file.size() > 0 && m_file.size() + data.size() > m_maxBytes) {
        rotate();
        if (!m_file.open(QIODevice::WriteOnly | QIODevice::Append))
            return;
    }
    m_file.write(data);
    m_file.flush();
}

/*!
 * \internal
 * \brief Closes the active file and shifts the rotated files by one generation.
 */
void RotatingLog::rotate()
{
    m_file.close();
    QFile::remove(QStringLiteral("%1.%2").arg(m_path).arg(m_keep));
    for (int i = m_keep - 1; i >= 1; --i)
        QFile::rename(QStringLiteral("%1.%2").arg(m_path).arg(i),
                      QStringLiteral("%1.%2").arg(m_path).arg(i + 1));
    if (!QFile::rename(m_path, m_path + QStringLiteral(".1")))
        QFile::remove(m_path); // cannot rotate (file in use): start over rather than grow without bound
}

} // namespace ServerHost
