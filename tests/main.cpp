// Runs every test class. A test name given on the command line runs in the
// class that has it, so `bin/test someTest` works as with one class.

#include <QGuiApplication>
#include <QMetaMethod>
#include <QtTest>

#include <memory>

QObject *makePixgenTests();
QObject *makeEngineTests();
QObject *makeSpriteTests();
QObject *makePoseTests();
QObject *makeAnimationTests();
QObject *makeWindowTests();

namespace {

bool hasSlot(const QObject *object, const QString &name) {
    const QMetaObject *meta = object->metaObject();
    for (int i = meta->methodOffset(); i < meta->methodCount(); ++i)
        if (QString::fromLatin1(meta->method(i).name()) == name.section(':', 0, 0))
            return true;
    return false;
}

} // namespace

int main(int argc, char *argv[]) {
    // The window's tests need a QGuiApplication; without a display they use
    // the offscreen platform.
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    QStringList names, options;
    for (int i = 1; i < argc; ++i)
        (argv[i][0] == '-' ? options : names) << QString::fromLocal8Bit(argv[i]);
    const std::unique_ptr<QObject> suites[] = {std::unique_ptr<QObject>(makePixgenTests()),
                                               std::unique_ptr<QObject>(makeEngineTests()),
                                               std::unique_ptr<QObject>(makeSpriteTests()),
                                               std::unique_ptr<QObject>(makePoseTests()),
                                               std::unique_ptr<QObject>(makeAnimationTests()),
                                               std::unique_ptr<QObject>(makeWindowTests())};
    int status = 0;
    bool ran = false;
    for (const auto &suite : suites) {
        QStringList mine;
        for (const QString &name : names)
            if (hasSlot(suite.get(), name))
                mine << name;
        if (!names.isEmpty() && mine.isEmpty())
            continue;
        ran = true;
        status |= QTest::qExec(suite.get(), QStringList{QString::fromLocal8Bit(argv[0])} + options + mine);
    }
    if (!ran) {
        fprintf(stderr, "No test named %s\n", qPrintable(names.join(", ")));
        return 1;
    }
    return status;
}
