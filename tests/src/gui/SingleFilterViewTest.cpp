/* Copyright (c) 2026 LMMS developers. SPDX-License-Identifier: GPL-2.0-or-later */
#include <QtTest>
#include <QDomDocument>
#include <cmath>
#include <memory>

#define protected public
#include "Effect.h"
#undef protected

#include "AudioDummy.h"
#include "AudioEngine.h"
#include "ConfigManager.h"
#include "EffectControlDialog.h"
#include "EffectControls.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "MainApplication.h"
#include "NotePlayHandle.h"
#include "SampleFrame.h"

using namespace lmms;

class SingleFilterViewTest : public QObject
{
	Q_OBJECT
	QTemporaryDir m_configDir;
	std::unique_ptr<gui::GuiApplication> m_gui;
	std::unique_ptr<Model> m_parent;
	Effect* m_effect = nullptr;
	gui::EffectControlDialog* m_dialog = nullptr;
	QWidget* m_display = nullptr;

	QDomElement state()
	{
		static QDomDocument doc;
		auto parent = doc.createElement("parent");
		return m_effect->controls()->saveState(doc, parent);
	}

	double param(const QString& name)
	{
		const auto element = state();
		const auto child = element.firstChildElement(name);
		return (child.isNull() ? element.attribute(name) : child.attribute("value")).toDouble();
	}

	void setParam(const QString& name, const QString& value)
	{
		auto element = state();
		auto child = element.firstChildElement(name);
		if (!child.isNull()) { child.setAttribute("value", value); }
		else { element.setAttribute(name, value); }
		m_effect->controls()->restoreState(element);
		QApplication::processEvents();
	}

	void sendMouse(QWidget* w, QEvent::Type type, QPoint pos, Qt::MouseButtons buttons, Qt::MouseButton button = Qt::LeftButton)
	{
		QMouseEvent event(type, pos, w->mapToGlobal(pos), button, buttons, Qt::NoModifier);
		QApplication::sendEvent(w, &event);
	}

	void drag(QWidget* w, QPoint from, QPoint to)
	{
		sendMouse(w, QEvent::MouseButtonPress, from, Qt::LeftButton);
		for (int i = 1; i <= 5; ++i)
		{
			sendMouse(w, QEvent::MouseMove, from + (to - from) * i / 5, Qt::LeftButton, Qt::NoButton);
		}
		sendMouse(w, QEvent::MouseButtonRelease, to, Qt::NoButton);
		QApplication::processEvents();
	}

	void wheel(QWidget* w, int delta)
	{
		const QPoint pos(w->width() / 2, w->height() / 2);
		QWheelEvent event(pos, w->mapToGlobal(pos), QPoint(), QPoint(0, delta), Qt::NoButton, Qt::NoModifier,
			Qt::NoScrollPhase, false);
		QApplication::sendEvent(w, &event);
		QApplication::processEvents();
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

		m_parent = std::make_unique<Model>(nullptr);
		m_effect = Effect::instantiate("filter", m_parent.get(), nullptr);
		QVERIFY(m_effect);
		QCOMPARE(m_effect->descriptor()->name, "filter");
		QCOMPARE(QString(m_effect->descriptor()->displayName), QString("Filter"));

		m_dialog = m_effect->controls()->createView();
		QVERIFY(m_dialog);
		m_dialog->show();
		QApplication::processEvents();

		for (auto widget : m_dialog->findChildren<QWidget*>())
		{
			if (QString(widget->metaObject()->className()) == "lmms::gui::SingleFilterDisplay")
			{
				m_display = widget;
				break;
			}
		}
		QVERIFY(m_display);
	}

	void settingsRoundTrip()
	{
		setParam("type", "22"); // Formant I
		setParam("cutoff", "740");
		setParam("resonance", "64");
		setParam("drive", "33");
		setParam("morph", "68");
		setParam("stereo", "25");
		setParam("lfo_amount", "45");
		setParam("env_amount", "-30");
		setParam("post_drive", "1");
		setParam("mix", "82");
		setParam("gain", "2.5");

		QCOMPARE(static_cast<int>(param("type")), 22);
		QVERIFY(std::abs(param("cutoff") - 740.0) < 1.0);
		QVERIFY(std::abs(param("resonance") - 64.0) < 0.5);
		QVERIFY(std::abs(param("drive") - 33.0) < 0.5);
		QVERIFY(std::abs(param("morph") - 68.0) < 0.5);
		QVERIFY(std::abs(param("stereo") - 25.0) < 0.5);
		QVERIFY(std::abs(param("lfo_amount") - 45.0) < 0.5);
		QVERIFY(std::abs(param("env_amount") - (-30.0)) < 0.5);
		QCOMPARE(static_cast<int>(param("post_drive")), 1);
		QVERIFY(std::abs(param("mix") - 82.0) < 0.5);
		QVERIFY(std::abs(param("gain") - 2.5) < 0.2);
	}

	void displayGesturesUpdateParameters()
	{
		setParam("type", "2"); // MG Low 24
		const QPoint pLeft(m_display->width() / 4, m_display->height() * 3 / 4);
		const QPoint pRight(m_display->width() * 3 / 4, m_display->height() / 4);
		drag(m_display, pLeft, pRight);
		QVERIFY(param("cutoff") > 2500.0);
		QVERIFY(param("resonance") > 55.0);

		const double beforeMorph = param("morph");
		wheel(m_display, 120);
		QVERIFY(param("morph") > beforeMorph);

		sendMouse(m_display, QEvent::MouseButtonDblClick, m_display->rect().center(), Qt::LeftButton);
		QApplication::processEvents();
		QVERIFY(std::abs(param("cutoff") - 1800.0) < 2.0);
		QVERIFY(std::abs(param("resonance") - 25.0) < 0.5);
	}

	void audioProcessesAcrossModesCleanly()
	{
		QCOMPARE(m_effect->wetLevel(), 1.f);
		for (int filterType : {2, 9, 18, 22, 24, 27})
		{
			setParam("type", QString::number(filterType));
			setParam("cutoff", "900");
			setParam("resonance", "55");
			setParam("drive", "30");
			setParam("lfo_amount", "25");
			setParam("env_amount", "20");
			setParam("mix", "100");

			std::vector<SampleFrame> buf(256);
			for (int i = 0; i < 256; ++i)
			{
				const float s = 0.4f * std::sin(2.f * 3.14159265f * 220.f * i / 44100.f)
					+ 0.25f * std::sin(2.f * 3.14159265f * 1320.f * i / 44100.f);
				buf[static_cast<std::size_t>(i)] = SampleFrame(s, s);
			}
			m_effect->processImpl(buf.data(), 256);

			float peak = 0.f;
			for (const auto& frame : buf)
			{
				QVERIFY(std::isfinite(frame.left()));
				QVERIFY(std::isfinite(frame.right()));
				peak = std::max(peak, std::max(std::abs(frame.left()), std::abs(frame.right())));
			}
			QVERIFY(peak > 0.01f);
		}
		if (const QString snapDir = qEnvironmentVariable("FILTER_SNAPSHOT_DIR"); !snapDir.isEmpty())
		{
			QDir().mkpath(snapDir);
			setParam("type", "2");
			setParam("cutoff", "1400");
			setParam("resonance", "52");
			setParam("stereo", "28");
			QApplication::processEvents();
			m_dialog->grab().save(snapDir + "/filter_mg24.png");

			setParam("type", "22");
			setParam("cutoff", "720");
			setParam("resonance", "60");
			setParam("stereo", "0");
			QApplication::processEvents();
			m_dialog->grab().save(snapDir + "/filter_formant.png");
		}
		else
		{
			m_dialog->grab();
		}
	}

	void cleanupTestCase()
	{
		delete m_dialog;
		delete m_effect;
		m_parent.reset();
		m_gui.reset();
	}
};

int main(int argc, char** argv)
{
	gui::MainApplication app(argc, argv);
	SingleFilterViewTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "SingleFilterViewTest.moc"
