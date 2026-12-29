/* Copyright (c) 2026 LMMS developers. SPDX-License-Identifier: GPL-2.0-or-later */
#include <QtTest>
#include <QDialog>
#include <QMouseEvent>
#include <atomic>
#include <memory>
#include <thread>

#include "AudioDummy.h"
#include "AudioEngine.h"
#include "AutomationClip.h"
#include "AutomationEditor.h"
#include "AutomationTrack.h"
#include "ClipView.h"
#include "ConfigManager.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "InlineAutomationOverlay.h"
#include "InstrumentTrack.h"
#include "JournallingObject.h"
#include "MainApplication.h"
#include "MainWindow.h"
#include "MidiClip.h"
#include "Note.h"
#include "NotePlayHandle.h"
#include "PatternStore.h"
#include "PianoRoll.h"
#include "ProjectJournal.h"
#include "SampleClip.h"
#include "SampleTrack.h"
#include "Song.h"
#include "SongEditor.h"
#include "TrackContentWidget.h"
#include "TrackView.h"

using namespace lmms;

namespace
{

class ReentrantJournalObject : public JournallingObject
{
public:
	int value = 0;
	int restoreCalls = 0;

	QString nodeName() const override { return QStringLiteral("reentranttest"); }

	void saveSettings(QDomDocument&, QDomElement& elem) override
	{
		elem.setAttribute(QStringLiteral("v"), value);
	}

	void loadSettings(const QDomElement& elem) override
	{
		++restoreCalls;
		value = elem.attribute(QStringLiteral("v")).toInt();
		// Attempt re-entrant undo/redo while already restoring; must be ignored
		Engine::projectJournal()->undo();
		Engine::projectJournal()->redo();
	}
};

} // namespace

class RapidUndoRedoTest : public QObject
{
	Q_OBJECT
	QTemporaryDir m_configDir;
	std::unique_ptr<gui::GuiApplication> m_gui;

	gui::SongEditor* songEditor() { return m_gui->songEditor()->m_editor; }

	//! Undoes and redoes the creation of clips on @p track while another thread locks the audio engine and runs
	//! @p audioCallback over and over, like the audio thread does during playback
	template<typename F>
	static void undoDuringPlayback(Track* track, F audioCallback)
	{
		std::atomic<bool> stop{false};
		std::thread audioThread([&]
		{
			while (!stop)
			{
				{
					const auto guard = Engine::audioEngine()->requestChangesGuard();
					audioCallback();
				}
				std::this_thread::yield();
			}
		});
		for (int i = 0; i < 300; ++i)
		{
			Engine::projectJournal()->undo();
			Engine::projectJournal()->redo();
		}
		stop = true;
		audioThread.join();
		QCoreApplication::processEvents();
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
		NotePlayHandleManager::init();
		m_gui = std::make_unique<gui::GuiApplication>();
		m_gui->mainWindow()->show();
		QCoreApplication::processEvents();
	}

	void init()
	{
		Engine::projectJournal()->clearJournal();
		Engine::projectJournal()->setJournalling(true);
	}

	//! The audio thread used to see clips that were still being constructed
	void undoDuringPlaybackHidesIncompleteClips()
	{
		for (const auto type : {Track::Type::Instrument, Track::Type::Sample, Track::Type::Automation})
		{
			init();
			auto* track = Track::create(type, Engine::getSong());
			for (int i = 0; i < 8; ++i) { track->createClip(TimePos(i, 0)); }
			track->addJournalCheckPoint();
			track->createClip(TimePos(8, 0));

			std::atomic<int> incomplete{0};
			undoDuringPlayback(track, [&]
			{
				for (Clip* clip : track->getClips())
				{
					const bool complete = type == Track::Type::Instrument ? dynamic_cast<MidiClip*>(clip) != nullptr
						: type == Track::Type::Sample ? dynamic_cast<SampleClip*>(clip) != nullptr
						: dynamic_cast<AutomationClip*>(clip) != nullptr;
					if (!complete) { ++incomplete; }
				}
			});
			QCOMPARE(incomplete.load(), 0);
			QCOMPARE(track->numOfClips(), 9);
			delete track;
		}
	}

	//! Undoing used to lock the clip before the audio engine and the audio thread did it the other way around
	void undoAutomationDuringPlaybackDoesNotDeadlock()
	{
		auto* target = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, Engine::getSong()));
		auto* track = Track::create(Track::Type::Automation, Engine::getSong());
		auto* clip = dynamic_cast<AutomationClip*>(track->createClip(TimePos(1, 0)));
		clip->addObject(target->volumeModel());
		Engine::projectJournal()->clearJournal();
		clip->addJournalCheckPoint();
		clip->movePosition(TimePos(2, 0));

		undoDuringPlayback(track, [&] { Engine::getSong()->automatedValuesAt(TimePos(4, 0)); });
		QCOMPARE(clip->startPosition(), TimePos(2, 0));
		QCOMPARE(clip->objects().size(), size_t{1});
		delete track;
		delete target;
	}

	//! While undoing, a pattern's clip may be missing for a moment. The audio thread must not create another one.
	void undoDuringPatternPlaybackKeepsClipCount()
	{
		Track::create(Track::Type::Pattern, Engine::getSong());
		auto* patternStore = Engine::patternStore();
		for (const auto type : {Track::Type::Instrument, Track::Type::Sample, Track::Type::Automation})
		{
			init();
			auto* track = Track::create(type, patternStore);
			const int clips = track->numOfClips();
			QVERIFY(clips > 0);
			track->addJournalCheckPoint();
			track->setColor(QColor(1, 2, 3));
			undoDuringPlayback(track, [&]
			{
				patternStore->automatedValuesAt(TimePos(0), 0);
				track->play(TimePos(0), 1, 0, 0);
			});
			QCOMPARE(track->numOfClips(), clips);
			delete track;
		}
	}

	void cleanupTestCase()
	{
		if (m_gui && m_gui->mainWindow())
		{
			m_gui->mainWindow()->deleteLater();
			QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
		}
		m_gui.reset();
	}

	void rapidTrackUndoRedoWithoutEventLoopDrain()
	{
		auto* track = dynamic_cast<InstrumentTrack*>(
			Track::create(Track::Type::Instrument, Engine::getSong()));
		QVERIFY(track != nullptr);
		track->loadInstrument("tripleoscillator");
		QCoreApplication::processEvents();

		// Build 15 track checkpoints with color changes and clips added/moved
		for (int i = 0; i < 15; ++i)
		{
			track->addJournalCheckPoint();
			track->setColor(QColor((i * 17) % 255, (i * 37) % 255, (i * 61) % 255));
			auto* clip = dynamic_cast<MidiClip*>(track->createClip(TimePos(i, 0)));
			QVERIFY(clip != nullptr);
			clip->addNote(Note(TimePos(0, 48), TimePos(0, 0), 60 + (i % 12)), false);
		}
		QCoreApplication::processEvents();

		// Spam undo 15 times WITHOUT draining Qt events in between (triggers pending-delete
		// ClipViews, Track::colorChanged, queued TrackView::createClipView, and ABA addresses)
		for (int i = 0; i < 15; ++i)
		{
			Engine::projectJournal()->undo();
		}
		// Immediately spam redo 15 times without draining events
		for (int i = 0; i < 15; ++i)
		{
			Engine::projectJournal()->redo();
		}
		// Spam alternating undo/redo rapidly
		for (int i = 0; i < 20; ++i)
		{
			Engine::projectJournal()->undo();
			Engine::projectJournal()->undo();
			Engine::projectJournal()->redo();
		}

		QCoreApplication::processEvents();

		// Verify no duplicate ClipViews were created for any live Clip
		gui::TrackView* tv = nullptr;
		for (auto* candidate : songEditor()->trackViews())
		{
			if (candidate->getTrack() == track)
			{
				tv = candidate;
				break;
			}
		}
		QVERIFY(tv != nullptr);
		const auto views = tv->getTrackContentWidget()->findChildren<gui::ClipView*>();
		int liveViews = 0;
		for (auto* v : views)
		{
			if (v->getClip() != nullptr)
			{
				++liveViews;
			}
		}
		QCOMPARE(liveViews, static_cast<int>(track->numOfClips()));

		delete track;
		QCoreApplication::processEvents();
	}

	void clipRemoveFollowedByImmediateUndoRedo()
	{
		auto* track = dynamic_cast<InstrumentTrack*>(
			Track::create(Track::Type::Instrument, Engine::getSong()));
		QVERIFY(track != nullptr);
		track->loadInstrument("tripleoscillator");
		auto* clip = dynamic_cast<MidiClip*>(track->createClip(TimePos(0, 0)));
		QVERIFY(clip != nullptr);
		clip->addNote(Note(TimePos(0, 48), TimePos(0, 0), 64), false);
		QCoreApplication::processEvents();

		gui::TrackView* tv = nullptr;
		for (auto* candidate : songEditor()->trackViews())
		{
			if (candidate->getTrack() == track)
			{
				tv = candidate;
				break;
			}
		}
		QVERIFY(tv != nullptr);
		auto views = tv->getTrackContentWidget()->findChildren<gui::ClipView*>();
		QVERIFY(!views.isEmpty());

		// ClipView::remove() calls m_clip->deleteLater(). Immediately undo/redo before DeferredDelete!
		views.first()->remove();
		Engine::projectJournal()->undo();
		Engine::projectJournal()->redo();
		Engine::projectJournal()->undo();
		QCoreApplication::processEvents();

		QCOMPARE(track->numOfClips(), 1);

		delete track;
		QCoreApplication::processEvents();
	}

	void pianoRollUndoMidDrag()
	{
		auto* track = dynamic_cast<InstrumentTrack*>(
			Track::create(Track::Type::Instrument, Engine::getSong()));
		QVERIFY(track != nullptr);
		track->loadInstrument("tripleoscillator");
		auto* clip = dynamic_cast<MidiClip*>(track->createClip(TimePos(0, 0)));
		QVERIFY(clip != nullptr);
		clip->addNote(Note(TimePos(0, 48), TimePos(0, 0), 60), false);
		QCoreApplication::processEvents();

		gui::PianoRoll* pr = m_gui->pianoRoll()->findChild<gui::PianoRoll*>();
		QVERIFY(pr != nullptr);
		pr->setCurrentMidiClip(clip);
		pr->resize(640, 480);
		pr->show();
		QCoreApplication::processEvents();

		// Push a checkpoint and add a second note
		clip->addJournalCheckPoint();
		clip->addNote(Note(TimePos(0, 48), TimePos(0, 48), 64), false);
		QCOMPARE(static_cast<int>(clip->notes().size()), 2);

		// Press and move mouse in PianoRoll, then undo MID-DRAG (deletes all Note* objects!)
		const QPoint p1(120, 200);
		const QPoint p2(180, 180);
		QMouseEvent press(QEvent::MouseButtonPress, p1, pr->mapToGlobal(p1),
			Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
		QApplication::sendEvent(pr, &press);

		QMouseEvent move1(QEvent::MouseMove, p2, pr->mapToGlobal(p2),
			Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
		QApplication::sendEvent(pr, &move1);

		// Rapidly undo & redo while mouse button is still held down
		Engine::projectJournal()->undo();
		Engine::projectJournal()->redo();
		Engine::projectJournal()->undo();

		// Continue dragging and releasing after Undo replaced all Note* instances
		QMouseEvent move2(QEvent::MouseMove, p1, pr->mapToGlobal(p1),
			Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
		QApplication::sendEvent(pr, &move2);

		QMouseEvent release(QEvent::MouseButtonRelease, p1, pr->mapToGlobal(p1),
			Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
		QApplication::sendEvent(pr, &release);

		pr->repaint();
		QCoreApplication::processEvents();

		pr->setCurrentMidiClip(nullptr);
		delete track;
		QCoreApplication::processEvents();
	}

	void automationEditorAndRedoResolveIDs()
	{
		auto* instTrack = dynamic_cast<InstrumentTrack*>(
			Track::create(Track::Type::Instrument, Engine::getSong()));
		QVERIFY(instTrack != nullptr);
		auto* midiClip = dynamic_cast<MidiClip*>(instTrack->createClip(TimePos(0, 0)));
		QVERIFY(midiClip != nullptr);

		auto* autoTrack = dynamic_cast<AutomationTrack*>(
			Track::create(Track::Type::Automation, Engine::getSong()));
		QVERIFY(autoTrack != nullptr);
		auto* autoClip = dynamic_cast<AutomationClip*>(autoTrack->createClip(TimePos(0, 0)));
		QVERIFY(autoClip != nullptr);
		autoClip->addObject(instTrack->volumeModel());
		autoClip->putValue(TimePos(0, 0), 50.f, false);
		autoClip->putValue(TimePos(0, 96), 100.f, false);
		QCoreApplication::processEvents();

		// Open AutomationClip and ghost MidiClip in AutomationEditor
		gui::AutomationEditor* ae = m_gui->automationEditor()->m_editor;
		QVERIFY(ae != nullptr);
		ae->setCurrentClip(autoClip);
		ae->setGhostMidiClip(midiClip);
		ae->resize(500, 300);
		ae->show();
		QCoreApplication::processEvents();

		// Checkpoint track, then add another clip and rapidly undo/redo (destroying autoClip while open)
		autoTrack->addJournalCheckPoint();
		autoClip->putValue(TimePos(1, 0), 25.f, false);
		autoTrack->addJournalCheckPoint();
		autoTrack->createClip(TimePos(2, 0));

		// Also checkpoint instTrack and undo it to destroy ghost midiClip while AutomationEditor paints
		instTrack->addJournalCheckPoint();
		instTrack->createClip(TimePos(1, 0));

		for (int i = 0; i < 6; ++i)
		{
			Engine::projectJournal()->undo();
			ae->repaint();
		}
		for (int i = 0; i < 6; ++i)
		{
			Engine::projectJournal()->redo();
			ae->repaint();
		}
		QCoreApplication::processEvents();

		// After redo, AutomationClip connections must be resolved
		QVERIFY(!autoTrack->getClips().empty());
		auto* restoredAutoClip = dynamic_cast<AutomationClip*>(autoTrack->getClips().front());
		QVERIFY(restoredAutoClip != nullptr);
		QVERIFY(!restoredAutoClip->objects().empty());

		// Also verify setGhostSample(nullptr) does not crash
		ae->setGhostSample(nullptr);
		ae->repaint();
		QCoreApplication::processEvents();

		delete autoTrack;
		delete instTrack;
		QCoreApplication::processEvents();
	}

	void midiClipRapidUndoDuringConcurrentAudioRead()
	{
		auto* track = dynamic_cast<InstrumentTrack*>(
			Track::create(Track::Type::Instrument, Engine::getSong()));
		QVERIFY(track != nullptr);
		auto* clip = dynamic_cast<MidiClip*>(track->createClip(TimePos(0, 0)));
		QVERIFY(clip != nullptr);

		for (int i = 0; i < 20; ++i)
		{
			clip->addJournalCheckPoint();
			clip->addNote(Note(TimePos(0, 48), TimePos(0, i * 12), 48 + (i % 24)), false);
		}

		std::atomic<bool> stop{false};
		std::atomic<int> totalNotesRead{0};
		std::thread audioReader([&]() {
			while (!stop.load(std::memory_order_relaxed))
			{
				if (track->tryLock())
				{
					int count = 0;
					for (const Note* n : clip->notes())
					{
						count += n->key();
					}
					totalNotesRead.fetch_add(count, std::memory_order_relaxed);
					track->unlock();
				}
			}
		});

		for (int round = 0; round < 3; ++round)
		{
			for (int i = 0; i < 20; ++i)
			{
				Engine::projectJournal()->undo();
			}
			for (int i = 0; i < 20; ++i)
			{
				Engine::projectJournal()->redo();
			}
		}

		stop.store(true, std::memory_order_relaxed);
		audioReader.join();
		QVERIFY(totalNotesRead.load() >= 0);

		delete track;
		QCoreApplication::processEvents();
	}

	void undoBlockedWhileModalDialogOpen()
	{
		ReentrantJournalObject obj;
		obj.value = 1;
		obj.addJournalCheckPoint();
		obj.value = 2;

		QDialog dlg(m_gui->mainWindow());
		dlg.setModal(true);
		dlg.open();
		QCoreApplication::processEvents();
		QVERIFY(QApplication::activeModalWidget() != nullptr);

		// MainWindow::undo() must refuse to mutate state while a modal dialog is open
		m_gui->mainWindow()->undo();
		QCOMPARE(obj.value, 2);

		dlg.accept();
		QCoreApplication::processEvents();
		QVERIFY(QApplication::activeModalWidget() == nullptr);

		// Once modal dialog is closed, undo works normally
		m_gui->mainWindow()->undo();
		QCOMPARE(obj.value, 1);
	}

	void journalReentrancyGuard()
	{
		ReentrantJournalObject obj;
		obj.value = 10;
		obj.addJournalCheckPoint();
		obj.value = 20;
		obj.addJournalCheckPoint();
		obj.value = 30;

		Engine::projectJournal()->undo();
		// Must only pop ONE checkpoint, ignoring re-entrant undo/redo inside loadSettings
		QCOMPARE(obj.value, 20);
		QCOMPARE(obj.restoreCalls, 1);

		Engine::projectJournal()->undo();
		QCOMPARE(obj.value, 10);
		QCOMPARE(obj.restoreCalls, 2);

		Engine::projectJournal()->redo();
		QCOMPARE(obj.value, 20);
		QCOMPARE(obj.restoreCalls, 3);
	}
};

int main(int argc, char** argv)
{
	gui::MainApplication app{argc, argv};
	RapidUndoRedoTest test;
	return QTest::qExec(&test, argc, argv);
}
#include "RapidUndoRedoTest.moc"
