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

class DetuneViewTest : public QObject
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
		for (int i = 1; i <= 6; ++i)
		{
			sendMouse(w, QEvent::MouseMove, from + (to - from) * i / 6, Qt::LeftButton, Qt::NoButton);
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
		m_effect = Effect::instantiate("detune", m_parent.get(), nullptr);
		QVERIFY(m_effect);
		QCOMPARE(m_effect->descriptor()->name, "detune");
		QCOMPARE(QString(m_effect->descriptor()->displayName), QString("Detune"));

		m_dialog = m_effect->controls()->createView();
		QVERIFY(m_dialog);
		m_dialog->show();
		QApplication::processEvents();

		for (auto widget : m_dialog->findChildren<QWidget*>())
		{
			if (QString(widget->metaObject()->className()) == "lmms::gui::DetuneDisplay")
			{
				m_display = widget;
				break;
			}
		}
		QVERIFY(m_display);
	}

	void settingsRoundTrip()
	{
		setParam("voices", "11");
		setParam("detune", "47.5");
		setParam("blend", "80");
		setParam("width", "92");
		setParam("mode", "3");
		setParam("keep_bass", "1");

		QCOMPARE(qRound(param("voices")), 11);
		QVERIFY(std::abs(param("detune") - 47.5) < 0.2);
		QVERIFY(std::abs(param("blend") - 80.0) < 0.2);
		QVERIFY(std::abs(param("width") - 92.0) < 0.2);
		QCOMPARE(qRound(param("mode")), 3);
		QCOMPARE(qRound(param("keep_bass")), 1);
	}

	void displayDragScrollAndDoubleClick()
	{
		setParam("voices", "7");
		setParam("detune", "22");
		setParam("width", "85");

		const QPoint center(m_display->width() / 2, m_display->height() / 2);
		// Drag up and left -> increase detune, decrease width
		drag(m_display, center, center + QPoint(-40, -30));
		QVERIFY(param("detune") > 30.0);
		QVERIFY(param("width") < 75.0);

		// Scroll up adds voices
		wheel(m_display, 240);
		QCOMPARE(qRound(param("voices")), 9);

		// Double click resets detune and width to defaults
		sendMouse(m_display, QEvent::MouseButtonDblClick, center, Qt::LeftButton);
		sendMouse(m_display, QEvent::MouseButtonRelease, center, Qt::NoButton);
		QApplication::processEvents();
		QVERIFY(std::abs(param("detune") - 22.0) < 0.2);
		QVERIFY(std::abs(param("width") - 85.0) < 0.2);
	}

	void audioProcessingProducesCleanStereoOutput()
	{
		setParam("mode", "1");
		setParam("voices", "7");
		setParam("detune", "22");
		setParam("blend", "65");
		setParam("width", "85");
		setParam("scatter", "8");
		setParam("keep_bass", "0");

		const auto frames = Engine::audioEngine()->framesPerPeriod();
		const float sr = Engine::audioEngine()->outputSampleRate();
		std::vector<SampleFrame> buf(frames);

		auto pumpBlocks = [&](int blocks) -> double {
			double energy = 0.0;
			for (int b = 0; b < blocks; ++b)
			{
				for (f_cnt_t f = 0; f < frames; ++f)
				{
					const float s = 0.5f * std::sin(2.f * 3.14159265f * 220.f * (b * frames + f) / sr);
					buf[f] = SampleFrame(s, s);
				}
				m_effect->processImpl(buf.data(), frames);
				for (const auto& s : buf)
				{
					if (!std::isfinite(s.left()) || !std::isfinite(s.right())) { return -1.0; }
					energy += s.left() * s.left() + s.right() * s.right();
				}
			}
			return energy;
		};

		QVERIFY(pumpBlocks(20) > 1.0);

		// Trigger a paint with live audio telemetry populated
		m_display->repaint();
		QApplication::processEvents();

		const QPixmap shot = m_dialog->grab();
		QVERIFY(!shot.isNull());
		QVERIFY(shot.width() >= 560 && shot.height() >= 300);

		if (const QString snapDir = qEnvironmentVariable("DETUNE_SNAPSHOT_DIR"); !snapDir.isEmpty())
		{
			QDir().mkpath(snapDir);
			// 1) Default Lush 7 Super with live audio
			m_dialog->grab().save(snapDir + "/detune_default.png");

			// 2) Octave mode + Keep Bass
			setParam("mode", "3");
			setParam("voices", "7");
			setParam("detune", "24");
			setParam("keep_bass", "1");
			pumpBlocks(20);
			m_dialog->repaint();
			QApplication::processEvents();
			m_dialog->grab().save(snapDir + "/detune_octave.png");

			// 3) Swarm 16 Wide
			setParam("mode", "1");
			setParam("voices", "16");
			setParam("detune", "48");
			setParam("blend", "80");
			setParam("width", "100");
			setParam("scatter", "16");
			setParam("keep_bass", "0");
			pumpBlocks(24);
			m_dialog->repaint();
			QApplication::processEvents();
			m_dialog->grab().save(snapDir + "/detune_swarm16.png");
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
	DetuneViewTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "DetuneViewTest.moc"
