/*
 * SampleMapWindowTest.cpp - GUI interaction tests for SampleMapWindow & SampleMapCanvas
 */

#include "SampleMapWindow.h"

#include "AudioDummy.h"
#include "AudioEngine.h"
#include "ConfigManager.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "MainWindow.h"
#include "NotePlayHandle.h"
#include "PatternEditor.h"
#include "Song.h"

#include <QApplication>
#include <QDir>
#include <QListWidget>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QWheelEvent>

#include <memory>

using namespace lmms;
using namespace lmms::gui;

class SampleMapWindowTest : public QObject
{
	Q_OBJECT

private slots:
	void testHoverAndScrollCyclesOverlappingDots()
	{
		SampleMapWindow win({}, QStringLiteral("Test Kit"));
		win.setPersistenceEnabled(false);
		win.resize(600, 480);
		win.show();
		QVERIFY(QTest::qWaitForWindowExposed(&win));

		// Place 3 overlapping dots right at the origin
		std::vector<SampleMapPoint> pts(3);
		pts[0].filePath = QStringLiteral("/tmp/hat_1.wav");
		pts[0].displayName = QStringLiteral("hat_1");
		pts[0].x = 0.0f; pts[0].y = 0.0f;

		pts[1].filePath = QStringLiteral("/tmp/hat_2.wav");
		pts[1].displayName = QStringLiteral("hat_2");
		pts[1].x = 0.002f; pts[1].y = 0.002f;

		pts[2].filePath = QStringLiteral("/tmp/hat_3.wav");
		pts[2].displayName = QStringLiteral("hat_3");
		pts[2].x = -0.002f; pts[2].y = 0.001f;

		win.setPointsForTesting(pts);
		auto* canvas = win.canvas();
		QVERIFY(canvas != nullptr);

		const QPointF centerScreen = canvas->mapToScreen(0.0f, 0.0f);
		QTest::mouseMove(canvas, centerScreen.toPoint());
		QCoreApplication::processEvents();

		QCOMPARE(canvas->nearbyIndices().size(), std::size_t{3});
		const int firstHovered = canvas->hoveredIndex();
		QVERIFY(firstHovered >= 0);

		// Scroll wheel while hovering over overlapping dots -> cycles nearby dots instead of zooming
		const float zoomBefore = canvas->zoom();
		QWheelEvent wheelDown(
			centerScreen,
			canvas->mapToGlobal(centerScreen.toPoint()),
			QPoint(0, 0),
			QPoint(0, -120),
			Qt::NoButton,
			Qt::NoModifier,
			Qt::NoScrollPhase,
			false);
		QCoreApplication::sendEvent(canvas, &wheelDown);

		QVERIFY(canvas->hoveredIndex() != firstHovered);
		QCOMPARE(canvas->zoom(), zoomBefore);

		// Ctrl + wheel zooms even when hovering over a dot
		QWheelEvent ctrlWheelUp(
			centerScreen,
			canvas->mapToGlobal(centerScreen.toPoint()),
			QPoint(0, 0),
			QPoint(0, 120),
			Qt::NoButton,
			Qt::ControlModifier,
			Qt::NoScrollPhase,
			false);
		QCoreApplication::sendEvent(canvas, &ctrlWheelUp);
		QVERIFY(canvas->zoom() > zoomBefore);
	}

	void testClickAuditionsAndGroupColorsBlend()
	{
		SampleMapWindow win({}, QStringLiteral("Color Test"));
		win.setPersistenceEnabled(false);
		win.resize(600, 480);
		win.show();
		QVERIFY(QTest::qWaitForWindowExposed(&win));

		std::vector<SampleMapPoint> pts(3);
		pts[0].filePath = QStringLiteral("/tmp/snare.wav");
		pts[0].displayName = QStringLiteral("snare");
		pts[0].x = -0.7f; pts[0].y = 0.0f;

		pts[1].filePath = QStringLiteral("/tmp/mid.wav");
		pts[1].displayName = QStringLiteral("mid");
		pts[1].x = 0.0f; pts[1].y = 0.0f;

		pts[2].filePath = QStringLiteral("/tmp/hat.wav");
		pts[2].displayName = QStringLiteral("hat");
		pts[2].x = 0.7f; pts[2].y = 0.0f;

		win.setPointsForTesting(pts);
		auto* canvas = win.canvas();

		QSignalSpy auditionSpy(canvas, &SampleMapCanvas::sampleAuditionRequested);
		const QPointF p0 = canvas->mapToScreen(-0.7f, 0.0f);
		QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, p0.toPoint());
		QCOMPARE(auditionSpy.count(), 1);
		QCOMPARE(auditionSpy.at(0).at(0).toInt(), 0);

		// Add Yellow ("Snares") and Green ("Hats") groups and assign endpoints
		const int snareId = win.addGroup(QStringLiteral("Snares"), QColor(240, 220, 40));
		const int hatId = win.addGroup(QStringLiteral("Hats"), QColor(30, 220, 110));
		win.assignPointToGroup(0, snareId);
		win.assignPointToGroup(2, hatId);

		const auto& colors = canvas->pointColors();
		QCOMPARE(colors.size(), std::size_t{3});
		// Midpoint should be blended greenish-yellow
		QVERIFY(colors[1].r > 100 && colors[1].r < 170);
		QVERIFY(colors[1].g > 200);
	}

	void testAuditionHistoryRecordsAndJumpsBack()
	{
		SampleMapWindow win({}, QStringLiteral("History Test"));
		win.setPersistenceEnabled(false);
		win.resize(800, 480);
		win.show();
		QVERIFY(QTest::qWaitForWindowExposed(&win));

		std::vector<SampleMapPoint> pts(3);
		for (int i = 0; i < 3; ++i)
		{
			pts[i].filePath = QStringLiteral("/tmp/s%1.wav").arg(i);
			pts[i].displayName = QStringLiteral("s%1").arg(i);
			pts[i].x = -0.6f + 0.6f * i;
			pts[i].y = 0.0f;
		}
		win.setPointsForTesting(pts);
		auto* canvas = win.canvas();

		// Audition 0, 1, then 0 again -> 0 moves to the top, no duplicates
		for (int idx : {0, 1, 0})
		{
			emit canvas->sampleAuditionRequested(idx);
		}
		QCOMPARE(win.auditionHistory(), (QStringList{QStringLiteral("/tmp/s0.wav"), QStringLiteral("/tmp/s1.wav")}));
		QCOMPARE(win.historyList()->count(), 2);
		QCOMPARE(win.historyList()->item(0)->text(), QStringLiteral("s0"));

		// Clicking the older entry flies to it, selects it, and doesn't reorder the list
		auto* list = win.historyList();
		const QRect r = list->visualItemRect(list->item(1));
		QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, r.center());
		QCOMPARE(canvas->selectedIndex(), 1);
		QCOMPARE(win.auditionHistory().first(), QStringLiteral("/tmp/s0.wav"));

		QTRY_VERIFY_WITH_TIMEOUT(canvas->zoom() >= 5.9f, 2000);
		const QPointF sp = canvas->mapToScreen(pts[1].x, pts[1].y);
		QVERIFY(std::abs(sp.x() - canvas->width() * 0.5) < 2.0);
		QVERIFY(std::abs(sp.y() - canvas->height() * 0.5) < 2.0);

		// History is capped
		std::vector<SampleMapPoint> many(SampleMapWindow::MaxHistory + 10);
		for (int i = 0; i < static_cast<int>(many.size()); ++i)
		{
			many[i].filePath = QStringLiteral("/tmp/m%1.wav").arg(i);
			many[i].displayName = QStringLiteral("m%1").arg(i);
		}
		win.setPointsForTesting(many);
		for (int i = 0; i < static_cast<int>(many.size()); ++i)
		{
			emit canvas->sampleAuditionRequested(i);
		}
		QCOMPARE(win.auditionHistory().size(), SampleMapWindow::MaxHistory);
	}

	void testClickSampleAfterPatternEditorPlayStopDoesNotCrash()
	{
		QTemporaryDir configDir;
		QVERIFY(configDir.isValid());
		NotePlayHandleManager::init();
		ConfigManager::inst()->loadConfigFile(configDir.path() + "/lmmsrc.xml");
		ConfigManager::inst()->setWorkingDir(configDir.path() + "/work/");
		ConfigManager::inst()->createWorkingDir();
		ConfigManager::inst()->setValue("app", "configured", "1");
		ConfigManager::inst()->setValue("audioengine", "audiodev", AudioDummy::name());
		ConfigManager::inst()->setValue("ui", "enableautosave", "0");

		auto gui = std::make_unique<GuiApplication>();
		auto* mw = getGUI()->mainWindow();
		QVERIFY(mw != nullptr);
		mw->show();
		mw->togglePatternEditorWin(true);
		auto* patternEditor = getGUI()->patternEditor();
		QVERIFY(patternEditor != nullptr);

		const QString dataDir = qEnvironmentVariable("LMMS_DATA_DIR");
		const QString sample1 = QDir(dataDir).filePath(QStringLiteral("samples/basses/bass01.ogg"));
		const QString sample2 = QDir(dataDir).filePath(QStringLiteral("samples/basses/bass_acid01.ogg"));
		QVERIFY2(QFile::exists(sample1), qPrintable(sample1));
		QVERIFY2(QFile::exists(sample2), qPrintable(sample2));

		auto* win = SampleMapWindow::openForDirectories({}, QStringLiteral("Pattern Focus Test"));
		win->setPersistenceEnabled(false);
		std::vector<SampleMapPoint> pts(2);
		pts[0].filePath = sample1;
		pts[0].displayName = QStringLiteral("bass01");
		pts[0].x = -0.5f; pts[0].y = 0.0f;
		pts[1].filePath = sample2;
		pts[1].displayName = QStringLiteral("bass_acid01");
		pts[1].x = 0.5f; pts[1].y = 0.0f;
		win->setPointsForTesting(pts);

		auto* canvas = win->canvas();
		QVERIFY(QTest::qWaitForWindowExposed(win));

		// 1. Click first sample in Sample Map to start preview PlayHandle
		const QPoint p0 = canvas->mapToScreen(-0.5f, 0.0f).toPoint();
		const QPoint p1 = canvas->mapToScreen(0.5f, 0.0f).toPoint();
		QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, p0);

		// Wait for async preview decode & AudioEngine to absorb the PlayHandle
		QTRY_VERIFY_WITH_TIMEOUT(!Engine::audioEngine()->playHandles().isEmpty(), 3000);
		QTest::qWait(50);

		// 2. Focus Pattern Editor, play and stop/pause (triggers AudioEngine::clear())
		patternEditor->activateWindow();
		patternEditor->setFocus();
		Engine::getSong()->playPattern();
		QTest::qWait(40);
		Engine::getSong()->togglePause();
		QTest::qWait(40);
		Engine::getSong()->stop();
		QTest::qWait(50);

		// 3. While focused on Pattern Editor, click samples in Sample Map (uncached and cached)
		for (int i = 0; i < 4; ++i)
		{
			patternEditor->setFocus();
			QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, (i % 2 == 0) ? p1 : p0);
			QTest::qWait(40);
		}

		// Repeat stop + click cycle, including clicking an entry in the "Recently heard" list
		Engine::getSong()->playPattern();
		QTest::qWait(30);
		Engine::getSong()->stop();
		QTest::qWait(50);
		patternEditor->setFocus();
		QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier, p0);
		QTest::qWait(40);

		if (win->historyList()->count() > 0)
		{
			Engine::getSong()->playPattern();
			QTest::qWait(30);
			Engine::getSong()->stop();
			QTest::qWait(50);
			patternEditor->setFocus();
			const QRect itemRect = win->historyList()->visualItemRect(win->historyList()->item(0));
			QTest::mouseClick(win->historyList()->viewport(), Qt::LeftButton, Qt::NoModifier, itemRect.center());
			QTest::qWait(40);
		}

		// removePlayHandle(nullptr) must be a safe no-op
		Engine::audioEngine()->removePlayHandle(nullptr);

		win->close();
		QCoreApplication::processEvents();
		gui.reset();
	}
};

QTEST_MAIN(SampleMapWindowTest)
#include "SampleMapWindowTest.moc"
