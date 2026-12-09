#ifndef ROTATINGLOG_H
#define ROTATINGLOG_H

#include <QFile>
#include <QString>
#include <QtGlobal>

namespace ServerHost {

/** Append-only log file that rotates to path.1 ... path.<keep> when it would exceed a size limit. */
class RotatingLog
{
public:
    /** Creates a log for \a path; the file and its directory are created on the first append. */
    explicit RotatingLog(const QString &path, qint64 maxBytes = 1024 * 1024, int keep = 3);

    /** Appends \a data, rotating first when the current file would grow beyond the limit. */
    void append(const QByteArray &data);

private:
    void rotate();

    QString m_path;
    qint64 m_maxBytes;
    int m_keep;
    QFile m_file;
};

} // namespace ServerHost

#endif // ROTATINGLOG_H
