/* Copyright (c) 2026 LMMS developers. SPDX-License-Identifier: GPL-2.0-or-later */
#include <QtTest>
#include <QLabel>
#include <QMainWindow>
#include <QMdiArea>
#include <QMdiSubWindow>
#include <QMenu>
#include <QMenuBar>
#include <QPushButton>

#include "ControlAccessibility.h"
#include "LmmsStyle.h"
#include "SubWindow.h"
#include "TilingWindowManager.h"
#include "WheelAccumulator.h"

using namespace lmms::gui;

class WorkspaceControlsTest : public QObject
{
	Q_OBJECT
private slots:
	void focusRingPreservesExistingChildren()
	{
		QWidget control;
		control.resize(200, 100);
		QLabel label("Value", &control);
		label.setGeometry(15, 20, 60, 25);
		const auto original = label.geometry();
		attachFocusRing(&control);
		control.show();
		QFocusEvent focusIn(QEvent::FocusIn, Qt::TabFocusReason);
		QApplication::sendEvent(&control, &focusIn);
		QCOMPARE(label.geometry(), original);
		auto ring = control.findChild<QWidget*>("lmmsFocusRing");
		QVERIFY(ring);
		QVERIFY(ring->isVisible());
		QCOMPARE(ring->geometry(), control.rect());
		control.resize(250, 120);
		QCOMPARE(ring->geometry(), control.rect());
		QFocusEvent focusOut(QEvent::FocusOut);
		QApplication::sendEvent(&control, &focusOut);
		QVERIFY(!ring->isVisible());
		QVERIFY(label.isVisible());
	}

	void smallWheelStepsAccumulateAndReset()
	{
		WheelAccumulator accumulator;
		const auto step = [&](int delta, unsigned long timestamp, Qt::ScrollPhase phase = Qt::NoScrollPhase)
		{
			QWheelEvent event(QPointF{}, QPointF{}, QPoint{}, QPoint(0, delta), Qt::NoButton,
				Qt::NoModifier, phase, false);
			event.setTimestamp(timestamp);
			return accumulator.steps(&event);
		};
		for (int i = 0; i < 7; ++i) { QCOMPARE(step(15, i * 10), 0); }
		QCOMPARE(step(15, 70), 1);
		QCOMPARE(step(60, 80), 0);
		QCOMPARE(step(-60, 90), 0);
		QCOMPARE(step(-60, 100), -1);
		QCOMPARE(step(60, 110), 0);
		QCOMPARE(step(60, 500), 0); // stale gesture
		QCOMPARE(step(120, 510, Qt::ScrollMomentum), 0);
		QCOMPARE(step(60, 520, Qt::ScrollBegin), 0);
		QCOMPARE(step(60, 530), 1);
	}

	void tilingSurvivesHiddenClosedAndReopenedWindows()
	{
		QMdiArea area;
		area.resize(1200, 800);
		area.show();
		TilingWindowManager manager(&area);
		QList<QMdiSubWindow*> windows;
		for (int i = 0; i < 4; ++i)
		{
			auto content = new QWidget;
			content->setMinimumSize(100, 80);
			auto window = area.addSubWindow(content);
			window->show();
			windows << window;
		}
		manager.setEnabled(true);
		const auto check = [&]
		{
			manager.retile();
			for (auto a : windows)
			{
				if (a->isHidden()) { continue; }
				QVERIFY(area.viewport()->rect().contains(a->geometry()));
				for (auto b : windows)
				{
					if (a != b && !b->isHidden()) { QVERIFY(!a->geometry().intersects(b->geometry())); }
				}
			}
		};
		check();
		const auto firstRect = windows[0]->geometry();
		const auto secondRect = windows[1]->geometry();
		const auto send = [&](QEvent::Type type, QPoint pos, Qt::MouseButton button, Qt::MouseButtons buttons)
		{
			QMouseEvent event(type, pos, windows[0]->mapToGlobal(pos), button, buttons, Qt::NoModifier);
			QApplication::sendEvent(windows[0], &event);
		};
		send(QEvent::MouseButtonPress, QPoint(50, 8), Qt::LeftButton, Qt::LeftButton);
		const auto target = windows[0]->mapFrom(area.viewport(), secondRect.center());
		send(QEvent::MouseMove, target, Qt::NoButton, Qt::LeftButton);
		send(QEvent::MouseButtonRelease, target, Qt::LeftButton, Qt::NoButton);
		QCOMPARE(windows[0]->geometry(), secondRect);
		QCOMPARE(windows[1]->geometry(), firstRect);
		check();
		windows[1]->hide();
		check();
		windows[1]->show();
		check();
		delete windows.takeLast();
		check();
		area.resize(900, 600);
		check();
		manager.setEnabled(false);
		manager.setEnabled(true);
		check();
	}

	void maximizedWindowKeepsItsButtons()
	{
		// The style decides whether a maximized window keeps its title bar
		LmmsStyle::s_palette = new QPalette(QApplication::palette());
		QApplication::setStyle(new LmmsStyle);

		QMainWindow main;
		main.menuBar()->addMenu("File");
		auto area = new QMdiArea;
		main.setCentralWidget(area);
		main.resize(1000, 700);
		main.show();
		auto window = addWindow(area);
		const auto normalGeometry = window->geometry();

		const auto button = [&](const QString& name) -> QPushButton*
		{
			for (auto b : window->findChildren<QPushButton*>(QString{}, Qt::FindDirectChildrenOnly))
			{
				if (b->toolTip() == name) { return b; }
			}
			return nullptr;
		};
		const auto close = button("Close"), maximize = button("Maximize");
		const auto restore = button("Restore"), detach = button("Detach");
		QVERIFY(close && maximize && restore && detach);

		maximize->click();
		QVERIFY(window->isMaximized());
		QVERIFY(window->contentsMargins().top() > 0);
		QVERIFY(close->isVisible() && restore->isVisible() && detach->isVisible());
		QVERIFY(!maximize->isVisible());
		QCOMPARE(close->geometry().right(), window->width() - 4);
		QCOMPARE(restore->x(), close->x() - 18);
		QCOMPARE(detach->x(), restore->x() - 18);
		QVERIFY(!close->geometry().intersects(window->widget()->geometry()));

		restore->click();
		QVERIFY(!window->isMaximized());
		QCOMPARE(window->geometry(), normalGeometry);
		QVERIFY(close->isVisible() && maximize->isVisible() && detach->isVisible());
		QVERIFY(!restore->isVisible());

		maximize->click();
		detach->click();
		QVERIFY(window->isDetached());
		window->attach();
		QVERIFY(!window->isDetached());
		QVERIFY(!window->isMaximized());
		QVERIFY(window->isVisible());
	}

	void staysOnBottom()
	{
		QMdiArea area;
		area.resize(1000, 700);
		area.show();
		auto a = addWindow(&area), b = addWindow(&area), c = addWindow(&area);
		using Order = QList<QMdiSubWindow*>;
		const auto order = [&] { return area.subWindowList(QMdiArea::StackingOrder); };
		const auto action = [](SubWindow* window, const QString& text) -> QAction*
		{
			for (auto act : window->systemMenu()->actions())
			{
				if (act->text().remove('&') == text) { return act; }
			}
			return nullptr;
		};
		const auto top = action(c, "Stay on Top"), bottom = action(c, "Stay on Bottom");
		QVERIFY(top && bottom);

		bottom->trigger();
		QVERIFY(c->staysOnBottom());
		QCOMPARE(order(), (Order{c, a, b}));
		area.setActiveSubWindow(a);
		area.setActiveSubWindow(c);
		c->raise();
		QCOMPARE(order(), (Order{c, b, a}));
		a->lower();
		QCOMPARE(order(), (Order{c, a, b}));

		// Several bottom windows can be reordered among themselves
		b->setStaysOnBottom(true);
		QCOMPARE(order().last(), a);
		c->raise();
		QCOMPARE(order(), (Order{b, c, a}));
		b->setStaysOnBottom(false);
		b->raise();

		top->trigger();
		QVERIFY(top->isChecked() && !bottom->isChecked() && !c->staysOnBottom());
		QCOMPARE(order().last(), c);
		bottom->trigger();
		QVERIFY(!top->isChecked() && bottom->isChecked() && c->staysOnBottom());
		QVERIFY(!(c->windowFlags() & Qt::WindowStaysOnTopHint));
		QCOMPARE(order().first(), c);

		// Would be stuck behind the main window
		c->detach();
		QVERIFY(!(c->widget()->windowFlags() & Qt::WindowStaysOnBottomHint));
		c->attach();
		QVERIFY(c->staysOnBottom());
		QCOMPARE(order().first(), c);

		bottom->trigger();
		QVERIFY(!c->staysOnBottom());
		c->raise();
		QCOMPARE(order().last(), c);
	}

private:
	static SubWindow* addWindow(QMdiArea* area)
	{
		auto window = new SubWindow(area->viewport());
		area->addSubWindow(window);
		auto content = new QWidget;
		content->setMinimumSize(100, 80);
		window->setWidget(content);
		window->resize(300, 200);
		window->show();
		return window;
	}
};

QTEST_MAIN(WorkspaceControlsTest)
#include "WorkspaceControlsTest.moc"
