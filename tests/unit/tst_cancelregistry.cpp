// Unit test for the console cancel registry: Ctrl+C reaches the running
// operation in its own thread once, and is reported as unhandled when no
// operation runs or a cancel was already requested.

#include <QCoreApplication>
#include <QThread>
#include <QtTest>

#include <thread>

#include "cancelregistry.h"

/*! Verifies CancelRegistry. */
class CancelRegistryTest : public QObject
{
    Q_OBJECT

private slots:
    /*! Clears the target after every test. */
    void cleanup();

    /*! Without a target a request is not handled, so the default handler can end the process. */
    void noTargetIsNotHandled();

    /*! A request runs the target's cancel function once, in the target's thread. */
    void postsCancelToTarget();

    /*! A second request is not handled, so a second Ctrl+C ends the process. */
    void secondRequestIsNotHandled();

    /*! After clearTarget() a request is not handled and nothing runs. */
    void clearedTargetIsNotHandled();

    /*! A request from another thread runs the cancel function in the target's thread. */
    void requestFromOtherThreadRunsInTargetThread();
};

void CancelRegistryTest::cleanup()
{
    CancelRegistry::clearTarget();
}

void CancelRegistryTest::noTargetIsNotHandled()
{
    QVERIFY(!CancelRegistry::requestCancel());
}

void CancelRegistryTest::postsCancelToTarget()
{
    QObject context;
    int calls = 0;
    CancelRegistry::setTarget(&context, [&calls] { ++calls; });
    QVERIFY(CancelRegistry::requestCancel());
    QCOMPARE(calls, 0); // posted, not called synchronously
    QCoreApplication::processEvents();
    QCOMPARE(calls, 1);
}

void CancelRegistryTest::secondRequestIsNotHandled()
{
    QObject context;
    int calls = 0;
    CancelRegistry::setTarget(&context, [&calls] { ++calls; });
    QVERIFY(CancelRegistry::requestCancel());
    QVERIFY(!CancelRegistry::requestCancel());
    QCoreApplication::processEvents();
    QCOMPARE(calls, 1);
}

void CancelRegistryTest::clearedTargetIsNotHandled()
{
    QObject context;
    int calls = 0;
    CancelRegistry::setTarget(&context, [&calls] { ++calls; });
    CancelRegistry::clearTarget();
    QVERIFY(!CancelRegistry::requestCancel());
    QCoreApplication::processEvents();
    QCOMPARE(calls, 0);
}

void CancelRegistryTest::requestFromOtherThreadRunsInTargetThread()
{
    QObject context;
    QThread *ranIn = nullptr;
    CancelRegistry::setTarget(&context, [&ranIn] { ranIn = QThread::currentThread(); });
    bool handled = false;
    std::thread other([&handled] { handled = CancelRegistry::requestCancel(); });
    other.join();
    QVERIFY(handled);
    QTRY_COMPARE(ranIn, QThread::currentThread());
}

QTEST_GUILESS_MAIN(CancelRegistryTest)

#include "tst_cancelregistry.moc"
