/* Copyright (c) 2026 LMMS developers. SPDX-License-Identifier: GPL-2.0-or-later */
#include <QtTest>
#include <memory>

#include <QApplication>
#include <QDir>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QTimer>

#include "AudioBusHandle.h"
#include "AudioDummy.h"
#include "AutomationClip.h"
#include "AutomationTrack.h"
#include "ConfigManager.h"
#include "Effect.h"
#include "EffectChain.h"
#include "EffectControls.h"
#include "EffectSelectDialog.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "InstrumentTrack.h"
#include "InstrumentTrackView.h"
#include "MainWindow.h"
#include "MidiClip.h"
#include "MidiClipView.h"
#include "SampleTrack.h"
#include "Song.h"
#include "SongEditor.h"
#include "TrackContentWidget.h"
#include "TrackOperationsWidget.h"
#include "TrackQuickActions.h"
#include "TrackView.h"

using namespace lmms;

class TrackQuickActionsTest : public QObject
{
	Q_OBJECT
	QTemporaryDir m_configDir;
	std::unique_ptr<gui::GuiApplication> m_gui;

	gui::TrackView* viewOf(Track* track)
	{
		for (auto* view : m_gui->songEditor()->m_editor->trackViews())
		{
			if (view->getTrack() == track) { return view; }
		}
		return nullptr;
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
	}

	void collectTrackParametersIncludesInstrumentTrackAndEffects()
	{
		auto* song = Engine::getSong();
		song->createEmptyProject();

		auto* track = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, song));
		QVERIFY(track);
		track->setName("Lead");
		track->loadInstrument("tripleoscillator");
		QCoreApplication::sendPostedEvents();

		auto* tv = viewOf(track);
		QVERIFY(tv);

		// Add an LMMS effect so we verify effect controls show up in the automation picker too
		const auto effects = gui::collectAvailableEffects();
		auto it = std::find_if(effects.begin(), effects.end(), [](const gui::QuickEffectEntry& e) {
			return e.type == QLatin1String("LMMS") && e.name.contains("Amplifier", Qt::CaseInsensitive);
		});
		QVERIFY(it != effects.end());
		Effect* fx = gui::addEffectKeyToTrack(tv, it->key);
		QVERIFY(fx);

		const auto params = gui::collectTrackAutomatableParameters(track);
		QVERIFY(!params.empty());

		auto hasModel = [&](const AutomatableModel* target) {
			return std::any_of(params.begin(), params.end(), [&](const gui::AutomatableParamEntry& e) {
				return e.model == target;
			});
		};
		auto hasCategory = [&](const QString& cat) {
			return std::any_of(params.begin(), params.end(), [&](const gui::AutomatableParamEntry& e) {
				return e.category.compare(cat, Qt::CaseInsensitive) == 0;
			});
		};

		QVERIFY(hasModel(track->volumeModel()));
		QVERIFY(hasModel(track->panningModel()));
		QVERIFY(hasModel(track->pitchModel()));
		QVERIFY(hasCategory("Instrument"));
		QVERIFY(hasCategory("Track"));
		QVERIFY(hasCategory("Effects"));

		// Verify dialog filtering & selection
		gui::TrackAutomationDialog dialog(track);
		QVERIFY(dialog.visibleCount() >= static_cast<int>(params.size()));
		dialog.setCategoryFilter("Track");
		dialog.setQuery("volume");
		QVERIFY(dialog.visibleCount() >= 1);
		dialog.acceptRow(0);
		QVERIFY(dialog.selectedModel() != nullptr);
	}

	void createAutomationTrackBelowTrackAndAlignedWithMidiClip()
	{
		auto* song = Engine::getSong();
		song->createEmptyProject();

		auto* synth = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, song));
		auto* drums = dynamic_cast<SampleTrack*>(Track::create(Track::Type::Sample, song));
		QVERIFY(synth && drums);
		synth->setName("Bass");
		drums->setName("Drums");

		auto* midiClip = dynamic_cast<MidiClip*>(synth->createClip(TimePos(3, 0)));
		QVERIFY(midiClip);
		midiClip->setAutoResize(false);
		midiClip->changeLength(TimePos(5, 0));
		QCoreApplication::sendPostedEvents();

		auto* synthView = viewOf(synth);
		auto* drumsView = viewOf(drums);
		QVERIFY(synthView && drumsView);

		// 1. Add automation track aligned with the MIDI clip
		AutomationTrack* autoTrack = gui::createAutomationTrackForModel(synthView, synth->volumeModel(), midiClip);
		QVERIFY(autoTrack);
		auto* autoView = viewOf(autoTrack);
		QVERIFY(autoView);

		const auto& views = m_gui->songEditor()->m_editor->trackViews();
		const int synthIdx = views.indexOf(synthView);
		const int autoIdx = views.indexOf(autoView);
		const int drumsIdx = views.indexOf(drumsView);
		QCOMPARE(autoIdx, synthIdx + 1);
		QVERIFY(autoIdx < drumsIdx);

		QCOMPARE(autoTrack->numOfClips(), 1);
		auto* autoClip = dynamic_cast<AutomationClip*>(autoTrack->getClip(0));
		QVERIFY(autoClip);
		QCOMPARE(autoClip->startPosition(), TimePos(3, 0));
		QCOMPARE(autoClip->length(), TimePos(5, 0));
		QVERIFY(std::find(autoClip->objects().begin(), autoClip->objects().end(), synth->volumeModel())
			!= autoClip->objects().end());

		// 2. Add automation track directly from track (without specific clip)
		AutomationTrack* autoTrack2 = gui::createAutomationTrackForModel(synthView, synth->panningModel(), nullptr);
		QVERIFY(autoTrack2);
		auto* autoView2 = viewOf(autoTrack2);
		QVERIFY(autoView2);
		QCOMPARE(m_gui->songEditor()->m_editor->trackViews().indexOf(autoView2), synthIdx + 1);
		QCOMPARE(autoTrack2->numOfClips(), 1);
		auto* autoClip2 = dynamic_cast<AutomationClip*>(autoTrack2->getClip(0));
		QVERIFY(autoClip2);
		QVERIFY(std::find(autoClip2->objects().begin(), autoClip2->objects().end(), synth->panningModel())
			!= autoClip2->objects().end());
		// Spans the track's existing clip range [bar 3, bar 8)
		QCOMPARE(autoClip2->startPosition(), TimePos(3, 0));
		QCOMPARE(autoClip2->length(), TimePos(5, 0));
	}

	void gearMenuAndMidiClipMenuExposeQuickActions()
	{
		auto* song = Engine::getSong();
		song->createEmptyProject();

		auto* synth = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, song));
		QVERIFY(synth);
		auto* midiClip = dynamic_cast<MidiClip*>(synth->createClip(TimePos(0)));
		QVERIFY(midiClip);
		QCoreApplication::sendPostedEvents();

		auto* synthView = viewOf(synth);
		QVERIFY(synthView);

		// Check track gear menu
		QMenu* gearMenu = synthView->getTrackOperationsWidget()->getTrackOpsMenu();
		QVERIFY(gearMenu);
		emit gearMenu->aboutToShow();

		bool foundAddAuto = false;
		QMenu* foundAddEffectMenu = nullptr;
		for (QAction* act : gearMenu->actions())
		{
			if (act->text().contains("Add automation track", Qt::CaseInsensitive))
			{
				foundAddAuto = true;
			}
			if (act->menu() && act->text().contains("Add effect", Qt::CaseInsensitive))
			{
				foundAddEffectMenu = act->menu();
			}
		}
		QVERIFY(foundAddAuto);
		QVERIFY(foundAddEffectMenu != nullptr);

		auto hasSubAction = [&](const QString& needle) {
			for (QAction* act : foundAddEffectMenu->actions())
			{
				if (act->text().contains(needle, Qt::CaseInsensitive)) { return true; }
			}
			return false;
		};
		QVERIFY(hasSubAction("All effects"));
		QVERIFY(hasSubAction("LMMS"));
		QVERIFY(hasSubAction("LV2"));
		QVERIFY(hasSubAction("VST3"));

		// Check MIDI strip context menu via real QContextMenuEvent
		auto* clipView = synthView->getTrackContentWidget()->findChild<gui::MidiClipView*>();
		QVERIFY(clipView);
		bool foundClipAddAuto = false;
		QTimer menuWatcher;
		menuWatcher.setInterval(15);
		connect(&menuWatcher, &QTimer::timeout, this, [&] {
			if (auto* popup = qobject_cast<QMenu*>(QApplication::activePopupWidget()))
			{
				for (QAction* act : popup->actions())
				{
					if (act->text().contains("Add automation track", Qt::CaseInsensitive))
					{
						foundClipAddAuto = true;
						break;
					}
				}
				popup->close();
				menuWatcher.stop();
			}
		});
		menuWatcher.start();
		QContextMenuEvent ctxEv(QContextMenuEvent::Mouse, clipView->rect().center(),
			clipView->mapToGlobal(clipView->rect().center()));
		QCoreApplication::sendEvent(clipView, &ctxEv);
		QVERIFY(foundClipAddAuto);
	}

	void quickEffectDialogFiltersAndOpensGuiImmediately()
	{
		auto* song = Engine::getSong();
		song->createEmptyProject();

		auto* synth = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, song));
		QVERIFY(synth);
		QCoreApplication::sendPostedEvents();

		auto* synthView = viewOf(synth);
		QVERIFY(synthView);

		gui::EffectSelectDialog dialog(synthView->window(), QStringLiteral("LMMS"));
		QCOMPARE(dialog.activeTypeFilter(), QStringLiteral("LMMS"));
		QVERIFY(dialog.visibleCount() > 0);
		for (int i = 0; i < dialog.visibleCount(); ++i)
		{
			QCOMPARE(dialog.visibleType(i), QStringLiteral("LMMS"));
		}

		dialog.setQuery("amplifier");
		QVERIFY(dialog.visibleCount() >= 1);
		dialog.acceptRow(0);
		QVERIFY(dialog.hasSelection());

		Effect* fx = gui::addEffectKeyToTrack(synthView, dialog.selectedKey());
		QVERIFY(fx);
		QCoreApplication::processEvents();
		QCOMPARE(synth->audioBusHandle()->effects()->effects().size(), std::size_t{1});
		QVERIFY(fx->controls()->isViewVisible());
	}

	void doubleClickGearOpensQuickEffectDialog()
	{
		auto* song = Engine::getSong();
		song->createEmptyProject();

		auto* synth = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, song));
		QVERIFY(synth);
		QCoreApplication::sendPostedEvents();

		auto* synthView = viewOf(synth);
		QVERIFY(synthView);
		QPushButton* gearBtn = synthView->getTrackOperationsWidget()->getTrackOpsButton();
		QVERIFY(gearBtn);

		bool openedEffectDialog = false;
		QTimer closeWatcher;
		closeWatcher.setInterval(20);
		connect(&closeWatcher, &QTimer::timeout, this, [&] {
			for (QWidget* w : QApplication::topLevelWidgets())
			{
				if (auto* dlg = qobject_cast<gui::EffectSelectDialog*>(w); dlg && dlg->isVisible())
				{
					openedEffectDialog = true;
					dlg->reject();
					closeWatcher.stop();
				}
			}
		});
		closeWatcher.start();

		// Trigger double-click via real click-1 (opens menu) + click-2 on menu over gear button
		gearBtn->click();
		QMenu* gearMenu = synthView->getTrackOperationsWidget()->getTrackOpsMenu();
		QVERIFY(gearMenu && gearMenu->isVisible());

		const QPoint globalCenter = gearBtn->mapToGlobal(gearBtn->rect().center());
		QMouseEvent secondPress(QEvent::MouseButtonPress, gearMenu->mapFromGlobal(globalCenter),
			globalCenter, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
		QCoreApplication::sendEvent(gearMenu, &secondPress);

		QTRY_VERIFY_WITH_TIMEOUT(openedEffectDialog, 2000);
		QVERIFY(!gearMenu->isVisible());
	}

	void interruptedClipDragDoesNotLeakJournallingState()
	{
		auto* song = Engine::getSong();
		song->createEmptyProject();

		auto* synth = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, song));
		QVERIFY(synth);
		auto* midiClip = dynamic_cast<MidiClip*>(synth->createClip(TimePos(0)));
		QVERIFY(midiClip);
		midiClip->setAutoResize(false);
		midiClip->changeLength(TimePos(4, 0));
		QCoreApplication::sendPostedEvents();

		auto* synthView = viewOf(synth);
		QVERIFY(synthView);
		auto* clipView = synthView->getTrackContentWidget()->findChild<gui::MidiClipView*>();
		QVERIFY(clipView);
		QVERIFY(midiClip->isJournalling());

		// Simulate starting a Move drag whose mouseReleaseEvent is lost (e.g. window switch),
		// then clicking again in Knife (Split) mode and releasing.
		const QPoint center = clipView->rect().center();
		QMouseEvent press1(QEvent::MouseButtonPress, center, clipView->mapToGlobal(center),
			Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
		QCoreApplication::sendEvent(clipView, &press1);
		QVERIFY(!midiClip->isJournalling());

		m_gui->songEditor()->m_editor->setEditMode(gui::SongEditor::EditMode::Knife);
		QMouseEvent press2(QEvent::MouseButtonPress, center, clipView->mapToGlobal(center),
			Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
		QCoreApplication::sendEvent(clipView, &press2);
		QVERIFY(midiClip->isJournalling());

		m_gui->songEditor()->m_editor->setEditMode(gui::SongEditor::EditMode::Draw);
	}

	void removeButtonAndDropdownMenuBehavior()
	{
		auto* song = Engine::getSong();
		song->createEmptyProject();
		ConfigManager::inst()->setValue("ui", "trackdeletionwarning", "1");

		auto* synth1 = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, song));
		auto* synth2 = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, song));
		auto* synth3 = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, song));
		QVERIFY(synth1 && synth2 && synth3);
		synth1->setName("Track One");
		synth2->setName("Track Two");
		synth3->setName("Track Three");
		QCoreApplication::processEvents();

		auto* tv1 = viewOf(synth1);
		auto* tv2 = viewOf(synth2);
		auto* tv3 = viewOf(synth3);
		QVERIFY(tv1 && tv2 && tv3);

		auto* ops1 = tv1->getTrackOperationsWidget();
		QPushButton* removeBtn1 = ops1->getRemoveTrackButton();
		QPushButton* menuBtn1 = ops1->getTrackOpsButton();
		QVERIFY(removeBtn1 && menuBtn1);
		QCOMPARE(removeBtn1->objectName(), QStringLiteral("btn-track-remove"));
		QCOMPARE(menuBtn1->objectName(), QStringLiteral("btn-track-menu"));
		QVERIFY(removeBtn1->geometry().left() < menuBtn1->geometry().left());

		// Dropdown menu holds all original gear-menu actions
		QMenu* opsMenu = ops1->getTrackOpsMenu();
		QVERIFY(opsMenu);
		emit opsMenu->aboutToShow();
		auto hasAction = [&](const QString& needle) {
			for (QAction* act : opsMenu->actions())
			{
				if (act->text().contains(needle, Qt::CaseInsensitive)) { return true; }
			}
			return false;
		};
		QVERIFY(hasAction("Clone this track"));
		QVERIFY(hasAction("Remove this track"));
		QVERIFY(hasAction("Clear this track"));
		QVERIFY(hasAction("Track color"));

		// 1. Shift+press on X then release outside must NOT delete or poison next normal click
		QTest::mousePress(removeBtn1, Qt::LeftButton, Qt::ShiftModifier, removeBtn1->rect().center());
		QTest::mouseRelease(removeBtn1, Qt::LeftButton, Qt::ShiftModifier, QPoint(-20, -20));
		QCoreApplication::processEvents();
		QVERIFY(viewOf(synth1) != nullptr);

		// 2. Normal click on X shows confirmation dialog; Cancel keeps the track
		bool sawConfirmCancel = false;
		QTimer cancelWatcher;
		cancelWatcher.setInterval(15);
		connect(&cancelWatcher, &QTimer::timeout, this, [&] {
			for (QWidget* w : QApplication::topLevelWidgets())
			{
				if (auto* mb = qobject_cast<QMessageBox*>(w); mb && mb->isVisible())
				{
					sawConfirmCancel = true;
					mb->done(QMessageBox::Cancel);
					cancelWatcher.stop();
				}
			}
		});
		cancelWatcher.start();
		QTest::mouseClick(removeBtn1, Qt::LeftButton, Qt::NoModifier);
		QCoreApplication::processEvents();
		QVERIFY(sawConfirmCancel);
		QVERIFY(viewOf(synth1) != nullptr);

		// 3. Normal click on X with OK deletes the track
		bool sawConfirmOk = false;
		QTimer okWatcher;
		okWatcher.setInterval(15);
		connect(&okWatcher, &QTimer::timeout, this, [&] {
			for (QWidget* w : QApplication::topLevelWidgets())
			{
				if (auto* mb = qobject_cast<QMessageBox*>(w); mb && mb->isVisible())
				{
					sawConfirmOk = true;
					mb->done(QMessageBox::Ok);
					okWatcher.stop();
				}
			}
		});
		okWatcher.start();
		QTest::mouseClick(removeBtn1, Qt::LeftButton, Qt::NoModifier);
		QTRY_VERIFY_WITH_TIMEOUT(viewOf(synth1) == nullptr, 2000);
		QVERIFY(sawConfirmOk);

		// 4. Shift+click on X deletes immediately without showing confirmation dialog
		bool sawUnexpectedConfirm = false;
		QTimer unexpectedWatcher;
		unexpectedWatcher.setInterval(10);
		connect(&unexpectedWatcher, &QTimer::timeout, this, [&] {
			for (QWidget* w : QApplication::topLevelWidgets())
			{
				if (auto* mb = qobject_cast<QMessageBox*>(w); mb && mb->isVisible())
				{
					sawUnexpectedConfirm = true;
					mb->done(QMessageBox::Cancel);
					unexpectedWatcher.stop();
				}
			}
		});
		unexpectedWatcher.start();

		QPushButton* removeBtn2 = tv2->getTrackOperationsWidget()->getRemoveTrackButton();
		QTest::mouseClick(removeBtn2, Qt::LeftButton, Qt::ShiftModifier);
		QTRY_VERIFY_WITH_TIMEOUT(viewOf(synth2) == nullptr, 2000);
		unexpectedWatcher.stop();
		QVERIFY(!sawUnexpectedConfirm);

		// 5. Rapid double Shift+click on X before queued deletion executes must not crash / double-delete
		QPushButton* removeBtn3 = tv3->getTrackOperationsWidget()->getRemoveTrackButton();
		QTest::mouseClick(removeBtn3, Qt::LeftButton, Qt::ShiftModifier);
		QTest::mouseClick(removeBtn3, Qt::LeftButton, Qt::ShiftModifier);
		QTRY_VERIFY_WITH_TIMEOUT(viewOf(synth3) == nullptr, 2000);
	}

	void captureTrackOpsScreenshots()
	{
		const QString dir = qEnvironmentVariable("TRACK_OPS_SNAPSHOT_DIR");
		if (dir.isEmpty()) { return; }
		QDir().mkpath(dir);

		auto* song = Engine::getSong();
		song->createEmptyProject();
		ConfigManager::inst()->setValue("ui", "trackdeletionwarning", "1");

		auto* lead = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, song));
		auto* bass = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, song));
		auto* sample = dynamic_cast<SampleTrack*>(Track::create(Track::Type::Sample, song));
		auto* pattern = Track::create(Track::Type::Pattern, song);
		auto* automation = Track::create(Track::Type::Automation, song);
		QVERIFY(lead && bass && sample && pattern && automation);

		lead->setName("Lead Synth");
		lead->setColor(QColor(0x4c, 0x9b, 0xf5));
		lead->createClip(TimePos(0, 0))->changeLength(TimePos(2, 0));
		lead->createClip(TimePos(2, 0))->changeLength(TimePos(2, 0));

		bass->setName("Sub Bass");
		bass->setColor(QColor(0x3f, 0xbf, 0x8f));
		bass->createClip(TimePos(0, 0))->changeLength(TimePos(4, 0));

		sample->setName("Drum Loop");
		sample->setColor(QColor(0xe5, 0x8b, 0x3b));

		pattern->setName("Beat Pattern");
		pattern->setColor(QColor(0x9b, 0x6b, 0xf2));
		pattern->createClip(TimePos(0, 0))->changeLength(TimePos(4, 0));

		automation->setName("Filter Automation");
		automation->setColor(QColor(0xe0, 0x54, 0x4e));
		automation->createClip(TimePos(0, 0))->changeLength(TimePos(4, 0));

		m_gui->mainWindow()->resize(1200, 720);
		auto* editorWin = m_gui->songEditor();
		if (auto* subWin = editorWin->parentWidget()) { subWin->resize(960, 560); }
		editorWin->resize(960, 540);
		editorWin->show();
		for (int i = 0; i < 6; ++i) { QCoreApplication::processEvents(); }

		QPixmap overview = editorWin->grab();
		QVERIFY(overview.save(dir + "/tracks_overview.png"));

		// Open the dropdown menu on the first track and composite it over the Song Editor
		auto* leadView = viewOf(lead);
		QVERIFY(leadView);
		QPushButton* menuBtn = leadView->getTrackOperationsWidget()->getTrackOpsButton();
		QVERIFY(menuBtn);
		menuBtn->click();
		QMenu* menu = leadView->getTrackOperationsWidget()->getTrackOpsMenu();
		QVERIFY(menu && menu->isVisible());
		menu->resize(menu->sizeHint());
		for (int i = 0; i < 4; ++i) { QCoreApplication::processEvents(); }

		QPixmap withMenu = editorWin->grab();
		QPixmap menuShot = menu->grab();
		menuShot.setDevicePixelRatio(withMenu.devicePixelRatio());
		{
			QPainter p(&withMenu);
			const QPoint popupPos = editorWin->mapFromGlobal(menuBtn->mapToGlobal(QPoint(0, menuBtn->height())));
			p.drawPixmap(popupPos, menuShot);
		}
		menu->close();
		QVERIFY(withMenu.save(dir + "/tracks_dropdown_open.png"));
	}
};

QTEST_MAIN(TrackQuickActionsTest)
#include "TrackQuickActionsTest.moc"
