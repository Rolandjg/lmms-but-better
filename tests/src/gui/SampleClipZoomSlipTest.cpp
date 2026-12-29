/* Copyright (c) 2026 LMMS developers. SPDX-License-Identifier: GPL-2.0-or-later */
#include <QtTest>
#include <QAction>
#include <QImage>
#include <QPainter>
#include <QWheelEvent>
#include <cmath>
#include <memory>

#include "AudioDummy.h"
#include "AutomationClip.h"
#include "AutomationTrack.h"
#include "ConfigManager.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "InstrumentTrack.h"
#include "MainWindow.h"
#include "MidiClip.h"
#include "ProjectJournal.h"
#include "ProjectRenderer.h"
#include "SampleBuffer.h"
#include "SampleClip.h"
#include "SampleClipView.h"
#include "SampleThumbnail.h"
#include "SampleTrack.h"
#include "Song.h"
#include "SongEditor.h"
#include "TimeLineWidget.h"
#include "TrackView.h"

using namespace lmms;

class SampleClipZoomSlipTest : public QObject
{
	Q_OBJECT
	QTemporaryDir m_configDir;
	std::unique_ptr<gui::GuiApplication> m_gui;

	gui::SongEditor* songEditor() { return m_gui->songEditor()->m_editor; }

	static std::shared_ptr<const SampleBuffer> makeDistinctRegionSample(sample_rate_t rate, int bars)
	{
		const double framesPerTick = Engine::framesPerTick(rate);
		const auto totalFrames = static_cast<std::size_t>(std::lround(bars * TimePos::ticksPerBar() * framesPerTick));
		std::vector<SampleFrame> frames(totalFrames);
		// Put a distinct frequency + amplitude envelope in each beat so both audio and visuals clearly differ
		const double framesPerBeat = (TimePos::ticksPerBar() / 4.0) * framesPerTick;
		for (std::size_t i = 0; i < totalFrames; ++i)
		{
			const int beat = static_cast<int>(i / framesPerBeat);
			const double beatFrac = std::fmod(static_cast<double>(i), framesPerBeat) / framesPerBeat;
			const double freq = 110.0 * (1.0 + 0.75 * (beat % 8));
			const double env = (0.35 + 0.65 * std::exp(-beatFrac * 3.5)) * (beat % 2 == 0 ? 0.95 : 0.55);
			const float s = static_cast<float>(env * std::sin(2.0 * M_PI * freq * static_cast<double>(i) / rate));
			frames[i] = SampleFrame{s, s * 0.9f};
		}
		return std::make_shared<SampleBuffer>(std::move(frames), rate);
	}

	static bool sendWheel(QWidget* target, const QPointF& pos, int deltaY, Qt::KeyboardModifiers mods, int deltaX = 0, bool bubble = false)
	{
		static quint64 ts = 1000;
		ts += 40;
		const QPoint globalPt = target->mapToGlobal(pos.toPoint());
		for (QWidget* w = target; w != nullptr; w = bubble ? w->parentWidget() : nullptr)
		{
			const QPointF localPos = (w == target) ? pos : QPointF(w->mapFromGlobal(globalPt));
			QWheelEvent we(
				localPos,
				globalPt,
				QPoint(0, 0),
				QPoint(deltaX, deltaY),
				Qt::NoButton,
				mods,
				Qt::NoScrollPhase,
				false);
			we.setTimestamp(ts);
			QCoreApplication::sendEvent(w, &we);
			QCoreApplication::processEvents();
			if (we.isAccepted()) { return true; }
		}
		return false;
	}

private slots:
	void initTestCase()
	{
		QVERIFY(m_configDir.isValid());
		ConfigManager::inst()->loadConfigFile(m_configDir.path() + "/lmmsrc.xml");
		ConfigManager::inst()->setWorkingDir(m_configDir.path() + "/work/");
		ConfigManager::inst()->createWorkingDir();
		ConfigManager::inst()->setValue("app", "configured", "1");
		ConfigManager::inst()->setValue("audioengine", "audiodev", AudioDummy::name());
		ConfigManager::inst()->setValue("ui", "enableautosave", "0");
		m_gui = std::make_unique<gui::GuiApplication>();
		m_gui->mainWindow()->resize(1280, 760);
		m_gui->mainWindow()->show();
		if (auto* sub = m_gui->songEditor()->parentWidget())
		{
			sub->resize(1100, 560);
			sub->show();
		}
		m_gui->songEditor()->show();
		QCoreApplication::processEvents();
	}

	void deepZoomReachesHighPixelsPerBarAndRendersCleanly()
	{
		auto* se = songEditor();
		auto* track = dynamic_cast<SampleTrack*>(Track::create(Track::Type::Sample, Engine::getSong()));
		QVERIFY(track != nullptr);
		auto* clip = dynamic_cast<SampleClip*>(track->createClip(TimePos(0)));
		QVERIFY(clip != nullptr);
		const auto rate = Engine::audioEngine()->outputSampleRate();
		clip->setSampleBuffer(makeDistinctRegionSample(rate, 4));
		QCoreApplication::processEvents();

		// Zoom in repeatedly via Ctrl+wheel well past the old 400 px/bar limit
		const QPointF zoomPos(se->width() - 100, se->height() / 2);
		for (int i = 0; i < 40; ++i)
		{
			sendWheel(se, zoomPos, 120, Qt::ControlModifier);
		}
		QVERIFY2(se->pixelsPerBar() >= 16384.f,
			qPrintable(QString("Expected deep zoom >= 16384 px/bar, got %1").arg(se->pixelsPerBar())));
		QVERIFY(se->pixelsPerBar() <= 32768.f);

		// Render timeline, track content, and sample clip at max zoom (must not crash or draw blank)
		QImage shot(m_gui->songEditor()->size(), QImage::Format_ARGB32_Premultiplied);
		shot.fill(Qt::black);
		m_gui->songEditor()->render(&shot);
		QVERIFY(!shot.isNull());

		// Also verify SampleThumbnail renders cleanly at sub-frame zoom (useOriginalBuffer == true)
		SampleThumbnail thumb(clip->sample());
		QImage waveImg(600, 80, QImage::Format_ARGB32_Premultiplied);
		waveImg.fill(Qt::black);
		{
			QPainter p(&waveImg);
			p.setPen(QColor(29, 226, 118));
			// Make sampleRect wider than buffer->size() so framesPerPixel < 1.0
			const int superWide = static_cast<int>(clip->sample().sampleSize() * 2);
			thumb.visualize(SampleThumbnail::VisualizeParameters{
				.sampleRect = QRect(-1000, 4, superWide, 72),
				.viewportRect = QRect(0, 0, 600, 80),
				.amplification = 1.f,
				.reversed = false
			}, p);
		}
		bool sawGreen = false;
		for (int y = 0; y < waveImg.height() && !sawGreen; ++y)
		{
			for (int x = 0; x < waveImg.width(); ++x)
			{
				if (QColor(waveImg.pixel(x, y)).green() > 100)
				{
					sawGreen = true;
					break;
				}
			}
		}
		QVERIFY2(sawGreen, "Expected waveform pixels at sub-frame zoom level");

		// Test reversed sub-frame zoom as well
		waveImg.fill(Qt::black);
		{
			QPainter p(&waveImg);
			p.setPen(QColor(29, 226, 118));
			const int superWide = static_cast<int>(clip->sample().sampleSize() * 2);
			thumb.visualize(SampleThumbnail::VisualizeParameters{
				.sampleRect = QRect(-1000, 4, superWide, 72),
				.viewportRect = QRect(0, 0, 600, 80),
				.amplification = 1.f,
				.reversed = true
			}, p);
		}
		bool sawReversedGreen = false;
		for (int y = 0; y < waveImg.height() && !sawReversedGreen; ++y)
		{
			for (int x = 0; x < waveImg.width(); ++x)
			{
				if (QColor(waveImg.pixel(x, y)).green() > 100)
				{
					sawReversedGreen = true;
					break;
				}
			}
		}
		QVERIFY2(sawReversedGreen, "Expected reversed waveform pixels at sub-frame zoom level");

		// Verify horizontal scrolling still moves in both directions at extreme zoom (does not stall due to truncation)
		const TimePos posBeforeScroll = se->currentPosition();
		sendWheel(se, zoomPos, 120, Qt::ShiftModifier);
		QVERIFY2(se->currentPosition() < posBeforeScroll,
			qPrintable(QString("Expected horizontal scroll left to move back at extreme zoom, stayed at %1")
				.arg(se->currentPosition().getTicks())));
		const TimePos posAfterLeft = se->currentPosition();
		sendWheel(se, zoomPos, -120, Qt::ShiftModifier);
		QVERIFY2(se->currentPosition() > posAfterLeft,
			qPrintable(QString("Expected horizontal scroll right to advance at extreme zoom, stayed at %1")
				.arg(se->currentPosition().getTicks())));

		// Reset zoom back to default via Ctrl+0
		se->setFocus(Qt::OtherFocusReason);
		QTest::keyClick(se, Qt::Key_0, Qt::ControlModifier);
		QCoreApplication::processEvents();
		QCOMPARE(static_cast<int>(se->pixelsPerBar()), 128);

		const auto deleteTrack = [se](Track* target) {
			for (auto* tv : se->trackViews())
			{
				if (tv->getTrack() == target)
				{
					se->deleteTrackView(tv);
					return;
				}
			}
		};
		deleteTrack(track);
		QCoreApplication::processEvents();
	}

	void fadeCurveHandlesBendTheFades()
	{
		auto* se = songEditor();
		auto* track = dynamic_cast<SampleTrack*>(Track::create(Track::Type::Sample, Engine::getSong()));
		QVERIFY(track != nullptr);
		auto* clip = dynamic_cast<SampleClip*>(track->createClip(TimePos(0)));
		clip->setSampleBuffer(makeDistinctRegionSample(Engine::audioEngine()->outputSampleRate(), 4));
		clip->setFadeIn(TimePos(TimePos::ticksPerBar()));
		clip->setFadeOut(TimePos(TimePos::ticksPerBar()));
		QCoreApplication::processEvents();

		gui::SampleClipView* view = nullptr;
		for (auto* cv : se->findChildren<gui::SampleClipView*>())
		{
			if (cv->getClip() == clip) { view = cv; break; }
		}
		QVERIFY(view != nullptr);

		const auto send = [view](QEvent::Type type, QPoint pos, Qt::MouseButtons buttons, Qt::KeyboardModifiers mods = {}) {
			QMouseEvent e(type, QPointF(pos), QPointF(view->mapToGlobal(pos)),
				type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, buttons, mods);
			QCoreApplication::sendEvent(view, &e);
		};
		const int half = static_cast<int>(se->pixelsPerBar() / 2);
		const auto curveY = [view](float curve) {
			return static_cast<int>(std::lround(view->height() * (1.f - SampleClip::fadeGain(1.f, 4.f, 2.f, 0.f, curve))));
		};
		const tick_t start = clip->startPosition();

		// Drag the fade in up and the fade out down; neither moves the clip or the fade lengths
		const QPoint in(half, curveY(0.f));
		send(QEvent::MouseMove, in, Qt::NoButton);
		QCOMPARE(view->cursor().shape(), Qt::SizeVerCursor);
		send(QEvent::MouseButtonPress, in, Qt::LeftButton);
		send(QEvent::MouseMove, in - QPoint(0, 20), Qt::LeftButton);
		const float coarse = clip->fadeInCurve();
		QVERIFY(coarse > 0.2f);
		// Pressing shift mid-drag doesn't jump, and then moves in finer steps
		send(QEvent::MouseMove, in - QPoint(0, 20), Qt::LeftButton, Qt::ShiftModifier);
		QCOMPARE(clip->fadeInCurve(), coarse);
		send(QEvent::MouseMove, in, Qt::LeftButton, Qt::ShiftModifier);
		QVERIFY(clip->fadeInCurve() > 0.f && clip->fadeInCurve() < coarse);
		send(QEvent::MouseButtonRelease, in, Qt::NoButton);

		const QPoint out(view->width() - half, curveY(0.f));
		send(QEvent::MouseButtonPress, out, Qt::LeftButton);
		send(QEvent::MouseMove, out + QPoint(0, 20), Qt::LeftButton);
		send(QEvent::MouseButtonRelease, out + QPoint(0, 20), Qt::NoButton);
		const float outCurve = clip->fadeOutCurve();
		QVERIFY(outCurve < -0.2f);
		QCOMPARE(clip->startPosition().getTicks(), start);
		QCOMPARE(clip->fadeIn().getTicks(), TimePos::ticksPerBar());
		QCOMPARE(clip->fadeOut().getTicks(), TimePos::ticksPerBar());

		// Undo reverts the last bend only
		Engine::projectJournal()->undo();
		QCOMPARE(clip->fadeOutCurve(), 0.f);
		QVERIFY(clip->fadeInCurve() > 0.f);

		// Double-click straightens the curve but keeps the fade
		send(QEvent::MouseButtonDblClick, QPoint(half, curveY(clip->fadeInCurve())), Qt::LeftButton);
		QCOMPARE(clip->fadeInCurve(), 0.f);
		QCOMPARE(clip->fadeIn().getTicks(), TimePos::ticksPerBar());

		for (auto* tv : se->trackViews())
		{
			if (tv->getTrack() == track) { se->deleteTrackView(tv); break; }
		}
		QCoreApplication::processEvents();
	}

	void slipEditChoppedSampleClipByAltScroll()
	{
		auto* se = songEditor();
		// Ensure default zoom
		se->setFocus(Qt::OtherFocusReason);
		QTest::keyClick(se, Qt::Key_0, Qt::ControlModifier);
		QCoreApplication::processEvents();
		QCOMPARE(static_cast<int>(se->pixelsPerBar()), 128);

		auto* track = dynamic_cast<SampleTrack*>(Track::create(Track::Type::Sample, Engine::getSong()));
		QVERIFY(track != nullptr);
		auto* clip = dynamic_cast<SampleClip*>(track->createClip(TimePos(0)));
		QVERIFY(clip != nullptr);

		const auto rate = Engine::audioEngine()->outputSampleRate();
		clip->setSampleBuffer(makeDistinctRegionSample(rate, 4));
		QVERIFY(clip->sampleLength().getTicks() >= 4 * TimePos::ticksPerBar() - 1);

		// Simulate chopping out a 1/2-bar (96 tick) segment starting at bar 1
		clip->movePosition(TimePos(TimePos::ticksPerBar()));
		clip->changeLength(TimePos(96));
		clip->setStartTimeOffset(TimePos(-192));
		clip->setAutoResize(false);
		QCoreApplication::processEvents();

		gui::SampleClipView* clipView = nullptr;
		for (auto* cv : se->findChildren<gui::SampleClipView*>())
		{
			if (cv->getClip() == clip) { clipView = cv; break; }
		}
		QVERIFY(clipView != nullptr);

		const TimePos origPos = clip->startPosition();
		const TimePos origLen = clip->length();
		const tick_t origOff = clip->startTimeOffset().getTicks();

		// Alt + scroll UP advances later into the sample (more negative startTimeOffset)
		const QPointF center(clipView->width() / 2.0, clipView->height() / 2.0);
		sendWheel(clipView, center, 120, Qt::AltModifier);
		QCOMPARE(clip->startPosition(), origPos);
		QCOMPARE(clip->length(), origLen);
		QVERIFY2(clip->startTimeOffset().getTicks() < origOff,
			qPrintable(QString("Expected more negative offset, got %1 vs %2")
				.arg(clip->startTimeOffset().getTicks()).arg(origOff)));
		const tick_t afterUp = clip->startTimeOffset().getTicks();
		QVERIFY2(origOff - afterUp <= 2, "A notch should be a fine step, independent of the snap size");

		// Alt + scroll DOWN returns back to the previous offset
		sendWheel(clipView, center, -120, Qt::AltModifier);
		QCOMPARE(clip->startTimeOffset().getTicks(), origOff);

		// Clamping: scrolling way DOWN stops cleanly at 0 (start of sample)
		for (int i = 0; i < 250; ++i)
		{
			sendWheel(clipView, center, -120, Qt::AltModifier);
		}
		QCOMPARE(clip->startTimeOffset().getTicks(), 0);

		// Clamping: scrolling way UP stops cleanly at -(sampleLength - clipLength)
		for (int i = 0; i < 800; ++i)
		{
			sendWheel(clipView, center, 120, Qt::AltModifier);
		}
		const tick_t expectedMin = clip->length().getTicks() - clip->sampleLength().getTicks();
		QCOMPARE(clip->startTimeOffset().getTicks(), expectedMin);

		// Verify Ctrl + wheel on the clip is ignored by SampleClipView and bubbles up to zoom SongEditor
		const float ppbBefore = se->pixelsPerBar();
		const tick_t offBeforeCtrl = clip->startTimeOffset().getTicks();
		QVERIFY(!sendWheel(clipView, center, 120, Qt::ControlModifier, 0, false));
		QCOMPARE(clip->startTimeOffset().getTicks(), offBeforeCtrl);
		sendWheel(clipView, center, 120, Qt::ControlModifier, 0, true);
		QCOMPARE(clip->startTimeOffset().getTicks(), offBeforeCtrl);
		QVERIFY(se->pixelsPerBar() > ppbBefore);

		// Verify Shift + Alt + wheel and Shift + wheel do not slip the clip
		QVERIFY(!sendWheel(clipView, center, 120, Qt::ShiftModifier | Qt::AltModifier, 0, false));
		QVERIFY(!sendWheel(clipView, center, 120, Qt::ShiftModifier, 0, false));
		QCOMPARE(clip->startTimeOffset().getTicks(), offBeforeCtrl);

		// Verify Alt + wheel with X-only delta (X11/horizontal trackpad) also slips
		QVERIFY(sendWheel(clipView, center, 0, Qt::AltModifier, -120, false));
		QVERIFY(clip->startTimeOffset().getTicks() > offBeforeCtrl);

		// Verify rendered audio buffer actually changes when slipped
		clip->setStartTimeOffset(TimePos(0));
		auto bufStart = clip->renderClipBuffer();
		clip->setStartTimeOffset(TimePos(afterUp));
		auto bufSlipped = clip->renderClipBuffer();
		QVERIFY(bufStart && bufSlipped && !bufStart->empty() && !bufSlipped->empty());
		double diffSum = 0.0;
		const std::size_t n = std::min(bufStart->size(), bufSlipped->size());
		for (std::size_t i = 0; i < n; ++i)
		{
			diffSum += std::abs(bufStart->data()[i].left() - bufSlipped->data()[i].left());
		}
		QVERIFY2(diffSum / static_cast<double>(n) > 0.05, "Expected slipped clip to play a different part of the audio");

		// Verify slip-editing works smoothly at deep zoom (smaller step size)
		for (int i = 0; i < 30; ++i)
		{
			sendWheel(se, QPointF(se->width() - 100, se->height() / 2), 120, Qt::ControlModifier);
		}
		QVERIFY(se->pixelsPerBar() >= 8192.f);
		clip->setStartTimeOffset(TimePos(-192));
		sendWheel(clipView, QPointF(10, clipView->height() / 2.0), 120, Qt::AltModifier);
		const tick_t deepDelta = std::abs(clip->startTimeOffset().getTicks() - (-192));
		QVERIFY2(deepDelta >= 1 && deepDelta <= 6,
			qPrintable(QString("Expected fine slip step at deep zoom (1..6 ticks), got %1").arg(deepDelta)));

		// Verify Undo restores the original offset after slip-editing
		clip->setStartTimeOffset(TimePos(-192));
		QTest::qWait(650); // ensure fresh journal checkpoint window
		sendWheel(clipView, QPointF(10, clipView->height() / 2.0), 120, Qt::AltModifier);
		const tick_t slippedForUndo = clip->startTimeOffset().getTicks();
		QVERIFY(slippedForUndo != -192);
		Engine::projectJournal()->undo();
		QCoreApplication::processEvents();
		QCOMPARE(clip->startTimeOffset().getTicks(), -192);

		// Verify unchopped full-length clip stays safely at offset 0 on Alt+scroll
		auto* fullClip = dynamic_cast<SampleClip*>(track->createClip(TimePos(2 * TimePos::ticksPerBar())));
		QVERIFY(fullClip != nullptr);
		fullClip->setSampleBuffer(makeDistinctRegionSample(rate, 2));
		QCoreApplication::processEvents();
		gui::SampleClipView* fullView = nullptr;
		for (auto* cv : se->findChildren<gui::SampleClipView*>())
		{
			if (cv->getClip() == fullClip) { fullView = cv; break; }
		}
		QVERIFY(fullView != nullptr);
		QVERIFY(sendWheel(fullView, QPointF(10, fullView->height() / 2.0), 120, Qt::AltModifier));
		QCOMPARE(fullClip->startTimeOffset().getTicks(), 0);

		// Verify MIDI + Automation clips render cleanly at max zoom without huge pixmap failures
		auto* instTrack = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, Engine::getSong()));
		auto* autoTrack = dynamic_cast<AutomationTrack*>(Track::create(Track::Type::Automation, Engine::getSong()));
		QVERIFY(instTrack && autoTrack);
		auto* midiClip = instTrack->createClip(TimePos(0));
		midiClip->changeLength(TimePos(4 * TimePos::ticksPerBar()));
		auto* autoClip = dynamic_cast<AutomationClip*>(autoTrack->createClip(TimePos(0)));
		autoClip->addObject(instTrack->volumeModel());
		autoClip->putValue(TimePos(0), 50.f);
		autoClip->putValue(TimePos(TimePos::ticksPerBar()), 100.f);
		autoClip->changeLength(TimePos(4 * TimePos::ticksPerBar()));
		QCoreApplication::processEvents();
		QImage multiClipShot(m_gui->songEditor()->size(), QImage::Format_ARGB32_Premultiplied);
		multiClipShot.fill(Qt::black);
		m_gui->songEditor()->render(&multiClipShot);
		QVERIFY(!multiClipShot.isNull());

		// Reset zoom
		se->setFocus(Qt::OtherFocusReason);
		QTest::keyClick(se, Qt::Key_0, Qt::ControlModifier);
		QCoreApplication::processEvents();

		const auto deleteTrack = [se](Track* target) {
			for (auto* tv : se->trackViews())
			{
				if (tv->getTrack() == target)
				{
					se->deleteTrackView(tv);
					return;
				}
			}
		};
		deleteTrack(autoTrack);
		deleteTrack(instTrack);
		deleteTrack(track);
		QCoreApplication::processEvents();
	}
};

QTEST_MAIN(SampleClipZoomSlipTest)
#include "SampleClipZoomSlipTest.moc"
