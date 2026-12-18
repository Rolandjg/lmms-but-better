/* Copyright (c) 2026 LMMS developers. SPDX-License-Identifier: GPL-2.0-or-later */
#include <QtTest>
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QPixmapCache>
#include <QScreen>
#include <QTemporaryDir>
#include <QWindow>

#include "embed.h"

class EmbedIconTest : public QObject
{
	Q_OBJECT
private slots:
	void svgIconFillsFullHiDpiSlotWhenCached()
	{
		QVERIFY(QGuiApplication::primaryScreen() != nullptr);
		QCOMPARE(QGuiApplication::primaryScreen()->devicePixelRatio(), 2.0);

		QTemporaryDir tempDir;
		QVERIFY(tempDir.isValid());

		const QString svgPath = tempDir.filePath("test_square.svg");
		{
			QFile f(svgPath);
			QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
			f.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"20\" height=\"20\" viewBox=\"0 0 20 20\">\n"
				"  <rect x=\"0\" y=\"0\" width=\"20\" height=\"20\" fill=\"#ff0000\"/>\n"
				"</svg>");
		}

		const auto savedPaths = QDir::searchPaths("artwork");
		QDir::setSearchPaths("artwork", {tempDir.path()});
		QPixmapCache::clear();

		// Warm QPixmapCache with the HiDPI pixmap (devicePixelRatio == 2.0),
		// matching what ArtworkIconEngine::naturalSize() does on first draw.
		const QPixmap cachedPm = lmms::embed::getIconPixmap("test_square");
		QCOMPARE(cachedPm.size(), QSize(40, 40));
		QCOMPARE(cachedPm.devicePixelRatio(), 2.0);

		const QIcon icon = lmms::embed::getIcon("test_square");
		QVERIFY(!icon.isNull());

		// Ask for pixmaps for a window on the 2x screen. QIcon::pixmap(QSize) alone uses the app-wide device
		// pixel ratio, which some environments (such as CI runners) report as 1 even with a 2x primary screen.
		QWindow window;
		QCOMPARE(window.devicePixelRatio(), 2.0);

		// Request exact natural size (20x20 logical -> 40x40 physical)
		const QPixmap exactPm = icon.pixmap(&window, QSize(20, 20));
		QCOMPARE(exactPm.size(), QSize(40, 40));
		QCOMPARE(exactPm.devicePixelRatio(), 2.0);
		const QImage exactImg = exactPm.toImage();
		QCOMPARE(qAlpha(exactImg.pixel(0, 0)), 255);
		QCOMPARE(qAlpha(exactImg.pixel(19, 19)), 255);
		QCOMPARE(qAlpha(exactImg.pixel(25, 25)), 255);
		QCOMPARE(qAlpha(exactImg.pixel(39, 39)), 255);

		// Request a larger slot (24x24 logical -> 48x48 physical):
		// 40x40 artwork should be centered at [4..43, 4..43].
		const QPixmap paddedPm = icon.pixmap(&window, QSize(24, 24));
		QCOMPARE(paddedPm.size(), QSize(48, 48));
		QCOMPARE(paddedPm.devicePixelRatio(), 2.0);
		const QImage paddedImg = paddedPm.toImage();
		QCOMPARE(qAlpha(paddedImg.pixel(3, 3)), 0);
		QCOMPARE(qAlpha(paddedImg.pixel(4, 4)), 255);
		QCOMPARE(qAlpha(paddedImg.pixel(43, 43)), 255);
		QCOMPARE(qAlpha(paddedImg.pixel(44, 44)), 0);

		// Paint onto a HiDPI target surface
		QImage surface(40, 40, QImage::Format_ARGB32_Premultiplied);
		surface.setDevicePixelRatio(2.0);
		surface.fill(Qt::transparent);
		{
			QPainter painter(&surface);
			icon.paint(&painter, QRect(0, 0, 20, 20));
		}
		QCOMPARE(qAlpha(surface.pixel(0, 0)), 255);
		QCOMPARE(qAlpha(surface.pixel(39, 39)), 255);

		QDir::setSearchPaths("artwork", savedPaths);
		QPixmapCache::clear();
	}
};

int main(int argc, char** argv)
{
	qputenv("QT_SCALE_FACTOR", "2");
#if (QT_VERSION < QT_VERSION_CHECK(6, 0, 0))
	QCoreApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
	QCoreApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
#endif
	QApplication app(argc, argv);
	EmbedIconTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "EmbedIconTest.moc"
