/* Copyright (c) 2026 LMMS developers. SPDX-License-Identifier: GPL-2.0-or-later */
#include <QtTest>
#include <QDomDocument>
#include <QPushButton>
#include <cmath>
#include <memory>

#define protected public
#include "Effect.h"
#undef protected

#include "AudioDummy.h"
#include "AudioEngine.h"
#include "ComboBox.h"
#include "ConfigManager.h"
#include "EffectControlDialog.h"
#include "EffectControls.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "MainApplication.h"
#include "NotePlayHandle.h"
#include "SampleFrame.h"

using namespace lmms;

class GranularPitchShifterViewTest : public QObject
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
		m_effect = Effect::instantiate("granularpitchshifter", m_parent.get(), nullptr);
		QVERIFY(m_effect);
		QCOMPARE(m_effect->descriptor()->name, "granularpitchshifter");

		m_dialog = m_effect->controls()->createView();
		QVERIFY(m_dialog);
		m_dialog->show();
		QApplication::processEvents();

		for (auto widget : m_dialog->findChildren<QWidget*>())
		{
			if (QString(widget->metaObject()->className()) == "lmms::gui::PitchShifterDisplay")
			{
				m_display = widget;
				break;
			}
		}
		QVERIFY(m_display);
	}

	void legacyStateLoadsWithBackwardsCompatibleDefaults()
	{
		// Dirty new parameters first, then restore a legacy XML without those attributes
		setParam("mix", "35");
		setParam("reverse", "80");
		setParam("freeze", "1");
		setParam("fine", "45");
		setParam("tone", "-50");

		QDomDocument doc;
		auto legacy = doc.createElement("GranularPitchShifterControls");
		legacy.setAttribute("range", "0");
		legacy.setAttribute("pitch", "7");
		legacy.setAttribute("size", "12");
		legacy.setAttribute("spray", "0.01");
		legacy.setAttribute("density", "2");
		m_effect->controls()->restoreState(legacy);
		QApplication::processEvents();

		QVERIFY(std::abs(param("pitch") - 7.0) < 0.05);
		QVERIFY(std::abs(param("mix") - 100.0) < 0.1);
		QVERIFY(std::abs(param("reverse")) < 0.1);
		QCOMPARE(static_cast<int>(param("freeze")), 0);
		QVERIFY(std::abs(param("fine")) < 0.1);
		QVERIFY(std::abs(param("tone")) < 0.1);
	}

	void displayGesturesAdjustPitch()
	{
		setParam("pitch", "0");
		setParam("fine", "0");

		wheel(m_display, 120);
		QVERIFY(std::abs(param("pitch") - 1.0) < 0.05);

		wheel(m_display, 120 * 4);
		QVERIFY(std::abs(param("pitch") - 5.0) < 0.05);

		sendMouse(m_display, QEvent::MouseButtonDblClick, m_display->rect().center(), Qt::LeftButton);
		QApplication::processEvents();
		QVERIFY(std::abs(param("pitch")) < 0.05);
	}

	void presetsApplyOnlyOnUserPick()
	{
		gui::ComboBox* combo = nullptr;
		for (auto cb : m_dialog->findChildren<gui::ComboBox*>())
		{
			if (cb->model() && cb->model()->displayName() == "Preset") { combo = cb; break; }
		}
		QVERIFY(combo);
		auto key = [combo](int k) {
			QKeyEvent event(QEvent::KeyPress, k, Qt::NoModifier);
			QApplication::sendEvent(combo, &event);
			QApplication::processEvents();
		};

		combo->model()->setValue(0);
		setParam("range", "2");
		setParam("size", "30");

		// A user pick applies the preset but keeps the ring buffer length
		key(Qt::Key_Down);
		QCOMPARE(combo->model()->value(), 1);
		QVERIFY(std::abs(param("pitch") - 12.0) < 0.05);
		QVERIFY(std::abs(param("size") - 14.0) < 0.05);
		QCOMPARE(static_cast<int>(param("range")), 2);

		// A programmatic index change (what undo/redo does) must not re-apply anything
		setParam("size", "30");
		combo->model()->setValue(0);
		QApplication::processEvents();
		QVERIFY(std::abs(param("size") - 30.0) < 0.05);
		QVERIFY(std::abs(param("pitch") - 12.0) < 0.05);

		// Re-picking the already selected preset resets to it
		key(Qt::Key_Home);
		QCOMPARE(combo->model()->value(), 0);
		QVERIFY(std::abs(param("pitch")) < 0.05);
		QVERIFY(std::abs(param("size") - 30.0) > 1.0);
		setParam("range", "0");
	}

	void activeIntervalButtonStaysCheckedWhenClickedAgain()
	{
		QPushButton* btn = nullptr;
		for (auto b : m_dialog->findChildren<QPushButton*>())
		{
			if (b->text() == "+12") { btn = b; break; }
		}
		QVERIFY(btn);
		btn->click();
		QApplication::processEvents();
		QVERIFY(btn->isChecked());
		btn->click();
		QApplication::processEvents();
		QVERIFY(btn->isChecked());
		QVERIFY(std::abs(param("pitch") - 12.0) < 0.05);
	}

	void displayDragLocksToOneAxis()
	{
		setParam("pitch", "0");
		setParam("fine", "0");
		setParam("spray", "0.005");
		const QPoint c = m_display->rect().center();
		auto drag = [&](QPoint to) {
			sendMouse(m_display, QEvent::MouseButtonPress, c, Qt::LeftButton);
			sendMouse(m_display, QEvent::MouseMove, to, Qt::LeftButton, Qt::NoButton);
			sendMouse(m_display, QEvent::MouseButtonRelease, to, Qt::NoButton);
			QApplication::processEvents();
		};

		// A plain click with a tiny wobble changes nothing
		drag(c + QPoint(2, 1));
		QVERIFY(std::abs(param("pitch")) < 0.01);
		QVERIFY(std::abs(param("spray") - 0.005) < 1e-5);

		// A vertical drag with sideways wobble only changes pitch
		drag(c + QPoint(3, -40));
		QVERIFY(param("pitch") > 1.0);
		QVERIFY(std::abs(param("spray") - 0.005) < 1e-5);

		// A horizontal drag only changes spray, and moves it along its log scale
		setParam("pitch", "0");
		drag(c + QPoint(20, 3));
		QVERIFY(std::abs(param("pitch")) < 0.01);
		QVERIFY(param("spray") > 0.005);
		QVERIFY(param("spray") < 0.25);
	}

	void audioProcessingHandlesForwardReverseAndFreeze()
	{
		QCOMPARE(m_effect->wetLevel(), 1.f);
		setParam("pitch", "12");
		setParam("fine", "15");
		setParam("size", "16");
		setParam("density", "2");
		setParam("panSpread", "65");
		setParam("tone", "25");
		setParam("feedback", "0.3");
		setParam("mix", "100");
		setParam("reverse", "0");
		setParam("freeze", "0");

		auto runBlocks = [&](int blocks, bool& allFinite) -> float {
			float peak = 0.f;
			allFinite = true;
			for (int b = 0; b < blocks; ++b)
			{
				std::vector<SampleFrame> buf(256);
				for (int i = 0; i < 256; ++i)
				{
					const float s = 0.5f * std::sin(2.f * 3.14159265f * 440.f * (b * 256 + i) / 44100.f);
					buf[static_cast<std::size_t>(i)] = SampleFrame(s, s);
				}
				m_effect->processImpl(buf.data(), 256);
				for (const auto& frame : buf)
				{
					if (!std::isfinite(frame.left()) || !std::isfinite(frame.right())) { allFinite = false; }
					peak = std::max(peak, std::max(std::abs(frame.left()), std::abs(frame.right())));
				}
			}
			return peak;
		};

		bool finite = true;
		// Forward grains produce audio
		QVERIFY(runBlocks(12, finite) > 0.05f);
		QVERIFY(finite);

		// Reverse grains produce finite audio
		setParam("reverse", "100");
		QVERIFY(runBlocks(12, finite) > 0.05f);
		QVERIFY(finite);

		// Freeze mode keeps producing audio even when input goes silent
		setParam("freeze", "1");
		float frozenPeak = 0.f;
		for (int b = 0; b < 8; ++b)
		{
			std::vector<SampleFrame> buf(256, SampleFrame(0.f, 0.f));
			m_effect->processImpl(buf.data(), 256);
			for (const auto& frame : buf)
			{
				QVERIFY(std::isfinite(frame.left()));
				QVERIFY(std::isfinite(frame.right()));
				frozenPeak = std::max(frozenPeak, std::max(std::abs(frame.left()), std::abs(frame.right())));
			}
		}
		QVERIFY(frozenPeak > 0.01f);

		if (const QString snapDir = qEnvironmentVariable("PITCH_SNAPSHOT_DIR"); !snapDir.isEmpty())
		{
			QDir().mkpath(snapDir);
			setParam("freeze", "0");
			setParam("pitch", "12");
			setParam("pitchSpread", "0.24");
			setParam("reverse", "30");
			setParam("density", "3");
			setParam("feedback", "0.45");
			QApplication::processEvents();
			m_dialog->grab().save(snapDir + "/pitch_shifter.png");
		}
		else
		{
			m_dialog->grab();
		}
	}

	void helpWindowTeardownDoesNotDeleteStaticObject()
	{
		// Opening the help window reparents GranularPitchShifterHelpView under MainWindow's MDI area.
		// Previously it was a function-local static, causing a heap-corruption crash when ~MainWindow() deleted it.
		QVERIFY(QMetaObject::invokeMethod(m_dialog, "showHelpWindow"));
		QApplication::processEvents();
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
	GranularPitchShifterViewTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "GranularPitchShifterViewTest.moc"
