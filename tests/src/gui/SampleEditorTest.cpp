/* Copyright (c) 2026 LMMS developers. SPDX-License-Identifier: GPL-2.0-or-later */
#include <QtTest>
#include <QApplication>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QTimer>
#include <algorithm>
#include <cmath>
#include <memory>

#include "AudioDummy.h"
#include "AudioEngine.h"
#include "AutomationClip.h"
#include "ConfigManager.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "MainWindow.h"
#include "ProjectJournal.h"
#include "ProjectRenderer.h"
#include "SampleClip.h"
#include "SampleClipView.h"
#include "SampleEditorWindow.h"
#include "SampleTrack.h"
#include "Song.h"
#include "SongEditor.h"

using namespace lmms;

class SampleEditorTest : public QObject
{
	Q_OBJECT
	QTemporaryDir m_dir;
	std::unique_ptr<gui::GuiApplication> m_gui;
	SampleTrack* m_track = nullptr;

	//! A clip of @p bars bars; every frame has its own value if @p ramp, else they all are 0.5
	SampleClip* makeClip(int bars, bool ramp = false)
	{
		const auto rate = Engine::audioEngine()->outputSampleRate();
		const auto count = static_cast<std::size_t>(bars * TimePos::ticksPerBar() * Engine::framesPerTick(rate));
		std::vector<SampleFrame> frames(count, SampleFrame{0.5f});
		for (std::size_t i = 0; ramp && i < count; ++i) { frames[i] = SampleFrame{static_cast<float>(i) / count}; }
		auto clip = dynamic_cast<SampleClip*>(m_track->createClip(TimePos(0)));
		clip->setSampleBuffer(std::make_shared<SampleBuffer>(std::move(frames), rate));
		return clip;
	}

	static bool near(double a, double b, double tolerance = 1e-6) { return std::abs(a - b) <= tolerance; }

private slots:
	void initTestCase()
	{
		QVERIFY(m_dir.isValid());
		ConfigManager::inst()->loadConfigFile(m_dir.path() + "/lmmsrc.xml");
		ConfigManager::inst()->setWorkingDir(m_dir.path() + "/work/");
		ConfigManager::inst()->createWorkingDir();
		ConfigManager::inst()->setValue("app", "configured", "1");
		ConfigManager::inst()->setValue("audioengine", "audiodev", AudioDummy::name());
		ConfigManager::inst()->setValue("ui", "enableautosave", "0");
		m_gui = std::make_unique<gui::GuiApplication>();
		m_gui->mainWindow()->resize(1280, 800);
		m_gui->mainWindow()->show();
		m_gui->songEditor()->show();
		QCoreApplication::processEvents();
	}

	void init()
	{
		m_track = dynamic_cast<SampleTrack*>(Track::create(Track::Type::Sample, Engine::getSong()));
		Engine::projectJournal()->setJournalling(true);
	}

	void cleanup()
	{
		// Takes the track's clips along, which the editor has to cope with too
		delete m_track;
		m_track = nullptr;
		Engine::projectJournal()->clearJournal();
		QCoreApplication::processEvents();
	}

	void cleanupTestCase() { m_gui.reset(); }

	void edgesBetweenTicksKeepAudioInPlace()
	{
		auto clip = makeClip(2);
		clip->movePosition(TimePos(100));
		clip->setContentRange(10.25, 50.5);
		QCOMPARE(static_cast<int>(clip->startPosition()), 110);
		QCOMPARE(static_cast<int>(clip->length()), 41);
		QCOMPARE(static_cast<int>(clip->startTimeOffset()), -10);
		QVERIFY(near(clip->contentStart(), 10.25));
		QVERIFY(near(clip->contentEnd(), 50.5));
		clip->setFadeInTicks(2.75);

		QDomDocument doc;
		auto element = doc.createElement("sampleclip");
		clip->saveSettings(doc, element);
		auto copy = new SampleClip(m_track);
		copy->loadSettings(element);
		QCOMPARE(copy->contentStart(), clip->contentStart());
		QCOMPARE(copy->contentEnd(), clip->contentEnd());
		QCOMPARE(copy->fadeInTicks(), 2.75);

		// Slipping keeps the edges; resizing to whole ticks resets the moved one
		clip->slipStartTimeOffset(-5);
		QVERIFY(near(clip->trimStart(), 0.25) && near(clip->trimEnd(), 0.5));
		clip->changeLength(TimePos(30));
		QVERIFY(near(clip->trimStart(), 0.25) && clip->trimEnd() == 0.);

		// Not before the start of the song
		clip->movePosition(TimePos(0));
		clip->setContentRange(-1000., clip->contentEnd());
		QCOMPARE(static_cast<int>(clip->startPosition()), 0);
	}

	void cutIsSeamless()
	{
		auto clip = makeClip(1, true);
		const double ticks = Engine::framesPerTick(clip->sample().sampleRate());
		const auto original = clip->renderClipBuffer();
		clip->setFadeIn(TimePos(0));
		const double cutFrame = 12345.;
		auto right = clip->cutContent(cutFrame / ticks, cutFrame / ticks);
		QVERIFY(right);
		const auto a = clip->renderClipBuffer();
		const auto b = right->renderClipBuffer();
		QCOMPARE(a->size(), static_cast<std::size_t>(cutFrame));
		QCOMPARE(a->size() + b->size(), original->size());
		QCOMPARE(a->data()[a->size() - 1].left(), original->data()[12344].left());
		QCOMPARE(b->data()[0].left(), original->data()[12345].left());
		// Both halves play the sample from the same place in the song
		QCOMPARE(static_cast<int>(clip->startPosition() + clip->startTimeOffset()),
			static_cast<int>(right->startPosition() + right->startTimeOffset()));
	}

	void cutPlaysLikeTheOriginal()
	{
		auto clip = makeClip(1);
		const double ticks = Engine::framesPerTick(clip->sample().sampleRate());
		// Leave a gap from one third to two thirds of a tick, and end in the middle of a tick
		clip->setContentRange(0., 150.5);
		QVERIFY(clip->cutContent(60.25, 80.75));
		const auto path = m_dir.filePath("cut.wav");
		auto engine = Engine::audioEngine();
		engine->storeAudioDevice();
		bool finished;
		{
			ProjectRenderer renderer(OutputSettings(engine->outputSampleRate(), 0, OutputSettings::BitDepth::Depth32Bit),
				ProjectRenderer::ExportFileFormat::Wave, path, TimePos{0}, TimePos{192});
			renderer.startProcessing();
			finished = renderer.wait(20000);
			if (!finished) { renderer.abortProcessing(); }
		}
		engine->restoreAudioDevice();
		QVERIFY(finished);

		const auto buffer = SampleBuffer::fromFile(path);
		QVERIFY(buffer->size() > 160 * ticks);
		const auto loud = [&](double tick, int frames) {
			return std::abs(buffer->data()[static_cast<std::size_t>(tick * ticks + frames)].left()) > 0.01f;
		};
		// Within a few frames of the requested positions
		QVERIFY(loud(60.25, -4) && !loud(60.25, 4));
		QVERIFY(!loud(80.75, -4) && loud(80.75, 4));
		QVERIFY(loud(150.5, -4) && !loud(150.5, 4));
	}

	void speedAndPitchAreIndependent()
	{
		auto clip = makeClip(2);
		const auto rate = clip->sample().sampleRate();
		const double seconds = static_cast<double>(clip->sample().sampleSize()) / rate;
		const auto now = [&] { return static_cast<double>(clip->sample().sampleSize()) / clip->sample().sampleRate(); };
		clip->setContentRange(20.5, 100.25);

		clip->setSpeedAndPitch(2., 0.);
		QCOMPARE(clip->sample().sampleRate(), rate);
		QVERIFY(near(now(), seconds / 2., 1e-3));
		QVERIFY(near(clip->speed(), 2., 1e-3) && near(clip->pitch(), 0.));
		QVERIFY(near(clip->contentStart(), 10.25, 0.01) && near(clip->contentEnd(), 50.125, 0.01));

		clip->setSpeedAndPitch(1., 12.);
		QCOMPARE(clip->sample().sampleRate(), 2 * rate);
		QVERIFY(near(now(), seconds, 1e-3));
		QVERIFY(near(clip->pitch(), 12., 1e-3));

		clip->setSpeedAndPitch(1., 0.);
		QCOMPARE(clip->sample().sampleRate(), rate);
		QVERIFY(near(now(), seconds, 1e-3));
		QVERIFY(near(clip->contentStart(), 20.5, 0.05) && near(clip->contentEnd(), 100.25, 0.05));
	}

	void reverseKeepsTheSameAudio()
	{
		auto clip = makeClip(1, true);
		clip->setContentRange(20.25, 60.5);
		const auto before = clip->renderClipBuffer();
		clip->reverse();
		const auto after = clip->renderClipBuffer();
		QVERIFY(std::abs(static_cast<long>(before->size()) - static_cast<long>(after->size())) <= 1);
		QVERIFY(near(before->data()[0].left(), after->data()[after->size() - 1].left(), 1e-4));
		QVERIFY(near(before->data()[before->size() - 1].left(), after->data()[0].left(), 1e-4));
	}

	void slicingAloneChangesNothing()
	{
		auto clip = makeClip(2, true);
		const auto before = clip->sample().buffer();
		const int length = clip->length();
		QVERIFY(clip->slice(10000.));
		QVERIFY(clip->slice(20000.));
		QVERIFY(!clip->slice(20000.));
		QVERIFY(!clip->slice(0.));
		QCOMPARE(m_track->numOfClips(), 1);
		QCOMPARE(clip->sliceCount(), 3);
		QCOMPARE(clip->sample().buffer(), before);
		QCOMPARE(static_cast<int>(clip->length()), length);
		QVERIFY(clip->joinSlices(0));
		QVERIFY(clip->joinSlices(0));
		QCOMPARE(clip->sliceCount(), 0);
	}

	void sliceEditsStayInsideTheSlice()
	{
		auto clip = makeClip(2, true);
		const auto original = clip->sample().buffer();
		const auto size = original->size();
		// Automatically sized clips round their length to whole ticks
		clip->setAutoResize(false);
		const double end = clip->contentEnd();
		const double ticks = Engine::framesPerTick(clip->sample().sampleRate());
		const auto value = [&](std::size_t frame) { return clip->sample().data()[frame].left(); };
		clip->slice(10000.);
		clip->slice(20000.);

		clip->editSlice(1, {.reversed = true});
		QCOMPARE(clip->sample().sampleSize(), size);
		QCOMPARE(value(9999), original->data()[9999].left());
		QCOMPARE(value(15000), original->data()[14999].left());
		QCOMPARE(value(25000), original->data()[25000].left());
		QVERIFY(near(clip->contentEnd(), end, 1e-5));

		// Slicing a reversed slice keeps its sound, and the halves can't be mixed up when joined again
		QVERIFY(clip->slice(12000.));
		QCOMPARE(value(15000), original->data()[14999].left());
		QCOMPARE(value(12000), original->data()[17999].left());
		QVERIFY(clip->joinSlices(1));

		// Half speed: 10000 frames more, the rest moves back, and the clip grows along
		clip->editSlice(1, {.speed = 0.5});
		QCOMPARE(clip->sample().sampleSize(), size + 10000);
		QCOMPARE(value(9999), original->data()[9999].left());
		QCOMPARE(value(35000), original->data()[25000].left());
		QVERIFY(near(clip->contentEnd(), end + 10000. / ticks, 1e-3));

		// The length is up to the speed alone, also when the pitch changes
		clip->editSlice(1, {.pitch = 7.});
		QCOMPARE(clip->sample().sampleSize(), size);
		QVERIFY(near(value(15000), original->data()[15000].left(), 0.03));

		clip->editSlice(1, {.gain = 0.f});
		QCOMPARE(value(15000), 0.f);
		clip->clearSlices();
		QCOMPARE(clip->sample().buffer(), original);
		QVERIFY(near(clip->contentEnd(), end, 1e-3));
	}

	void slicesOfReversedClip()
	{
		auto clip = makeClip(1, true);
		clip->reverse();
		const auto original = clip->sample().buffer();
		const auto size = original->size();
		clip->slice(1000.);
		clip->editSlice(0, {.gain = 0.f});
		// The first slice heard is the end of the buffer
		QCOMPARE(clip->sample().data()[size - 500].left(), 0.f);
		QCOMPARE(clip->sample().data()[size - 2000].left(), original->data()[size - 2000].left());
		QCOMPARE(clip->sliceEdges().at(1), 1000.);
	}

	void slicesAreSavedAndFollowTheClipsSpeed()
	{
		auto clip = makeClip(2, true);
		clip->slice(10000.);
		clip->slice(20000.);
		clip->editSlice(1, {.speed = 0.5, .pitch = 3., .gain = 0.7f, .reversed = true});

		QDomDocument doc;
		auto element = doc.createElement("sampleclip");
		clip->saveSettings(doc, element);
		auto copy = new SampleClip(m_track);
		copy->loadSettings(element);
		QCOMPARE(copy->sliceCount(), 3);
		QCOMPARE(copy->sliceEdges(), clip->sliceEdges());
		QVERIFY(copy->sliceEdit(1) == clip->sliceEdit(1));
		QCOMPARE(copy->sample().data()[15000].left(), clip->sample().data()[15000].left());
		QCOMPARE(static_cast<int>(copy->length()), static_cast<int>(clip->length()));

		const auto edges = clip->sliceEdges();
		clip->setSpeedAndPitch(2., 0.);
		QCOMPARE(clip->sliceCount(), 3);
		QVERIFY(near(clip->sliceEdges().at(1), edges.at(1) / 2., 2.));
		QVERIFY(near(clip->sliceEdges().at(2), edges.at(2) / 2., 4.));
		QCOMPARE(clip->sample().sampleSize(), static_cast<std::size_t>(clip->sliceEdges().back()));
		clip->resample(0.5);
		QCOMPARE(clip->sliceCount(), 3);

		// Cutting a sliced clip leaves the sound alone
		const auto before = clip->renderClipBuffer();
		auto right = clip->cutContent(50., 50.);
		QVERIFY(right);
		QCOMPARE(clip->renderClipBuffer()->size() + right->renderClipBuffer()->size(), before->size());
	}

	void knifeIsolatesSection()
	{
		auto clip = makeClip(2, true);
		auto editor = gui::SampleEditorWindow::open(clip);
		auto wave = editor->waveEditor();
		QCoreApplication::processEvents();
		const double start = wave->clipStart();
		const double end = wave->clipEnd();
		QTest::keyClick(wave, Qt::Key_K);
		QVERIFY(wave->knifeMode());

		const auto drag = [&](int from, int to, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
			const QPoint a(from, wave->height() / 2);
			const QPoint b(to, wave->height() / 2);
			QTest::mousePress(wave, Qt::LeftButton, modifiers, a);
			QMouseEvent move(QEvent::MouseMove, b, wave->mapToGlobal(b), Qt::NoButton, Qt::LeftButton, modifiers);
			QCoreApplication::sendEvent(wave, &move);
			QTest::mouseRelease(wave, Qt::LeftButton, modifiers, b);
		};
		// On the clip's start the knife must not trim
		drag(static_cast<int>(wave->xOf(0.)) + 1, static_cast<int>(wave->xOf(0.)) + 1);
		drag(300, 500);
		QCOMPARE(m_track->numOfClips(), 1);
		QCOMPARE(wave->clipStart(), start);
		QCOMPARE(wave->clipEnd(), end);
		const int isolated = wave->activeSlice();
		QVERIFY(isolated > 0);
		QVERIFY(near(wave->xOf(wave->sliceRange(isolated)->first), 300., 1.));
		QVERIFY(near(wave->xOf(wave->sliceRange(isolated)->second), 500., 1.));

		const int slices = clip->sliceCount();
		editor->reverse();
		QVERIFY(clip->sliceEdit(isolated).reversed);
		QVERIFY(!clip->sample().reversed());

		// Shift-dragging the right edge stretches the slice to twice its length
		QTest::keyClick(wave, Qt::Key_K);
		drag(500, 700, Qt::ShiftModifier);
		QVERIFY(near(clip->sliceEdit(isolated).speed, 0.5, 0.01));
		QVERIFY(clip->sliceEdit(isolated).reversed);
		QVERIFY(wave->clipEnd() > end);

		if (const auto path = qgetenv("SAMPLE_EDITOR_SLICE_SHOT"); !path.isEmpty())
		{
			QVERIFY(editor->grab().save(QString::fromLocal8Bit(path)));
		}

		Engine::projectJournal()->undo();
		QCOMPARE(clip->sliceEdit(isolated).speed, 1.);
		QVERIFY(near(wave->clipEnd(), end, 1.));
		Engine::projectJournal()->undo();
		QVERIFY(!clip->sliceEdit(isolated).reversed);
		QCOMPARE(clip->sliceCount(), slices);
	}

	void warpingKeepsOtherEdges()
	{
		auto clip = makeClip(2, true);
		clip->slice(std::vector<double>{30000., 10000., 20000.});
		QCOMPARE(clip->sliceEdges().size(), std::size_t(5));
		const auto original = clip->sample().buffer();
		const int length = clip->length();
		auto edges = clip->sliceEdges();
		edges[2] = 25000.;
		QVERIFY(clip->warpSlices(edges, true));
		QCOMPARE(clip->sliceEdges(), edges);
		QCOMPARE(static_cast<int>(clip->length()), length);
		QCOMPARE(clip->sample().sampleSize(), original->size());
		QVERIFY(near(clip->sliceEdit(1).speed, 10000. / 15000.) && near(clip->sliceEdit(2).speed, 2.));
		QCOMPARE(clip->sliceEdit(1).pitch, 0.);
		QCOMPARE(clip->sample().data()[5000].left(), original->data()[5000].left());
		QCOMPARE(clip->sample().data()[35000].left(), original->data()[35000].left());

		// Joining warped slices leaves the other edges alone as well
		QVERIFY(clip->joinSlices(1));
		QCOMPARE(clip->sliceEdges().at(1), 10000.);
		QCOMPARE(clip->sliceEdges().at(2), 30000.);
		QVERIFY(near(clip->sliceEdit(1).speed, 1.));

		// Without preserving it, the pitch follows
		edges = clip->sliceEdges();
		edges[1] = 5000.;
		QVERIFY(clip->warpSlices(edges, false));
		QVERIFY(near(clip->sliceEdit(0).pitch, 12.));

		edges[1] = edges[2];
		QVERIFY(!clip->warpSlices(edges, true));
	}

	void clipFollowsSongTempo()
	{
		auto song = Engine::getSong();
		const int tempo = song->getTempo();
		auto clip = makeClip(2, true);
		auto plain = makeClip(2, true);
		clip->setContentRange(10.25, 300.5);
		clip->slice(30000.);
		const double start = clip->contentStart();
		const double end = clip->contentEnd();
		const int position = clip->startPosition();
		const double size = clip->sample().sampleSize();
		const double edge = clip->sliceEdges()[1];
		clip->followTempo(tempo);
		QCOMPARE(clip->sample().sampleSize(), static_cast<std::size_t>(size));

		song->setTempo(tempo / 2);
		QTRY_VERIFY(near(clip->sample().sampleSize(), size * 2., 3.));
		QVERIFY(near(clip->sliceEdges()[1], edge * 2., 3.));
		QCOMPARE(clip->contentStart(), start);
		QCOMPARE(clip->contentEnd(), end);
		QCOMPARE(static_cast<int>(clip->startPosition()), position);
		QCOMPARE(clip->pitch(), 0.);
		QCOMPARE(plain->sample().sampleSize(), static_cast<std::size_t>(size));

		// A clip saved at another tempo catches up
		QDomDocument doc;
		auto element = doc.createElement("sampleclip");
		clip->saveSettings(doc, element);
		song->setTempo(tempo);
		QTRY_VERIFY(near(clip->sample().sampleSize(), size, 3.));
		auto copy = new SampleClip(m_track);
		copy->loadSettings(element);
		QCOMPARE(copy->sampleBpm(), static_cast<double>(tempo));
		QTRY_VERIFY(near(copy->sample().sampleSize(), size, 3.));
		QCOMPARE(copy->contentEnd(), end);

		// Changing the speed by hand sticks, and so does the current state after turning it off
		clip->setSpeedAndPitch(2., 0.);
		QVERIFY(near(clip->sampleBpm(), tempo / 2., 1e-6));
		clip->followTempo(0.);
		const auto stretched = clip->sample().sampleSize();
		song->setTempo(tempo / 2);
		QTest::qWait(400);
		QCOMPARE(clip->sample().sampleSize(), stretched);
		song->setTempo(tempo);
	}

	void tempoChangeWaitsForRunningEdit()
	{
		auto song = Engine::getSong();
		const int tempo = song->getTempo();
		auto clip = makeClip(2, true);
		const double size = clip->sample().sampleSize();
		clip->slice(30000.);
		clip->followTempo(tempo);
		song->setTempo(tempo / 2);
		QVERIFY(SampleClip::tempoUpdatesPending());

		// Showing progress processes events, so the update can come up at any time
		int calls = 0;
		clip->editSlice(0, {.speed = 0.5}, [&](float) {
			++calls;
			SampleClip::flushTempoUpdates();
			QCOMPARE(clip->speed(), 1.);
		});
		QVERIFY(calls > 0);
		QTRY_VERIFY(near(clip->speed(), 0.5, 1e-3));
		QVERIFY(near(clip->unslicedBuffer()->size(), size * 2., 3.));
		QVERIFY(near(clip->sample().sampleSize(), (size + 30000.) * 2., 6.));
		song->setTempo(tempo);
	}

	void exportFollowsTempoAutomation()
	{
		auto song = Engine::getSong();
		auto engine = Engine::audioEngine();
		const int tempo = song->getTempo();
		auto clip = makeClip(4);
		clip->setAutoResize(false);
		clip->followTempo(tempo);
		auto automation = AutomationClip::globalAutomationClip(&song->tempoModel());
		automation->clear();
		automation->putValue(TimePos(0), tempo, false);
		automation->putValue(TimePos(1, 0), tempo / 2, false);

		const auto path = m_dir.filePath("tempo.wav");
		engine->storeAudioDevice();
		{
			ProjectRenderer renderer(OutputSettings(engine->outputSampleRate(), 0, OutputSettings::BitDepth::Depth32Bit),
				ProjectRenderer::ExportFileFormat::Wave, path, TimePos(0), TimePos(4, 0));
			QVERIFY(renderer.isReady());
			renderer.startProcessing();
			QTRY_VERIFY_WITH_TIMEOUT(renderer.isFinished(), 30000);
		}
		engine->restoreAudioDevice();
		automation->clear();
		song->setTempo(tempo);

		// The sample is as long as the clip only if it was stretched for the slower part
		const auto buffer = SampleBuffer::fromFile(path);
		const auto frames = static_cast<double>(buffer->size());
		QVERIFY(near(frames, 7 * TimePos::ticksPerBar() * Engine::framesPerTick(), 4. * engine->framesPerPeriod()));
		std::size_t silent = 0;
		for (const auto& frame : *buffer) { silent += std::abs(frame.left()) < 0.05f; }
		QVERIFY2(silent < 0.02 * frames, qPrintable(QString("%1 of %2 frames are silent").arg(silent).arg(frames)));
	}

	void duplicateKeepsEverything()
	{
		auto clip = makeClip(4, true);
		clip->setContentRange(200.25, 500.5);
		clip->setFadeInTicks(0.34);
		m_gui->songEditor()->m_editor->selectAllClips(false);
		QCoreApplication::processEvents();
		auto views = m_gui->mainWindow()->findChildren<gui::SampleClipView*>();
		const auto view = std::find_if(views.begin(), views.end(), [&](auto v) { return v->getClip() == clip; });
		QVERIFY(view != views.end());
		(*view)->duplicate({*view});
		QCOMPARE(m_track->numOfClips(), 2);
		auto copy = dynamic_cast<SampleClip*>(m_track->getClip(1));
		if (copy == clip) { copy = dynamic_cast<SampleClip*>(m_track->getClip(0)); }
		QCOMPARE(copy->startPosition(), clip->endPosition());
		QCOMPARE(copy->length(), clip->length());
		QCOMPARE(copy->startTimeOffset(), clip->startTimeOffset());
		QCOMPARE(copy->contentStart(), clip->contentStart());
		QCOMPARE(copy->contentEnd(), clip->contentEnd());
		QCOMPARE(copy->getAutoResize(), clip->getAutoResize());
		QCOMPARE(copy->fadeInTicks(), 0.34);

		// The dialog must not touch the fade, which it can only show rounded
		QTimer::singleShot(0, [] {
			auto dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
			QVERIFY(dialog);
			dialog->findChildren<QDoubleSpinBox*>().last()->setValue(-6.);
			dialog->accept();
		});
		(*view)->editFadesAndGain();
		QVERIFY(clip->gain() < 0.6f);
		QCOMPARE(clip->fadeInTicks(), 0.34);
	}

	void transientsSquaresAndQuantize()
	{
		// Hits a bit off the beats of two bars
		const auto rate = Engine::audioEngine()->outputSampleRate();
		const double ticks = Engine::framesPerTick(rate);
		std::vector<SampleFrame> frames(static_cast<std::size_t>(384 * ticks));
		std::vector<double> hits;
		for (int beat = 0; beat < 8; ++beat)
		{
			const auto hit = static_cast<std::size_t>((beat * 48 + (beat % 2 ? 4 : 0)) * ticks);
			hits.push_back(hit);
			for (std::size_t i = 0; i < rate / 5 && hit + i < frames.size(); ++i)
			{
				frames[hit + i] = SampleFrame{static_cast<float>(0.8 * std::exp(-20. * i / rate) * std::cos(0.05 * i))};
			}
		}
		auto clip = dynamic_cast<SampleClip*>(m_track->createClip(TimePos(0)));
		clip->setSampleBuffer(std::make_shared<SampleBuffer>(std::move(frames), rate));
		auto editor = gui::SampleEditorWindow::open(clip);
		auto wave = editor->waveEditor();
		QCoreApplication::processEvents();
		QCOMPARE(wave->transients().size(), hits.size());
		for (std::size_t i = 0; i < hits.size(); ++i) { QVERIFY(near(wave->transients()[i], hits[i], 50.)); }

		editor->sliceAtTransients();
		QCOMPARE(clip->sliceCount(), 8);

		// Drag the square of the second edge
		const auto before = clip->sliceEdges();
		const QPoint from(static_cast<int>(std::lround(wave->xOf(before[2]))), 26);
		const QPoint to = from + QPoint(40, 0);
		QTest::mousePress(wave, Qt::LeftButton, Qt::NoModifier, from);
		QMouseEvent move(QEvent::MouseMove, to, wave->mapToGlobal(to), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
		QCoreApplication::sendEvent(wave, &move);
		if (const auto path = qgetenv("SAMPLE_EDITOR_WARP_SHOT"); !path.isEmpty())
		{
			QVERIFY(editor->grab().save(QString::fromLocal8Bit(path)));
		}
		QTest::mouseRelease(wave, Qt::LeftButton, Qt::NoModifier, to);
		auto after = clip->sliceEdges();
		QVERIFY(near(after[2], before[2] + 40. * wave->framesPerPixel(), 2.));
		after[2] = before[2];
		QCOMPARE(after, before);
		Engine::projectJournal()->undo();
		QCOMPARE(clip->sliceEdges(), before);

		editor->quantizeSlices();
		for (int beat = 1; beat < 8; ++beat) { QVERIFY(near(clip->sliceEdges()[beat], beat * 48 * ticks, 1.)); }
		QCOMPARE(clip->sliceEdges().back(), before.back());

		// Double-clicking removes an edge on its square and adds one elsewhere
		QTest::mouseDClick(wave, Qt::LeftButton, Qt::NoModifier, QPoint(std::lround(wave->xOf(clip->sliceEdges()[2])), 26));
		QTest::mouseRelease(wave, Qt::LeftButton);
		QCOMPARE(clip->sliceCount(), 7);
		QTest::mouseDClick(wave, Qt::LeftButton, Qt::NoModifier, QPoint(200, wave->height() / 2));
		QTest::mouseRelease(wave, Qt::LeftButton, Qt::NoModifier, QPoint(200, wave->height() / 2));
		QCOMPARE(clip->sliceCount(), 8);
	}

	void doubleClickOpensEditor()
	{
		auto clip = makeClip(2);
		QCoreApplication::processEvents();
		gui::SampleClipView* view = nullptr;
		for (auto candidate : m_gui->songEditor()->findChildren<gui::SampleClipView*>())
		{
			if (candidate->getClip() == clip) { view = candidate; }
		}
		QVERIFY(view);
		QTest::mouseDClick(view, Qt::LeftButton, Qt::NoModifier, QPoint(view->width() / 3, view->height() - 8));
		QTest::mouseRelease(view, Qt::LeftButton, Qt::NoModifier, QPoint(view->width() / 3, view->height() - 8));
		auto editor = m_gui->mainWindow()->findChild<gui::SampleEditorWindow*>();
		QVERIFY(editor);
		QVERIFY(editor->isVisible());
		QCOMPARE(editor->clip(), clip);
	}

	void editorCutsUndoesAndTrims()
	{
		auto clip = makeClip(2);
		auto editor = gui::SampleEditorWindow::open(clip);
		QVERIFY(editor);
		auto wave = editor->waveEditor();
		wave->setCursorFrame(20001.);
		editor->cutAtCursor();
		QCOMPARE(m_track->numOfClips(), 2);
		QVERIFY(near(wave->clipEnd(), 20001., 0.01));
		editor->showNeighbor(1);
		QVERIFY(editor->clip() != clip);
		QVERIFY(near(wave->clipStart(), 20001., 0.01));

		// Undo replaces the track's clips; the editor goes on with the restored one
		Engine::projectJournal()->undo();
		QCoreApplication::processEvents();
		QCOMPARE(m_track->numOfClips(), 1);
		QVERIFY(editor->isVisible());
		QCOMPARE(editor->clip(), dynamic_cast<SampleClip*>(m_track->getClip(0)));
		QVERIFY(wave->clipEnd() > 40000.);

		wave->setSelection(1000., 3001.);
		editor->deleteSelection();
		QCOMPARE(m_track->numOfClips(), 2);
		QVERIFY(near(wave->clipEnd(), 1000., 0.01));
		wave->setSelection(100., 500.);
		editor->trimToSelection();
		QVERIFY(near(wave->clipStart(), 100., 0.01) && near(wave->clipEnd(), 500., 0.01));
		Engine::projectJournal()->undo();
		QVERIFY(near(wave->clipStart(), 0., 0.01) && near(wave->clipEnd(), 1000., 0.01));
	}

	void draggingHandles()
	{
		auto clip = makeClip(2);
		auto editor = gui::SampleEditorWindow::open(clip);
		auto wave = editor->waveEditor();
		QCoreApplication::processEvents();
		const double end = wave->clipEnd();
		const auto drag = [&](QPoint from, QPoint to) {
			QTest::mousePress(wave, Qt::LeftButton, Qt::NoModifier, from);
			QMouseEvent move(QEvent::MouseMove, to, wave->mapToGlobal(to), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
			QCoreApplication::sendEvent(wave, &move);
			QTest::mouseRelease(wave, Qt::LeftButton, Qt::NoModifier, to);
		};
		const int left = static_cast<int>(std::lround(wave->xOf(0.)));
		drag({left, wave->height() - 20}, {left + 50, wave->height() - 20});
		QVERIFY(near(wave->clipStart(), 50. * wave->framesPerPixel(), 2.));
		QVERIFY(near(wave->clipEnd(), end, 0.01));
		drag({left + 50, 41}, {left + 150, 41});
		QVERIFY(near(clip->fadeInTicks() * wave->framesPerTick(), 100. * wave->framesPerPixel(), 2.));

		// A plain drag selects and leaves the clip alone
		const double start = wave->clipStart();
		drag({left + 200, wave->height() - 20}, {left + 300, wave->height() - 20});
		QVERIFY(wave->selection());
		QCOMPARE(wave->clipStart(), start);

		if (const auto path = qgetenv("SAMPLE_EDITOR_SHOT"); !path.isEmpty())
		{
			QVERIFY(editor->grab().save(QString::fromLocal8Bit(path)));
		}

		// One undo step per drag
		Engine::projectJournal()->undo();
		QCOMPARE(clip->fadeInTicks(), 0.);
		QCOMPARE(wave->clipStart(), start);
		Engine::projectJournal()->undo();
		QVERIFY(near(wave->clipStart(), 0., 0.01));
	}

	void previewAndDeletedClip()
	{
		auto clip = makeClip(2);
		auto editor = gui::SampleEditorWindow::open(clip);
		editor->togglePreview();
		editor->togglePreview();
		editor->togglePreview();
		delete clip;
		QCoreApplication::processEvents();
		QVERIFY(!editor->clip());
		QVERIFY(!editor->isVisible());
	}
};

QTEST_MAIN(SampleEditorTest)
#include "SampleEditorTest.moc"
