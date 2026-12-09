/* Copyright (c) 2026 LMMS developers. SPDX-License-Identifier: GPL-2.0-or-later */
#include <QtTest>
#include <QElapsedTimer>
#include <QMouseEvent>
#include <algorithm>
#include <memory>

#include "AudioDummy.h"
#include "AudioEngine.h"
#include "ConfigManager.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "InstrumentTrack.h"
#include "MainApplication.h"
#include "MainWindow.h"
#include "MidiClip.h"
#include "NotePlayHandle.h"
#include "PianoRoll.h"
#include "ProjectJournal.h"
#include "Song.h"
#include "Track.h"

using namespace lmms;

//! Stability and interaction tests for placing, editing, auditioning, and deleting notes in the Piano Roll.
class PianoRollInteractionTest : public QObject
{
	Q_OBJECT
	QTemporaryDir m_configDir;
	std::unique_ptr<gui::GuiApplication> m_gui;

	struct TestContainer : TrackContainer
	{
		QString nodeName() const override { return "trackcontainer"; }
	};

	static void sendMouse(gui::PianoRoll* roll, QEvent::Type type, QPoint pos,
		Qt::MouseButton button, Qt::MouseButtons buttons,
		Qt::KeyboardModifiers modifiers = Qt::NoModifier)
	{
		QCursor::setPos(roll->mapToGlobal(pos));
		QMouseEvent event(type, pos, roll->mapToGlobal(pos), button, buttons, modifiers);
		QApplication::sendEvent(roll, &event);
	}

	static void click(gui::PianoRoll* roll, QPoint pos, Qt::MouseButton button,
		Qt::KeyboardModifiers modifiers = Qt::NoModifier)
	{
		sendMouse(roll, QEvent::MouseMove, pos, Qt::NoButton, Qt::NoButton, modifiers);
		sendMouse(roll, QEvent::MouseButtonPress, pos, button, button, modifiers);
		sendMouse(roll, QEvent::MouseButtonRelease, pos, button, Qt::NoButton, modifiers);
		QCoreApplication::processEvents();
	}

	static void drag(gui::PianoRoll* roll, QPoint from, QPoint to,
		Qt::MouseButton button = Qt::LeftButton,
		Qt::KeyboardModifiers modifiers = Qt::NoModifier)
	{
		sendMouse(roll, QEvent::MouseMove, from, Qt::NoButton, Qt::NoButton, modifiers);
		sendMouse(roll, QEvent::MouseButtonPress, from, button, button, modifiers);
		sendMouse(roll, QEvent::MouseMove, (from + to) / 2, Qt::NoButton, button, modifiers);
		sendMouse(roll, QEvent::MouseMove, to, Qt::NoButton, button, modifiers);
		sendMouse(roll, QEvent::MouseButtonRelease, to, button, Qt::NoButton, modifiers);
		QCoreApplication::processEvents();
	}

	gui::PianoRoll* openRoll(MidiClip* clip, gui::PianoRoll::EditMode mode = gui::PianoRoll::EditMode::Draw)
	{
		auto* window = m_gui->pianoRoll();
		window->setCurrentMidiClip(clip);
		window->resize(900, 600);
		window->show();
		auto* roll = window->findChild<gui::PianoRoll*>();
		Q_ASSERT(roll);
		QMetaObject::invokeMethod(roll, "setEditMode", Qt::DirectConnection,
			Q_ARG(int, static_cast<int>(mode)));
		QCoreApplication::processEvents();
		return roll;
	}

	static QPoint gridPoint(gui::PianoRoll* roll, int xOffset, int yOffset)
	{
		const int keyWidth = roll->property("whiteKeyWidth").toInt();
		return QPoint(keyWidth + 24 + xOffset, 96 + yOffset);
	}

private slots:
	void initTestCase()
	{
		NotePlayHandleManager::init();
		QVERIFY(m_configDir.isValid());
		ConfigManager::inst()->loadConfigFile(m_configDir.path() + "/lmmsrc.xml");
		ConfigManager::inst()->setWorkingDir(m_configDir.path() + "/work/");
		ConfigManager::inst()->createWorkingDir();
		ConfigManager::inst()->setValue("app", "configured", "1");
		ConfigManager::inst()->setValue("audioengine", "audiodev", AudioDummy::name());
		ConfigManager::inst()->setValue("ui", "enableautosave", "0");
		m_gui = std::make_unique<gui::GuiApplication>();
		m_gui->mainWindow()->show();
	}

	void cleanupTestCase()
	{
		Engine::getSong()->stop();
		m_gui->pianoRoll()->setCurrentMidiClip(nullptr);
		m_gui->mainWindow()->deleteLater();
		QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
		m_gui.reset();
		NotePlayHandleManager::free();
	}

	//! Clicking, dragging, and pressing keys when no clip is loaded must never crash.
	void interactionsWithNullClipAreSafe()
	{
		auto* roll = openRoll(nullptr, gui::PianoRoll::EditMode::Draw);
		click(roll, gridPoint(roll, 10, 40), Qt::LeftButton);
		click(roll, gridPoint(roll, 10, 40), Qt::RightButton);
		drag(roll, gridPoint(roll, 10, 40), gridPoint(roll, 120, 80));
		// Also click on the piano keystrip on the left
		click(roll, QPoint(12, 120), Qt::LeftButton);
		QVERIFY(!roll->hasValidMidiClip());
	}

	//! Placing, moving, erasing, and undoing notes with a real instrument loaded.
	void placeDragEraseUndoNotes()
	{
		TestContainer container;
		InstrumentTrack track{&container};
		QVERIFY(track.loadInstrument("tripleoscillator"));
		MidiClip clip{&track};
		clip.clearNotes();

		auto* roll = openRoll(&clip, gui::PianoRoll::EditMode::Draw);

		// Place a note in Draw mode
		const QPoint p1 = gridPoint(roll, 20, 60);
		click(roll, p1, Qt::LeftButton);
		QCOMPARE(clip.notes().size(), 1u);

		// Place a second note further right and lower
		const QPoint p2 = gridPoint(roll, 140, 110);
		click(roll, p2, Qt::LeftButton);
		QCOMPARE(clip.notes().size(), 2u);
		QVERIFY(std::is_sorted(clip.notes().begin(), clip.notes().end(), Note::lessThan));

		// Drag the first note to a new pitch and position
		const int origKey = clip.notes().front()->key();
		const tick_t origPos = clip.notes().front()->pos().getTicks();
		drag(roll, p1, p1 + QPoint(64, 36));
		QCOMPARE(clip.notes().size(), 2u);
		QVERIFY(std::is_sorted(clip.notes().begin(), clip.notes().end(), Note::lessThan));
		QVERIFY(clip.notes().front()->key() != origKey || clip.notes().front()->pos().getTicks() != origPos);

		// Right-click on the second note to erase it
		click(roll, p2, Qt::RightButton);
		QCOMPARE(clip.notes().size(), 1u);

		// Undo should restore the erased note cleanly
		Engine::projectJournal()->undo();
		QCoreApplication::processEvents();
		QCOMPARE(clip.notes().size(), 2u);

		// Redo should erase it again
		Engine::projectJournal()->redo();
		QCoreApplication::processEvents();
		QCOMPARE(clip.notes().size(), 1u);

		m_gui->pianoRoll()->setCurrentMidiClip(nullptr);
	}

	//! Placing notes on a track that has no instrument loaded yet must not crash auditioning.
	void placeNotesWithoutInstrumentLoaded()
	{
		TestContainer container;
		InstrumentTrack track{&container};
		MidiClip clip{&track};
		clip.clearNotes();

		auto* roll = openRoll(&clip, gui::PianoRoll::EditMode::Draw);
		for (int i = 0; i < 6; ++i)
		{
			click(roll, gridPoint(roll, i * 32, (i % 3) * 28), Qt::LeftButton);
		}
		QCOMPARE(clip.notes().size(), 6u);
		QVERIFY(std::is_sorted(clip.notes().begin(), clip.notes().end(), Note::lessThan));

		// Also click and drag along the piano keyboard strip
		drag(roll, QPoint(12, 120), QPoint(12, 220));
		m_gui->pianoRoll()->setCurrentMidiClip(nullptr);
	}

	//! Rapid burst of note placements, drags, and deletions while playback is running.
	void rapidNotePlacementDuringPlayback()
	{
		auto* song = Engine::getSong();
		auto* track = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, song));
		QVERIFY(track);
		QVERIFY(track->loadInstrument("tripleoscillator"));

		auto* clip = dynamic_cast<MidiClip*>(track->createClip(TimePos{0}));
		QVERIFY(clip);
		clip->clearNotes();

		auto* roll = openRoll(clip, gui::PianoRoll::EditMode::Draw);
		song->playMidiClip(clip);
		QCoreApplication::processEvents();

		constexpr int kNoteCount = 24;
		for (int i = 0; i < kNoteCount; ++i)
		{
			const QPoint pt = gridPoint(roll, (i % 8) * 44, (i / 8) * 32 + (i % 4) * 12);
			click(roll, pt, Qt::LeftButton);
		}
		QVERIFY(clip->notes().size() >= 8u);
		QVERIFY(std::is_sorted(clip->notes().begin(), clip->notes().end(), Note::lessThan));

		// Let the audio engine process a few cycles with notes active
		QTest::qWait(60);

		// Drag and erase while still playing
		drag(roll, gridPoint(roll, 0, 0), gridPoint(roll, 88, 48));
		click(roll, gridPoint(roll, 88, 48), Qt::RightButton);
		QTest::qWait(30);

		song->stop();
		QCoreApplication::processEvents();
		m_gui->pianoRoll()->setCurrentMidiClip(nullptr);
		song->createEmptyProject();
		QCoreApplication::processEvents();
	}

	//! Cycling through every edit mode and clicking/dragging on notes and empty space must stay stable.
	void allEditModesSmokeTest()
	{
		TestContainer container;
		InstrumentTrack track{&container};
		QVERIFY(track.loadInstrument("tripleoscillator"));
		MidiClip clip{&track};
		clip.clearNotes();
		clip.addNote(Note{TimePos{192}, TimePos{0}, 60}, false);
		clip.addNote(Note{TimePos{192}, TimePos{192}, 64}, false);

		const gui::PianoRoll::EditMode modes[] = {
			gui::PianoRoll::EditMode::Draw,
			gui::PianoRoll::EditMode::Select,
			gui::PianoRoll::EditMode::Detuning,
			gui::PianoRoll::EditMode::Knife,
			gui::PianoRoll::EditMode::Strum,
			gui::PianoRoll::EditMode::Erase,
		};

		for (auto mode : modes)
		{
			auto* roll = openRoll(&clip, mode);
			click(roll, gridPoint(roll, 16, 60), Qt::LeftButton);
			drag(roll, gridPoint(roll, 16, 60), gridPoint(roll, 120, 100));
			const QImage frame = roll->grab().toImage();
			QVERIFY(!frame.isNull());
		}

		m_gui->pianoRoll()->setCurrentMidiClip(nullptr);
	}

	//! Painting a dense Piano Roll (1,000 notes) must stay responsive and never stall.
	void highNoteCountPaintPerformance()
	{
		TestContainer container;
		InstrumentTrack track{&container};
		MidiClip clip{&track};
		clip.clearNotes();
		constexpr int kNotes = 1000;
		for (int i = 0; i < kNotes; ++i)
		{
			clip.addNote(Note{TimePos{24}, TimePos{(i % 64) * 24}, 36 + (i % 48)}, false);
		}

		auto* roll = openRoll(&clip, gui::PianoRoll::EditMode::Draw);
		// Warm up first paint
		QVERIFY(!roll->grab().toImage().isNull());

		constexpr int kFrames = 10;
		QElapsedTimer timer;
		timer.start();
		for (int f = 0; f < kFrames; ++f)
		{
			roll->update();
			QVERIFY(!roll->grab().toImage().isNull());
		}
		const qint64 elapsedMs = timer.elapsed();
		const double avgMs = static_cast<double>(elapsedMs) / kFrames;
		qInfo().nospace() << "[perf] pianoRollHighNoteCountPaint: "
			<< QString::number(avgMs, 'f', 1) << " ms/frame (" << kNotes << " notes, " << kFrames << " frames)";
		QVERIFY2(avgMs < 1000.0, qPrintable(QString("PianoRoll paint too slow: %1 ms/frame").arg(avgMs)));

		m_gui->pianoRoll()->setCurrentMidiClip(nullptr);
	}
};

int main(int argc, char** argv)
{
	gui::MainApplication app{argc, argv};
	PianoRollInteractionTest test;
	return QTest::qExec(&test, argc, argv);
}
#include "PianoRollInteractionTest.moc"
