/* Copyright (c) 2026 LMMS developers. SPDX-License-Identifier: GPL-2.0-or-later */
#include <QtTest>
#include <QApplication>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QMimeData>
#include <atomic>
#include <memory>
#include <thread>

#include "AudioDummy.h"
#include "AudioEngine.h"
#include "Clipboard.h"
#include "ConfigManager.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "Instrument.h"
#include "InstrumentTrack.h"
#include "InstrumentTrackView.h"
#include "InstrumentTrackWindow.h"
#include "MainApplication.h"
#include "MainWindow.h"
#include "SampleTrackView.h"
#include "Song.h"
#include "SongEditor.h"
#include "Track.h"
#include "TrackContainerView.h"
#include "TrackLabelButton.h"

using namespace lmms;

namespace
{

QStringList* s_capturedWarnings = nullptr;
QtMessageHandler s_prevHandler = nullptr;

void captureQtMessages(QtMsgType type, const QMessageLogContext& ctx, const QString& msg)
{
	if (s_capturedWarnings && (type == QtWarningMsg || type == QtCriticalMsg))
	{
		s_capturedWarnings->append(msg);
	}
	if (s_prevHandler)
	{
		s_prevHandler(type, ctx, msg);
	}
}

std::unique_ptr<QMimeData> makeStringPairMime(const QString& key, const QString& value)
{
	auto mime = std::make_unique<QMimeData>();
	const QString payload = key + QLatin1Char(':') + value;
	mime->setData(Clipboard::mimeType(Clipboard::MimeType::StringPair), payload.toUtf8());
	return mime;
}

} // namespace

class TrackDragDropTest : public QObject
{
	Q_OBJECT
	QTemporaryDir m_configDir;
	std::unique_ptr<gui::GuiApplication> m_gui;
	gui::SongEditor* m_songEditor = nullptr;

	void resetSongTracks()
	{
		m_songEditor->clearAllTracks();
		QApplication::processEvents();
		QCOMPARE(m_songEditor->trackViews().size(), 0);
	}

	gui::InstrumentTrackView* addInstrumentTrack(const QString& pluginName)
	{
		auto* track = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, Engine::getSong()));
		if (!track) { return nullptr; }
		track->loadInstrument(pluginName);
		auto* tv = dynamic_cast<gui::InstrumentTrackView*>(m_songEditor->createTrackView(track));
		QApplication::processEvents();
		return tv;
	}

	void ensureLaidOut()
	{
		m_songEditor->resize(800, 400);
		m_songEditor->show();
		m_songEditor->grab();
		QApplication::processEvents();
	}

	bool performSongDrop(const QPoint& pos, const QMimeData* mime)
	{
		const auto actions = Qt::CopyAction | Qt::MoveAction;
		QDragEnterEvent enter(pos, actions, mime, Qt::LeftButton, Qt::NoModifier);
		QApplication::sendEvent(m_songEditor, &enter);
		if (!enter.isAccepted()) { return false; }

		QDropEvent drop(pos, actions, mime, Qt::LeftButton, Qt::NoModifier);
		QApplication::sendEvent(m_songEditor, &drop);
		QApplication::processEvents();
		return drop.isAccepted();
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
		m_songEditor = gui::getGUI()->songEditor()->m_editor;
		QVERIFY(m_songEditor);
	}

	void replaceInstrumentSafeUnderLatencyPollingAndNoMaxSizeWarning()
	{
		resetSongTracks();
		auto* tv = addInstrumentTrack("tripleoscillator");
		QVERIFY(tv);
		auto* track = tv->model();
		QVERIFY(track);
		QVERIFY(tv->getInstrumentTrackWindow());

		QStringList warnings;
		s_capturedWarnings = &warnings;
		s_prevHandler = qInstallMessageHandler(captureQtMessages);

		// Simulate the audio thread continuously querying source latency while
		// instruments are repeatedly swapped on the GUI thread.
		std::atomic<bool> stop{false};
		std::thread poller([&]()
		{
			while (!stop.load(std::memory_order_relaxed))
			{
				Engine::audioEngine()->requestChangeInModel();
				(void)track->audioBusHandle()->latency();
				Engine::audioEngine()->doneChangeInModel();
			}
		});

		const QStringList plugins = {
			QStringLiteral("vst3instrument"),
			QStringLiteral("tripleoscillator"),
			QStringLiteral("kicker"),
			QStringLiteral("vst3instrument"),
			QStringLiteral("bitinvader"),
		};
		for (int round = 0; round < 3; ++round)
		{
			for (const QString& plugin : plugins)
			{
				Instrument* inst = track->loadInstrument(plugin);
				QVERIFY(inst);
				QApplication::processEvents();
			}
		}

		stop.store(true, std::memory_order_relaxed);
		poller.join();

		qInstallMessageHandler(s_prevHandler);
		s_capturedWarnings = nullptr;

		for (const QString& w : warnings)
		{
			QVERIFY2(!w.contains(QStringLiteral("QWidget::setMaximumSize")), qPrintable(w));
		}
	}

	void dropZonesOnInstrumentTrackAndVisualOverlay()
	{
		resetSongTracks();
		auto* tv0 = addInstrumentTrack("tripleoscillator");
		auto* tv1 = addInstrumentTrack("kicker");
		QVERIFY(tv0 && tv1);
		ensureLaidOut();

		auto mime = makeStringPairMime("instrument", "bitinvader");
		const auto actions = Qt::CopyAction | Qt::MoveAction;

		// TrackLabelButton and InstrumentTrackView ignore instrument drags so Qt
		// propagates them straight up to TrackContainerView (m_songEditor).
		{
			const QPoint labelCenterLocal = tv0->trackLabelButton()->rect().center();
			QDragEnterEvent labelEnter(labelCenterLocal, actions, mime.get(), Qt::LeftButton, Qt::NoModifier);
			QApplication::sendEvent(tv0->trackLabelButton(), &labelEnter);
			QVERIFY(labelEnter.isAccepted());
			QCOMPARE(m_songEditor->dropTarget().mode, gui::TrackContainerView::DropTarget::Mode::Replace);
			QCOMPARE(m_songEditor->dropTarget().replaceTrackView, tv0);
			QVERIFY(m_songEditor->isDropIndicatorVisible());

			QDragLeaveEvent resetLeave;
			QApplication::sendEvent(m_songEditor, &resetLeave);
			QVERIFY(!m_songEditor->isDropIndicatorVisible());
		}

		// Top edge of track 0 -> Insert at index 0 (CopyAction / '+' cursor)
		const QPoint topEdgePos = tv0->mapTo(m_songEditor, QPoint(20, 2));
		QDragEnterEvent enter(topEdgePos, actions, mime.get(), Qt::LeftButton, Qt::NoModifier);
		QApplication::sendEvent(m_songEditor, &enter);
		QVERIFY(enter.isAccepted());
		QCOMPARE(enter.dropAction(), Qt::CopyAction);
		QCOMPARE(m_songEditor->dropTarget().mode, gui::TrackContainerView::DropTarget::Mode::Insert);
		QCOMPARE(m_songEditor->dropTarget().insertIndex, 0);
		QVERIFY(m_songEditor->isDropIndicatorVisible());

		// Center of track 0's TrackLabelButton -> Replace track 0 (MoveAction / no '+' cursor)
		const QPoint labelCenter = tv0->trackLabelButton()->mapTo(m_songEditor, tv0->trackLabelButton()->rect().center());
		QDragMoveEvent moveReplace(labelCenter, actions, mime.get(), Qt::LeftButton, Qt::NoModifier);
		QApplication::sendEvent(m_songEditor, &moveReplace);
		QVERIFY(moveReplace.isAccepted());
		QCOMPARE(moveReplace.dropAction(), Qt::MoveAction);
		QCOMPARE(m_songEditor->dropTarget().mode, gui::TrackContainerView::DropTarget::Mode::Replace);
		QCOMPARE(m_songEditor->dropTarget().replaceTrackView, tv0);
		QVERIFY(m_songEditor->isDropIndicatorVisible());

		// Bottom edge of track 0 -> Insert at index 1 (between track 0 and track 1)
		const QPoint bottomEdgePos = tv0->mapTo(m_songEditor, QPoint(20, tv0->height() - 2));
		QDragMoveEvent moveBelow(bottomEdgePos, actions, mime.get(), Qt::LeftButton, Qt::NoModifier);
		QApplication::sendEvent(m_songEditor, &moveBelow);
		QVERIFY(moveBelow.isAccepted());
		QCOMPARE(moveBelow.dropAction(), Qt::CopyAction);
		QCOMPARE(m_songEditor->dropTarget().mode, gui::TrackContainerView::DropTarget::Mode::Insert);
		QCOMPARE(m_songEditor->dropTarget().insertIndex, 1);

		// Empty space below all tracks -> Insert at end (index 2)
		const QPoint belowAll = tv1->mapTo(m_songEditor, QPoint(20, tv1->height() + 40));
		QDragMoveEvent moveEnd(belowAll, actions, mime.get(), Qt::LeftButton, Qt::NoModifier);
		QApplication::sendEvent(m_songEditor, &moveEnd);
		QVERIFY(moveEnd.isAccepted());
		QCOMPARE(m_songEditor->dropTarget().mode, gui::TrackContainerView::DropTarget::Mode::Insert);
		QCOMPARE(m_songEditor->dropTarget().insertIndex, 2);

		// Drag leave hides the overlay and clears the target
		QDragLeaveEvent leave;
		QApplication::sendEvent(m_songEditor, &leave);
		QCOMPARE(m_songEditor->dropTarget().mode, gui::TrackContainerView::DropTarget::Mode::None);
		QVERIFY(!m_songEditor->isDropIndicatorVisible());
	}

	void dropReplaceOnLabelButtonReplacesTrackAndOpensWindow()
	{
		resetSongTracks();
		auto* tv0 = addInstrumentTrack("tripleoscillator");
		auto* tv1 = addInstrumentTrack("kicker");
		QVERIFY(tv0 && tv1);
		ensureLaidOut();

		QCOMPARE(tv0->model()->instrumentName(), QStringLiteral("TripleOscillator"));
		QVERIFY(!tv0->trackLabelButton()->isChecked());

		auto mime = makeStringPairMime("instrument", "bitinvader");
		Engine::setDndPluginKey(nullptr);
		const QPoint labelCenter = tv0->trackLabelButton()->mapTo(m_songEditor, tv0->trackLabelButton()->rect().center());
		QVERIFY(performSongDrop(labelCenter, mime.get()));

		QCOMPARE(m_songEditor->trackViews().size(), 2);
		QCOMPARE(m_songEditor->trackViews()[0], tv0);
		QCOMPARE(tv0->model()->instrument()->nodeName(), QStringLiteral("bitinvader"));
		QVERIFY(tv0->trackLabelButton()->isChecked());
		QVERIFY(!m_songEditor->isDropIndicatorVisible());
	}

	void dropInsertAboveAndBelowPlacesTrackAtExactIndex()
	{
		resetSongTracks();
		auto* tv0 = addInstrumentTrack("tripleoscillator");
		auto* tv1 = addInstrumentTrack("kicker");
		QVERIFY(tv0 && tv1);
		ensureLaidOut();

		// Insert above track 0
		{
			auto mime = makeStringPairMime("instrument", "bitinvader");
			Engine::setDndPluginKey(nullptr);
			const QPoint topEdgePos = tv0->mapTo(m_songEditor, QPoint(20, 2));
			QVERIFY(performSongDrop(topEdgePos, mime.get()));
			QCOMPARE(m_songEditor->trackViews().size(), 3);
			auto* inserted = dynamic_cast<gui::InstrumentTrackView*>(m_songEditor->trackViews()[0]);
			QVERIFY(inserted);
			QCOMPARE(inserted->model()->instrument()->nodeName(), QStringLiteral("bitinvader"));
			QCOMPARE(m_songEditor->trackViews()[1], tv0);
			QCOMPARE(tv0->model()->instrument()->nodeName(), QStringLiteral("tripleoscillator"));
			QCOMPARE(m_songEditor->trackViews()[2], tv1);
		}

		ensureLaidOut();

		// Insert right below track 0 (which is now at index 1 -> inserted at index 2)
		{
			auto mime = makeStringPairMime("instrument", "vst3instrument");
			Engine::setDndPluginKey(nullptr);
			const QPoint bottomEdgePos = tv0->mapTo(m_songEditor, QPoint(20, tv0->height() - 2));
			QVERIFY(performSongDrop(bottomEdgePos, mime.get()));
			QCOMPARE(m_songEditor->trackViews().size(), 4);
			QCOMPARE(m_songEditor->trackViews()[1], tv0);
			auto* inserted = dynamic_cast<gui::InstrumentTrackView*>(m_songEditor->trackViews()[2]);
			QVERIFY(inserted);
			QCOMPARE(inserted->model()->instrument()->nodeName(), QStringLiteral("vst3instrument"));
			QCOMPARE(m_songEditor->trackViews()[3], tv1);
		}
	}

	void dropInstrumentOverSampleTrackInsertsInsteadOfReplacing()
	{
		resetSongTracks();
		auto* sampleTrack = Track::create(Track::Type::Sample, Engine::getSong());
		QVERIFY(sampleTrack);
		auto* stv = dynamic_cast<gui::SampleTrackView*>(m_songEditor->createTrackView(sampleTrack));
		QVERIFY(stv);
		ensureLaidOut();

		// Instrument drags over SampleTrackView must insert above/below, never replace
		auto instMime = makeStringPairMime("instrument", "kicker");
		const auto actions = Qt::CopyAction | Qt::MoveAction;

		const QPoint upperHalf = stv->mapTo(m_songEditor, QPoint(20, stv->height() / 4));
		QDragEnterEvent enterUpper(upperHalf, actions, instMime.get(), Qt::LeftButton, Qt::NoModifier);
		QApplication::sendEvent(m_songEditor, &enterUpper);
		QVERIFY(enterUpper.isAccepted());
		QCOMPARE(m_songEditor->dropTarget().mode, gui::TrackContainerView::DropTarget::Mode::Insert);
		QCOMPARE(m_songEditor->dropTarget().insertIndex, 0);

		const QPoint lowerHalf = stv->mapTo(m_songEditor, QPoint(20, (stv->height() * 3) / 4));
		QDragMoveEvent moveLower(lowerHalf, actions, instMime.get(), Qt::LeftButton, Qt::NoModifier);
		QApplication::sendEvent(m_songEditor, &moveLower);
		QVERIFY(moveLower.isAccepted());
		QCOMPARE(m_songEditor->dropTarget().mode, gui::TrackContainerView::DropTarget::Mode::Insert);
		QCOMPARE(m_songEditor->dropTarget().insertIndex, 1);

		// Sample files are still accepted directly by SampleTrackView
		auto sampleMime = makeStringPairMime("samplefile", "/tmp/example.wav");
		QDragEnterEvent sampleEnter(QPoint(20, stv->height() / 2), actions, sampleMime.get(), Qt::LeftButton, Qt::NoModifier);
		QApplication::sendEvent(stv, &sampleEnter);
		QVERIFY(sampleEnter.isAccepted());
	}

	void cleanupTestCase()
	{
		resetSongTracks();
		m_gui->mainWindow()->deleteLater();
		QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
		m_gui.reset();
		NotePlayHandleManager::free();
	}
};

int main(int argc, char** argv)
{
	gui::MainApplication app{argc, argv};
	TrackDragDropTest test;
	return QTest::qExec(&test, argc, argv);
}
#include "TrackDragDropTest.moc"
