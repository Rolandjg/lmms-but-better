/*
 * SampleMapWindowTest.cpp - GUI interaction tests for SampleMapWindow & SampleMapCanvas
 */

#include "SampleMapWindow.h"

#include <QApplication>
#include <QSignalSpy>
#include <QTest>
#include <QWheelEvent>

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
};

QTEST_MAIN(SampleMapWindowTest)
#include "SampleMapWindowTest.moc"
