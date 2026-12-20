#include "compositoradapter.h"
#include "controller.h"
#include "fakes.h"

#include <QDir>
#include <QFile>
#include <QImage>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickItemGrabResult>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSignalSpy>
#include <QStyleHints>
#include <QTemporaryDir>
#include <QTest>
#include <QtQml/private/qqmlcontextdata_p.h>
#include <QtQml/private/qqmldata_p.h>

#include <gtest/gtest.h>

namespace {
bool hasOrigin(QObject* object, const QString& suffix) {
  auto* data = QQmlData::get(object);
  for (auto* context = (data != nullptr) ? data->context : nullptr; context != nullptr;
       context = context->parent().data()) {
    if (context->url().toString().endsWith(suffix)) {
      qInfo().noquote() << "CONTROL_IMPLEMENTATION" << context->url();
      return true;
    }
  }
  return false;
}

class RuntimeControls : public testing::Test {
 protected:
  void load(bool manual = false, const QString& error = {}, bool multiple = true, const QString& scenario = {}) {
    config.user_mode = manual ? Greeter::Config::UserMode::Manual : Greeter::Config::UserMode::List;
    config.keyboard_layouts = {
        {.id = "us", .layout = "us", .variant = {}, .label = "English"},
        {.id = "de", .layout = "de", .variant = {}, .label = "German"},
    };
    if (multiple) {
      accounts.records += {.username = "bob", .display_name = "Bob", .avatar = {}, .uid = 1001};
    }
    for (int i = 0; i < 25; ++i) {
      files.records += {
          .id = QString("session-%1").arg(i),
          .name = QString("Session %1").arg(i),
          .command = {"fake-session"},
      };
    }
    Greeter::DemoAccountSource demoAccounts(multiple ? Greeter::DemoAccountSource::Profile::Multiple
                                                     : Greeter::DemoAccountSource::Profile::Single);
    Greeter::IAccountSource* accountSource =
        scenario.isEmpty() ? static_cast<Greeter::IAccountSource*>(&accounts) : &demoAccounts;
    controller =
        std::make_unique<Greeter::Controller>(!scenario.isEmpty(), scenario, config, temporary.filePath("state.json"),
                                              &transport, accountSource, &power, &files);
    compositor = std::make_unique<Greeter::CompositorAdapter>(config, !scenario.isEmpty());
    engine = std::make_unique<QQmlApplicationEngine>();
    engine->addImportPath(HOLONIGHT_QML_IMPORT_PATH);
    QObject::connect(engine.get(), &QQmlEngine::warnings, engine.get(), [this](const QList<QQmlError>& errors) {
      for (const auto& entry : errors) {
        diagnostics += entry.toString();
      }
    });
    auto* context = engine->rootContext();
    context->setContextProperty("statusKinds",
                                QVariant::fromValue(engine->newQMetaObject(&Greeter::Controller::staticMetaObject)));
    context->setContextProperty("greeterController", controller.get());
    context->setContextProperty("greeterCompositor", compositor.get());
    context->setContextProperty("greeterConfigError", error);
    context->setContextProperty("greeterConfigWarning", QString{});
    context->setContextProperty("greeterDemo", true);
    context->setContextProperty("greeterBackground", QString{});
    context->setContextProperty("greeterMachineName", "Acceptance");
    engine->loadFromModule("Holonight.Greeter", "Main");
    ASSERT_EQ(engine->rootObjects().size(), 1) << qPrintable(diagnostics.join('\n'));
    window = qobject_cast<QQuickWindow*>(engine->rootObjects().first());
    ASSERT_NE(window, nullptr);
    QCoreApplication::processEvents();
  }
  void TearDown() override {
    engine.reset();
    EXPECT_TRUE(diagnostics.isEmpty()) << qPrintable(diagnostics.join('\n'));
  }
  QObject* object(const char* name) {
    auto* result = window->findChild<QObject*>(QString::fromLatin1(name));
    EXPECT_NE(result, nullptr) << name;
    return result;
  }
  QQuickItem* focusItem(const char* name) {
    auto* item = qobject_cast<QQuickItem*>(object(name));
    if (QString::fromLatin1(name).endsWith("Button") &&
        (QString::fromLatin1(name) == "rebootButton" || QString::fromLatin1(name) == "powerButton")) {
      return evaluate(item, "focusTarget").value<QQuickItem*>();
    }
    return item;
  }
  void checkCycle(const QStringList& names) {
    auto* first = focusItem(qPrintable(names.first()));
    ASSERT_NE(first, nullptr);
    first->forceActiveFocus(Qt::TabFocusReason);
    for (int direction : {1, -1}) {
      for (int step = 1; step <= names.size(); ++step) {
        QTest::keyClick(window, direction == 1 ? Qt::Key_Tab : Qt::Key_Backtab);
        const auto& name = names[((direction * step) + names.size()) % names.size()];
        EXPECT_EQ(window->activeFocusItem(), focusItem(qPrintable(name)))
            << qPrintable(name) << " direction " << direction;
      }
    }
  }
  static QVariant evaluate(QObject* target, const QString& expression) {
    QQmlExpression expr(qmlContext(target), target, expression);
    auto result = expr.evaluate();
    EXPECT_FALSE(expr.hasError()) << qPrintable(expr.error().toString());
    return result;
  }
  void activate(const char* name, int index) {
    auto* combo = object(name);
    ASSERT_TRUE(combo->setProperty("currentIndex", index));
    ASSERT_TRUE(QMetaObject::invokeMethod(combo, "activated", Q_ARG(int, index)));
    QCoreApplication::processEvents();
  }
  void prompt(const char* kind = "secret", const char* message = "Password") {
    transport.reply({
        {"type", "auth_message"},
        {"auth_message_type", kind},
        {"auth_message", message},
    });
    QCoreApplication::processEvents();
  }
  void captureDemo(const QString& profile) {
    const auto directory = qEnvironmentVariable("GREETER_SELECTOR_ARTIFACTS");
    if (directory.isEmpty()) {
      return;
    }
    ASSERT_TRUE(QDir{}.mkpath(directory));
    for (double scale : {1.0, 1.25}) {
      window->resize(qRound(1672 * scale), qRound(941 * scale));
      QTest::qWait(100);
      const auto image = captureWindow();
      ASSERT_FALSE(image.isNull());
      ASSERT_TRUE(image.save(directory + "/" + profile + "-" + QString::number(scale) + ".png"));
    }
  }
  void checkPasswordCaret(bool recordedOnly, bool candidate = false);
  [[nodiscard]] QImage captureWindow() const;
  void checkCaretPixels(QQuickItem* field, const char* phase, bool acceptance, int& captureIndex);
  // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes): TEST_F state.
  QTemporaryDir temporary;
  // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes): TEST_F state.
  Greeter::Config config;
  // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes): TEST_F state.
  FakeTransport transport;
  // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes): TEST_F state.
  FakeAccounts accounts;
  // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes): TEST_F state.
  FakePower power;
  // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes): TEST_F state.
  FakeFiles files;
  // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes): TEST_F state.
  std::unique_ptr<Greeter::Controller> controller;
  // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes): TEST_F state.
  std::unique_ptr<Greeter::CompositorAdapter> compositor;
  // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes): TEST_F state.
  QStringList diagnostics;
  // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes): TEST_F state.
  std::unique_ptr<QQmlApplicationEngine> engine;
  // NOLINTNEXTLINE(cppcoreguidelines-non-private-member-variables-in-classes): TEST_F state.
  QQuickWindow* window = nullptr;
};

TEST_F(RuntimeControls, SelectorEscapeKeepsCommitAndAuthentication) {
  load();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(window));
  transport.connectNow();
  prompt();
  const auto requests = transport.sent.size();
  for (const auto* name : {"userSelector", "sessionSelector", "keyboardSelector"}) {
    auto* combo = focusItem(name);
    combo->forceActiveFocus(Qt::TabFocusReason);
    const auto committed = combo->property("currentIndex").toInt();
    QTest::keyClick(window, Qt::Key_Space);
    ASSERT_TRUE(QTest::qWaitFor([&] { return evaluate(combo, "popup.opened").toBool(); }));
    if (combo == object("userSelector")) {
      EXPECT_TRUE(
          evaluate(combo, "popup.contentItem.currentItem.selected && popup.contentItem.currentItem.keyboardCursor")
              .toBool());
    }
    QTest::keyClick(window, Qt::Key_Down);
    EXPECT_NE(combo->property("highlightedIndex").toInt(), committed);
    EXPECT_EQ(combo->property("currentIndex").toInt(), committed);
    if (combo == object("userSelector")) {
      EXPECT_TRUE(
          evaluate(combo, "!popup.contentItem.currentItem.selected && popup.contentItem.currentItem.keyboardCursor")
              .toBool());
    }
    QTest::keyClick(window, Qt::Key_Escape);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !evaluate(combo, "popup.visible").toBool(); }));
    EXPECT_EQ(combo->property("currentIndex").toInt(), committed);
    EXPECT_EQ(controller->state(), "input-prompt");
    EXPECT_EQ(transport.sent.size(), requests);
  }
}

TEST_F(RuntimeControls, KeyboardRevealHoldReleaseAndFocusLoss) {
  load();
  transport.connectNow();
  prompt();
  auto* response = object("responseField");
  auto* reveal = qobject_cast<QQuickItem*>(object("revealButton"));
  response->setProperty("text", "disposable reveal sample");
  const auto sent = transport.sent.size();
  reveal->forceActiveFocus(Qt::TabFocusReason);
  QTest::keyPress(window, Qt::Key_Space);
  EXPECT_EQ(response->property("echoMode").toInt(), 0);
  QKeyEvent repeatRelease(QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier, QString{}, true);
  QCoreApplication::sendEvent(window, &repeatRelease);
  EXPECT_EQ(response->property("echoMode").toInt(), 0);
  QTest::keyRelease(window, Qt::Key_Space);
  EXPECT_EQ(response->property("echoMode").toInt(), 2);
  QTest::keyPress(window, Qt::Key_Space);
  EXPECT_EQ(response->property("echoMode").toInt(), 0);
  qobject_cast<QQuickItem*>(response)->forceActiveFocus(Qt::TabFocusReason);
  EXPECT_EQ(response->property("echoMode").toInt(), 2);
  QTest::keyRelease(window, Qt::Key_Space);
  EXPECT_EQ(transport.sent.size(), sent);
}

TEST_F(RuntimeControls, KeyboardCycleIncludesAccountBothDirections) {
  load();
  transport.connectNow();
  prompt();
  power.capabilitiesNow(true, true);
  QCoreApplication::processEvents();
  auto* response = qobject_cast<QQuickItem*>(object("responseField"));
  response->forceActiveFocus(Qt::TabFocusReason);
  QTest::keyClick(window, Qt::Key_Backtab);
  EXPECT_EQ(window->activeFocusItem(), object("userSelector"));
  QTest::keyClick(window, Qt::Key_Tab);
  EXPECT_EQ(window->activeFocusItem(), response);
}

TEST_F(RuntimeControls, CompleteCycleSkipsCompactAndDisabledActions) {
  load();
  transport.connectNow();
  prompt();
  power.capabilitiesNow(true, true);
  QCoreApplication::processEvents();
  const QStringList inputs{
      "userSelector", "responseField", "revealButton", "primaryButton", "sessionSelector", "keyboardSelector",
  };
  checkCycle(inputs + QStringList{"rebootButton", "powerButton"});
  window->resize(850, 941);
  QCoreApplication::processEvents();
  checkCycle(inputs);
  window->resize(1672, 941);
  power.capabilitiesNow(false, true);
  QCoreApplication::processEvents();
  checkCycle(inputs + QStringList{"rebootButton"});
  object("keyboardSelector")->setProperty("enabled", false);
  power.capabilitiesNow(false, false);
  QCoreApplication::processEvents();
  checkCycle(inputs.sliced(0, 5));
}

TEST_F(RuntimeControls, SingleAccountAndManualCycles) {
  load(false, {}, false);
  transport.connectNow();
  prompt();
  checkCycle({
      "responseField",
      "revealButton",
      "primaryButton",
      "sessionSelector",
      "keyboardSelector",
  });
}

TEST_F(RuntimeControls, ManualUsernameCycleAndPromptFocus) {
  load(true);
  EXPECT_FALSE(object("singleAccountLabel")->property("visible").toBool());
  checkCycle({"usernameField", "sessionSelector", "keyboardSelector"});
  object("usernameField")->setProperty("text", "alice");
  checkCycle({
      "usernameField",
      "primaryButton",
      "sessionSelector",
      "keyboardSelector",
  });
  QMetaObject::invokeMethod(object("usernameField"), "accepted");
  transport.connectNow();
  prompt();
  ASSERT_TRUE(QTest::qWaitFor([&] { return window->activeFocusItem() == object("responseField"); }));
  checkCycle({
      "responseField",
      "revealButton",
      "primaryButton",
      "sessionSelector",
      "keyboardSelector",
  });
}

TEST_F(RuntimeControls, RevealCancellationHidingDisablingAndDeactivation) {
  load();
  transport.connectNow();
  prompt();
  auto* response = object("responseField");
  auto* reveal = focusItem("revealButton");
  const auto sent = transport.sent.size();
  for (const auto& cancel : {
           QString("canceled()"),
           QString("enabled = false"),
           QString("visible = false"),
       }) {
    reveal->setProperty("enabled", true);
    reveal->setProperty("visible", true);
    reveal->forceActiveFocus(Qt::TabFocusReason);
    QTest::keyPress(window, Qt::Key_Space);
    ASSERT_EQ(response->property("echoMode").toInt(), 0);
    evaluate(reveal, cancel);
    EXPECT_EQ(response->property("echoMode").toInt(), 2);
    QTest::keyRelease(window, Qt::Key_Space);
  }
  reveal->setProperty("visible", true);
  reveal->forceActiveFocus(Qt::TabFocusReason);
  QTest::keyPress(window, Qt::Key_Space);
  QWindow other;
  other.show();
  other.requestActivate();
  ASSERT_TRUE(QTest::qWaitFor([&] { return !window->isActive(); }));
  EXPECT_EQ(response->property("echoMode").toInt(), 2);
  QTest::keyRelease(window, Qt::Key_Space);
  other.hide();
  window->requestActivate();
  ASSERT_TRUE(QTest::qWaitFor([&] { return window->isActive(); }));
  reveal->forceActiveFocus(Qt::TabFocusReason);
  QTest::keyClick(window, Qt::Key_Return);
  EXPECT_EQ(transport.sent.size(), sent);
  // Mouse events are delivered directly to the isolated offscreen test window.
  const auto point = reveal->mapToScene(QPointF(reveal->width() / 2, reveal->height() / 2)).toPoint();
  QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, point);
  EXPECT_EQ(response->property("echoMode").toInt(), 0);
  QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, point);
  EXPECT_EQ(response->property("echoMode").toInt(), 2);
  EXPECT_EQ(transport.sent.size(), sent);
}

TEST_F(RuntimeControls, AccountRowsFallbackLongNamesAndSelectionFocus) {
  accounts.records[0].display_name = QString(160, 'A');
  QImage avatar(16, 16, QImage::Format_RGB32);
  avatar.fill(Qt::cyan);
  const auto avatarPath = temporary.filePath("alice.png");
  ASSERT_TRUE(avatar.save(avatarPath));
  accounts.records[0].avatar = avatarPath;
  load();
  EXPECT_EQ(object("userAvatar")->property("source").toUrl(), QUrl("file:" + avatarPath));
  transport.connectNow();
  prompt();
  auto* selector = object("userSelector");
  EXPECT_TRUE(hasOrigin(selector, "/Holonight/Controls/HnIconComboBox.qml"));
  EXPECT_EQ(object("userAvatar")->property("width").toDouble(), 132);
  EXPECT_GT(evaluate(selector, "indicator.width").toDouble(), 0);
  evaluate(selector, "popup.open()");
  ASSERT_TRUE(QTest::qWaitFor([&] { return evaluate(selector, "popup.opened").toBool(); }));
  auto* row = evaluate(selector, "popup.contentItem.currentItem").value<QObject*>();
  ASSERT_NE(row, nullptr);
  EXPECT_TRUE(hasOrigin(row, "/Holonight/Controls/HnListDelegate.qml"));
  EXPECT_EQ(evaluate(row, "contentItem.children[1].color"), row->property("contentForeground"));
  EXPECT_TRUE(evaluate(row, "contentItem.children[1].truncated").toBool());
  EXPECT_TRUE(evaluate(row,
                       "contentItem.children[0].fallbackSource.toString()."
                       "endsWith('no-avatar.png')")
                  .toBool());
  EXPECT_LE(row->property("width").toDouble(), selector->property("width").toDouble());
  evaluate(selector, "popup.close()");
  activate("userSelector", 1);
  EXPECT_TRUE(object("userAvatar")->property("source").toUrl().isEmpty());
  transport.reply({{"type", "success"}});
  transport.connectNow();
  EXPECT_EQ(transport.sent.last().value("username"), "bob");
  prompt();
  ASSERT_TRUE(QTest::qWaitFor([&] { return window->activeFocusItem() == object("responseField"); }));
  activate("sessionSelector", 1);
  EXPECT_EQ(window->activeFocusItem(), object("responseField"));
}

TEST_F(RuntimeControls, SemanticDisabledFooterAndPowerPresentation) {
  load();
  auto* footer = object("keyboardSelector");
  footer->setProperty("enabled", false);
  evaluate(footer, "down = true");
  EXPECT_EQ(evaluate(footer, "background.color").value<QColor>().alpha(), 0);
  EXPECT_EQ(evaluate(footer, "background.border.width").toInt(), 0);
  EXPECT_EQ(evaluate(footer, "contentItem.children[0].resolvedColor"),
            evaluate(footer, "contentItem.children[1].color"));
  EXPECT_EQ(evaluate(footer, "indicator.resolvedColor"), evaluate(footer, "contentItem.children[1].color"));
  power.capabilitiesNow(true, true);
  auto* reboot = object("rebootButton");
  auto* poweroff = object("powerButton");
  EXPECT_EQ(reboot->property("width"), poweroff->property("width"));
  for (auto* action : {reboot, poweroff}) {
    auto* icon = action->findChild<QQuickItem*>("systemActionIcon");
    ASSERT_NE(icon, nullptr);
    EXPECT_EQ(icon->property("size").toInt(), 32);
    EXPECT_EQ(evaluate(action, "children[0].data[0].fillColor").value<QColor>().alpha(), 0);
    EXPECT_GT(evaluate(action, "children[0].data[0].strokeWidth").toDouble(), 0);
  }
  EXPECT_EQ(power.offs, 0);
  EXPECT_EQ(power.reboots, 0);
}

TEST_F(RuntimeControls, PowerIconsRemainSquareAndCenteredAtWindowScales) {
  load();
  power.capabilitiesNow(true, true);
  for (const QSize size : {QSize(1672, 941), QSize(2090, 1176)}) {
    SCOPED_TRACE(QString("%1x%2").arg(size.width()).arg(size.height()).toStdString());
    window->resize(size);
    QCoreApplication::processEvents();
    const int expectedSize = size.width() == 1672 ? 32 : 40;
    for (const auto* name : {"rebootButton", "powerButton"}) {
      SCOPED_TRACE(name);
      auto* button = focusItem(name);
      ASSERT_NE(button, nullptr);
      const double expectedButtonSize = 62 * window->property("referenceScale").toDouble();
      EXPECT_DOUBLE_EQ(button->width(), expectedButtonSize);
      EXPECT_DOUBLE_EQ(button->height(), expectedButtonSize);
      auto* icon = object(name)->findChild<QQuickItem*>("systemActionIcon");
      ASSERT_NE(icon, nullptr);
      ASSERT_TRUE(QTest::qWaitFor([&] { return icon->width() == expectedSize && icon->height() == expectedSize; }));
      const auto center = icon->mapToItem(button, QPointF(icon->width() / 2, icon->height() / 2));
      EXPECT_NEAR(center.x(), button->width() / 2, 0.5);
      EXPECT_NEAR(center.y(), button->height() / 2, 0.5);
    }
  }
  captureDemo("power-icons");
}

TEST_F(RuntimeControls, AccountFeedbackAndContentSizedFooter) {
  load();
  for (const auto* name : {"userSelector", "keyboardSelector", "sessionSelector"}) {
    auto* selector = object(name);
    EXPECT_EQ(evaluate(selector, "indicator.width").toInt(), 24);
    EXPECT_EQ(evaluate(selector, "indicator.height").toInt(), 24);
  }
  auto* account = focusItem("userSelector");
  EXPECT_EQ(evaluate(account, "background.color").value<QColor>().alpha(), 0);
  EXPECT_EQ(evaluate(account, "background.border.width").toInt(), 0);
  account->forceActiveFocus(Qt::TabFocusReason);
  EXPECT_GT(evaluate(account, "background.border.width").toInt(), 0);
  focusItem("responseField")->forceActiveFocus(Qt::MouseFocusReason);
  account->forceActiveFocus(Qt::MouseFocusReason);
  evaluate(account, "popup.open()");
  EXPECT_EQ(evaluate(account, "background.border.width").toInt(), 0);
  evaluate(account, "popup.close()");
  auto* keyboard = object("keyboardSelector");
  auto* session = object("sessionSelector");
  QTest::qWait(30);
  EXPECT_FALSE(evaluate(keyboard, "contentItem.children[1].truncated").toBool());
  for (double scale : {0.78, 1.0, 1.25}) {
    object("loginPanel")->setProperty("scale", scale);
    keyboard->setProperty("displayText", "US");
    QTest::qWait(30);
    const double shortWidth = keyboard->property("width").toDouble();
    EXPECT_NEAR(shortWidth, keyboard->property("naturalWidth").toDouble(), 1);
    EXPECT_GT(session->property("width").toDouble(), shortWidth);
    keyboard->setProperty("displayText", QString(100, 'W'));
    session->setProperty("displayText", QString(100, 'S'));
    QTest::qWait(30);
    EXPECT_GT(keyboard->property("width").toDouble(), shortWidth);
    EXPECT_TRUE(evaluate(keyboard, "contentItem.children[1].truncated").toBool());
    EXPECT_TRUE(evaluate(session, "contentItem.children[1].truncated").toBool());
    EXPECT_GT(session->property("width").toDouble(), 100);
  }
}

TEST_F(RuntimeControls, BundledOutlineIconsLoad) {
  load(false, {}, true, "wrong-password");
  captureDemo("multiple");
  auto* icon = object("revealIcon");
  for (const auto* name :
       {"user", "eye", "eye-off", "session", "keyboard", "warning", "reboot", "shutdown", "chevron-down"}) {
    const auto source = QString("qrc:/qt/qml/Holonight/Greeter/qml/icons/%1.svg").arg(name);
    EXPECT_TRUE(QFile::exists(source.mid(3))) << name;
    icon->setProperty("source", QUrl(source));
    ASSERT_TRUE(QTest::qWaitFor([&] { return evaluate(icon, "children[0].status === Image.Ready").toBool(); })) << name;
    EXPECT_FALSE(icon->property("hasError").toBool()) << name;
  }
}

// Blink changes are confined to this test and restored even on assertion
// failure.
class SteadyCaret {
 public:
  SteadyCaret() : previous(QGuiApplication::styleHints()->cursorFlashTime()) {
    QGuiApplication::styleHints()->setCursorFlashTime(0);
  }
  SteadyCaret(const SteadyCaret&) = delete;
  SteadyCaret& operator=(const SteadyCaret&) = delete;
  SteadyCaret(SteadyCaret&&) = delete;
  SteadyCaret& operator=(SteadyCaret&&) = delete;
  ~SteadyCaret() { QGuiApplication::styleHints()->setCursorFlashTime(previous); }

 private:
  int previous;
};

TEST_F(RuntimeControls, PasswordCaretPixels) { checkPasswordCaret(false); }

// UQC-217: retained failing shared-renderer reproduction, explicitly opt in
// until an upstream repair is available. Do not weaken the visibility
// assertion.
TEST_F(RuntimeControls, DISABLED_PasswordCaretRecordedGeometry) { checkPasswordCaret(true); }

// UQC-218: rejected for text softening. Pixel visibility is necessary but
// not sufficient for acceptance; retain this experiment outside ordinary CI.
TEST_F(RuntimeControls, DISABLED_PasswordCaretLayerCandidate) { checkPasswordCaret(true, true); }

QImage caretDifference(const QImage& cursor_on, const QImage& cursor_off) {
  QImage difference(cursor_on.size(), QImage::Format_RGB32);
  difference.fill(Qt::black);
  for (int row = 0; row < cursor_on.height(); ++row) {
    for (int column = 0; column < cursor_on.width(); ++column) {
      if (cursor_on.pixel(column, row) != cursor_off.pixel(column, row)) {
        difference.setPixelColor(column, row, Qt::white);
      }
    }
  }
  return difference;
}

int changedCaretPixels(const QImage& cursor_on, const QImage& cursor_off, const QRect& region) {
  int changed = 0;
  const auto bounded = region.intersected(cursor_on.rect());
  for (int row = bounded.top(); row <= bounded.bottom(); ++row) {
    for (int column = bounded.left(); column <= bounded.right(); ++column) {
      if (cursor_on.pixel(column, row) != cursor_off.pixel(column, row)) {
        ++changed;
      }
    }
  }
  return changed;
}

QImage RuntimeControls::captureWindow() const {
  window->update();
  QCoreApplication::processEvents();
  return window->grabWindow();
}

void RuntimeControls::checkCaretPixels(QQuickItem* field, const char* phase, bool acceptance, int& captureIndex) {
  SCOPED_TRACE(phase);
  QCoreApplication::processEvents();
  const auto cursor_on = captureWindow();
  const auto cursor = field->property("cursorRectangle").toRectF();
  const auto mapped = field->mapRectToScene(cursor);
  const double dpr = window->devicePixelRatio();
  const QRect region = QRectF(mapped.x() * dpr, mapped.y() * dpr, mapped.width() * dpr, mapped.height() * dpr)
                           .adjusted(-2, -2, 2, 2)
                           .toAlignedRect();
  QCoreApplication::processEvents();
  const bool visible = field->property("cursorVisible").toBool();
  field->setProperty("cursorVisible", false);
  const auto cursor_off = captureWindow();
  field->setProperty("cursorVisible", visible);
  ASSERT_FALSE(cursor_on.isNull());
  ASSERT_EQ(cursor_on.size(), cursor_off.size());
  const QString artifacts = qEnvironmentVariable("GREETER_CARET_ARTIFACTS");
  if (!artifacts.isEmpty()) {
    ASSERT_TRUE(QDir{}.mkpath(artifacts));
    const QString base =
        artifacts + QLatin1Char('/') + QString::number(captureIndex++) + QLatin1Char('-') + QString::fromLatin1(phase);
    ASSERT_TRUE(cursor_on.save(base + "-on.png"));
    ASSERT_TRUE(cursor_off.save(base + "-off.png"));
    const QImage difference = caretDifference(cursor_on, cursor_off);
    ASSERT_TRUE(difference.save(base + "-diff.png"));
  }
  const int changed = changedCaretPixels(cursor_on, cursor_off, region);
  qInfo() << "CARET_PIXELS" << phase << "focus" << field->hasActiveFocus() << "visible" << visible << "size"
          << field->size() << "font" << field->property("font") << "padding" << field->property("leftPadding")
          << field->property("rightPadding") << field->property("topPadding") << field->property("bottomPadding")
          << "cursor" << cursor << "mapped" << mapped << "dpr" << dpr << "pixels" << changed;
  for (auto* ancestor = field; ancestor != nullptr; ancestor = ancestor->parentItem()) {
    qInfo() << "CARET_ANCESTOR" << ancestor->objectName() << "scale" << ancestor->scale() << "clip" << ancestor->clip()
            << "bounds" << ancestor->mapRectToScene(ancestor->boundingRect()) << "clipRect"
            << ancestor->mapRectToScene(ancestor->clipRect()) << "itemRect"
            << ancestor->mapRectToScene(QRectF({}, ancestor->size()));
  }
  if (field->hasActiveFocus()) {
    EXPECT_TRUE(visible);
    if (acceptance) {
      EXPECT_GT(changed, 0);
    }
  } else {
    EXPECT_FALSE(visible);
    EXPECT_EQ(changed, 0);
  }
}

void RuntimeControls::checkPasswordCaret(bool recordedOnly, bool candidate) {
  SteadyCaret steady;
  load();
  transport.connectNow();
  prompt();
  auto* response = focusItem("responseField");
  if (candidate) {
    evaluate(response, "layer.enabled = true");
    evaluate(response, "layer.smooth = true");
  }
  ASSERT_TRUE(QTest::qWaitFor([&] { return response->hasActiveFocus() && response->width() > 0; }));
  ASSERT_NEAR(window->devicePixelRatio(), qEnvironmentVariable("QT_SCALE_FACTOR").toDouble(), 0.01);
  qInfo() << "CARET_BACKEND" << window->rendererInterface()->graphicsApi();
  if (qEnvironmentVariableIsSet("GREETER_CARET_GRAPHICS")) {
    EXPECT_EQ(window->rendererInterface()->graphicsApi(), QSGRendererInterface::OpenGL);
    QFile maps("/proc/self/maps");
    ASSERT_TRUE(maps.open(QIODevice::ReadOnly));
    EXPECT_TRUE(maps.readAll().contains("/platformthemes/libqholonight.so"));
  }
  auto capture = [this] { return captureWindow(); };
  // Complete the initial Wayland configure before requesting case dimensions.
  ASSERT_TRUE(QTest::qWaitForWindowExposed(window));
  ASSERT_FALSE(capture().isNull());
  int captureIndex = 0;
  auto check = [&](QQuickItem* field, const char* phase, bool acceptance = true) {
    checkCaretPixels(field, phase, acceptance, captureIndex);
  };
  const bool fractional = window->devicePixelRatio() > 1;
  const QSize recorded = fractional ? QSize(1021, 1257) : QSize(1276, 1571);
  const QList<QSize> sizes =
      recordedOnly ? QList<QSize>{recorded} : QList<QSize>{QSize(1672, 941), QSize(2560, 1600), QSize(850, 700)};
  for (const QSize size : sizes) {
    window->resize(size);
    QCoreApplication::processEvents();
    ASSERT_TRUE(QTest::qWaitFor([&] { return window->size() == size; }))
        << "actual " << window->width() << "x" << window->height();
    if (size == recorded) {
      ASSERT_DOUBLE_EQ(window->property("panelScale").toDouble(), 0.78);
      ASSERT_EQ(response->size(), QSizeF(420, 57));
      const auto cursor = response->property("cursorRectangle").toRectF();
      ASSERT_EQ(cursor, QRectF(54, 17, 1, 23));
      const auto mapped = response->mapRectToScene(cursor);
      ASSERT_NEAR(mapped.x(), fractional ? 543.136 : 771.616, 0.001);
      ASSERT_NEAR(mapped.y(), fractional ? 633.026 : 789.111, 0.001);
      ASSERT_NEAR(mapped.width(), 0.78, 0.001);
      ASSERT_NEAR(mapped.height(), 17.94, 0.001);
      qInfo() << "RECORDED_GEOMETRY" << window->size() << mapped;
    }
    if (!response->hasActiveFocus()) {
      response->forceActiveFocus(Qt::TabFocusReason);
    }
    check(response, "empty");
    QTest::keyClick(window, Qt::Key_X);
    EXPECT_EQ(response->property("length").toInt(), 1);
    EXPECT_NE(response->property("displayText"), response->property("text"));
    check(response, "populated");
    QTest::keyClick(window, Qt::Key_Backspace);
    EXPECT_EQ(response->property("length").toInt(), 0);
    check(response, "cleared");
    focusItem("revealButton")->forceActiveFocus(Qt::TabFocusReason);
    check(response, "unfocused");
    QTest::keyPress(window, Qt::Key_Space);
    EXPECT_EQ(response->property("echoMode").toInt(), 0);
    check(response, "revealed-unfocused");
    QTest::keyRelease(window, Qt::Key_Space);
    response->forceActiveFocus(Qt::TabFocusReason);
    EXPECT_EQ(response->property("echoMode").toInt(), 2);
    check(response, "refocused-remasked");

    if (candidate) {
      // Exercise scrolling and cursor navigation using disposable input only.
      response->setProperty("text", QString(80, QLatin1Char('x')));
      QTest::keyClick(window, Qt::Key_End);
      check(response, "long-masked-end");
      QTest::keyClick(window, Qt::Key_Home);
      EXPECT_EQ(response->property("cursorPosition").toInt(), 0);
      check(response, "long-masked-home");
      QTest::keyClick(window, Qt::Key_Right);
      EXPECT_EQ(response->property("cursorPosition").toInt(), 1);
      check(response, "long-masked-right");
      response->setProperty("echoMode", 0);
      check(response, "long-revealed");
      evaluate(response, "layer.enabled = false");
      check(response, "long-revealed-direct", false);
      evaluate(response, "layer.enabled = true");
      response->setProperty("echoMode", 2);
      check(response, "long-remasked");
      response->setProperty("text", QString{});
      check(response, "long-cleared");
      const auto position = response->position();
      const double panelScale = window->property("panelScale").toDouble();
      response->setTransformOrigin(QQuickItem::TopLeft);
      for (double scale : {0.78, 1.0, 1.25}) {
        response->setScale(scale / panelScale);
        for (int quarter = 0; quarter <= 4; ++quarter) {
          const double shift = quarter / (4.0 * window->devicePixelRatio());
          response->setPosition(position + QPointF(shift / panelScale, shift / panelScale));
          const auto mapped = response->mapRectToScene(response->property("cursorRectangle").toRectF());
          ASSERT_NEAR(mapped.width(), scale, 0.001);
          const auto phase = QString("sweep-%1-%2").arg(scale).arg(quarter).toLatin1();
          check(response, phase.constData());
        }
      }
      response->setScale(1);
      response->setPosition(position);
      continue;
    }

    // Minimal selected-style field at the same scene position/scale, with no
    // greeter ancestors. Change font, padding and transform independently.
    QQmlComponent component(engine.get());
    component.setData(
        "import QtQuick\nimport QtQuick.Controls as Controls\n"
        "Controls.TextField { echoMode: TextInput.Password }",
        QUrl("file:///caret-reference.qml"));
    std::unique_ptr<QObject> referenceOwner(component.create());
    auto* reference = qobject_cast<QQuickItem*>(referenceOwner.get());
    ASSERT_NE(reference, nullptr) << qPrintable(component.errorString());
    reference->setParentItem(window->contentItem());
    reference->setSize(response->size());
    reference->setTransformOrigin(QQuickItem::TopLeft);
    const auto position = response->mapToScene(QPointF{});
    const auto unit = response->mapToScene(QPointF(1, 0));
    const double scale = unit.x() - position.x();
    reference->setPosition(position);
    reference->setScale(scale);
    reference->setZ(100);
    const auto defaultFont = reference->property("font");
    const auto defaultPadding = reference->property("leftPadding");
    for (const char* name : {"font", "leftPadding", "rightPadding", "topPadding", "bottomPadding"}) {
      reference->setProperty(name, response->property(name));
    }
    reference->forceActiveFocus(Qt::TabFocusReason);
    check(reference, "minimal-equivalent");
    reference->setProperty("font", defaultFont);
    check(reference, "minimal-default-font");
    reference->setProperty("font", response->property("font"));
    reference->setProperty("leftPadding", defaultPadding);
    check(reference, "minimal-default-left-padding");
    reference->setProperty("leftPadding", response->property("leftPadding"));
    reference->setPosition(QPointF(qRound(position.x()), qRound(position.y())));
    check(reference, "minimal-rounded-position", false);
    reference->setPosition(position);
    reference->setScale(1);
    // This diagnostic variant has a retained software/DPR-1.25 failure
    // outside production composition; it is not the reported scale-1 G07.
    check(reference, "minimal-unscaled", false);
    if (recordedOnly) {
      // Remove Controls entirely to locate the ownership boundary in QtQuick.
      QQmlComponent plainComponent(engine.get());
      plainComponent.setData("import QtQuick\nTextInput { echoMode: TextInput.Password }",
                             QUrl("file:///caret-qtquick-reference.qml"));
      std::unique_ptr<QObject> plainOwner(plainComponent.create());
      auto* plain = qobject_cast<QQuickItem*>(plainOwner.get());
      ASSERT_NE(plain, nullptr) << qPrintable(plainComponent.errorString());
      plain->setParentItem(window->contentItem());
      plain->setSize(response->size());
      plain->setTransformOrigin(QQuickItem::TopLeft);
      plain->setPosition(position);
      plain->setScale(scale);
      plain->setZ(101);
      for (const char* name : {
               "font",
               "color",
               "leftPadding",
               "rightPadding",
               "topPadding",
               "bottomPadding",
               "verticalAlignment",
           }) {
        ASSERT_TRUE(plain->setProperty(name, response->property(name)));
      }
      plain->forceActiveFocus(Qt::TabFocusReason);
      ASSERT_EQ(plain->property("cursorRectangle"), response->property("cursorRectangle"));
      check(plain, "plain-qtquick-equivalent");
    }
  }
}

TEST_F(RuntimeControls, PasswordInheritsSelectedStyleAndRendersStates) {
  load();
  transport.connectNow();
  prompt();
  auto* response = focusItem("responseField");
  const bool fusion = qEnvironmentVariable("QT_QUICK_CONTROLS_STYLE") == "Fusion";
  EXPECT_TRUE(hasOrigin(response, fusion ? "/Fusion/TextField.qml" : "/Holonight/TextField.qml"));
  for (bool enabled : {true, false}) {
    response->setEnabled(enabled);
    for (bool focused : {false, true}) {
      if (focused && enabled) {
        response->forceActiveFocus(Qt::TabFocusReason);
      } else {
        focusItem("sessionSelector")->forceActiveFocus(Qt::TabFocusReason);
      }
      QCoreApplication::processEvents();
      EXPECT_EQ(evaluate(response, "color").value<QColor>(),
                evaluate(response,
                         fusion ? "palette.text"
                                : (enabled ? "controlColors.colors.textPrimary" : "controlColors.colors.textDisabled"))
                    .value<QColor>());
      EXPECT_EQ(evaluate(response, "selectionColor").value<QColor>(),
                evaluate(response, fusion ? "palette.highlight" : "controlColors.colors.selection").value<QColor>());
      ASSERT_TRUE(QTest::qWaitFor([&] { return response->width() > 0 && response->height() > 0; }));
      const auto grab = response->grabToImage();
      ASSERT_FALSE(grab.isNull());
      QSignalSpy ready(grab.data(), &QQuickItemGrabResult::ready);
      ASSERT_TRUE(ready.wait());
      const auto image = grab->image();
      ASSERT_FALSE(image.isNull());
      const QColor pixel = image.pixelColor(image.width() / 3, image.height() / 2);
      EXPECT_GT(pixel.alpha(), 0);
      qInfo() << "PASSWORD_RENDER" << (fusion ? "Fusion" : "Holonight") << "dpr" << window->devicePixelRatio()
              << "enabled" << enabled << "focus" << response->hasActiveFocus() << "pixel" << pixel << "text"
              << evaluate(response, "color").value<QColor>();
    }
  }
}

TEST_F(RuntimeControls, SelectedImplementationsAndCompositePainting) {
  load();
  ASSERT_NE(window, nullptr);
  const QString prefix =
      qEnvironmentVariable("QT_QUICK_CONTROLS_STYLE") == "Fusion" ? "/QtQuick/Controls/Fusion/" : "/Holonight/";
  EXPECT_TRUE(hasOrigin(window, prefix + "ApplicationWindow.qml"));
  EXPECT_TRUE(hasOrigin(object("userSelector"), prefix + "ComboBox.qml"));
  EXPECT_TRUE(hasOrigin(object("responseField"), prefix + "TextField.qml"));
  EXPECT_TRUE(object("primaryButton")->property("highlighted").toBool());
  EXPECT_TRUE(hasOrigin(object("primaryButton"), prefix + "Button.qml"));
  EXPECT_TRUE(hasOrigin(object("sessionSelector"), "/Holonight/Controls/HnIconComboBox.qml"));
  EXPECT_TRUE(hasOrigin(object("sessionSelector"), prefix + "ComboBox.qml"));
  EXPECT_TRUE(hasOrigin(object("userAvatar"), "/Holonight/Controls/HnAvatar.qml"));
  EXPECT_EQ(window->color(), QColor("#050b18"));
  auto* selector = object("sessionSelector");
  EXPECT_EQ(selector->property("iconRole").toString(), "");
  EXPECT_TRUE(evaluate(selector, "contentItem.children[0].source.toString().endsWith('session.svg')").toBool());
  QFile maps("/proc/self/maps");
  ASSERT_TRUE(maps.open(QIODevice::ReadOnly));
  auto contents = maps.readAll();
  const QByteArray root = QByteArray(HOLONIGHT_QML_IMPORT_PATH) + "/Holonight/";
  for (const auto* module : {
           "Core/libholonight_core_qml.so",
           "Controls/libholonight_controls_qml.so",
       }) {
    EXPECT_TRUE(contents.contains(root + module));
  }
  EXPECT_EQ(contents.contains(root + "libholonight_qml.so"), prefix == "/Holonight/");
}

TEST_F(RuntimeControls, UserSessionPasswordOtpFingerprintAndCancellation) {
  load();
  ASSERT_NE(window, nullptr);
  EXPECT_EQ(controller->state(), "connecting");
  transport.connectNow();
  prompt();
  auto* response = object("responseField");
  EXPECT_TRUE(response->property("visible").toBool());
  EXPECT_EQ(response->property("echoMode").toInt(), 2);
  response->setProperty("text", "test-password");
  EXPECT_NE(response->property("displayText").toString(), "test-password");
  QMetaObject::invokeMethod(response, "accepted");
  EXPECT_EQ(transport.sent.last().value("response"), "test-password");
  EXPECT_TRUE(response->property("text").toString().isEmpty());
  prompt("visible", "OTP");
  EXPECT_EQ(response->property("echoMode").toInt(), 0);
  response->setProperty("text", "123456");
  QMetaObject::invokeMethod(object("primaryButton"), "clicked");
  EXPECT_EQ(transport.sent.last().value("response"), "123456");
  prompt("info", "Touch fingerprint sensor");
  EXPECT_EQ(controller->state(), "informational-prompt");
  EXPECT_FALSE(response->property("visible").toBool());
  controller->restartAuthentication();
  EXPECT_EQ(transport.cancellations, 1);
  transport.reply({{"type", "success"}});
  transport.connectNow();
  prompt();
  activate("userSelector", 1);
  transport.reply({{"type", "success"}});
  transport.connectNow();
  EXPECT_EQ(transport.sent.last().value("username"), "bob");
  activate("sessionSelector", 3);
  EXPECT_EQ(controller->selectedSession(), "session-2");
  prompt();
  controller->respond("wrong");
  transport.reply({
      {"type", "error"},
      {"error_type", "auth_error"},
      {"description", "backend detail"},
  });
  EXPECT_FALSE(controller->status().contains("backend detail"));
  transport.reply({{"type", "success"}});
  QMetaObject::invokeMethod(object("primaryButton"), "clicked");
  transport.connectNow();
  prompt();
  EXPECT_EQ(controller->state(), "input-prompt");
  EXPECT_TRUE(response->property("visible").toBool());
}

TEST_F(RuntimeControls, SuccessfulAuthenticationDisablesSelectorsAndPersistsFakeSession) {
  load();
  ASSERT_NE(window, nullptr);
  transport.connectNow();
  prompt();
  auto* response = object("responseField");
  response->setProperty("text", "test-password");
  QMetaObject::invokeMethod(object("primaryButton"), "clicked");
  transport.reply({{"type", "success"}});
  EXPECT_EQ(controller->state(), "starting");
  EXPECT_FALSE(object("userSelector")->property("enabled").toBool());
  EXPECT_FALSE(object("sessionSelector")->property("enabled").toBool());
  EXPECT_EQ(transport.sent.last().value("type"), "start_session");
  EXPECT_EQ(files.saveCalls, 0);
  QSignalSpy started(controller.get(), &Greeter::Controller::sessionStarted);
  transport.reply({{"type", "success"}});
  EXPECT_EQ(started.count(), 1);
  EXPECT_EQ(files.saveCalls, 1);
  EXPECT_EQ(controller->state(), "authenticated");
}

TEST_F(RuntimeControls, ManualEntryAndConfigurationErrors) {
  load(true);
  ASSERT_NE(window, nullptr);
  auto* username = object("usernameField");
  EXPECT_TRUE(username->property("visible").toBool());
  EXPECT_FALSE(object("primaryButton")->property("enabled").toBool());
  username->setProperty("text", "manual-user");
  EXPECT_TRUE(object("primaryButton")->property("enabled").toBool());
  QMetaObject::invokeMethod(username, "accepted");
  transport.connectNow();
  EXPECT_EQ(transport.sent.last().value("username"), "manual-user");
}

TEST_F(RuntimeControls, InvalidConfigurationDisablesAuthenticationAndSessions) {
  load(true, "Invalid configuration");
  ASSERT_NE(window, nullptr);
  EXPECT_FALSE(object("usernameField")->property("enabled").toBool());
  EXPECT_FALSE(object("primaryButton")->property("enabled").toBool());
  EXPECT_FALSE(object("sessionSelector")->property("enabled").toBool());
  EXPECT_TRUE(transport.sent.isEmpty());
}

TEST_F(RuntimeControls, SingleDemoAccountRemainsVisibleAndSkipsSelectorFocus) {
  load(false, {}, false, "wrong-password");
  captureDemo("single");
  ASSERT_NE(window, nullptr);
  auto* selector = object("userSelector");
  EXPECT_EQ(selector->property("count").toInt(), 1);
  EXPECT_EQ(selector->property("displayText").toString(), "Alice Morgan");
  EXPECT_FALSE(selector->property("visible").toBool());
  auto* label = object("singleAccountLabel");
  EXPECT_TRUE(label->property("visible").toBool());
  EXPECT_EQ(label->property("text").toString(), "Alice Morgan");
  QCoreApplication::processEvents();
  checkCycle({
      "responseField",
      "revealButton",
      "primaryButton",
      "sessionSelector",
      "keyboardSelector",
      "rebootButton",
      "powerButton",
  });
  controller->respond("wrong");
  EXPECT_EQ(controller->status(), "Authentication failed");
  EXPECT_EQ(accounts.calls, 0);
  EXPECT_TRUE(transport.path.isEmpty());
  EXPECT_TRUE(transport.sent.isEmpty());
  EXPECT_EQ(transport.cancellations, 0);
  EXPECT_EQ(transport.disconnections, 0);
  EXPECT_EQ(power.queries, 0);
  EXPECT_EQ(power.offs, 0);
  EXPECT_EQ(power.reboots, 0);
  EXPECT_EQ(files.saveCalls, 0);
}

TEST_F(RuntimeControls, DemoRendersRepeatedFailuresAndSimulatesActions) {
  load(false, {}, true, "wrong-password");
  ASSERT_NE(window, nullptr);
  ASSERT_TRUE(QTest::qWaitForWindowExposed(window));
  EXPECT_EQ(object("userSelector")->property("count").toInt(), 3);
  EXPECT_TRUE(object("userSelector")->property("enabled").toBool());
  checkCycle({
      "userSelector",
      "responseField",
      "revealButton",
      "primaryButton",
      "sessionSelector",
      "keyboardSelector",
      "rebootButton",
      "powerButton",
  });
  for (int attempt = 0; attempt < 3; ++attempt) {
    object("responseField")->setProperty("text", "discard on user switch");
    activate("userSelector", (attempt + 1) % 3);
    EXPECT_EQ(object("userSelector")->property("currentValue").toString(),
              QStringList({"bob", "charlie", "alice"})[attempt]);
    EXPECT_EQ(controller->state(), "input-prompt");
    EXPECT_TRUE(controller->status().isEmpty());
    EXPECT_TRUE(object("responseField")->property("text").toString().isEmpty());
    object("responseField")->setProperty("text", "wrong");
    QMetaObject::invokeMethod(object("primaryButton"), "clicked");
    QCoreApplication::processEvents();
    EXPECT_EQ(object("loginStatus")->property("text").toString(), "Authentication failed");
    EXPECT_TRUE(object("loginStatus")->property("visible").toBool());
    EXPECT_EQ(object("loginStatus")->property("color").value<QColor>(),
              evaluate(object("loginStatus"), "HoloniightPalette.error").value<QColor>());
    EXPECT_TRUE(object("primaryButton")->property("enabled").toBool());
    EXPECT_TRUE(object("responseField")->property("text").toString().isEmpty());
  }
  EXPECT_FALSE(window->grabWindow().isNull());
  for (const auto* button : {"rebootButton", "powerButton"}) {
    QMetaObject::invokeMethod(object(button), "clicked");
    EXPECT_FALSE(window->property("pendingPowerAction").toString().isEmpty());
    QMetaObject::invokeMethod(window, "confirmPowerAction");
    const QString expected = QString::fromLatin1(button) == "rebootButton" ? "Reboot simulated in demo mode"
                                                                           : "Shutdown simulated in demo mode";
    ASSERT_TRUE(QTest::qWaitFor([&] { return controller->status() == expected; }));
  }
  activate("keyboardSelector", 1);
  EXPECT_EQ(compositor->keyboardLayoutId(), "de");
  EXPECT_TRUE(transport.path.isEmpty());
  EXPECT_TRUE(transport.sent.isEmpty());
  EXPECT_EQ(transport.cancellations, 0);
  EXPECT_EQ(transport.disconnections, 0);
  EXPECT_EQ(power.queries, 0);
  EXPECT_EQ(power.offs, 0);
  EXPECT_EQ(power.reboots, 0);
  EXPECT_EQ(files.saveCalls, 0);
}

TEST_F(RuntimeControls, PowerConfirmationUsesOnlyFakeService) {
  load();
  ASSERT_NE(window, nullptr);
  EXPECT_FALSE(object("rebootButton")->property("enabled").toBool());
  power.capabilitiesNow(true, true);
  EXPECT_TRUE(object("rebootButton")->property("enabled").toBool());
  QMetaObject::invokeMethod(object("rebootButton"), "clicked");
  EXPECT_EQ(window->property("pendingPowerAction").toString(), "reboot");
  EXPECT_EQ(power.reboots, 0);
  QMetaObject::invokeMethod(window, "cancelPowerConfirmation");
  EXPECT_TRUE(window->property("pendingPowerAction").toString().isEmpty());
  QMetaObject::invokeMethod(object("powerButton"), "clicked");
  QMetaObject::invokeMethod(window, "confirmPowerAction");
  ASSERT_TRUE(QTest::qWaitFor([&] { return power.offs == 1; }));
  EXPECT_EQ(power.reboots, 0);
}

TEST_F(RuntimeControls, KeyboardSelectorCapturesIpcAndPreservesSelectionOnFailure) {
  load();
  ASSERT_NE(window, nullptr);
  const auto oldPath = qgetenv("PATH");
  QFile script(temporary.filePath("hyprctl"));
  ASSERT_TRUE(script.open(QIODevice::WriteOnly));
  script.write("#!/bin/sh\nprintf '%s\\n' \"$@\" > \"$0.args\"\nexit 0\n");
  script.close();
  ASSERT_TRUE(script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
  qputenv("PATH", temporary.path().toUtf8());
  activate("keyboardSelector", 1);
  EXPECT_EQ(compositor->keyboardLayoutId(), "de");
  QFile args(script.fileName() + ".args");
  ASSERT_TRUE(args.open(QIODevice::ReadOnly));
  EXPECT_EQ(args.readAll(), "switchxkblayout\nall\n1\n");
  ASSERT_TRUE(script.open(QIODevice::WriteOnly | QIODevice::Truncate));
  script.write("#!/bin/sh\nexit 1\n");
  script.close();
  activate("keyboardSelector", 0);
  EXPECT_EQ(compositor->keyboardLayoutId(), "de");
  EXPECT_EQ(object("keyboardSelector")->property("currentIndex").toInt(), 1);
  qputenv("PATH", oldPath);
}

TEST_F(RuntimeControls, ResponsiveLayoutAndScaledPopupOverflowReachability) {
  load();
  ASSERT_NE(window, nullptr);
  EXPECT_EQ(window->size(), QSize(1672, 941));
  auto* selector = object("sessionSelector");
  for (const QSize size : {
           QSize(1672, 941),
           QSize(899, 941),
           QSize(900, 941),
           QSize(2200, 1200),
       }) {
    window->resize(size);
    QCoreApplication::processEvents();
    EXPECT_EQ(window->property("compact").toBool(), size.width() < 900);
    for (double scale : {0.78, 1.0, 1.25}) {
      object("loginPanel")->setProperty("scale", scale);
      for (bool above : {false, true}) {
        QCoreApplication::processEvents();
        const double targetY = above ? size.height() - (56 * scale) - 10 : 10;
        auto* panel = object("loginPanel");
        panel->setProperty("y", panel->property("y").toDouble() + targetY -
                                    qobject_cast<QQuickItem*>(selector)->mapToScene(QPointF{}).y());
        auto* popup = evaluate(selector, "popup").value<QObject*>();
        ASSERT_NE(popup, nullptr);
        evaluate(selector, "currentIndex = 24; popup.open()");
        ASSERT_TRUE(QTest::qWaitFor([&] { return popup->property("opened").toBool(); }));
        EXPECT_NEAR(selector->property("effectiveScale").toDouble(), scale, 0.01);
        EXPECT_EQ(selector->property("delegateHeight"), selector->property("height"));
        EXPECT_NEAR(popup->property("scale").toDouble(), scale, 0.01);
        EXPECT_EQ(popup->property("opensAbove").toBool(), above);
        const double renderedTop =
            popup->property("y").toDouble() + (above ? popup->property("height").toDouble() * (1 - scale) : 0);
        EXPECT_GE(renderedTop, 0);
        EXPECT_LE(renderedTop + (popup->property("height").toDouble() * scale), size.height());
        auto* list = evaluate(selector, "popup.contentItem").value<QObject*>();
        ASSERT_NE(list, nullptr);
        ASSERT_TRUE(QTest::qWaitFor(
            [&] { return list->property("contentHeight").toDouble() > list->property("height").toDouble(); }));
        EXPECT_TRUE(list->property("interactive").toBool());
        EXPECT_EQ(list->property("currentIndex").toInt(), 24);
        EXPECT_TRUE(evaluate(list,
                             "currentItem.y >= contentY - 1 && currentItem.y + "
                             "currentItem.height <= contentY + height + 1")
                        .toBool());
        EXPECT_EQ(evaluate(list, "currentItem.height").toDouble(), selector->property("height").toDouble());
        EXPECT_TRUE(evaluate(list, "currentItem.iconSource.toString().length === 0").toBool());
        evaluate(list, "positionViewAtIndex(0, ListView.Beginning)");
        ASSERT_TRUE(QTest::qWaitFor([&] { return list->property("contentY").toDouble() <= 0.1; }));
        evaluate(list, "positionViewAtIndex(count - 1, ListView.End)");
        ASSERT_TRUE(QTest::qWaitFor([&] {
          return list->property("contentY").toDouble() + list->property("height").toDouble() >=
                 list->property("contentHeight").toDouble() - 1;
        }));
        evaluate(selector, "popup.close()");
        ASSERT_TRUE(QTest::qWaitFor([&] { return !popup->property("visible").toBool(); }));
      }
    }
  }
}

TEST(Wallpaper, SecondaryEngineLoadsTemporaryImageWithoutProviderDiscovery) {
  QTemporaryDir temporary;
  QImage image(32, 32, QImage::Format_RGB32);
  image.fill(Qt::blue);
  ASSERT_TRUE(image.save(temporary.filePath("wallpaper.png")));
  QQmlEngine engine;
  auto paths = engine.importPathList();
  paths.removeAll(QStringLiteral(HOLONIGHT_QML_IMPORT_PATH));
  engine.setImportPathList(paths);
  QQmlComponent component(&engine, QUrl("qrc:/qt/qml/Holonight/Greeter/qml/Background.qml"));
  std::unique_ptr<QObject> root(component.createWithInitialProperties({
      {"demo", false},
      {"backgroundPath", temporary.filePath("wallpaper.png")},
  }));
  ASSERT_NE(root, nullptr) << qPrintable(component.errorString());
  ASSERT_TRUE(QTest::qWaitFor([&] { return root->property("backgroundLoaded").toBool(); }));
  EXPECT_FALSE(root->property("backgroundLoadFailed").toBool());
}
}  // namespace
