#include "compositoradapter.h"
#include "config.h"
#include "controller.h"
#include "greetdclient.h"
#include "outputmanager.h"
#include "services.h"

#include <QCommandLineParser>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QLoggingCategory>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QSysInfo>
#include <QWindow>

#include <memory>

Q_LOGGING_CATEGORY(greeterLifecycle, "holonight.greeter.lifecycle")

int main(int argc, char** argv) {
  QGuiApplication app(argc, argv);
  QCoreApplication::setApplicationName("holonight-greeter");
  qCInfo(greeterLifecycle) << "application-starting";
  QCommandLineParser parser;
  parser.addHelpOption();
  parser.addOption({"config", "Configuration file", "path", "/etc/holonight/greeter.toml"});
  parser.addOption({"state", "State file", "path", "/var/lib/holonight-greeter/state.json"});
  parser.addOption({"demo", "Run windowed with simulated authentication and actions"});
  parser.addOption({"demo-scenario", "Demo scenario", "name", "default"});
  parser.addOption({"demo-users", "Demo accounts: single or multiple (requires demo mode)", "profile"});
  parser.process(app);
  const QString scenario = parser.value("demo-scenario");
  if (!QStringList{"default", "wrong-password", "otp", "fingerprint"}.contains(scenario)) {
    parser.showHelp(2);
  }

  const bool demo = parser.isSet("demo") || parser.isSet("demo-scenario");
  const QString demoUsers = parser.value("demo-users");
  if (parser.isSet("demo-users") && (!demo || !QStringList{"single", "multiple"}.contains(demoUsers))) {
    parser.showHelp(2);
  }
  qCInfo(greeterLifecycle) << "configuration-loading" << (demo ? "demo" : "production");
  const auto config = Greeter::loadConfig(parser.value("config"));
  qCInfo(greeterLifecycle) << "configuration-loaded" << (config.valid() ? "valid" : "invalid")
                           << (config.warning.isEmpty() ? "no-warning" : "warning");
  Greeter::GreetdClient transport;
  std::unique_ptr<Greeter::IAccountSource> accounts;
  if (parser.isSet("demo-users")) {
    const auto profile = demoUsers == "single" ? Greeter::DemoAccountSource::Profile::Single
                                               : Greeter::DemoAccountSource::Profile::Multiple;
    accounts = std::make_unique<Greeter::DemoAccountSource>(profile);
  } else {
    accounts = std::make_unique<Greeter::SystemAccountSource>();
  }
  Greeter::LogindPowerService power;
  Greeter::SystemFileSystem files;
  Greeter::CompositorAdapter compositor(config.value, demo);
  Greeter::Controller controller(demo, scenario, config.value, parser.value("state"), &transport, accounts.get(),
                                 &power, &files);
  QObject::connect(&controller, &Greeter::Controller::sessionStarted, &app, [] {
    qCInfo(greeterLifecycle) << "session-started";
    QCoreApplication::quit();
  });
  QObject::connect(&app, &QCoreApplication::aboutToQuit, [] { qCInfo(greeterLifecycle) << "application-exiting"; });
  QQmlApplicationEngine engine;
  if (QFileInfo{QCoreApplication::applicationFilePath()}.canonicalFilePath() ==
      QFileInfo{QStringLiteral(GREETER_BUILD_EXECUTABLE)}.canonicalFilePath()) {
    engine.addImportPath(QStringLiteral(HOLONIGHT_QML_IMPORT_PATH));
  } else {
    engine.addImportPath(
        QDir{QCoreApplication::applicationDirPath()}.absoluteFilePath(QStringLiteral(GREETER_INSTALL_QML_PATH)));
  }
  QObject::connect(
      &engine, &QQmlApplicationEngine::objectCreationFailed, &app,
      [] { qCCritical(greeterLifecycle) << "qml-load-failed"; }, Qt::QueuedConnection);
  engine.rootContext()->setContextProperty(
      "statusKinds", QVariant::fromValue(engine.newQMetaObject(&Greeter::Controller::staticMetaObject)));
  engine.rootContext()->setContextProperty("greeterController", &controller);
  engine.rootContext()->setContextProperty("greeterConfigError", config.error);
  engine.rootContext()->setContextProperty("greeterConfigWarning", config.warning);
  engine.rootContext()->setContextProperty("greeterDemo", demo);
  engine.rootContext()->setContextProperty("greeterCompositor", &compositor);
  engine.rootContext()->setContextProperty("greeterBackground", config.value.background);
  engine.rootContext()->setContextProperty("greeterMachineName", QSysInfo::machineHostName());
  engine.loadFromModule("Holonight.Greeter", "Main");
  if (engine.rootObjects().isEmpty()) {
    qCCritical(greeterLifecycle) << "qml-root-missing";
    return 1;
  }
  qCInfo(greeterLifecycle) << "qml-loaded";
  std::unique_ptr<Greeter::OutputManager> outputs;
  if (!demo) {
    outputs = std::make_unique<Greeter::OutputManager>(qobject_cast<QWindow*>(engine.rootObjects().first()),
                                                       config.value.primary_output, config.value.background);
  }
  const int result = QGuiApplication::exec();
  qCInfo(greeterLifecycle) << "event-loop-finished" << result;
  return result;
}
