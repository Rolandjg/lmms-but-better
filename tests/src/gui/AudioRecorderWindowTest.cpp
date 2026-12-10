/*
 * AudioRecorderWindowTest.cpp - GUI integration tests for AudioRecorderWindow & SongEditor recording
 */

#include <QtTest>
#include <cmath>
#include <memory>
#include <numbers>

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QListWidget>
#include <QPushButton>
#include <QToolButton>

#include "AudioDummy.h"
#include "AudioRecorder.h"
#include "AudioRecorderWindow.h"
#include "ConfigManager.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "MainWindow.h"
#include "NotePlayHandle.h"
#include "SampleClip.h"
#include "SampleTrack.h"
#include "SampleTrackView.h"
#include "Song.h"
#include "SongEditor.h"

using namespace lmms;

class AudioRecorderWindowTest : public QObject
{
	Q_OBJECT
	QTemporaryDir m_configDir;
	std::unique_ptr<gui::GuiApplication> m_gui;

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
	}

	void cleanupTestCase()
	{
		m_gui.reset();
	}

	void recorderWindowOpensRendersAndRecordsTake()
	{
		auto* mw = gui::getGUI()->mainWindow();
		QVERIFY(mw != nullptr);

		auto* rec = mw->audioRecorder();
		QVERIFY(rec != nullptr);
		rec->setHardwareCaptureEnabled(false);
		rec->setCountInBars(0);
		rec->setThresholdStartEnabled(false);
		rec->setRecordingsDirectory(m_configDir.path() + "/recs");

		mw->show();
		mw->toggleAudioRecorderWin();
		auto* win = mw->audioRecorderWindow();
		QVERIFY(win != nullptr);
		QVERIFY(!win->isHidden());
		QVERIFY(win->parentWidget() != nullptr && !win->parentWidget()->isHidden());
		QVERIFY(win->isVisible());

		// Render window offscreen to verify no paint crashes in LiveWaveformDisplay / StereoLevelMeterWidget
		QPixmap shot(win->size());
		win->render(&shot);
		QVERIFY(!shot.isNull());

		// Start recording from the UI button, feed audio, render live waveform, stop
		win->onRecordStopClicked();
		QCOMPARE(rec->state(), AudioRecorder::State::Recording);

		const sample_rate_t sr = rec->effectiveTargetSampleRate();
		std::vector<float> audio(4096 * 2);
		for (int i = 0; i < 4096; ++i)
		{
			const float s = 0.4f * std::sin(2.0f * std::numbers::pi_v<float> * 330.0f * i / sr);
			audio[static_cast<std::size_t>(i) * 2] = s;
			audio[static_cast<std::size_t>(i) * 2 + 1] = s;
		}
		rec->pushCapturedFrames(audio.data(), 4096, 2, sr);
		rec->processCapturedData();

		// Render both recorder window and song editor with the live-building crimson SampleClip
		win->render(&shot);
		auto* se = gui::getGUI()->songEditor();
		QPixmap seShot(se->size());
		se->render(&seShot);

		win->onRecordStopClicked();
		QCOMPARE(rec->state(), AudioRecorder::State::Idle);
		QCOMPARE(rec->takes().size(), std::size_t{1});

		auto* takesList = win->findChild<QListWidget*>();
		QVERIFY(takesList != nullptr);
		QCOMPARE(takesList->count(), 1);
	}

	void sampleTrackArmButtonSyncsWithTrack()
	{
		auto* song = Engine::getSong();
		auto* track = dynamic_cast<SampleTrack*>(Track::create(Track::Type::Sample, song));
		QVERIFY(track != nullptr);
		QVERIFY(!track->isRecordArmed());

		QCoreApplication::processEvents();
		auto* se = gui::getGUI()->songEditor()->m_editor;
		gui::SampleTrackView* targetView = nullptr;
		for (auto* tv : se->trackViews())
		{
			if (auto* stv = dynamic_cast<gui::SampleTrackView*>(tv); stv && stv->model() == track)
			{
				targetView = stv;
				break;
			}
		}
		QVERIFY(targetView != nullptr);
		auto* armBtn = targetView->findChild<QToolButton*>(QStringLiteral("sampleTrackRecordArm"));
		QVERIFY(armBtn != nullptr);
		armBtn->click();
		QVERIFY(track->isRecordArmed());
	}
};

QTEST_MAIN(AudioRecorderWindowTest)
#include "AudioRecorderWindowTest.moc"
