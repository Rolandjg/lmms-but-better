/* Copyright (c) 2026 LMMS developers. SPDX-License-Identifier: GPL-2.0-or-later */
#include <QtTest>
#include <QDropEvent>
#include <QMimeData>
#include <memory>

#include "AudioDummy.h"
#include "Clipboard.h"
#include "ConfigManager.h"
#include "DataFile.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "InstrumentTrack.h"
#include "MainApplication.h"
#include "MainWindow.h"
#include "MidiClip.h"
#include "MidiClipView.h"
#include "MidiDummy.h"
#include "NotePlayHandle.h"
#include "PatternEditor.h"
#include "PatternStore.h"
#include "PianoRoll.h"
#include "ProjectJournal.h"
#include "Song.h"
#include "SongEditor.h"
#include "TrackContentWidget.h"
#include "TrackView.h"

using namespace lmms;

//! Instances of MIDI clips: clips of a family share their notes, all other clips never do
class MidiClipInstanceTest : public QObject
{
	Q_OBJECT
	QTemporaryDir m_configDir;
	std::unique_ptr<gui::GuiApplication> m_gui;

	gui::SongEditor* songEditor() { return m_gui->songEditor()->m_editor; }

	static void settle()
	{
		QCoreApplication::processEvents();
		QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
	}

	static InstrumentTrack* addTrack(TrackContainer* container = nullptr)
	{
		return dynamic_cast<InstrumentTrack*>(
			Track::create(Track::Type::Instrument, container ? container : Engine::getSong()));
	}

	static MidiClip* addClip(Track* track, int bar, int key = 60)
	{
		auto clip = dynamic_cast<MidiClip*>(track->createClip(TimePos(bar, 0)));
		clip->addNote(Note(TimePos(0, 48), TimePos(0), key), false);
		return clip;
	}

	static MidiClip* clipAt(Track* track, int index) { return dynamic_cast<MidiClip*>(track->getClips().at(index)); }

	gui::TrackView* viewOf(Track* track)
	{
		for (auto view : static_cast<gui::TrackContainerView*>(songEditor())->trackViews())
		{
			if (view->getTrack() == track) { return view; }
		}
		return nullptr;
	}

	gui::MidiClipView* viewOf(MidiClip* clip)
	{
		settle();
		for (auto view : m_gui->mainWindow()->findChildren<gui::MidiClipView*>())
		{
			if (view->getClip() == clip) { return view; }
		}
		return nullptr;
	}

	static void undo() { Engine::projectJournal()->undo(); settle(); }
	static void redo() { Engine::projectJournal()->redo(); settle(); }

private slots:
	void initTestCase()
	{
		QVERIFY(m_configDir.isValid());
		ConfigManager::inst()->loadConfigFile(m_configDir.path() + "/lmmsrc.xml");
		ConfigManager::inst()->setWorkingDir(m_configDir.path() + "/work/");
		ConfigManager::inst()->createWorkingDir();
		ConfigManager::inst()->setValue("app", "configured", "1");
		ConfigManager::inst()->setValue("audioengine", "audiodev", AudioDummy::name());
		// Raw MIDI clients like this one get the current track assigned automatically
		ConfigManager::inst()->setValue("audioengine", "mididev", MidiDummy::name());
		ConfigManager::inst()->setValue("ui", "enableautosave", "0");
		NotePlayHandleManager::init();
		m_gui = std::make_unique<gui::GuiApplication>();
		m_gui->mainWindow()->show();
		m_gui->songEditor()->show();
	}

	void init()
	{
		Engine::getSong()->clearProject();
		settle();
		Engine::projectJournal()->clearJournal();
		Engine::projectJournal()->setJournalling(true);
		QVERIFY(MidiClip::instanceFamilies().empty());
	}

	void editsReachTheWholeFamily()
	{
		auto track = addTrack();
		auto other = addTrack();
		auto a = addClip(track, 0);
		auto b = addClip(other, 4, 72);
		auto separate = a->clone();
		b->makeInstanceOf(a);
		QVERIFY(a->sharesNotesWith(b));
		QVERIFY(!a->sharesNotesWith(separate));
		QCOMPARE(b->notes().size(), size_t{1});
		QCOMPARE(b->notes()[0]->key(), 60);
		QCOMPARE(b->startPosition(), TimePos(4, 0));

		// Signals arrive exactly once per clip, whichever clip is edited
		QSignalSpy spyA(a, &Model::dataChanged);
		QSignalSpy spyB(b, &Model::dataChanged);
		emit b->dataChanged();
		QCOMPARE(spyA.count(), 1);
		QCOMPARE(spyB.count(), 1);

		b->addNote(Note(TimePos(0, 48), TimePos(2, 0), 64), false);
		QCOMPARE(a->notes().size(), size_t{2});
		QCOMPARE(a->length(), TimePos(3, 0));
		QCOMPARE(b->length(), TimePos(3, 0));
		QCOMPARE(separate->notes().size(), size_t{1});

		// The name, length, etc. stay individual
		a->setName("Verse");
		a->setAutoResize(false);
		a->changeLength(TimePos(1, 0));
		QVERIFY(b->name().isEmpty());
		QCOMPARE(b->length(), TimePos(3, 0));
	}

	void labels()
	{
		auto track = addTrack();
		std::vector<MidiClip*> clips;
		for (int i = 0; i < 54; ++i)
		{
			clips.push_back(addClip(track, i));
			clips.back()->clone()->makeInstanceOf(clips.back());
		}
		QCOMPARE(clips[0]->instanceLabel(), QString("A"));
		QCOMPARE(clips[25]->instanceLabel(), QString("Z"));
		QCOMPARE(clips[26]->instanceLabel(), QString("AA"));
		QCOMPARE(clips[27]->instanceLabel(), QString("AB"));
		QCOMPARE(clips[52]->instanceLabel(), QString("BA"));

		auto sibling = clips[0]->clone();
		sibling->makeInstanceOf(clips[0]);
		QVERIFY(sibling->setInstanceLabel(" Chorus "));
		QCOMPARE(clips[0]->instanceLabel(), QString("Chorus"));
		QVERIFY(!clips[0]->setInstanceLabel("B"));
		QVERIFY(!clips[0]->setInstanceLabel("  "));
		QCOMPARE(sibling->instanceLabel(), QString("Chorus"));
	}

	void familyEndsWithItsLastClip()
	{
		auto track = addTrack();
		auto a = addClip(track, 0);
		auto b = addClip(track, 4);
		b->makeInstanceOf(a);
		QCOMPARE(MidiClip::instanceFamilies().size(), size_t{1});
		QCOMPARE(MidiClip::instanceFamilies()[0].clipCount, 2);

		auto viewA = viewOf(a);
		auto viewB = viewOf(b);
		QVERIFY(viewA && viewB);
		viewA->remove();
		QCOMPARE(MidiClip::instanceFamilies()[0].clipCount, 1);
		QCOMPARE(b->notes().size(), size_t{1});
		// Must not wait for the deferred deletion of the clip
		viewB->remove();
		QVERIFY(MidiClip::instanceFamilies().empty());
		settle();

		undo();
		QCOMPARE(MidiClip::instanceFamilies().size(), size_t{1});
		undo();
		QCOMPARE(MidiClip::instanceFamilies()[0].clipCount, 2);
		QCOMPARE(clipAt(track, 0)->instanceLabel(), QString("A"));
		QVERIFY(clipAt(track, 0)->sharesNotesWith(clipAt(track, 1)));

		delete track;
		QVERIFY(MidiClip::instanceFamilies().empty());
	}

	void uniqueAndJoinWithUndo()
	{
		auto track = addTrack();
		auto a = addClip(track, 0, 60);
		auto b = addClip(track, 4, 61);
		auto c = addClip(track, 8, 62);
		b->makeInstanceOf(a);

		b->addJournalCheckPoint();
		b->makeUnique();
		QVERIFY(!b->isInstance());
		b->notes()[0]->setKey(50);
		QCOMPARE(a->notes()[0]->key(), 60);
		undo();
		QVERIFY(b->sharesNotesWith(a));
		QCOMPARE(b->notes()[0]->key(), 60);
		redo();
		QVERIFY(!b->isInstance());
		QCOMPARE(b->notes()[0]->key(), 50);
		QCOMPARE(a->notes()[0]->key(), 60);

		c->addJournalCheckPoint();
		QVERIFY(c->joinInstances(a->instanceId()));
		QCOMPARE(c->notes()[0]->key(), 60);
		undo();
		QVERIFY(!c->isInstance());
		QCOMPARE(c->notes()[0]->key(), 62);
		QCOMPARE(a->notes()[0]->key(), 60);
	}

	void undoThroughOneInstance()
	{
		auto a = addClip(addTrack(), 0);
		auto b = addClip(addTrack(), 0);
		b->makeInstanceOf(a);
		a->addJournalCheckPoint();
		a->addNote(Note(TimePos(0, 48), TimePos(3, 0), 70), false);
		b->addJournalCheckPoint();
		QVERIFY(b->setInstanceLabel("Lead"));

		undo();
		QCOMPARE(a->instanceLabel(), QString("A"));
		QCOMPARE(a->notes().size(), size_t{2});
		undo();
		QCOMPARE(b->notes().size(), size_t{1});
		QCOMPARE(b->length(), TimePos(1, 0));
		redo();
		redo();
		QCOMPARE(b->notes().size(), size_t{2});
		QCOMPARE(b->length(), TimePos(4, 0));
		QCOMPARE(a->instanceLabel(), QString("Lead"));
		QVERIFY(a->sharesNotesWith(b));
	}

	void saveAndLoad()
	{
		auto track = addTrack();
		auto a = addClip(track, 0, 60);
		addClip(track, 4)->makeInstanceOf(a);
		addClip(track, 8, 65);
		a->setInstanceLabel("Hook");
		const QString file = m_configDir.path() + "/instances.mmp";
		QVERIFY(Engine::getSong()->saveProjectFile(file));
		Engine::getSong()->loadProject(file);
		settle();

		Track* loaded = nullptr;
		for (auto t : Engine::getSong()->tracks()) { if (t->type() == Track::Type::Instrument) { loaded = t; } }
		QVERIFY(loaded);
		QCOMPARE(loaded->numOfClips(), 3);
		QVERIFY(clipAt(loaded, 0)->sharesNotesWith(clipAt(loaded, 1)));
		QCOMPARE(clipAt(loaded, 1)->instanceLabel(), QString("Hook"));
		QCOMPARE(clipAt(loaded, 1)->notes().size(), size_t{1});
		QVERIFY(!clipAt(loaded, 2)->isInstance());
		QCOMPARE(MidiClip::instanceFamilies().size(), size_t{1});
	}

	//! Saving takes the automatically assigned MIDI device away for a moment
	void savingKeepsUndoHistory()
	{
		auto track = addTrack();
		auto a = addClip(track, 0);
		track->autoAssignMidiDevice(true);
		QVERIFY(!Engine::projectJournal()->canUndo());

		a->addJournalCheckPoint();
		a->addNote(Note(TimePos(0, 48), TimePos(0, 96), 64), false);
		undo();
		QVERIFY(Engine::getSong()->saveProjectFile(m_configDir.path() + "/undo.mmp"));
		QVERIFY(!Engine::projectJournal()->canUndo());
		QVERIFY(Engine::projectJournal()->canRedo());
		redo();
		QCOMPARE(a->notes().size(), size_t{2});
	}

	void duplicatesAreSeparate()
	{
		auto track = addTrack();
		auto a = addClip(track, 0);
		auto b = addClip(track, 4);
		b->makeInstanceOf(a);
		auto c = addClip(track, 8, 70);
		c->makeInstanceOf(a);
		c->makeUnique();
		auto d = addClip(track, 12);
		d->makeInstanceOf(c);
		d->makeUnique(); // c is the only instance of its family now

		auto target = addClip(track, 16);
		Clip::copyStateTo(a, target);
		QVERIFY(!target->isInstance());

		// A duplicated track keeps the links between its own clips
		auto copy = track->clone();
		settle();
		QVERIFY(clipAt(copy, 0)->sharesNotesWith(clipAt(copy, 1)));
		QVERIFY(!clipAt(copy, 0)->sharesNotesWith(a));
		QVERIFY(clipAt(copy, 0)->instanceLabel() != a->instanceLabel());
		QVERIFY(!clipAt(copy, 2)->isInstance());
		clipAt(copy, 0)->clearNotes();
		QCOMPARE(a->notes().size(), size_t{1});
	}

	void copyAndPaste()
	{
		auto track = addTrack();
		auto a = addClip(track, 0);
		auto view = viewOf(a);
		QVERIFY(view);
		view->copy({view});
		// The clipboard holds the old notes, which must not come back
		a->addNote(Note(TimePos(0, 48), TimePos(0, 96), 64), false);

		auto content = viewOf(track)->getTrackContentWidget();
		QVERIFY(content->pasteSelection(TimePos(4, 10), Clipboard::getMimeData(), false, true));
		settle();
		QCOMPARE(track->numOfClips(), 2);
		QVERIFY(clipAt(track, 0)->sharesNotesWith(clipAt(track, 1)));
		QCOMPARE(clipAt(track, 1)->notes().size(), size_t{2});

		QVERIFY(content->pasteSelection(TimePos(8, 10), Clipboard::getMimeData()));
		QVERIFY(!clipAt(track, 2)->isInstance());
		QCOMPARE(clipAt(track, 2)->notes().size(), size_t{1});

		undo();
		QCOMPARE(track->numOfClips(), 2);
		undo();
		QCOMPARE(track->numOfClips(), 1);
		QVERIFY(!clipAt(track, 0)->isInstance());
		QCOMPARE(clipAt(track, 0)->notes().size(), size_t{2});
		redo();
		QVERIFY(clipAt(track, 0)->sharesNotesWith(clipAt(track, 1)));
	}

	void pasteOnOtherTrackUndoesInOneStep()
	{
		auto track = addTrack();
		auto other = addTrack();
		auto a = addClip(track, 0);
		auto view = viewOf(a);
		QVERIFY(view);
		view->copy({view});
		QVERIFY(viewOf(other)->getTrackContentWidget()->pasteSelection(
			TimePos(4, 10), Clipboard::getMimeData(), false, true));
		QVERIFY(a->isInstance());
		QVERIFY(clipAt(other, 0)->sharesNotesWith(a));
		undo();
		QCOMPARE(other->numOfClips(), 0);
		QVERIFY(!a->isInstance());
		QVERIFY(MidiClip::instanceFamilies().empty());
		redo();
		QCOMPARE(other->numOfClips(), 1);
		QVERIFY(clipAt(other, 0)->sharesNotesWith(a));
	}

	void dropInstance()
	{
		auto track = addTrack();
		auto other = addTrack();
		auto a = addClip(track, 0, 60);
		auto target = addClip(other, 0, 72);
		auto view = viewOf(a);
		auto targetView = viewOf(target);
		QVERIFY(view && targetView);

		// The data of a drag that was started with shift
		view->copy({view});
		const QString format = Clipboard::mimeType(Clipboard::MimeType::StringPair);
		QByteArray data = Clipboard::getMimeData()->data(format);
		QVERIFY(data.contains("asInstances=\"0\""));
		data.replace("asInstances=\"0\"", "asInstances=\"1\"");
		QMimeData mimeData;
		mimeData.setData(format, data);

		const auto drop = [&mimeData](QWidget* widget, const QPoint& pos)
		{
			QDragEnterEvent enter(pos, Qt::CopyAction, &mimeData, Qt::LeftButton, Qt::ShiftModifier);
			QApplication::sendEvent(widget, &enter);
			QDropEvent event(pos, Qt::CopyAction, &mimeData, Qt::LeftButton, Qt::ShiftModifier);
			QApplication::sendEvent(widget, &event);
		};

		// Onto a clip
		drop(targetView, QPoint(4, 4));
		QVERIFY(target->sharesNotesWith(a));
		QCOMPARE(target->notes()[0]->key(), 60);
		undo();
		QVERIFY(!a->isInstance());
		QVERIFY(!target->isInstance());
		QCOMPARE(target->notes()[0]->key(), 72);

		// Onto an empty part of a track
		auto content = viewOf(other)->getTrackContentWidget();
		const int ppb = static_cast<int>(static_cast<gui::TrackContainerView*>(songEditor())->pixelsPerBar());
		drop(content, QPoint(ppb * 3 + 2, 4));
		QCOMPARE(other->numOfClips(), 2);
		QVERIFY(clipAt(other, 1)->sharesNotesWith(a));
		QCOMPARE(clipAt(other, 1)->startPosition(), TimePos(3, 0));
		undo();
		QCOMPARE(other->numOfClips(), 1);
		QVERIFY(!a->isInstance());
	}

	void splitInstance()
	{
		auto track = addTrack();
		auto a = addClip(track, 0);
		a->addNote(Note(TimePos(0, 48), TimePos(1, 0), 64), false);
		auto b = addClip(track, 4);
		b->makeInstanceOf(a);
		auto right = a->clone();
		right->makeInstanceOf(a);
		a->setAutoResize(false);
		a->changeLength(TimePos(1, 0));
		right->setAutoResize(false);
		right->setStartTimeOffset(-TimePos::ticksPerBar());
		right->changeLength(TimePos(1, 0));
		// Editing the family leaves manually sized clips alone
		b->addNote(Note(TimePos(0, 48), TimePos(5, 0), 64), false);
		QCOMPARE(a->length(), TimePos(1, 0));
		QCOMPARE(right->length(), TimePos(1, 0));
		QCOMPARE(right->startTimeOffset(), TimePos(-TimePos::ticksPerBar()));
		QCOMPARE(b->length(), TimePos(6, 0));
	}

	void clipsCopiedTogetherFormOneFamily()
	{
		auto track = addTrack();
		auto other = addTrack();
		auto a = addClip(track, 0, 60);
		auto b = addClip(other, 1, 72);
		auto viewA = viewOf(a);
		auto viewB = viewOf(b);
		QVERIFY(viewA && viewB);
		viewA->copy({viewA, viewB});
		auto content = viewOf(track)->getTrackContentWidget();
		QVERIFY(content->pasteSelection(TimePos(4, 10), Clipboard::getMimeData(), false, true));
		settle();

		const auto check = [&]
		{
			QCOMPARE(MidiClip::instanceFamilies().size(), size_t{1});
			QCOMPARE(MidiClip::instanceFamilies()[0].parts.size(), size_t{2});
			QCOMPARE(MidiClip::instanceFamilies()[0].clipCount, 4);
			// Every copy is linked to its original only, and no notes are lost
			QVERIFY(clipAt(track, 0)->sharesNotesWith(clipAt(track, 1)));
			QVERIFY(clipAt(other, 0)->sharesNotesWith(clipAt(other, 1)));
			QVERIFY(!clipAt(track, 0)->sharesNotesWith(clipAt(other, 0)));
			QCOMPARE(clipAt(track, 1)->notes()[0]->key(), 60);
			QCOMPARE(clipAt(other, 1)->notes()[0]->key(), 72);
		};
		check();
		QCOMPARE(clipAt(other, 1)->instanceLabel(), QString("A"));

		// The label belongs to the whole family, also when undoing
		auto renamed = clipAt(track, 1);
		QSignalSpy spy(clipAt(other, 1), &Model::dataChanged);
		renamed->addJournalCheckPoint();
		QVERIFY(renamed->setInstanceLabel("Drop"));
		QCOMPARE(clipAt(other, 1)->instanceLabel(), QString("Drop"));
		QCOMPARE(spy.count(), 1);
		undo();
		QCOMPARE(clipAt(other, 1)->instanceLabel(), QString("A"));
		redo();
		QCOMPARE(clipAt(other, 0)->instanceLabel(), QString("Drop"));
		undo();

		undo();
		QVERIFY(MidiClip::instanceFamilies().empty());
		QCOMPARE(track->numOfClips(), 1);
		QCOMPARE(other->numOfClips(), 1);
		redo();
		check();

		// Pasting again extends the family, and a new selection gets the next label
		QVERIFY(content->pasteSelection(TimePos(8, 10), Clipboard::getMimeData(), false, true));
		QCOMPARE(MidiClip::instanceFamilies().size(), size_t{1});
		auto c = addClip(track, 20);
		addClip(track, 21)->makeInstanceOf(c);
		QCOMPARE(c->instanceLabel(), QString("B"));

		const QString file = m_configDir.path() + "/family.mmp";
		QVERIFY(Engine::getSong()->saveProjectFile(file));
		Engine::getSong()->loadProject(file);
		settle();
		const auto families = MidiClip::instanceFamilies();
		QCOMPARE(families.size(), size_t{2});
		QCOMPARE(families[0].label, QString("A"));
		QCOMPARE(families[0].parts.size(), size_t{2});
		QCOMPARE(families[0].clipCount, 6);
	}

	void newFamilyFromSelection()
	{
		auto track = addTrack();
		auto a1 = addClip(track, 0, 60);
		auto a2 = addClip(track, 1);
		a2->makeInstanceOf(a1);
		auto single = addClip(track, 2, 65);
		auto c = addClip(track, 3, 70);
		// Selected through the GUI, so that the undo step is tested as well
		const auto view = viewOf(c);
		QVERIFY(view);
		for (auto clip : {c, single, a1, a2}) { viewOf(clip)->setSelected(true); }
		QCOMPARE(view->getClickedClips().size(), 4);
		QVERIFY(QMetaObject::invokeMethod(view, "addSelectionToNewFamily"));

		const auto check = [&]
		{
			const auto families = MidiClip::instanceFamilies();
			QCOMPARE(families.size(), size_t{1});
			QCOMPARE(families[0].label, QString("B"));
			QCOMPARE(families[0].parts.size(), size_t{3});
			QVERIFY(a1->sharesNotesWith(a2));
			QCOMPARE(a1->notes()[0]->key(), 60);
			QCOMPARE(single->notes()[0]->key(), 65);
			QCOMPARE(c->notes()[0]->key(), 70);
		};
		check();
		undo();
		QCOMPARE(MidiClip::instanceFamilies().size(), size_t{1});
		QCOMPARE(a1->instanceLabel(), QString("A"));
		QVERIFY(a1->sharesNotesWith(a2));
		QVERIFY(!single->isInstance());
		QVERIFY(!c->isInstance());
		redo();
		check();
		undo();

		// A single clip, taken out of a family with other clips
		songEditor()->selectAllClips(false);
		QVERIFY(QMetaObject::invokeMethod(viewOf(a2), "addSelectionToNewFamily"));
		QCOMPARE(a1->instanceLabel(), QString("A"));
		QCOMPARE(a2->instanceLabel(), QString("B"));
		QVERIFY(!a1->sharesNotesWith(a2));
		QCOMPARE(a2->notes()[0]->key(), 60);
	}

	void pasteAgainAfterUndo()
	{
		auto track = addTrack();
		auto view = viewOf(addClip(track, 0));
		QVERIFY(view);
		view->copy({view});
		auto content = viewOf(track)->getTrackContentWidget();
		for (int i = 0; i < 2; ++i)
		{
			QVERIFY(content->pasteSelection(TimePos(4, 10), Clipboard::getMimeData(), false, true));
			QCOMPARE(track->numOfClips(), 2);
			QVERIFY(clipAt(track, 0)->sharesNotesWith(clipAt(track, 1)));
			undo();
			QCOMPARE(track->numOfClips(), 1);
			QVERIFY(!clipAt(track, 0)->isInstance());
		}
	}

	void cutClipsStayOneFamily()
	{
		auto track = addTrack();
		auto viewA = viewOf(addClip(track, 0, 60));
		auto viewB = viewOf(addClip(track, 1, 72));
		QVERIFY(viewA && viewB);
		viewA->cut({viewA, viewB});
		settle();
		auto content = viewOf(track)->getTrackContentWidget();
		for (int bar : {4, 8})
		{
			QVERIFY(content->pasteSelection(TimePos(bar, 10), Clipboard::getMimeData(), false, true));
		}
		const auto families = MidiClip::instanceFamilies();
		QCOMPARE(families.size(), size_t{1});
		QCOMPARE(families[0].parts.size(), size_t{2});
		QVERIFY(clipAt(track, 0)->sharesNotesWith(clipAt(track, 2)));
		QVERIFY(clipAt(track, 1)->sharesNotesWith(clipAt(track, 3)));

		// The family ends only with the last clip of its last part
		delete clipAt(track, 0);
		delete clipAt(track, 1);
		QCOMPARE(MidiClip::instanceFamilies().size(), size_t{1});
		track->deleteClips();
		QVERIFY(MidiClip::instanceFamilies().empty());
	}

	void cutAndPasteTwice()
	{
		auto track = addTrack();
		auto a = addClip(track, 0);
		auto view = viewOf(a);
		QVERIFY(view);
		view->cut({view});
		settle();
		auto content = viewOf(track)->getTrackContentWidget();
		QVERIFY(content->pasteSelection(TimePos(4, 10), Clipboard::getMimeData(), false, true));
		QVERIFY(content->pasteSelection(TimePos(8, 10), Clipboard::getMimeData(), false, true));
		QCOMPARE(track->numOfClips(), 2);
		QVERIFY(clipAt(track, 0)->sharesNotesWith(clipAt(track, 1)));
		QCOMPARE(clipAt(track, 0)->notes().size(), size_t{1});
	}

	void keyboard()
	{
		auto track = addTrack();
		auto a = addClip(track, 0);
		auto view = viewOf(a);
		QVERIFY(view);
		Engine::getSong()->setPlayPos(0, Song::PlayMode::Song);
		QApplication::setActiveWindow(m_gui->mainWindow());
		view->setFocus();
		QTest::keyClick(view, Qt::Key_C, Qt::ControlModifier);
		QTest::keyClick(view, Qt::Key_V, Qt::ControlModifier | Qt::ShiftModifier);
		QTest::keyClick(view, Qt::Key_V, Qt::ControlModifier | Qt::ShiftModifier);
		QTest::keyClick(view, Qt::Key_V, Qt::ControlModifier);
		settle();
		QCOMPARE(track->numOfClips(), 4);
		for (int i = 0; i < 4; ++i) { QCOMPARE(clipAt(track, i)->startPosition(), TimePos(i, 0)); }
		QVERIFY(clipAt(track, 1)->sharesNotesWith(a));
		QVERIFY(clipAt(track, 2)->sharesNotesWith(a));
		QVERIFY(!clipAt(track, 3)->isInstance());
	}

	void pasteRepeatedlyOffTheGrid()
	{
		auto track = addTrack();
		auto a = addClip(track, 0);
		a->changeLength(TimePos(0, 20));
		a->setAutoResize(false);
		auto view = viewOf(a);
		QVERIFY(view);
		Engine::getSong()->setPlayPos(0, Song::PlayMode::Song);
		QApplication::setActiveWindow(m_gui->mainWindow());
		view->setFocus();
		QTest::keyClick(view, Qt::Key_C, Qt::ControlModifier);
		for (int i = 0; i < 3; ++i) { QTest::keyClick(view, Qt::Key_V, Qt::ControlModifier); }
		settle();
		QCOMPARE(track->numOfClips(), 4);
		const int snap = TimePos::ticksPerBar() * songEditor()->getSnapSize();
		for (int i = 0; i < 4; ++i) { QCOMPARE(clipAt(track, i)->startPosition(), TimePos(0, i * snap)); }
	}

	void duplicateRepeatedly()
	{
		auto track = addTrack();
		auto a = addClip(track, 1);
		a->changeLength(TimePos(0, 100)); // off the grid
		a->setAutoResize(false); // like resizing with the mouse does
		auto view = viewOf(a);
		QVERIFY(view);
		QApplication::setActiveWindow(m_gui->mainWindow());
		songEditor()->selectAllClips(false);
		view->setFocus();
		// No event processing in between, like with a fast key repeat
		for (int i = 0; i < 3; ++i) { QTest::keyClick(view, Qt::Key_D, Qt::ControlModifier); }
		settle();
		QCOMPARE(track->numOfClips(), 4);
		for (int i = 0; i < 4; ++i)
		{
			QCOMPARE(clipAt(track, i)->startPosition(), TimePos(1, i * 100));
			QCOMPARE(clipAt(track, i)->length(), TimePos(0, 100));
			QCOMPARE(clipAt(track, i)->notes().size(), size_t{1});
			QVERIFY(!clipAt(track, i)->isInstance());
			QCOMPARE(viewOf(clipAt(track, i))->isSelected(), i == 3);
		}
		undo();
		QCOMPARE(track->numOfClips(), 3);
	}

	void duplicateSelectionAsInstances()
	{
		auto track = addTrack();
		auto other = addTrack();
		auto a = addClip(track, 0);
		auto b = addClip(other, 1, 64);
		auto viewA = viewOf(a);
		auto viewB = viewOf(b);
		QVERIFY(viewA && viewB);
		viewA->duplicate({viewA, viewB}, true);
		settle();
		QCOMPARE(clipAt(track, 1)->startPosition(), TimePos(2, 0));
		QCOMPARE(clipAt(other, 1)->startPosition(), TimePos(3, 0));
		QVERIFY(clipAt(track, 1)->sharesNotesWith(a));
		QVERIFY(clipAt(other, 1)->sharesNotesWith(b));
		QCOMPARE(MidiClip::instanceFamilies().size(), size_t{1});
		undo();
		QCOMPARE(track->numOfClips(), 1);
		QCOMPARE(other->numOfClips(), 1);
		QVERIFY(MidiClip::instanceFamilies().empty());
	}

	void patternStepsChangeOnce()
	{
		auto store = Engine::patternStore();
		auto first = addTrack(store);
		auto second = addTrack(store);
		settle();
		auto a = dynamic_cast<MidiClip*>(first->getClip(store->currentPattern()));
		auto b = dynamic_cast<MidiClip*>(second->getClip(store->currentPattern()));
		QVERIFY(a && b);
		b->makeInstanceOf(a);
		const int steps = a->steps();
		auto editor = m_gui->patternEditor()->m_editor;
		editor->addSteps();
		QCOMPARE(b->steps(), steps + TimePos::stepsPerBar());
		editor->cloneSteps();
		QCOMPARE(a->steps(), 2 * (steps + TimePos::stepsPerBar()));
		QCOMPARE(a->length(), b->length());
	}

	//! Steps of tracks created while the editor was hidden used to stay invisible until something updated the clip
	void stepsAreVisibleWhenOpeningTheEditor()
	{
		auto editorWindow = m_gui->patternEditor()->parentWidget();
		editorWindow->hide();
		auto store = Engine::patternStore();
		Track::create(Track::Type::Pattern, Engine::getSong());
		auto track = addTrack(store);
		auto view = viewOf(dynamic_cast<MidiClip*>(track->getClip(store->currentPattern())));
		QVERIFY(view);

		editorWindow->show();
		m_gui->patternEditor()->show();
		settle();
		QVERIFY(view->parentWidget()->width() > 160);
		QCOMPARE(view->width(), view->parentWidget()->width());
	}

	void draggingDrawsSteps()
	{
		auto store = Engine::patternStore();
		Track::create(Track::Type::Pattern, Engine::getSong());
		auto track = addTrack(store);
		settle();
		auto clip = dynamic_cast<MidiClip*>(track->getClip(store->currentPattern()));
		QVERIFY(clip);
		auto editorWindow = m_gui->patternEditor()->parentWidget();
		editorWindow->resize(1000, 400);
		editorWindow->show();
		m_gui->patternEditor()->show();
		auto view = viewOf(clip);
		QVERIFY(view);
		settle();
		QVERIFY(view->width() > 160);
		QCOMPARE(clip->steps(), 16);

		const auto send = [view](QEvent::Type type, int step, Qt::MouseButton button, Qt::MouseButtons buttons,
			Qt::KeyboardModifiers modifiers)
		{
			const QPointF pos((step + 0.5) * view->width() / 16, view->height() / 2.0);
			QMouseEvent event(type, pos, view->mapToGlobal(pos.toPoint()), button, buttons, modifiers);
			QCoreApplication::sendEvent(view, &event);
		};
		// Jumps straight to each step, like a fast mouse movement
		const auto drag = [&](std::vector<int> path, Qt::KeyboardModifiers modifiers,
			Qt::MouseButton button = Qt::LeftButton)
		{
			send(QEvent::MouseButtonPress, path.front(), button, button, modifiers);
			for (size_t i = 1; i < path.size(); ++i)
			{
				send(QEvent::MouseMove, path[i], Qt::NoButton, button, modifiers);
			}
			send(QEvent::MouseButtonRelease, path.back(), button, Qt::NoButton, modifiers);
			// Moving without a button must not draw
			send(QEvent::MouseMove, 0, Qt::NoButton, Qt::NoButton, modifiers);
		};
		const auto steps = [clip]
		{
			QString result;
			for (int i = 0; i < 16; ++i) { result += clip->noteAtStep(i) ? 'x' : '.'; }
			return result;
		};
		const auto shift = Qt::ShiftModifier;
		const auto ctrlShift = Qt::ControlModifier | Qt::ShiftModifier;
		const QString empty(16, '.');

		drag({2, 9}, Qt::NoModifier);
		QCOMPARE(steps(), QString("..xxxxxxxx......"));
		undo(); // the whole drag at once
		QCOMPARE(steps(), empty);
		redo();
		QCOMPARE(steps(), QString("..xxxxxxxx......"));
		drag({9, 2}, Qt::NoModifier); // starting on a set step erases
		QCOMPARE(steps(), empty);

		drag({0, 15}, shift);
		QCOMPARE(steps(), QString("x.x.x.x.x.x.x.x."));
		clip->clearNotes();
		drag({1, 15}, shift);
		QCOMPARE(steps(), QString(".x.x.x.x.x.x.x.x"));
		clip->clearNotes();
		drag({0, 15}, ctrlShift);
		QCOMPARE(steps(), QString("x...x...x...x..."));
		clip->clearNotes();
		drag({1, 6, 15}, ctrlShift);
		QCOMPARE(steps(), QString(".x...x...x...x.."));
		clip->clearNotes();
		drag({8, 14, 0}, ctrlShift); // turning around past the start
		QCOMPARE(steps(), QString("x...x...x......."));
		clip->clearNotes();
		drag({3, 40}, Qt::NoModifier); // past the end of the row
		QCOMPARE(steps(), QString("...xxxxxxxxxxxxx"));
		clip->clearNotes();
		drag({5}, Qt::NoModifier); // plain clicks still toggle
		QCOMPARE(steps(), QString(".....x.........."));
		drag({5}, Qt::NoModifier);
		QCOMPARE(steps(), empty);

		// Going back without releasing takes the steps back
		drag({2, 9, 5}, Qt::NoModifier);
		QCOMPARE(steps(), QString("..xxxx.........."));
		undo(); // still a single undo step
		QCOMPARE(steps(), empty);
		drag({2, 9, 2}, Qt::NoModifier); // all the way, the clicked step stays
		QCOMPARE(steps(), QString("..x............."));
		clip->clearNotes();
		drag({9, 2, 6}, Qt::NoModifier); // drawing to the left
		QCOMPARE(steps(), QString("......xxxx......"));
		clip->clearNotes();
		drag({8, 12, 5}, Qt::NoModifier); // past the start
		QCOMPARE(steps(), QString(".....xxxx......."));
		clip->clearNotes();
		drag({2, 9, 4, 7}, Qt::NoModifier); // and forward again
		QCOMPARE(steps(), QString("..xxxxxx........"));
		clip->clearNotes();
		drag({0, 15, 7}, shift);
		QCOMPARE(steps(), QString("x.x.x.x........."));
		clip->clearNotes();
		drag({0, 15, 7}, ctrlShift);
		QCOMPARE(steps(), QString("x...x..........."));
		clip->clearNotes();

		// Steps that were there before are kept as they were
		clip->addStepNote(6)->setVolume(40);
		drag({2, 9, 4}, Qt::NoModifier);
		QCOMPARE(steps(), QString("..xxx.x........."));
		QCOMPARE(static_cast<int>(clip->noteAtStep(6)->getVolume()), 40);
		drag({2, 9, 4}, Qt::NoModifier); // the same while erasing
		QCOMPARE(steps(), QString("......x........."));
		QCOMPARE(static_cast<int>(clip->noteAtStep(6)->getVolume()), 40);
		clip->clearNotes();

		// Scrolling during a drag changes all of its steps, even with the cursor elsewhere
		const auto scroll = [&](QPoint angle, Qt::MouseButtons buttons, Qt::KeyboardModifiers modifiers)
		{
			QWheelEvent event(QPointF(5, 5), QPointF(5, 5), QPoint(), angle, buttons, modifiers,
				Qt::NoScrollPhase, false);
			QCoreApplication::sendEvent(m_gui->mainWindow(), &event);
		};
		const auto volume = [clip](int step) { return static_cast<int>(clip->noteAtStep(step)->getVolume()); };
		clip->setStep(15, true);
		send(QEvent::MouseButtonPress, 1, Qt::LeftButton, Qt::LeftButton, shift);
		send(QEvent::MouseMove, 5, Qt::NoButton, Qt::LeftButton, shift);
		QCOMPARE(volume(1), 100);
		scroll({0, -480}, Qt::LeftButton, shift);
		scroll({-120, 0}, Qt::LeftButton, shift); // macOS turns Shift+scroll sideways
		for (int step : {1, 3, 5}) { QCOMPARE(volume(step), 75); }
		send(QEvent::MouseMove, 7, Qt::NoButton, Qt::LeftButton, shift); // further steps match
		QCOMPARE(volume(7), 75);
		scroll({0, 120}, Qt::LeftButton, shift);
		QCOMPARE(volume(7), 80);
		send(QEvent::MouseButtonRelease, 7, Qt::LeftButton, Qt::NoButton, shift);
		scroll({0, -120}, Qt::NoButton, Qt::NoModifier); // the drag is over
		QCOMPARE(volume(1), 80);
		QCOMPARE(volume(15), 100); // not part of the drag
		QCOMPARE(steps(), QString(".x.x.x.x.......x"));
		undo(); // drawing and scrolling together
		QCOMPARE(steps(), QString("...............x"));
		clip->clearNotes();

		// Backing off from a scrolled step gives it its old volume back
		clip->addStepNote(4)->setVolume(40);
		send(QEvent::MouseButtonPress, 1, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
		send(QEvent::MouseMove, 6, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
		scroll({0, -120}, Qt::LeftButton, Qt::NoModifier);
		QCOMPARE(volume(4), 35);
		send(QEvent::MouseMove, 2, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
		QCOMPARE(steps(), QString(".xx.x..........."));
		QCOMPARE(volume(4), 40);
		QCOMPARE(volume(2), 95);
		send(QEvent::MouseButtonRelease, 2, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
		clip->clearNotes();
#ifdef Q_OS_MACOS
		// Physical Ctrl+Shift arrives as a right click
		drag({2, 15}, Qt::MetaModifier | Qt::ShiftModifier, Qt::RightButton);
		QCOMPARE(steps(), QString("..x...x...x...x."));
#endif
	}

	void pianoRollSurvivesChangesThroughOtherInstances()
	{
		auto track = addTrack();
		auto a = addClip(track, 0);
		auto b = addClip(track, 4);
		b->makeInstanceOf(a);
		m_gui->pianoRoll()->setCurrentMidiClip(a);
		settle();
		b->clearNotes();
		settle();
		b->addNote(Note(TimePos(0, 48), TimePos(0), 66), false);
		a->makeUnique();
		delete b;
		settle();
		QCOMPARE(a->notes().size(), size_t{1});
		delete a;
		settle();
		QVERIFY(m_gui->pianoRoll()->currentMidiClip() == nullptr);
	}

	void cleanupTestCase()
	{
		Engine::getSong()->clearProject();
		m_gui->mainWindow()->deleteLater();
		QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
		m_gui.reset();
	}
};

int main(int argc, char** argv)
{
	new gui::MainApplication(argc, argv);
	MidiClipInstanceTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "MidiClipInstanceTest.moc"
