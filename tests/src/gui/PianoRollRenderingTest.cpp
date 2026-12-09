/* Copyright (c) 2026 LMMS developers. SPDX-License-Identifier: GPL-2.0-or-later */
#include <QtTest>
#include <QMouseEvent>
#include <algorithm>
#include <memory>

#include <QAction>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QPushButton>
#include <QSlider>
#include <QTimer>
#include <QToolButton>

#include "AudioDummy.h"
#include "AudioEngine.h"
#include "ComboBox.h"
#include "ConfigManager.h"
#include "DetuningHelper.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "InstrumentTrack.h"
#include "MainApplication.h"
#include "MainWindow.h"
#include "MidiClip.h"
#include "PianoRoll.h"
#include "ProjectJournal.h"

using namespace lmms;

class PianoRollRenderingTest : public QObject
{
	Q_OBJECT
	QTemporaryDir m_configDir;
	std::unique_ptr<gui::GuiApplication> m_gui;

	// Keeps the fixtures out of the Song Editor's asynchronous track views
	struct TestContainer : TrackContainer
	{
		QString nodeName() const override { return "trackcontainer"; }
	};

	gui::PianoRoll* openInPitchBendMode(MidiClip& clip)
	{
		auto* window = m_gui->pianoRoll();
		window->setCurrentMidiClip(&clip);
		window->show();
		auto* roll = window->findChild<gui::PianoRoll*>();
		QMetaObject::invokeMethod(roll, "setEditMode", Qt::DirectConnection,
			Q_ARG(int, static_cast<int>(gui::PianoRoll::EditMode::Detuning)));
		QCoreApplication::processEvents();
		return roll;
	}

	static void send(gui::PianoRoll* roll, QEvent::Type type, QPoint pos, Qt::MouseButton button, Qt::MouseButtons buttons,
		Qt::KeyboardModifiers modifiers = Qt::NoModifier)
	{
		QCursor::setPos(roll->mapToGlobal(pos));
		QMouseEvent event(type, pos, roll->mapToGlobal(pos), button, buttons, modifiers);
		QApplication::sendEvent(roll, &event);
	}

	//! A one-note clip opened in Draw mode, plus a grid point on that note's time but not on its row
	gui::PianoRoll* openForAudition(MidiClip& clip, QPoint& beside)
	{
		clip.clearNotes();
		clip.addNote(Note{TimePos{192 * 16}, TimePos{0}, 60}, false);
		auto* window = m_gui->pianoRoll();
		window->setCurrentMidiClip(&clip);
		window->show();
		auto* roll = window->findChild<gui::PianoRoll*>();
		QMetaObject::invokeMethod(roll, "setEditMode", Qt::DirectConnection,
			Q_ARG(int, static_cast<int>(gui::PianoRoll::EditMode::Draw)));
		QCoreApplication::processEvents();
		beside = QPoint(roll->property("whiteKeyWidth").toInt() + 4, 30);
		return roll;
	}

	static void click(gui::PianoRoll* roll, QPoint pos, Qt::MouseButton button)
	{
		send(roll, QEvent::MouseMove, pos, Qt::NoButton, Qt::NoButton);
		send(roll, QEvent::MouseButtonPress, pos, button, button);
		send(roll, QEvent::MouseButtonRelease, pos, button, Qt::NoButton);
	}

	static void drag(gui::PianoRoll* roll, QPoint from, QPoint to)
	{
		send(roll, QEvent::MouseMove, from, Qt::NoButton, Qt::NoButton);
		send(roll, QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
		send(roll, QEvent::MouseMove, (from + to) / 2, Qt::NoButton, Qt::LeftButton);
		send(roll, QEvent::MouseMove, to, Qt::NoButton, Qt::LeftButton);
		send(roll, QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton);
	}

	//! Hovers the whole editor and returns the centers of the spots showing @p shape, left to right
	static std::vector<QPoint> hits(gui::PianoRoll* roll, Qt::CursorShape shape)
	{
		std::vector<std::vector<QPoint>> clusters;
		for (int y = 0; y < roll->height(); y += 2)
		{
			for (int x = 0; x < roll->width(); x += 2)
			{
				QMouseEvent move(QEvent::MouseMove, QPoint(x, y), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
				QApplication::sendEvent(roll, &move);
				if (roll->cursor().shape() != shape) { continue; }
				auto cluster = std::find_if(clusters.begin(), clusters.end(), [&](const auto& points)
				{
					return (points.front() - QPoint(x, y)).manhattanLength() < 24;
				});
				if (cluster == clusters.end()) { clusters.push_back({QPoint(x, y)}); }
				else { cluster->push_back(QPoint(x, y)); }
			}
		}
		std::vector<QPoint> centers;
		for (const auto& points : clusters)
		{
			QPoint sum;
			for (const auto& point : points) { sum += point; }
			centers.push_back(sum / static_cast<int>(points.size()));
		}
		std::sort(centers.begin(), centers.end(), [](QPoint a, QPoint b) { return a.x() < b.x(); });
		return centers;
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

	void bendsStayAboveNotes_data()
	{
		QTest::addColumn<int>("progression");
		QTest::newRow("discrete") << static_cast<int>(AutomationClip::ProgressionType::Discrete);
		QTest::newRow("linear") << static_cast<int>(AutomationClip::ProgressionType::Linear);
		QTest::newRow("cubic") << static_cast<int>(AutomationClip::ProgressionType::CubicHermite);
	}

	void bendsStayAboveNotes()
	{
		QFETCH(int, progression);
		auto guard = Engine::audioEngine()->requestChangesGuard();
		struct TestContainer : TrackContainer
		{
			QString nodeName() const override { return "trackcontainer"; }
		} container;
		InstrumentTrack track{&container};
		MidiClip clip{&track};
		clip.clearNotes();
		auto* bent = clip.addNote(Note{TimePos{384}, TimePos{0}, 60}, false);
		bent->createDetuning();
		auto* curve = bent->detuning()->automationClip();
		curve->putValue(0, 0, false);
		curve->putValue(96, 12, false);
		curve->putValue(384, 12, false);
		curve->setProgressionType(static_cast<AutomationClip::ProgressionType>(progression));
		// The bend crosses this note body and then runs along its center.
		clip.addNote(Note{TimePos{384}, TimePos{0}, 72}, false);
		auto* window = m_gui->pianoRoll();
		window->setCurrentMidiClip(&clip);
		window->show();
		QCoreApplication::processEvents();
		auto* roll = window->findChild<gui::PianoRoll*>();
		QVERIFY(roll);
		const QImage before = roll->grab().toImage();
		QVERIFY(!before.isNull());

		// Alter only draw order, keeping note positions and the viewport identical.
		// The underlying vector belongs to this mutable fixture.
		auto& notes = const_cast<NoteVector&>(clip.notes());
		std::reverse(notes.begin(), notes.end());
		roll->update();
		const QImage after = roll->grab().toImage();
		window->setCurrentMidiClip(nullptr);
		QVERIFY2(before == after, "A later note body must not erase an earlier pitch bend");
	}

	void mouseHoverRepaints_data()
	{
		QTest::addColumn<bool>("pitchBendMode");
		QTest::newRow("draw") << false;
		QTest::newRow("pitch-bend") << true;
	}

	void mouseHoverRepaints()
	{
		QFETCH(bool, pitchBendMode);
		auto guard = Engine::audioEngine()->requestChangesGuard();
		struct TestContainer : TrackContainer
		{
			QString nodeName() const override { return "trackcontainer"; }
		} container;
		InstrumentTrack track{&container};
		MidiClip clip{&track};
		clip.clearNotes();
		auto* note = clip.addNote(Note{TimePos{384}, TimePos{0}, 60}, false);
		note->createDetuning();
		note->detuning()->automationClip()->putValue(0, 0, false);
		note->detuning()->automationClip()->putValue(384, 12, false);
		note->setSelected(true);
		auto* window = m_gui->pianoRoll();
		window->setCurrentMidiClip(&clip);
		window->show();
		auto* roll = window->findChild<gui::PianoRoll*>();
		QVERIFY(roll);
		QVERIFY(QMetaObject::invokeMethod(roll, "setEditMode", Qt::DirectConnection,
			Q_ARG(int, static_cast<int>(pitchBendMode
				? gui::PianoRoll::EditMode::Detuning : gui::PianoRoll::EditMode::Draw))));
		roll->setFocus();
		QTest::qWait(50);
		QVERIFY(roll->isVisible());

		struct PaintObserver : QObject
		{
			int paints = 0;
			bool eventFilter(QObject*, QEvent* event) override
			{
				if (event->type() == QEvent::Paint) { ++paints; }
				return false;
			}
		} observer;
		roll->installEventFilter(&observer);
		// Deliver movement with no buttons held, without note on/off signals
		// or an explicit grab/update that could hide a missing repaint request.
		const QPointF pos(roll->width() / 2, roll->height() / 2);
		QMouseEvent move(QEvent::MouseMove, pos, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
		QApplication::sendEvent(roll, &move);
		QTest::qWait(50);
		roll->removeEventFilter(&observer);
		window->setCurrentMidiClip(nullptr);
		QVERIFY2(observer.paints > 0, "Mouse movement must repaint the hovered row in every edit mode");
	}

	void defaultsOnFreshConfig()
	{
		auto* window = m_gui->pianoRoll();
		QString quantization, zoomY;
		for (auto* combo : window->findChildren<gui::ComboBox*>())
		{
			auto* model = combo->model();
			if (!model) { continue; }
			if (combo->toolTip() == "Quantization") { quantization = model->currentText(); }
			if (combo->toolTip() == "Vertical zooming") { zoomY = model->currentText(); }
		}
		QCOMPARE(quantization, QString("1/16"));
		QCOMPARE(zoomY, QString("100%"));
	}

	void grabOffGridPoint()
	{
		auto guard = Engine::audioEngine()->requestChangesGuard();
		TestContainer container;
		InstrumentTrack track{&container};
		MidiClip clip{&track};
		clip.clearNotes();
		auto* note = clip.addNote(Note{TimePos{192}, TimePos{0}, 60}, false);
		note->createDetuning();
		auto* curve = note->detuning()->automationClip();
		curve->putValue(0, 0, false);
		curve->putValue(50, 4, false); // off the 1/16 grid
		note->setSelected(true);
		auto* roll = openInPitchBendMode(clip);

		const auto points = hits(roll, Qt::SizeAllCursor);
		QCOMPARE(points.size(), 2);
		const QPoint start = points[0], offGrid = points[1];
		const int keyHeight = (start.y() - offGrid.y()) / 4;
		QVERIFY(keyHeight > 2);

		// Dragging straight up keeps the point's exact time
		drag(roll, offGrid, offGrid - QPoint(0, keyHeight));
		curve = clip.notes().front()->detuning()->automationClip();
		QVERIFY(curve->getTimeMap().contains(50));
		QCOMPARE(curve->getTimeMap().size(), 2);
		QCOMPARE(curve->getTimeMap()[50].getInValue(), 5.f);

		// Dragging sideways snaps it to the grid
		drag(roll, offGrid - QPoint(0, keyHeight), offGrid + QPoint(30, -keyHeight));
		QCOMPARE(curve->getTimeMap().size(), 2);
		QVERIFY(!curve->getTimeMap().contains(50));
		QCOMPARE(curve->getTimeMap().lastKey() % 12, 0);
		gui::getGUI()->pianoRoll()->setCurrentMidiClip(nullptr);
	}

	void steepHandleStaysReachable()
	{
		auto guard = Engine::audioEngine()->requestChangesGuard();
		TestContainer container;
		InstrumentTrack track{&container};
		MidiClip clip{&track};
		clip.clearNotes();
		auto* note = clip.addNote(Note{TimePos{192}, TimePos{0}, 60}, false);
		note->createDetuning();
		auto* curve = note->detuning()->automationClip();
		curve->putValue(0, 0, false);
		curve->putValue(96, 5, false);
		// Several semitones per tick: the old handles were drawn hundreds of pixels away
		QVERIFY(curve->setNodeTangent(96, false, -3.f, false));
		note->setSelected(true);
		auto* roll = openInPitchBendMode(clip);

		const auto points = hits(roll, Qt::SizeAllCursor);
		const auto handles = hits(roll, Qt::CrossCursor);
		QCOMPARE(points.size(), 2);
		QCOMPARE(handles.size(), 2);
		for (const QPoint& handle : handles)
		{
			const int distance = std::min((handle - points[0]).manhattanLength(), (handle - points[1]).manhattanLength());
			QVERIFY2(distance < 50, "Tangent handles stay next to their point");
		}

		// Right-clicking the handle restores the automatic tangent
		const QPoint inHandle = (handles[0] - points[1]).manhattanLength() < (handles[1] - points[1]).manhattanLength()
			? handles[0] : handles[1];
		click(roll, inHandle, Qt::RightButton);
		QVERIFY(!clip.notes().front()->detuning()->automationClip()->getTimeMap()[96].lockedTangents());
		gui::getGUI()->pianoRoll()->setCurrentMidiClip(nullptr);
	}

	void velocityLaneWorksInPitchBendMode()
	{
		auto guard = Engine::audioEngine()->requestChangesGuard();
		TestContainer container;
		InstrumentTrack track{&container};
		MidiClip clip{&track};
		clip.clearNotes();
		auto* note = clip.addNote(Note{TimePos{192}, TimePos{0}, 60}, false);
		note->createDetuning();
		note->detuning()->automationClip()->putValue(0, 0, false);
		note->detuning()->automationClip()->putValue(96, 2, false);
		note->setSelected(true);
		auto* roll = openInPitchBendMode(clip);
		const auto points = hits(roll, Qt::SizeAllCursor);
		QVERIFY(!points.empty());
		const QPoint start = points.front();
		click(roll, QPoint(start.x() + 1, roll->height() - 20), Qt::LeftButton);
		QVERIFY(clip.notes().front()->getVolume() < DefaultVolume);
		gui::getGUI()->pianoRoll()->setCurrentMidiClip(nullptr);
	}

	void auditionRequiresShiftAndAlt_data()
	{
		QTest::addColumn<int>("modifiers");
		QTest::newRow("alt") << static_cast<int>(Qt::AltModifier);
		QTest::newRow("shift") << static_cast<int>(Qt::ShiftModifier);
	}

	void auditionRequiresShiftAndAlt()
	{
		QFETCH(int, modifiers);
		auto guard = Engine::audioEngine()->requestChangesGuard();
		TestContainer container;
		InstrumentTrack track{&container};
		MidiClip clip{&track};
		QPoint beside;
		auto* roll = openForAudition(clip, beside);
		send(roll, QEvent::MouseMove, beside, Qt::NoButton, Qt::NoButton);
		send(roll, QEvent::MouseButtonPress, beside, Qt::LeftButton, Qt::LeftButton, Qt::KeyboardModifiers(modifiers));
		QVERIFY(!track.pianoModel()->isKeyPressed(60));
		send(roll, QEvent::MouseButtonRelease, beside, Qt::LeftButton, Qt::NoButton, Qt::KeyboardModifiers(modifiers));
		gui::getGUI()->pianoRoll()->setCurrentMidiClip(nullptr);
	}

	void auditionStopsWithModifierRelease_data()
	{
		QTest::addColumn<int>("key");
		QTest::addColumn<int>("remaining");
		QTest::newRow("alt") << static_cast<int>(Qt::Key_Alt) << static_cast<int>(Qt::ShiftModifier);
		QTest::newRow("alt reported as meta") << static_cast<int>(Qt::Key_Meta) << static_cast<int>(Qt::ShiftModifier);
		QTest::newRow("shift") << static_cast<int>(Qt::Key_Shift) << static_cast<int>(Qt::AltModifier);
	}

	void auditionStopsWithModifierRelease()
	{
		QFETCH(int, key);
		QFETCH(int, remaining);
		auto guard = Engine::audioEngine()->requestChangesGuard();
		TestContainer container;
		InstrumentTrack track{&container};
		MidiClip clip{&track};
		QPoint beside;
		auto* roll = openForAudition(clip, beside);
		const Qt::KeyboardModifiers held = Qt::ShiftModifier | Qt::AltModifier;
		const Qt::KeyboardModifiers after(remaining);
		send(roll, QEvent::MouseMove, beside, Qt::NoButton, Qt::NoButton, held);
		send(roll, QEvent::MouseButtonPress, beside, Qt::LeftButton, Qt::LeftButton, held);
		QVERIFY(track.pianoModel()->isKeyPressed(60));

		QKeyEvent release(QEvent::KeyRelease, key, after);
		QApplication::sendEvent(roll, &release);
		QVERIFY(!track.pianoModel()->isKeyPressed(60));

		// Still inert while the button stays down: dragging over the velocity lane must not edit the note
		const QPoint inVelocityLane(beside.x(), roll->height() - 20);
		const volume_t volume = clip.notes().front()->getVolume();
		send(roll, QEvent::MouseMove, inVelocityLane, Qt::NoButton, Qt::LeftButton, after);
		QCOMPARE(clip.notes().front()->getVolume(), volume);
		QVERIFY(!track.pianoModel()->isKeyPressed(60));
		send(roll, QEvent::MouseButtonRelease, inVelocityLane, Qt::LeftButton, Qt::NoButton, after);
		QCOMPARE(clip.notes().size(), std::size_t{1});
		gui::getGUI()->pianoRoll()->setCurrentMidiClip(nullptr);
	}

	void auditionStopsOnMoveIfReleaseWasMissed()
	{
		auto guard = Engine::audioEngine()->requestChangesGuard();
		TestContainer container;
		InstrumentTrack track{&container};
		MidiClip clip{&track};
		QPoint beside;
		auto* roll = openForAudition(clip, beside);
		const Qt::KeyboardModifiers held = Qt::ShiftModifier | Qt::AltModifier;
		send(roll, QEvent::MouseMove, beside, Qt::NoButton, Qt::NoButton, held);
		send(roll, QEvent::MouseButtonPress, beside, Qt::LeftButton, Qt::LeftButton, held);
		QVERIFY(track.pianoModel()->isKeyPressed(60));
		send(roll, QEvent::MouseMove, beside + QPoint(4, 0), Qt::NoButton, Qt::LeftButton, held);
		QVERIFY(track.pianoModel()->isKeyPressed(60));
		send(roll, QEvent::MouseMove, beside + QPoint(8, 0), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
		QVERIFY(!track.pianoModel()->isKeyPressed(60));
		send(roll, QEvent::MouseButtonRelease, beside + QPoint(8, 0), Qt::LeftButton, Qt::NoButton);
		gui::getGUI()->pianoRoll()->setCurrentMidiClip(nullptr);
	}

	void duplicateFollowsSelection_data()
	{
		QTest::addColumn<int>("firstPos");
		QTest::addColumn<int>("lastEnd");
		QTest::addColumn<int>("shift");
		QTest::newRow("two beats") << 0 << 96 << 96;
		QTest::newRow("ends off the grid") << 0 << 40 << 48;
		QTest::newRow("pickup from beat 2") << 48 << 192 << 192;
		QTest::newRow("bar and a bit") << 0 << 200 << 384;
	}

	void duplicateFollowsSelection()
	{
		QFETCH(int, firstPos);
		QFETCH(int, lastEnd);
		QFETCH(int, shift);
		auto guard = Engine::audioEngine()->requestChangesGuard();
		TestContainer container;
		InstrumentTrack track{&container};
		MidiClip clip{&track};
		clip.clearNotes();
		auto* first = clip.addNote(Note{TimePos{12}, TimePos{firstPos}, 60}, false);
		first->createDetuning();
		first->detuning()->automationClip()->putValue(0, 0, false);
		first->detuning()->automationClip()->putValue(6, 3, false);
		auto* last = clip.addNote(Note{TimePos{12}, TimePos{lastEnd - 12}, 64}, false);
		first->setSelected(true);
		last->setSelected(true);
		auto* window = m_gui->pianoRoll();
		window->setCurrentMidiClip(&clip);
		auto* roll = window->findChild<gui::PianoRoll*>();
		QVERIFY(QMetaObject::invokeMethod(roll, "duplicateSelectedNotes", Qt::DirectConnection));
		QCOMPARE(clip.notes().size(), 4u);
		std::vector<int> selectedPositions;
		for (const Note* note : clip.notes())
		{
			if (note->selected()) { selectedPositions.push_back(note->pos()); }
		}
		QCOMPARE(selectedPositions, (std::vector<int>{firstPos + shift, lastEnd - 12 + shift}));

		// The copy's glide is its own
		Note* copy = nullptr;
		for (Note* note : clip.notes()) { if (note->selected() && note->key() == 60) { copy = note; } }
		QVERIFY(copy && copy->detuning());
		copy->detuning()->automationClip()->putValue(6, 7, false);
		for (Note* note : clip.notes())
		{
			if (!note->selected() && note->key() == 60)
			{
				QCOMPARE(note->detuning()->automationClip()->valueAt(6), 3.f);
			}
		}
		window->setCurrentMidiClip(nullptr);
	}

	void humanizePreviewsAndUndoes()
	{
		auto guard = Engine::audioEngine()->requestChangesGuard();
		TestContainer container;
		InstrumentTrack track{&container};
		MidiClip clip{&track};
		clip.clearNotes();
		for (int i = 0; i < 16; ++i) { clip.addNote(Note{TimePos{24}, TimePos{i * 48}, 60}, false); }
		auto* window = m_gui->pianoRoll();
		window->setCurrentMidiClip(&clip);
		auto* roll = window->findChild<gui::PianoRoll*>();
		auto unchanged = [&clip]
		{
			int i = 0;
			for (const Note* note : clip.notes())
			{
				if (note->pos() != i * 48 || note->getVolume() != DefaultVolume || note->length() != 24) { return false; }
				++i;
			}
			return true;
		};

		auto runDialog = [&](bool accept)
		{
			bool previewed = false;
			QTimer::singleShot(0, [&]
			{
				auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
				QVERIFY(dialog && dialog->objectName() == "pianoRollHumanizeDialog");
				dialog->findChild<QSlider*>("velocity")->setValue(30);
				dialog->findChild<QSlider*>("timing")->setValue(60);
				dialog->findChild<QSlider*>("length")->setValue(40);
				previewed = !unchanged();
				accept ? dialog->accept() : dialog->reject();
			});
			QVERIFY(QMetaObject::invokeMethod(roll, "humanizeNotes", Qt::DirectConnection));
			QVERIFY2(previewed, "Moving the sliders previews the result");
		};

		runDialog(false);
		QVERIFY2(unchanged(), "Cancel restores the notes");
		runDialog(true);
		QVERIFY(!unchanged());
		QVERIFY(std::is_sorted(clip.notes().begin(), clip.notes().end(), Note::lessThan));
		Engine::projectJournal()->undo();
		QVERIFY2(unchanged(), "Humanizing is one undo step");
		window->setCurrentMidiClip(nullptr);
	}

	void chopDivisionMath()
	{
		const std::vector<Note> oneBar = {Note{TimePos{192}, TimePos{0}, 60, 85, -15}};

		// Standard divisions: 1/8, 1/16, 1/32
		const auto eighths = MidiClip::buildChoppedNotes(oneBar, 8.0, 100);
		QCOMPARE(eighths.size(), 8u);
		for (size_t i = 0; i < eighths.size(); ++i)
		{
			QCOMPARE(eighths[i].pos().getTicks(), static_cast<tick_t>(i * 24));
			QCOMPARE(eighths[i].length().getTicks(), 24);
			QCOMPARE(eighths[i].getVolume(), 85);
			QCOMPARE(eighths[i].getPanning(), -15);
		}

		const auto sixteenths = MidiClip::buildChoppedNotes(oneBar, 16.0, 100);
		QCOMPARE(sixteenths.size(), 16u);
		QCOMPARE(sixteenths.front().length().getTicks(), 12);
		QCOMPARE(sixteenths.back().endPos().getTicks(), 192);

		const auto thirtySeconds = MidiClip::buildChoppedNotes(oneBar, 32.0, 100);
		QCOMPARE(thirtySeconds.size(), 32u);
		QCOMPARE(thirtySeconds.front().length().getTicks(), 6);
		QCOMPARE(thirtySeconds.back().endPos().getTicks(), 192);

		// Non-power-of-two division: 1/14 divides 1 bar into 14 contiguous slices with no drift
		const auto fourteenths = MidiClip::buildChoppedNotes(oneBar, 14.0, 100);
		QCOMPARE(fourteenths.size(), 14u);
		tick_t cursor = 0;
		for (const Note& n : fourteenths)
		{
			QCOMPARE(n.pos().getTicks(), cursor);
			QVERIFY(n.length().getTicks() == 13 || n.length().getTicks() == 14);
			cursor = n.endPos().getTicks();
		}
		QCOMPARE(cursor, 192);

		// Continuous intermediate division (between 1/8 and 1/14)
		const auto custom = MidiClip::buildChoppedNotes(oneBar, 11.5, 100);
		QCOMPARE(custom.size(), 12u);
		QCOMPARE(custom.front().pos().getTicks(), 0);
		QCOMPARE(custom.back().endPos().getTicks(), 192);

		// Gate scales each slice length without moving slice start positions
		const auto gated = MidiClip::buildChoppedNotes(oneBar, 8.0, 50);
		QCOMPARE(gated.size(), 8u);
		for (size_t i = 0; i < gated.size(); ++i)
		{
			QCOMPARE(gated[i].pos().getTicks(), static_cast<tick_t>(i * 24));
			QCOMPARE(gated[i].length().getTicks(), 12);
		}

		// Note shorter than one chop division is never extended past its original end
		const std::vector<Note> shortNote = {Note{TimePos{12}, TimePos{24}, 64}};
		const auto shortResult = MidiClip::buildChoppedNotes(shortNote, 4.0, 100);
		QCOMPARE(shortResult.size(), 1u);
		QCOMPARE(shortResult.front().pos().getTicks(), 24);
		QCOMPARE(shortResult.front().length().getTicks(), 12);
	}

	void chopPreviewsListensCancelsAndUndoes()
	{
		auto guard = Engine::audioEngine()->requestChangesGuard();
		TestContainer container;
		InstrumentTrack track{&container};
		MidiClip clip{&track};
		clip.clearNotes();
		auto* target = clip.addNote(Note{TimePos{192}, TimePos{0}, 60, 90, 10}, false);
		target->createDetuning();
		target->detuning()->automationClip()->putValue(0, 0, false);
		target->detuning()->automationClip()->putValue(96, 4, false);
		target->setSelected(true);
		auto* untouched = clip.addNote(Note{TimePos{48}, TimePos{192}, 64, 75, -20}, false);
		untouched->setSelected(false);

		auto* window = m_gui->pianoRoll();
		window->setCurrentMidiClip(&clip);
		window->show();
		auto* roll = window->findChild<gui::PianoRoll*>();
		QVERIFY(roll);
		QApplication::setActiveWindow(m_gui->mainWindow());
		roll->setFocus(Qt::OtherFocusReason);
		QCoreApplication::processEvents();

		auto matchesOriginal = [&clip](bool checkSelection)
		{
			if (clip.notes().size() != 2) { return false; }
			const Note* n0 = clip.notes()[0];
			const Note* n1 = clip.notes()[1];
			return n0->pos() == 0 && n0->length() == 192 && n0->key() == 60
				&& n0->getVolume() == 90 && n0->getPanning() == 10
				&& (!checkSelection || n0->selected())
				&& n0->detuning() && n0->detuning()->automationClip()->valueAt(96) == 4.f
				&& n1->pos() == 192 && n1->length() == 48 && n1->key() == 64
				&& n1->getVolume() == 75 && n1->getPanning() == -20
				&& (!checkSelection || !n1->selected());
		};
		QVERIFY(matchesOriginal(true));

		// Trigger via Ctrl+Shift+U, preview presets + continuous slider + Listen, then Cancel
		bool sawDialog = false;
		bool sawPreset14 = false;
		bool sawContinuousSlider = false;
		bool sawSpin32 = false;
		bool sawListening = false;
		QTimer::singleShot(0, [&]
		{
			auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
			sawDialog = dialog && dialog->objectName() == "pianoRollChopDialog";
			if (!sawDialog) { return; }

			// 1/14 preset live preview
			auto* preset14 = dialog->findChild<QToolButton*>("preset_14");
			QVERIFY(preset14);
			preset14->click();
			sawPreset14 = (clip.notes().size() == 15) && preset14->isChecked();

			// Continuous slider between 1/8 and 1/14
			auto* divSlider = dialog->findChild<QSlider*>("division");
			QVERIFY(divSlider);
			divSlider->setValue(450); // ~1/10.67
			sawContinuousSlider = (clip.notes().size() > 9 && clip.notes().size() < 15);

			// Exact spinbox entry 1/32
			auto* divSpin = dialog->findChild<QDoubleSpinBox*>("divisionSpin");
			QVERIFY(divSpin);
			divSpin->setValue(32.0);
			sawSpin32 = (clip.notes().size() == 33);

			// Listen button starts MidiClip playback, Space toggles it back off
			auto* listen = dialog->findChild<QPushButton*>("listen");
			QVERIFY(listen);
			listen->click();
			sawListening = Engine::getSong()->isPlaying()
				&& Engine::getSong()->playMode() == Song::PlayMode::MidiClip;

			dialog->reject();
		});
		QTest::keyClick(roll, Qt::Key_U, Qt::ControlModifier | Qt::ShiftModifier);
		QVERIFY2(sawDialog, "Ctrl+Shift+U opens the Chop dialog");
		QVERIFY2(sawPreset14, "Clicking 1/14 preset previews 14 chopped notes plus the unselected note");
		QVERIFY2(sawContinuousSlider, "Moving the continuous slider previews intermediate divisions live");
		QVERIFY2(sawSpin32, "Setting 1/32 in the spinbox previews 32 slices live");
		QVERIFY2(sawListening, "Clicking Listen plays the preview clip");
		QVERIFY2(!Engine::getSong()->isPlaying(), "Closing the dialog stops preview playback it started");
		QVERIFY2(matchesOriginal(true), "Cancel restores the original notes untouched");

		// Apply 1/14 with 50% gate and verify single-step undo
		QApplication::setActiveWindow(m_gui->mainWindow());
		roll->setFocus(Qt::OtherFocusReason);
		QCoreApplication::processEvents();
		bool sawApplyDialog = false;
		QTimer::singleShot(0, [&]
		{
			auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
			sawApplyDialog = dialog && dialog->objectName() == "pianoRollChopDialog";
			if (!sawApplyDialog) { return; }
			dialog->findChild<QToolButton*>("preset_14")->click();
			dialog->findChild<QSlider*>("gate")->setValue(50);
			dialog->accept();
		});
		QTest::keyClick(roll, Qt::Key_U, Qt::ControlModifier | Qt::ShiftModifier);
		QVERIFY2(sawApplyDialog, "Second Ctrl+Shift+U opens the Chop dialog");

		QCOMPARE(clip.notes().size(), 15u);
		QVERIFY(std::is_sorted(clip.notes().begin(), clip.notes().end(), Note::lessThan));
		int selectedCount = 0;
		for (const Note* n : clip.notes())
		{
			if (n->selected())
			{
				++selectedCount;
				QCOMPARE(n->key(), 60);
				QVERIFY(n->length() == 6 || n->length() == 7);
			}
			else
			{
				QCOMPARE(n->pos().getTicks(), 192);
				QCOMPARE(n->length().getTicks(), 48);
				QCOMPARE(n->key(), 64);
			}
		}
		QCOMPARE(selectedCount, 14);

		// Each chopped slice owns its own independent detuning helper
		QVERIFY(clip.notes()[0]->detuning() && clip.notes()[1]->detuning());
		QVERIFY(clip.notes()[0]->detuning().get() != clip.notes()[1]->detuning().get());

		// Undo restores the original 2 notes in one step
		Engine::projectJournal()->undo();
		QVERIFY2(matchesOriginal(false), "Chopping is one undo step");
		window->setCurrentMidiClip(nullptr);
	}

	void glideMenuSetsCurveShape()
	{
		auto guard = Engine::audioEngine()->requestChangesGuard();
		TestContainer container;
		InstrumentTrack track{&container};
		MidiClip clip{&track};
		clip.clearNotes();
		auto* note = clip.addNote(Note{TimePos{192}, TimePos{0}, 60}, false);
		note->createDetuning();
		note->detuning()->automationClip()->putValue(0, 0, false);
		note->detuning()->automationClip()->putValue(96, 2, false);
		note->setSelected(true);
		auto* window = m_gui->pianoRoll();
		window->setCurrentMidiClip(&clip);
		auto* button = window->findChild<QToolButton*>("pianoRollGlideMenuButton");
		QVERIFY(button && button->defaultAction());
		QVERIFY(button->defaultAction()->text().startsWith("Pitch Bend mode"));
		QVERIFY(QMetaObject::invokeMethod(button->menu(), "aboutToShow", Qt::DirectConnection));
		QAction* straight = nullptr;
		for (auto* action : button->menu()->actions())
		{
			if (action->text() == "Straight lines") { straight = action; }
			if (action->text() == "Smooth curves") { QVERIFY(action->isChecked()); }
		}
		QVERIFY(straight && !straight->isChecked());
		straight->trigger();
		QCOMPARE(clip.notes().front()->detuning()->automationClip()->progressionType(),
			AutomationClip::ProgressionType::Linear);
		window->setCurrentMidiClip(nullptr);
	}

	//! Saves screenshots of the pitch bend editor when PIANOROLL_TEST_SNAPSHOTS=<dir> is set
	void pitchBendSnapshots()
	{
		const QString dir = qEnvironmentVariable("PIANOROLL_TEST_SNAPSHOTS");
		if (dir.isEmpty()) { QSKIP("Set PIANOROLL_TEST_SNAPSHOTS to save screenshots"); }
		auto guard = Engine::audioEngine()->requestChangesGuard();
		struct TestContainer : TrackContainer
		{
			QString nodeName() const override { return "trackcontainer"; }
		} container;
		InstrumentTrack track{&container};
		MidiClip clip{&track};
		clip.clearNotes();
		auto* rise = clip.addNote(Note{TimePos{192}, TimePos{0}, 60}, false);
		rise->createDetuning();
		auto* curve = rise->detuning()->automationClip();
		curve->putValue(0, 0, false);
		curve->putValue(96, 7, false);
		curve->putValue(191, 7, false);
		auto* steep = clip.addNote(Note{TimePos{192}, TimePos{192}, 64}, false);
		steep->createDetuning();
		steep->detuning()->automationClip()->putValue(0, 0, false);
		steep->detuning()->automationClip()->putValue(24, -5, false);
		steep->detuning()->automationClip()->putValue(150, -5, false);
		steep->detuning()->automationClip()->setNodeTangent(24, false, -2.f, false);
		clip.addNote(Note{TimePos{96}, TimePos{384}, 55}, false);
		clip.addNote(Note{TimePos{96}, TimePos{384}, 59}, false);
		rise->setSelected(true);
		steep->setSelected(true);

		auto* window = m_gui->pianoRoll();
		window->setCurrentMidiClip(&clip);
		window->resize(1100, 640);
		window->show();
		auto* roll = window->findChild<gui::PianoRoll*>();
		QVERIFY(roll);
		QVERIFY(QMetaObject::invokeMethod(roll, "setEditMode", Qt::DirectConnection,
			Q_ARG(int, static_cast<int>(gui::PianoRoll::EditMode::Detuning))));
		QTest::qWait(50);
		QVERIFY(window->grab().save(dir + "/pitchbend.png"));

		// Hover a curve handle
		const auto handles = hits(roll, Qt::CrossCursor);
		QVERIFY(!handles.empty());
		send(roll, QEvent::MouseMove, handles.front(), Qt::NoButton, Qt::NoButton);
		QVERIFY(roll->grab().save(dir + "/pitchbend_hover.png"));

		auto* button = window->findChild<QToolButton*>("pianoRollGlideMenuButton");
		QVERIFY(QMetaObject::invokeMethod(button->menu(), "aboutToShow", Qt::DirectConnection));
		button->menu()->adjustSize();
		QVERIFY(button->menu()->grab().save(dir + "/glide_menu.png"));

		QTimer::singleShot(0, [&]
		{
			auto* dialog = QApplication::activeModalWidget();
			QTest::qWait(20);
			dialog->grab().save(dir + "/humanize.png");
			static_cast<QDialog*>(dialog)->reject();
		});
		QMetaObject::invokeMethod(roll, "humanizeNotes", Qt::DirectConnection);
		window->setCurrentMidiClip(nullptr);
	}

	void cleanupTestCase()
	{
		m_gui->mainWindow()->deleteLater();
		QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
		m_gui.reset();
		NotePlayHandleManager::free();
	}
};

int main(int argc, char** argv)
{
	gui::MainApplication app{argc, argv};
	PianoRollRenderingTest test;
	return QTest::qExec(&test, argc, argv);
}
#include "PianoRollRenderingTest.moc"
