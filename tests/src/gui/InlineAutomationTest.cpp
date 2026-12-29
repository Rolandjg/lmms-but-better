/* Copyright (c) 2026 LMMS developers. SPDX-License-Identifier: GPL-2.0-or-later */
#include <QtTest>
#include <QDomDocument>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QWheelEvent>
#include <cmath>
#include <memory>

#include "AudioDummy.h"
#include "AutomationClip.h"
#include "ConfigManager.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "ImportFilter.h"
#include "InlineAutomationOverlay.h"
#include "InstrumentTrack.h"
#include "lmmsconfig.h"
#include "MainApplication.h"
#include "MainWindow.h"
#include "ProjectJournal.h"
#include "Song.h"
#include "SongEditor.h"
#include "TrackContentWidget.h"
#include "TrackView.h"

using namespace lmms;

class InlineAutomationTest : public QObject
{
	Q_OBJECT
	QTemporaryDir m_configDir;
	std::unique_ptr<gui::GuiApplication> m_gui;
	InstrumentTrack* m_track = nullptr;
	gui::TrackView* m_trackView = nullptr;
	gui::InlineAutomationOverlay* m_overlay = nullptr;

	static constexpr int TrackHeight = 80;

	gui::SongEditor* songEditor() { return m_gui->songEditor()->m_editor; }

	void sendMouse(QWidget* target, QEvent::Type type, QPoint pos, Qt::MouseButton button,
		Qt::MouseButtons buttons, Qt::KeyboardModifiers modifiers = Qt::NoModifier)
	{
		QMouseEvent event(type, pos, target->mapToGlobal(pos), button, buttons, modifiers);
		QApplication::sendEvent(target, &event);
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
		m_gui->mainWindow()->show();
		m_gui->songEditor()->show();
	}

	void init()
	{
		ConfigManager::inst()->setValue("ui", "abletonstyleautomation", "0");
		QCoreApplication::processEvents();

		m_track = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, Engine::getSong()));
		QVERIFY(m_track);
		m_track->setHeight(TrackHeight);
		QCoreApplication::processEvents();

		m_trackView = nullptr;
		for (gui::TrackView* tv : songEditor()->trackViews())
		{
			if (tv && tv->getTrack() == m_track)
			{
				m_trackView = tv;
				break;
			}
		}
		QVERIFY(m_trackView);
		m_trackView->setFixedHeight(TrackHeight);
		m_trackView->resize(640, TrackHeight);
		QCoreApplication::processEvents();

		m_overlay = m_trackView->getTrackContentWidget()->inlineAutomationOverlay();
		QVERIFY(m_overlay);
	}

	void cleanup()
	{
		ConfigManager::inst()->setValue("ui", "abletonstyleautomation", "0");
		if (m_trackView)
		{
			songEditor()->deleteTrackView(m_trackView);
			m_trackView = nullptr;
			m_track = nullptr;
			m_overlay = nullptr;
		}
		QCoreApplication::processEvents();
	}

	void defaultSettingIsOff()
	{
		QVERIFY(!gui::SongEditor::abletonStyleAutomationEnabled());
		QVERIFY(!songEditor()->isAutomationMode());
		QVERIFY(!m_overlay->isVisible());
	}

	void toggleSettingAndAutomationMode()
	{
		ConfigManager::inst()->setValue("ui", "abletonstyleautomation", "1");
		QCoreApplication::processEvents();

		QVERIFY(gui::SongEditor::abletonStyleAutomationEnabled());
		QVERIFY(songEditor()->isAutomationMode());
		QVERIFY(m_overlay->isVisible());

		songEditor()->setAutomationMode(false);
		QVERIFY(!songEditor()->isAutomationMode());
		QVERIFY(!m_overlay->isVisible());

		songEditor()->toggleAutomationMode();
		QVERIFY(songEditor()->isAutomationMode());
		QVERIFY(m_overlay->isVisible());

		// Turning setting off automatically disables automation mode & hides overlay
		ConfigManager::inst()->setValue("ui", "abletonstyleautomation", "0");
		QCoreApplication::processEvents();
		QVERIFY(!songEditor()->isAutomationMode());
		QVERIFY(!m_overlay->isVisible());
	}

	void clickDragAndDeletePointsOnOverlay()
	{
		ConfigManager::inst()->setValue("ui", "abletonstyleautomation", "1");
		QCoreApplication::processEvents();
		QVERIFY(m_overlay->isVisible());
		QVERIFY(!m_track->hasInlineAutomations());
		QCOMPARE(m_overlay->displayedModel(), static_cast<AutomatableModel*>(m_track->volumeModel()));

		// Click at bar 1 (tick 192) at ~50% height (Alt = unquantized for exact check)
		const int targetTick = TimePos::ticksPerBar();
		const QPoint clickPos(static_cast<int>(std::lround(m_overlay->xOfTick(targetTick))), m_overlay->height() / 2);
		QVERIFY(clickPos.x() > 40 && clickPos.x() < m_overlay->width() - 10);

		sendMouse(m_overlay, QEvent::MouseButtonPress, clickPos, Qt::LeftButton, Qt::LeftButton, Qt::AltModifier);
		sendMouse(m_overlay, QEvent::MouseButtonRelease, clickPos, Qt::LeftButton, Qt::NoButton, Qt::AltModifier);

		QVERIFY(m_track->hasInlineAutomations());
		AutomationClip* clip = m_track->activeInlineAutomation();
		QVERIFY(clip);
		QCOMPARE(clip->firstObject(), static_cast<const AutomatableModel*>(m_track->volumeModel()));
		QVERIFY(clip->getTimeMap().contains(0));
		QVERIFY(clip->getTimeMap().size() >= 2);

		// Drag that point vertically upward (higher value)
		const int createdTick = std::prev(clip->getTimeMap().end()).key();
		const float initialVal = clip->getTimeMap()[createdTick].getInValue();
		const QPoint nodePos(
			static_cast<int>(std::lround(m_overlay->xOfTick(createdTick))),
			static_cast<int>(std::lround(m_overlay->yOfValue(initialVal))));
		const QPoint draggedPos(nodePos.x(), std::max(8, nodePos.y() - 25));

		sendMouse(m_overlay, QEvent::MouseButtonPress, nodePos, Qt::LeftButton, Qt::LeftButton, Qt::AltModifier);
		sendMouse(m_overlay, QEvent::MouseMove, draggedPos, Qt::NoButton, Qt::LeftButton, Qt::AltModifier);
		sendMouse(m_overlay, QEvent::MouseButtonRelease, draggedPos, Qt::LeftButton, Qt::NoButton, Qt::AltModifier);

		const float movedVal = clip->getTimeMap()[createdTick].getInValue();
		QVERIFY2(movedVal > initialVal + 5.f, "Dragging breakpoint upward should increase value");

		// Right-click the breakpoint to delete it
		const QPoint deletePos(
			static_cast<int>(std::lround(m_overlay->xOfTick(createdTick))),
			static_cast<int>(std::lround(m_overlay->yOfValue(movedVal))));
		sendMouse(m_overlay, QEvent::MouseButtonPress, deletePos, Qt::RightButton, Qt::RightButton);
		sendMouse(m_overlay, QEvent::MouseButtonRelease, deletePos, Qt::RightButton, Qt::NoButton);

		QVERIFY(!clip->getTimeMap().contains(createdTick));
	}

	void multipleAutomationsCyclingAndPlayback()
	{
		FloatModel* vol = m_track->volumeModel();
		FloatModel* pan = m_track->panningModel();

		AutomationClip* volClip = m_track->ensureInlineAutomation(vol);
		AutomationClip* panClip = m_track->ensureInlineAutomation(pan);
		QVERIFY(volClip);
		QVERIFY(panClip);
		QCOMPARE(m_track->inlineAutomations().size(), std::size_t{2});
		QCOMPARE(m_track->activeInlineAutomation(), panClip);

		// Cycle forward and backward
		m_track->cycleInlineAutomation(1);
		QCOMPARE(m_track->activeInlineAutomation(), volClip);
		m_track->cycleInlineAutomation(-1);
		QCOMPARE(m_track->activeInlineAutomation(), panClip);

		// Verify AutomationClip::isAutomated recognizes inline-automated models
		QVERIFY(AutomationClip::isAutomated(vol));
		QVERIFY(AutomationClip::isAutomated(pan));

		// Put points well past bar 4 (bar 8 = 8 * 192 ticks) to verify no 1-bar/4-bar clamping
		const int bar2 = 2 * TimePos::ticksPerBar();
		const int bar8 = 8 * TimePos::ticksPerBar();
		volClip->clear();
		volClip->putValue(TimePos(bar2), 50.f, false);
		volClip->putValue(TimePos(bar8), 150.f, false);

		panClip->clear();
		panClip->putValue(TimePos(0), -100.f, false);
		panClip->putValue(TimePos(bar8), 100.f, false);

		// Before first volume node (bar 1), Ableton behavior holds flat at first node's value (50)
		const auto valsBar1 = Engine::getSong()->automatedValuesAt(TimePos(TimePos::ticksPerBar()), -1);
		QVERIFY(valsBar1.contains(vol));
		QVERIFY(std::abs(valsBar1[vol] - 50.f) < 0.5f);

		// Midpoint between bar 2 and bar 8 is bar 5 -> linear value 100
		const auto valsBar5 = Engine::getSong()->automatedValuesAt(TimePos(5 * TimePos::ticksPerBar()), -1);
		QVERIFY(valsBar5.contains(vol));
		QVERIFY(std::abs(valsBar5[vol] - 100.f) < 0.5f);
		QVERIFY(valsBar5.contains(pan));
		// Pan at bar 5 of 0..8: -100 + 200 * (5/8) = 25
		QVERIFY(std::abs(valsBar5[pan] - 25.f) < 0.5f);

		// Past last node (bar 12), holds at 150 and 100
		const auto valsBar12 = Engine::getSong()->automatedValuesAt(TimePos(12 * TimePos::ticksPerBar()), -1);
		QVERIFY(std::abs(valsBar12[vol] - 150.f) < 0.5f);
		QVERIFY(std::abs(valsBar12[pan] - 100.f) < 0.5f);

		// Muting one inline lane stops evaluating only that lane
		panClip->setMuted(true);
		const auto valsMuted = Engine::getSong()->automatedValuesAt(TimePos(bar8), -1);
		QVERIFY(valsMuted.contains(vol));
		QVERIFY(!valsMuted.contains(pan));

		// Removing a lane updates active lane cleanly
		m_track->removeInlineAutomation(panClip);
		QCOMPARE(m_track->inlineAutomations().size(), std::size_t{1});
		QCOMPARE(m_track->activeInlineAutomation(), volClip);
	}

	void saveAndLoadRoundTrip()
	{
		FloatModel* vol = m_track->volumeModel();
		AutomationClip* volClip = m_track->ensureInlineAutomation(vol);
		QVERIFY(volClip);
		volClip->putValue(TimePos(0), 25.f, false);
		volClip->putValue(TimePos(4 * TimePos::ticksPerBar()), 175.f, false);

		QDomDocument doc;
		QDomElement root = doc.createElement("test");
		doc.appendChild(root);
		m_track->saveState(doc, root);

		// Clear and restore into the same track (re-resolving object IDs)
		m_track->clearInlineAutomations();
		QVERIFY(!m_track->hasInlineAutomations());

		m_track->restoreState(root.firstChildElement("track"));
		AutomationClip::resolveAllIDs();

		QCOMPARE(m_track->inlineAutomations().size(), std::size_t{1});
		AutomationClip* restored = m_track->activeInlineAutomation();
		QVERIFY(restored);
		QCOMPARE(restored->firstObject(), static_cast<const AutomatableModel*>(vol));
		QVERIFY(std::abs(restored->valueAt(TimePos(2 * TimePos::ticksPerBar())) - 100.f) < 0.5f);
	}

	void owningTrackAndContextMenu()
	{
		QCOMPARE(gui::findOwningSongTrack(m_track->volumeModel()), static_cast<Track*>(m_track));
		QCOMPARE(gui::findOwningSongTrack(m_track->panningModel()), static_cast<Track*>(m_track));

		m_track->ensureInlineAutomation(m_track->volumeModel());
		m_track->ensureInlineAutomation(m_track->panningModel());

		QMenu menu;
		gui::populateInlineAutomationMenu(&menu, m_trackView);
		QVERIFY(menu.actions().size() >= 6);
	}

	void altWheelSwitchesAutomations()
	{
		ConfigManager::inst()->setValue("ui", "abletonstyleautomation", "1");
		QCoreApplication::processEvents();
		QVERIFY(m_overlay->isVisible());

		const auto sendAltWheel = [&](QPoint angleDelta) {
			const QPoint pos = m_overlay->rect().center();
			QWheelEvent we(pos, m_overlay->mapToGlobal(pos), QPoint(), angleDelta,
				Qt::NoButton, Qt::AltModifier, Qt::NoScrollPhase, false);
			QApplication::sendEvent(m_overlay, &we);
		};

		// With 0 inline automations, Alt+Scroll cycles preview parameter without creating lanes
		AutomatableModel* initialPreview = m_overlay->displayedModel();
		QVERIFY(initialPreview != nullptr);
		sendAltWheel(QPoint(0, -120));
		QVERIFY(!m_track->hasInlineAutomations());
		QVERIFY(m_overlay->displayedModel() != initialPreview);

		// With 2 inline automations, Alt+Scroll cycles between them (including macOS x-axis delta)
		AutomationClip* volClip = m_track->ensureInlineAutomation(m_track->volumeModel());
		AutomationClip* panClip = m_track->ensureInlineAutomation(m_track->panningModel());
		QCOMPARE(m_track->activeInlineAutomation(), panClip);

		sendAltWheel(QPoint(0, -120));
		QCOMPARE(m_track->activeInlineAutomation(), volClip);

		// macOS Alt+Wheel axis-swapped delta in x
		sendAltWheel(QPoint(-120, 0));
		QCOMPARE(m_track->activeInlineAutomation(), panClip);
	}

	void perSegmentCurveBendingAndPersistence()
	{
		ConfigManager::inst()->setValue("ui", "abletonstyleautomation", "1");
		QCoreApplication::processEvents();

		FloatModel* vol = m_track->volumeModel();
		AutomationClip* clip = m_track->ensureInlineAutomation(vol);
		QVERIFY(clip);
		clip->setProgressionType(AutomationClip::ProgressionType::Linear);
		clip->clear();

		const int bar0 = 0;
		const int bar1 = TimePos::ticksPerBar();
		const int bar2 = 2 * TimePos::ticksPerBar();
		clip->putValue(TimePos(bar0), 0.f, false);
		clip->putValue(TimePos(bar2), 200.f, false);

		// Straight linear midpoint is 100
		QVERIFY(std::abs(clip->valueAt(TimePos(bar1)) - 100.f) < 0.5f);

		// Drag midpoint bend handle upward via Alt+drag -> bows upward (> 100)
		const QPoint midPos(
			static_cast<int>(std::lround(m_overlay->xOfTick(bar1))),
			static_cast<int>(std::lround(m_overlay->yOfValue(100.f))));
		const QPoint upPos(midPos.x(), midPos.y() - 35);

		sendMouse(m_overlay, QEvent::MouseMove, midPos, Qt::NoButton, Qt::NoButton);
		sendMouse(m_overlay, QEvent::MouseButtonPress, midPos, Qt::LeftButton, Qt::LeftButton, Qt::AltModifier);
		sendMouse(m_overlay, QEvent::MouseMove, upPos, Qt::NoButton, Qt::LeftButton, Qt::AltModifier);
		sendMouse(m_overlay, QEvent::MouseButtonRelease, upPos, Qt::LeftButton, Qt::NoButton, Qt::AltModifier);

		const float curvedUpVal = clip->valueAt(TimePos(bar1));
		QVERIFY2(clip->getTimeMap()[bar0].getCurve() > 0.2f, "Dragging up should produce positive curve");
		QVERIFY2(curvedUpVal > 125.f, "Positive curve should bow midpoint upward");

		// Save/Load preserves segment curvature
		QDomDocument doc;
		QDomElement root = doc.createElement("test");
		doc.appendChild(root);
		m_track->saveState(doc, root);

		m_track->clearInlineAutomations();
		m_track->restoreState(root.firstChildElement("track"));
		AutomationClip::resolveAllIDs();

		AutomationClip* restored = m_track->activeInlineAutomation();
		QVERIFY(restored);
		QVERIFY(std::abs(restored->valueAt(TimePos(bar1)) - curvedUpVal) < 0.5f);

		// Double-clicking bend handle resets curve back to 0 (linear)
		const QPoint bentHandlePos(
			static_cast<int>(std::lround(m_overlay->xOfTick(bar1))),
			static_cast<int>(std::lround(m_overlay->yOfValue(curvedUpVal))));
		sendMouse(m_overlay, QEvent::MouseButtonDblClick, bentHandlePos, Qt::LeftButton, Qt::LeftButton);
		QVERIFY(std::abs(restored->getTimeMap()[bar0].getCurve()) < 1e-4f);
		QVERIFY(std::abs(restored->valueAt(TimePos(bar1)) - 100.f) < 0.5f);
	}

	void pencilDrawModeAndPresetShapes()
	{
		ConfigManager::inst()->setValue("ui", "abletonstyleautomation", "1");
		QCoreApplication::processEvents();

		// Draw mode toggle automatically enables automation mode, and turning automation mode off resets it
		songEditor()->setAutomationMode(false);
		songEditor()->setAutomationDrawMode(true);
		QVERIFY(songEditor()->isAutomationMode());
		QVERIFY(songEditor()->isAutomationDrawMode());

		// Drag across the lane in pencil draw mode to paint multiple points
		const QPoint p1(static_cast<int>(std::lround(m_overlay->xOfTick(TimePos::ticksPerBar() / 2))), 20);
		const QPoint p2(static_cast<int>(std::lround(m_overlay->xOfTick(TimePos::ticksPerBar()))), 55);
		const QPoint p3(static_cast<int>(std::lround(m_overlay->xOfTick(TimePos::ticksPerBar() * 3 / 2))), 25);

		sendMouse(m_overlay, QEvent::MouseButtonPress, p1, Qt::LeftButton, Qt::LeftButton);
		sendMouse(m_overlay, QEvent::MouseMove, p2, Qt::NoButton, Qt::LeftButton);
		sendMouse(m_overlay, QEvent::MouseMove, p3, Qt::NoButton, Qt::LeftButton);
		sendMouse(m_overlay, QEvent::MouseButtonRelease, p3, Qt::LeftButton, Qt::NoButton);

		AutomationClip* clip = m_track->activeInlineAutomation();
		QVERIFY(clip);
		QVERIFY(clip->getTimeMap().size() >= 3);

		// Preset shapes: Exponential Swell Up sets concave curve
		const int bar1 = TimePos::ticksPerBar();
		gui::insertInlineAutomationShape(clip, gui::InlineAutomationShape::ExpSwellUp, bar1, TimePos::ticksPerBar());
		QVERIFY(clip->getTimeMap().contains(bar1));
		QVERIFY(clip->getTimeMap()[bar1].getCurve() < -0.5f);

		// S-Curve Up creates curved ease-in + ease-out halves
		gui::insertInlineAutomationShape(clip, gui::InlineAutomationShape::SCurveUp, bar1, TimePos::ticksPerBar());
		QVERIFY(clip->getTimeMap()[bar1].getCurve() < -0.3f);
		QVERIFY(clip->getTimeMap()[bar1 + TimePos::ticksPerBar() / 2].getCurve() > 0.3f);

		// 4-step gate inserts crisp jumps
		gui::insertInlineAutomationShape(clip, gui::InlineAutomationShape::Gate4Step, bar1, TimePos::ticksPerBar());
		QVERIFY(clip->getTimeMap().size() >= 8);

		songEditor()->setAutomationMode(false);
		QVERIFY(!songEditor()->isAutomationDrawMode());
	}

	void keybindToggleWithAAndShiftA()
	{
		ConfigManager::inst()->setValue("ui", "abletonstyleautomation", "1");
		QCoreApplication::processEvents();
		QVERIFY(songEditor()->isAutomationMode());

		QApplication::setActiveWindow(m_gui->mainWindow());
		m_overlay->setFocus(Qt::OtherFocusReason);
		QCoreApplication::processEvents();

		// Pressing plain A toggles OFF, then ON
		QTest::keyClick(QApplication::focusWidget(), Qt::Key_A);
		QCoreApplication::processEvents();
		QVERIFY(!songEditor()->isAutomationMode());
		QVERIFY(!m_overlay->isVisible());

		QTest::keyClick(songEditor(), Qt::Key_A);
		QCoreApplication::processEvents();
		QVERIFY(songEditor()->isAutomationMode());
		QVERIFY(m_overlay->isVisible());

		// Pressing Shift+A toggles OFF and ON even when MainWindow has focus
		m_gui->mainWindow()->setFocus(Qt::OtherFocusReason);
		QCoreApplication::processEvents();
		QTest::keyClick(m_gui->mainWindow(), Qt::Key_A, Qt::ShiftModifier);
		QCoreApplication::processEvents();
		QVERIFY(!songEditor()->isAutomationMode());

		QTest::keyClick(m_gui->mainWindow(), Qt::Key_A, Qt::ShiftModifier);
		QCoreApplication::processEvents();
		QVERIFY(songEditor()->isAutomationMode());

		// Pressing B toggles pencil draw mode when focused in Song Editor
		m_overlay->setFocus(Qt::OtherFocusReason);
		QCoreApplication::processEvents();
		QTest::keyClick(m_overlay, Qt::Key_B);
		QCoreApplication::processEvents();
		QVERIFY(songEditor()->isAutomationDrawMode());
		QTest::keyClick(m_overlay, Qt::Key_B);
		QCoreApplication::processEvents();
		QVERIFY(!songEditor()->isAutomationDrawMode());

		// Typing A / Shift+A in a QLineEdit must NOT toggle automation mode
		QLineEdit edit(m_gui->mainWindow());
		edit.show();
		edit.setFocus(Qt::OtherFocusReason);
		QCoreApplication::processEvents();
		QTest::keyClick(&edit, Qt::Key_A, Qt::ShiftModifier);
		QCoreApplication::processEvents();
		QVERIFY(songEditor()->isAutomationMode());
		QCOMPARE(edit.text().toLower(), QStringLiteral("a"));
	}

	void timeSelectionMoveDuplicateAndCrossParamPaste()
	{
		ConfigManager::inst()->setValue("ui", "abletonstyleautomation", "1");
		QCoreApplication::processEvents();

		FloatModel* vol = m_track->volumeModel();
		FloatModel* pan = m_track->panningModel();
		AutomationClip* volClip = m_track->ensureInlineAutomation(vol);
		QVERIFY(volClip);

		const int bar0 = 0;
		const int bar1 = TimePos::ticksPerBar();
		const int bar2 = 2 * TimePos::ticksPerBar();
		const int bar3 = 3 * TimePos::ticksPerBar();

		// Put an exponential swell on Volume over bar 0..1
		gui::insertInlineAutomationShape(volClip, gui::InlineAutomationShape::ExpSwellUp, bar0, bar1);
		const float origMidVal = volClip->valueAt(TimePos(bar1 / 2));
		QVERIFY(origMidVal < 80.f); // Concave swell stays below linear midpoint (100)

		// Highlight bar 0..1 and duplicate -> copies to bar 1..2 and advances selection
		m_overlay->setTimeSelection(bar0, bar1);
		QVERIFY(m_overlay->duplicateSelection());
		QCOMPARE(m_overlay->selectionStartTick(), bar1);
		QCOMPARE(m_overlay->selectionEndTick(), bar2);
		QVERIFY(std::abs(volClip->valueAt(TimePos(bar1 + bar1 / 2)) - origMidVal) < 1.0f);

		// Copy selection from Volume (0..200) and paste onto Panning (-100..+100) at bar 2..3
		QVERIFY(m_overlay->copySelection());
		AutomationClip* panClip = m_track->ensureInlineAutomation(pan);
		QVERIFY(panClip);
		QVERIFY(m_overlay->pasteAt(bar2));
		// Preceding bars 0..2 stay flat at Pan's initial 0.0 (not ramped down), while bar 2..3 starts at -100 -> +100
		QVERIFY(std::abs(panClip->valueAt(TimePos(bar1)) - 0.f) < 1.0f);
		QVERIFY(std::abs(panClip->valueAt(TimePos(bar2)) - 0.f) < 1.0f);
		const auto bar2It = panClip->getTimeMap().constFind(bar2);
		QVERIFY(bar2It != panClip->getTimeMap().constEnd());
		QVERIFY(std::abs(bar2It->getOutValue() - (-100.f)) < 1.0f);
		QVERIFY(std::abs(panClip->valueAt(TimePos(bar3)) - 100.f) < 1.0f);
		// Curvature preserved on pasted panning curve (below linear midpoint 0)
		QVERIFY(panClip->valueAt(TimePos(bar2 + bar1 / 2)) < -20.f);

		// Drag the highlighted selection horizontally from bar 2..3 back to bar 1..2
		m_overlay->setTimeSelection(bar2, bar3);
		const QPoint grabPos(
			static_cast<int>(std::lround((m_overlay->xOfTick(bar2) + m_overlay->xOfTick(bar3)) / 2.f)),
			4);
		const QPoint dropPos(
			static_cast<int>(std::lround((m_overlay->xOfTick(bar1) + m_overlay->xOfTick(bar2)) / 2.f)),
			4);
		sendMouse(m_overlay, QEvent::MouseButtonPress, grabPos, Qt::LeftButton, Qt::LeftButton);
		sendMouse(m_overlay, QEvent::MouseMove, dropPos, Qt::NoButton, Qt::LeftButton);
		sendMouse(m_overlay, QEvent::MouseButtonRelease, dropPos, Qt::LeftButton, Qt::NoButton);

		QCOMPARE(m_overlay->selectionStartTick(), bar1);
		QCOMPARE(m_overlay->selectionEndTick(), bar2);
		QVERIFY(std::abs(panClip->valueAt(TimePos(bar1)) - 0.f) < 1.0f);
		const auto bar1It = panClip->getTimeMap().constFind(bar1);
		QVERIFY(bar1It != panClip->getTimeMap().constEnd());
		QVERIFY(std::abs(bar1It->getOutValue() - (-100.f)) < 1.0f);
		QVERIFY(std::abs(panClip->valueAt(TimePos(bar2)) - 100.f) < 1.0f);
	}

	void hudDodgesPointsVertically()
	{
		ConfigManager::inst()->setValue("ui", "abletonstyleautomation", "1");
		QCoreApplication::processEvents();

		FloatModel* vol = m_track->volumeModel();
		AutomationClip* clip = m_track->ensureInlineAutomation(vol);
		QVERIFY(clip);

		// 1. Points near the bottom -> HUD stays at top-left
		clip->clear();
		clip->putValue(TimePos(0), 10.f, false);
		clip->putValue(TimePos(TimePos::ticksPerBar() / 2), 10.f, false);
		const QRect topHud = m_overlay->hudRect();
		QCOMPARE(topHud.left(), 8);
		QCOMPARE(topHud.top(), 2);

		// 2. Point near the top-left (1 beat) -> HUD moves down to bottom-left
		clip->clear();
		clip->putValue(TimePos(0), 100.f, false);
		clip->putValue(TimePos(TimePos::ticksPerBar() / 4), 200.f, false);
		const QRect bottomHud = m_overlay->hudRect();
		QCOMPARE(bottomHud.left(), 8);
		QVERIFY2(bottomHud.top() > m_overlay->height() / 2, "HUD should move to bottom when top has points");

		// 3. Points at BOTH top and bottom inside pill span on tall track -> HUD moves to middle-left
		clip->clear();
		clip->putValue(TimePos(TimePos::ticksPerBar() / 4), 198.f, false);
		clip->putValue(TimePos(TimePos::ticksPerBar() / 2), 2.f, false);
		const QRect midHud = m_overlay->hudRect();
		QCOMPARE(midHud.left(), 8);
		QVERIFY2(midHud.top() > topHud.top() + 8 && midHud.top() < bottomHud.top() - 8,
			"HUD should move to middle when both top and bottom are occupied on tall track");
	}

	void hudDodgesPointsOnDefaultCompactTrack()
	{
		ConfigManager::inst()->setValue("ui", "abletonstyleautomation", "1");
		QCoreApplication::processEvents();

		// Resize to LMMS default 32px track height
		m_track->setHeight(DEFAULT_TRACK_HEIGHT);
		m_trackView->setFixedHeight(DEFAULT_TRACK_HEIGHT);
		m_trackView->resize(640, DEFAULT_TRACK_HEIGHT);
		QCoreApplication::processEvents();
		QCOMPARE(m_overlay->height(), DEFAULT_TRACK_HEIGHT);

		FloatModel* vol = m_track->volumeModel();
		AutomationClip* clip = m_track->ensureInlineAutomation(vol);
		QVERIFY(clip);

		const int beat1 = TimePos::ticksPerBar() / 4;
		const int bar1 = TimePos::ticksPerBar();

		auto assertNoPointOccluded = [&](const char* stage) {
			const QRect hud = m_overlay->hudRect();
			const QRectF inflated = QRectF(hud).adjusted(-3.5, -3.5, 3.5, 3.5);
			QVERIFY2(hud.isValid(), stage);
			QVERIFY2(hud.left() <= 210, stage);
			for (auto it = clip->getTimeMap().constBegin(); it != clip->getTimeMap().constEnd(); ++it)
			{
				const QPointF pt(m_overlay->xOfTick(it.key()), m_overlay->yOfValue(it.value().getInValue()));
				QVERIFY2(!inflated.contains(pt), stage);
			}
		};

		// Test at both default zoom (128 px/bar) and zoomed-out (64 px/bar)
		for (float ppb : {128.f, 64.f})
		{
			songEditor()->setPixelsPerBar(ppb);
			QCoreApplication::processEvents();

			// Step 1: Draw point at 1 beat at the very top (auto-node remains at tick 0)
			clip->clear();
			clip->putValue(TimePos(0), 100.f, false);
			clip->putValue(TimePos(beat1), 200.f, false);
			assertNoPointOccluded("Step 1: top point at 1 beat");
			QVERIFY2(m_overlay->hudRect().top() >= 16, "HUD should move to bottom immediately on top point");
			QCOMPARE(m_overlay->hudRect().left(), 8);

			// Step 2: Draw point at very bottom-left (tick 0)
			clip->putValue(TimePos(0), 0.f, false);
			assertNoPointOccluded("Step 2: bottom-left point added");
			QVERIFY2(m_overlay->hudRect().top() >= 16, "HUD should stay at bottom when bottom-left is at x=0");
			QCOMPARE(m_overlay->hudRect().left(), 8);

			// Step 3: Draw point at end of measure (1 bar) at bottom-right
			clip->putValue(TimePos(bar1), 0.f, false);
			assertNoPointOccluded("Step 3: bottom-right point at end of measure");
		}
	}

	void quantizationDoesNotCorruptShapesOrPaste()
	{
		ConfigManager::inst()->setValue("ui", "abletonstyleautomation", "1");
		QCoreApplication::processEvents();

		const int prevQuant = AutomationClip::quantization();
		// Simulate AutomationEditor setting a coarse 1/4-bar (48 tick) static quantization
		AutomationClip::setQuantization(48);

		FloatModel* vol = m_track->volumeModel();
		AutomationClip* clip = m_track->ensureInlineAutomation(vol);
		QVERIFY(clip);

		// Sine1 over 1 bar inserts 17 points spaced 12 ticks apart — none may be deleted by s_quantization=48
		const int bar = TimePos::ticksPerBar();
		gui::insertInlineAutomationShape(clip, gui::InlineAutomationShape::Sine1, 0, bar);
		QCOMPARE(clip->getTimeMap().size(), 17);

		// Copy & paste the fine sine wave to bar 2 -> all 17 pasted points must survive
		m_overlay->setTimeSelection(0, bar);
		QVERIFY(m_overlay->copySelection());
		QVERIFY(m_overlay->pasteAt(bar * 2));

		int bar2Count = 0;
		for (auto it = clip->getTimeMap().constBegin(); it != clip->getTimeMap().constEnd(); ++it)
		{
			if (it.key() >= bar * 2 && it.key() <= bar * 3) { ++bar2Count; }
		}
		QCOMPARE(bar2Count, 17);

		// Thread-safe valueAtHoldingFirst holds first node before its tick and returns nullopt when empty
		clip->clear();
		QVERIFY(!clip->valueAtHoldingFirst(TimePos(0)).has_value());
		clip->putValue(TimePos(bar), 160.f, false, true);
		const auto held = clip->valueAtHoldingFirst(TimePos(0));
		QVERIFY(held.has_value());
		QVERIFY(std::abs(*held - 160.f) < 0.01f);

		AutomationClip::setQuantization(prevQuant);
	}

	void duplicateAndInsertShapePreserveAdjacentBoundaries()
	{
		ConfigManager::inst()->setValue("ui", "abletonstyleautomation", "1");
		QCoreApplication::processEvents();

		FloatModel* vol = m_track->volumeModel();
		AutomationClip* clip = m_track->ensureInlineAutomation(vol);
		QVERIFY(clip);

		const int bar = TimePos::ticksPerBar();

		// 1. Insert RampUp [0..bar] (0 -> 200) and duplicate twice -> sawtooth 0->200 | 0->200 | 0->200
		gui::insertInlineAutomationShape(clip, gui::InlineAutomationShape::RampUp, 0, bar);
		m_overlay->setTimeSelection(0, bar);
		QVERIFY(m_overlay->duplicateSelection());
		QVERIFY(std::abs(clip->valueAt(TimePos(bar / 2)) - 100.f) < 1.f);
		QVERIFY(std::abs(clip->valueAt(TimePos(bar)) - 200.f) < 1.f);
		QVERIFY(std::abs(clip->valueAt(TimePos(bar + bar / 2)) - 100.f) < 1.f);
		QVERIFY(std::abs(clip->valueAt(TimePos(bar * 2)) - 200.f) < 1.f);

		// Selection automatically advanced to [bar, bar*2]; duplicate again to bar 3
		QVERIFY(m_overlay->duplicateSelection());
		QVERIFY(std::abs(clip->valueAt(TimePos(bar / 2)) - 100.f) < 1.f);
		QVERIFY(std::abs(clip->valueAt(TimePos(bar + bar / 2)) - 100.f) < 1.f);
		QVERIFY(std::abs(clip->valueAt(TimePos(bar * 2 + bar / 2)) - 100.f) < 1.f);
		QVERIFY(std::abs(clip->valueAt(TimePos(bar * 3)) - 200.f) < 1.f);

		// 2. Inserting a shape in bar 2 after an existing RampUp in bar 1 must not corrupt bar 1
		clip->clear();
		gui::insertInlineAutomationShape(clip, gui::InlineAutomationShape::RampUp, 0, bar);
		gui::insertInlineAutomationShape(clip, gui::InlineAutomationShape::RampUp, bar, bar);
		QVERIFY(std::abs(clip->valueAt(TimePos(bar / 2)) - 100.f) < 1.f);
		QVERIFY(std::abs(clip->valueAt(TimePos(bar)) - 200.f) < 1.f);
		QVERIFY(std::abs(clip->valueAt(TimePos(bar + bar / 2)) - 100.f) < 1.f);

		// 3. Pasting a shape into the middle of a 3-bar ramp preserves both preceding and following bars
		clip->clear();
		clip->putValue(TimePos(0), 0.f, false, true);
		clip->putValue(TimePos(bar * 3), 180.f, false, true);
		m_overlay->setTimeSelection(0, bar);
		// Build a flat-zero pattern on bar 0..bar? Instead copy a known pattern from pan clip
		AutomationClip* panClip = m_track->ensureInlineAutomation(m_track->panningModel());
		gui::insertInlineAutomationShape(panClip, gui::InlineAutomationShape::RampDown, 0, bar);
		m_overlay->setTimeSelection(0, bar);
		QVERIFY(m_overlay->copySelection());

		m_track->setActiveInlineAutomation(clip);
		QVERIFY(m_overlay->pasteAt(bar));
		// Preceding bar [0..bar] still ramps 0 -> 60
		QVERIFY(std::abs(clip->valueAt(TimePos(bar / 2)) - 30.f) < 1.f);
		// Following bar [bar*2..bar*3] still ramps 120 -> 180
		QVERIFY(std::abs(clip->valueAt(TimePos(bar * 2 + bar / 2)) - 150.f) < 1.f);
	}

	void barInsertRemoveAndEmptyClipSaveSafety()
	{
		ConfigManager::inst()->setValue("ui", "abletonstyleautomation", "1");
		QCoreApplication::processEvents();

		FloatModel* vol = m_track->volumeModel();
		AutomationClip* clip = m_track->ensureInlineAutomation(vol);
		QVERIFY(clip);
		const int bar = TimePos::ticksPerBar();

		clip->clear();
		clip->putValue(TimePos(0), 40.f, false, true);
		clip->putValue(TimePos(bar), 160.f, false, true);
		clip->setSegmentCurve(TimePos(bar), 0.5f);
		clip->putValue(TimePos(bar * 2), 80.f, false, true);

		// insertBar at bar 1 shifts nodes >= bar right by 1 bar, preserving curve
		m_track->insertBar(TimePos(bar));
		QVERIFY(clip->getTimeMap().contains(0));
		QVERIFY(!clip->getTimeMap().contains(bar));
		QVERIFY(clip->getTimeMap().contains(bar * 2));
		QVERIFY(clip->getTimeMap().contains(bar * 3));
		QVERIFY(std::abs(clip->getTimeMap().constFind(bar * 2)->getCurve() - 0.5f) < 1e-4f);

		// removeBar at bar 2 shifts nodes >= bar*2 back left by 1 bar
		m_track->removeBar(TimePos(bar * 2));
		QVERIFY(clip->getTimeMap().contains(0));
		QVERIFY(clip->getTimeMap().contains(bar));
		QVERIFY(clip->getTimeMap().contains(bar * 2));
		QVERIFY(std::abs(clip->getTimeMap().constFind(bar)->getCurve() - 0.5f) < 1e-4f);

		// Cleared inline automation clip must not be serialized as a zombie empty lane
		clip->clear();
		QDomDocument doc;
		QDomElement root = doc.createElement("test");
		m_track->saveState(doc, root);
		const QDomNodeList inlineNodes = root.elementsByTagName("inlineautomations");
		QCOMPARE(inlineNodes.count(), 0);
	}

	void altDragCopySnapsToGridAndTopBarGrabsSelection()
	{
		ConfigManager::inst()->setValue("ui", "abletonstyleautomation", "1");
		QCoreApplication::processEvents();
		songEditor()->setAutomationMode(true);
		songEditor()->setPixelsPerBar(128.f);
		QCoreApplication::processEvents();

		FloatModel* vol = m_track->volumeModel();
		AutomationClip* clip = m_track->ensureInlineAutomation(vol);
		QVERIFY(clip);
		const int bar = TimePos::ticksPerBar();

		// Flat curve right at the very top (y=4) where CurveHitDistance would otherwise cover the top grab bar
		clip->clear();
		clip->putValue(TimePos(0), 200.f, false, true);
		clip->putValue(TimePos(bar), 200.f, false, true);
		m_overlay->setTimeSelection(0, bar);

		// Alt+drag from top grab bar (y=2) by 1 bar + 5px off-grid -> should SNAP to bar 1 (192) and COPY!
		const QPoint grabPos(static_cast<int>(m_overlay->xOfTick(bar / 2)), 2);
		const QPoint dropPos(static_cast<int>(m_overlay->xOfTick(bar + bar / 2)) + 5, 2);

		QMouseEvent press(QEvent::MouseButtonPress, grabPos, Qt::LeftButton, Qt::LeftButton, Qt::AltModifier);
		QApplication::sendEvent(m_overlay, &press);
		QMouseEvent move(QEvent::MouseMove, dropPos, Qt::NoButton, Qt::LeftButton, Qt::AltModifier);
		QApplication::sendEvent(m_overlay, &move);
		QMouseEvent release(QEvent::MouseButtonRelease, dropPos, Qt::LeftButton, Qt::NoButton, Qt::AltModifier);
		QApplication::sendEvent(m_overlay, &release);

		// Selection should snap cleanly to [bar, bar*2] (NOT off-grid!)
		QCOMPARE(m_overlay->selectionStartTick(), bar);
		QCOMPARE(m_overlay->selectionEndTick(), bar * 2);
		// Original bar 0 node still present (copy, not move)
		QVERIFY(clip->getTimeMap().contains(0));
		QVERIFY(clip->getTimeMap().contains(bar * 2));
	}

	void steppedPencilDrawPreservesRampAndHandlesFineSnap()
	{
		ConfigManager::inst()->setValue("ui", "abletonstyleautomation", "1");
		QCoreApplication::processEvents();
		songEditor()->setAutomationMode(true);
		songEditor()->setAutomationDrawMode(true);
		songEditor()->setPixelsPerBar(128.f);
		QCoreApplication::processEvents();

		FloatModel* vol = m_track->volumeModel();
		AutomationClip* clip = m_track->ensureInlineAutomation(vol);
		QVERIFY(clip);
		const int bar = TimePos::ticksPerBar();
		const int beat = bar / 4;

		// Ramp 0 -> 200 over 2 bars; Shift+draw a flat step at 180 in bar 2 beat 2 [bar+beat, bar+2*beat]
		// (away from top-left HUD pill)
		clip->clear();
		clip->putValue(TimePos(0), 0.f, false, true);
		clip->putValue(TimePos(bar * 2), 200.f, false, true);

		const int stepStart = bar + beat;
		const QPoint drawPos(static_cast<int>(m_overlay->xOfTick(stepStart + beat / 2)),
			static_cast<int>(m_overlay->yOfValue(180.f)));
		QMouseEvent press(QEvent::MouseButtonPress, drawPos, Qt::LeftButton, Qt::LeftButton, Qt::ShiftModifier);
		QApplication::sendEvent(m_overlay, &press);
		QMouseEvent release(QEvent::MouseButtonRelease, drawPos, Qt::LeftButton, Qt::NoButton, Qt::ShiftModifier);
		QApplication::sendEvent(m_overlay, &release);

		// Before stepStart: ramp at bar 1 (bar) should still be ~100 (not flattened to 0!)
		QVERIFY(std::abs(clip->valueAt(TimePos(bar)) - 100.f) < 2.f);
		QVERIFY(std::abs(clip->valueAt(TimePos(stepStart + beat / 2)) - 180.f) < 5.f);

		// Finest snap (1/16): Shift+draw creates both step boundaries cleanly
		const int prevSnap = songEditor()->snappingModel()->value();
		songEditor()->snappingModel()->setValue(songEditor()->snappingModel()->size() - 1);
		clip->clear();
		QMouseEvent pressFine(QEvent::MouseButtonPress, drawPos, Qt::LeftButton, Qt::LeftButton, Qt::ShiftModifier);
		QApplication::sendEvent(m_overlay, &pressFine);
		QMouseEvent releaseFine(QEvent::MouseButtonRelease, drawPos, Qt::LeftButton, Qt::NoButton, Qt::ShiftModifier);
		QApplication::sendEvent(m_overlay, &releaseFine);
		QVERIFY(clip->getTimeMap().size() >= 2);
		songEditor()->snappingModel()->setValue(prevSnap);
	}

	void undoRedoPreservesCurvesAndDoesNotDuplicateObjects()
	{
		ConfigManager::inst()->setValue("ui", "abletonstyleautomation", "1");
		QCoreApplication::processEvents();

		FloatModel* vol = m_track->volumeModel();
		AutomationClip* clip = m_track->ensureInlineAutomation(vol);
		QVERIFY(clip);
		const int bar = TimePos::ticksPerBar();

		clip->clear();
		clip->putValue(TimePos(0), 20.f, false, true);
		clip->putValue(TimePos(bar), 180.f, false, true);
		clip->setSegmentCurve(TimePos(0), -0.6f);
		QCOMPARE(static_cast<int>(clip->objects().size()), 1);

		ProjectJournal* journal = Engine::projectJournal();
		const bool prevJournalling = journal->isJournalling();
		journal->setJournalling(true);

		clip->addJournalCheckPoint();
		clip->setSegmentCurve(TimePos(0), 0.7f);
		clip->putValue(TimePos(bar), 100.f, false, true);
		QVERIFY(std::abs(clip->valueAt(TimePos(bar)) - 100.f) < 0.1f);

		int dataChangedCount = 0;
		QObject connGuard;
		QObject::connect(clip, &AutomationClip::dataChanged, &connGuard, [&]() { ++dataChangedCount; });

		// Undo restores previous value and curvature without duplicating target model pointers
		journal->undo();
		QVERIFY(std::abs(clip->valueAt(TimePos(bar)) - 180.f) < 0.1f);
		QVERIFY(std::abs(clip->getTimeMap().constFind(0)->getCurve() - (-0.6f)) < 1e-4f);
		QCOMPARE(static_cast<int>(clip->objects().size()), 1);

		// Redo restores edited state and emits dataChanged synchronously
		dataChangedCount = 0;
		journal->redo();
		QVERIFY(std::abs(clip->valueAt(TimePos(bar)) - 100.f) < 0.1f);
		QVERIFY(std::abs(clip->getTimeMap().constFind(0)->getCurve() - 0.7f) < 1e-4f);
		QVERIFY(dataChangedCount >= 1);
		QCOMPARE(static_cast<int>(clip->objects().size()), 1);

		// Repeated undo never accumulates duplicate objects
		journal->undo();
		QCOMPARE(static_cast<int>(clip->objects().size()), 1);

		journal->setJournalling(prevJournalling);
	}

	void previewOverrideClearsWhenReselectingActiveClip()
	{
		ConfigManager::inst()->setValue("ui", "abletonstyleautomation", "1");
		QCoreApplication::processEvents();
		songEditor()->setAutomationMode(true);

		FloatModel* vol = m_track->volumeModel();
		AutomationClip* volClip = m_track->ensureInlineAutomation(vol);
		QVERIFY(volClip);
		QCOMPARE(m_overlay->activeClip(), volClip);

		// Alt+Scroll cycles into an unautomated preview parameter (e.g. Panning)
		m_overlay->cycleDisplayedParameter(1);
		QCOMPARE(m_overlay->activeClip(), static_cast<AutomationClip*>(nullptr));
		QVERIFY(m_overlay->displayedModel() != vol);

		// While previewing an unautomated parameter, menu must not check Volume or show "Remove this automation"
		{
			QMenu menu;
			gui::populateInlineAutomationMenu(&menu, m_trackView);
			bool sawRemove = false;
			QAction* volAction = nullptr;
			for (QAction* act : menu.actions())
			{
				if (act->text().contains("Remove this automation")) { sawRemove = true; }
				if (act->isCheckable() && act->text().startsWith(QStringLiteral("● "))) { volAction = act; }
			}
			QVERIFY(!sawRemove);
			QVERIFY(volAction != nullptr);
			QVERIFY(!volAction->isChecked());

			// Triggering the existing Volume lane action clears preview and returns to volClip
			volAction->trigger();
			QCOMPARE(m_overlay->activeClip(), volClip);
		}

		// Preview again, then call showInlineAutomationForModel(vol) -> must also clear preview
		m_overlay->cycleDisplayedParameter(1);
		QCOMPARE(m_overlay->activeClip(), static_cast<AutomationClip*>(nullptr));
		gui::showInlineAutomationForModel(vol, m_track);
		QCOMPARE(m_overlay->activeClip(), volClip);

		// Verify single-lock applyValueHoldingFirst populates map cleanly and skips empty clips
		AutomatedValueMap valMap;
		volClip->clear();
		volClip->applyValueHoldingFirst(TimePos(0), valMap);
		QVERIFY(valMap.isEmpty());
		volClip->putValue(TimePos(TimePos::ticksPerBar()), 145.f, false, true);
		volClip->applyValueHoldingFirst(TimePos(0), valMap);
		QVERIFY(valMap.contains(vol));
		QVERIFY(std::abs(valMap[vol] - 145.f) < 0.01f);
	}

	void midiImportWithInlineAutomationMode()
	{
#ifndef LMMS_HAVE_FLUIDSYNTH
		QSKIP("MidiImport shows a blocking setup dialog when built without FluidSynth");
#else
		ConfigManager::inst()->setSF2File(m_configDir.path() + "/dummy.sf2");
		ConfigManager::inst()->setValue("ui", "abletonstyleautomation", "1");
		QCoreApplication::processEvents();
		songEditor()->setAutomationMode(true);
		QVERIFY(songEditor()->isAutomationMode());

		// Write a minimal multi-track SMF with tempo, time sig, notes, CC7, pitch bend, and a >1 bar gap
		auto chunk = [](const char tag[4], const QByteArray& payload) {
			QByteArray out(tag, 4);
			const quint32 len = static_cast<quint32>(payload.size());
			out.append(static_cast<char>((len >> 24) & 0xFF));
			out.append(static_cast<char>((len >> 16) & 0xFF));
			out.append(static_cast<char>((len >> 8) & 0xFF));
			out.append(static_cast<char>(len & 0xFF));
			out.append(payload);
			return out;
		};

		const QByteArray hdrPayload("\x00\x01\x00\x02\x01\xE0", 6); // format 1, 2 tracks, 480 ppqn
		const QByteArray t0 = QByteArray::fromHex(
			"00FF0305547261636B"
			"00FF580404021808"
			"00FF510307A120"
			"8360FF5103061A80"
			"00FF2F00");
		const QByteArray t1 = QByteArray::fromHex(
			"00FF03055069616E6F"
			"00C000"
			"00B00764"
			"00903C64"
			"8170B00750"
			"8170803C00"
			"00E00060"
			"9E00904064"
			"8360804000"
			"00FF2F00");

		const QString midiPath = m_configDir.path() + "/import_test.mid";
		{
			QFile f(midiPath);
			QVERIFY(f.open(QIODevice::WriteOnly));
			f.write(chunk("MThd", hdrPayload));
			f.write(chunk("MTrk", t0));
			f.write(chunk("MTrk", t1));
		}

		const int initialTrackViews = static_cast<int>(songEditor()->trackViews().size());
		ImportFilter::import(midiPath, Engine::getSong());
		QCoreApplication::processEvents();

		// Must have imported Tempo, TimeSig Num/Den, CC/PitchBend AutomationTracks + InstrumentTrack
		QVERIFY(static_cast<int>(songEditor()->trackViews().size()) > initialTrackViews);

		InstrumentTrack* importedInst = nullptr;
		int automationTrackCount = 0;
		for (gui::TrackView* tv : songEditor()->trackViews())
		{
			QVERIFY(tv != nullptr);
			Track* t = tv->getTrack();
			QVERIFY(t != nullptr);
			if (t == m_track) { continue; }
			if (auto* it = dynamic_cast<InstrumentTrack*>(t))
			{
				importedInst = it;
				auto* ov = tv->getTrackContentWidget()->inlineAutomationOverlay();
				QVERIFY(ov != nullptr);
				QVERIFY(ov->isVisible());
				ov->grab(); // Exercise paintEvent on freshly imported track
			}
			else if (t->type() == Track::Type::Automation)
			{
				++automationTrackCount;
				QCOMPARE(tv->getTrackContentWidget()->inlineAutomationOverlay(),
					static_cast<gui::InlineAutomationOverlay*>(nullptr));
			}
		}
		QVERIFY(importedInst != nullptr);
		QVERIFY(importedInst->numOfClips() >= 1);
		QVERIFY(automationTrackCount >= 3);

		// Add inline automation on the imported instrument track and evaluate it
		AutomationClip* inlineVol = importedInst->ensureInlineAutomation(importedInst->volumeModel());
		QVERIFY(inlineVol != nullptr);
		inlineVol->putValue(TimePos(0), 75.f, false, true);
		const AutomatedValueMap values = Engine::getSong()->automatedValuesAt(TimePos(0));
		QVERIFY(values.contains(importedInst->volumeModel()));

		// Toggle automation mode off and back on, then clean up all imported track views
		songEditor()->setAutomationMode(false);
		songEditor()->setAutomationMode(true);
		QCoreApplication::processEvents();

		const auto viewsCopy = songEditor()->trackViews();
		for (gui::TrackView* tv : viewsCopy)
		{
			if (tv && tv != m_trackView)
			{
				songEditor()->deleteTrackView(tv);
			}
		}
		QCoreApplication::processEvents();
#endif
	}

	//! The song used to keep pointers to the models it automated, including those deleted with their track
	void deleteAutomatedTrackDuringPlayback()
	{
		auto* song = Engine::getSong();
		auto* clip = m_track->ensureInlineAutomation(m_track->volumeModel());
		QVERIFY(clip);
		clip->putValue(TimePos(0), 75.f, false, true);

		const auto waitForPlayback = [song]
		{
			const int start = song->getPlayPos().getTicks();
			return QTest::qWaitFor([&] { return song->getPlayPos().getTicks() > start + 4; });
		};
		song->playSong();
		QVERIFY(waitForPlayback());
		QCOMPARE(m_track->volumeModel()->value(), 75.f);

		songEditor()->deleteTrackView(m_trackView);
		m_trackView = nullptr;
		m_track = nullptr;
		m_overlay = nullptr;
		QVERIFY(waitForPlayback());
		song->stop();
	}
};

int main(int argc, char** argv)
{
	gui::MainApplication app(argc, argv);
	InlineAutomationTest tc;
	return QTest::qExec(&tc, argc, argv);
}

#include "InlineAutomationTest.moc"
