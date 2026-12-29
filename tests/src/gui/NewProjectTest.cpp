/* Copyright (c) 2026 LMMS developers. SPDX-License-Identifier: GPL-2.0-or-later */
#include <QtTest>
#include <memory>

#include "AudioDummy.h"
#include "ConfigManager.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "MainWindow.h"
#include "PatternStore.h"
#include "PatternTrack.h"
#include "Song.h"
#include "SongEditor.h"

using namespace lmms;

class NewProjectTest : public QObject
{
	Q_OBJECT
	QTemporaryDir m_dir;
	std::unique_ptr<gui::GuiApplication> m_gui;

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
		m_gui->mainWindow()->show();
		m_gui->songEditor()->show();
		QCoreApplication::processEvents();
	}

	void cleanupTestCase() { m_gui.reset(); }

	void newProjectsBackToBack()
	{
		for (int round = 0; round < 4; ++round) { Engine::getSong()->createNewProject(); }
		QCOMPARE(Engine::patternStore()->numOfPatterns(), 1);
		QVERIFY(PatternTrack::findPatternTrack(0));
	}

	void patternsStayConsistentAcrossNewProjects()
	{
		for (int round = 0; round < 4; ++round)
		{
			Engine::getSong()->createNewProject();
			QCoreApplication::processEvents();
			const int count = Engine::patternStore()->numOfPatterns();
			QVERIFY(count > 0);
			for (int i = 0; i < count; ++i)
			{
				auto track = PatternTrack::findPatternTrack(i);
				QVERIFY(track);
				QCOMPARE(track->trackContainer(), static_cast<TrackContainer*>(Engine::getSong()));
			}
			QVERIFY(!PatternTrack::findPatternTrack(count));
			// More than one pattern, so deleting them has something to renumber
			Engine::getSong()->addPatternTrack();
			Engine::getSong()->addPatternTrack();
			QCoreApplication::processEvents();
		}
	}
};

QTEST_MAIN(NewProjectTest)
#include "NewProjectTest.moc"
