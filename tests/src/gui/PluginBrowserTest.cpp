/* Copyright (c) 2026 LMMS developers. SPDX-License-Identifier: GPL-2.0-or-later */
#include <QtTest>
#include <QElapsedTimer>
#include <QLineEdit>
#include <QProgressBar>
#include <QToolButton>
#include <QTreeWidget>
#include <memory>

#include "AudioDummy.h"
#include "ConfigManager.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "MainApplication.h"
#include "MainWindow.h"
#include "NotePlayHandle.h"
#include "PluginBrowser.h"
#include "SideBar.h"

using namespace lmms;

class PluginBrowserTest : public QObject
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
		m_gui->mainWindow()->resize(1280, 800);
		m_gui->mainWindow()->show();
	}

	void opensImmediatelyAndLoadsAsynchronously()
	{
		auto* sideBar = m_gui->mainWindow()->findChild<gui::SideBar*>();
		QVERIFY(sideBar);

		QToolButton* instrumentsBtn = nullptr;
		for (auto* btn : sideBar->findChildren<QToolButton*>())
		{
			if (btn->text().contains(QStringLiteral("Instrument Plugins")))
			{
				instrumentsBtn = btn;
				break;
			}
		}
		QVERIFY(instrumentsBtn);

		// Clicking the Instrument Plugins tab must open the panel immediately without blocking
		QElapsedTimer openTimer;
		openTimer.start();
		instrumentsBtn->click();
		const qint64 openMs = openTimer.elapsed();
		QVERIFY2(openMs < 500, qPrintable(QStringLiteral("Opening Instrument Plugins blocked for %1 ms").arg(openMs)));

		auto* browser = m_gui->mainWindow()->findChild<gui::PluginBrowser*>();
		QVERIFY(browser);
		QVERIFY(browser->isVisible());

		auto* progressBar = browser->findChild<QProgressBar*>();
		auto* tree = browser->findChild<QTreeWidget*>();
		auto* searchBar = browser->findChild<QLineEdit*>();
		QVERIFY(progressBar);
		QVERIFY(tree);
		QVERIFY(searchBar);

		// Wait for asynchronous discovery and UI population to finish
		QTRY_VERIFY_WITH_TIMEOUT(!progressBar->isVisible(), 30000);

		QVERIFY(tree->topLevelItemCount() >= 1);
		auto* lmmsRoot = tree->topLevelItem(0);
		QVERIFY(lmmsRoot);
		QCOMPARE(lmmsRoot->text(0), QStringLiteral("LMMS"));
		QVERIFY(!lmmsRoot->isHidden());
		QVERIFY(lmmsRoot->childCount() >= 5);

		// Verify native instruments are sorted case-insensitively and contain known instruments
		QStringList names;
		for (int i = 0; i < lmmsRoot->childCount(); ++i)
		{
			auto* item = lmmsRoot->child(i);
			auto* widget = qobject_cast<gui::PluginDescWidget*>(tree->itemWidget(item, 0));
			QVERIFY(widget);
			names << widget->name();
		}
		for (int i = 1; i < names.size(); ++i)
		{
			QVERIFY2(QString::compare(names[i - 1], names[i], Qt::CaseInsensitive) <= 0,
				qPrintable(QStringLiteral("Unsorted: '%1' before '%2'").arg(names[i - 1], names[i])));
		}
		QVERIFY(names.contains(QStringLiteral("TripleOscillator")));
		QVERIFY(names.contains(QStringLiteral("AudioFileProcessor")));

		// Verify search filtering works
		searchBar->setText(QStringLiteral("Triple"));
		emit searchBar->textEdited(QStringLiteral("Triple"));
		int visibleCount = 0;
		for (int i = 0; i < lmmsRoot->childCount(); ++i)
		{
			auto* item = lmmsRoot->child(i);
			auto* widget = qobject_cast<gui::PluginDescWidget*>(tree->itemWidget(item, 0));
			if (widget->name().contains(QStringLiteral("Triple"), Qt::CaseInsensitive))
			{
				QVERIFY(!item->isHidden());
				++visibleCount;
			}
			else
			{
				QVERIFY(item->isHidden());
			}
		}
		QVERIFY(visibleCount >= 1);

		searchBar->clear();
		emit searchBar->textEdited(QString());
		for (int i = 0; i < lmmsRoot->childCount(); ++i)
		{
			QVERIFY(!lmmsRoot->child(i)->isHidden());
		}
	}

	void destroyingMidLoadIsSafe()
	{
		// Creating and immediately destroying a PluginBrowser cancels its loader cleanly
		auto browser = std::make_unique<gui::PluginBrowser>(m_gui->mainWindow());
		browser.reset();
		QCoreApplication::processEvents();
	}

	void cleanupTestCase()
	{
		m_gui.reset();
		NotePlayHandleManager::free();
	}
};

int main(int argc, char** argv)
{
	gui::MainApplication app(argc, argv);
	PluginBrowserTest tc;
	return QTest::qExec(&tc, argc, argv);
}

#include "PluginBrowserTest.moc"
