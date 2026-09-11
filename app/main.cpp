#include <QGuiApplication>
#include <QQmlApplicationEngine>

int main(int argc, char* argv[])
{
    QGuiApplication app(argc, argv);
    app.setOrganizationName("windows-player");

    QQmlApplicationEngine engine;
    engine.loadFromModule("player", "Main");
    if (engine.rootObjects().isEmpty())
        return -1;
    return app.exec();
}
