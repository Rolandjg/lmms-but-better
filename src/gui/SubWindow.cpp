/*
 * SubWindow.cpp - Implementation of QMdiSubWindow that correctly tracks
 *   the geometry that windows should be restored to.
 *   Workaround for https://bugreports.qt.io/browse/QTBUG-256
 *   This implementation adds a custom themed title bar to
 *   the subwindow.
 *
 * Copyright (c) 2015 Colin Wallace <wallace.colin.a@gmail.com>
 * Copyright (c) 2016 Steffen Baranowsky <baramgb@freenet.de>
 * This file is part of LMMS - https://lmms.io
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 *
 */

#include "SubWindow.h"

#include <algorithm>
#include <utility>
#include <vector>

#include <QAction>
#include <QGuiApplication>
#include <QLabel>
#include <QLayout>
#include <QMdiArea>
#include <QMenu>
#include <QMetaMethod>
#include <QMouseEvent>
#include <QMoveEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QStyleOption>
#include <QStyleOptionTitleBar>
#include <QWindow>

#include "ConfigManager.h"
#include "DeprecationHelper.h"
#include "TilingWindowManager.h"
#include "embed.h"

namespace lmms::gui
{

namespace
{

//! How far in from the left, right and bottom edges the window can be grabbed to resize it
constexpr int EdgeGrabWidth = 5;
//! The top edge is thinner, so it doesn't crowd the title bar buttons
constexpr int TopEdgeGrabWidth = 3;
//! How far along an edge from a corner a grab resizes both directions
constexpr int CornerGrabLength = 14;

Qt::CursorShape cursorForEdges(Qt::Edges edges)
{
	const bool left = edges & Qt::LeftEdge, right = edges & Qt::RightEdge;
	const bool top = edges & Qt::TopEdge, bottom = edges & Qt::BottomEdge;
	if ((left && top) || (right && bottom)) { return Qt::SizeFDiagCursor; }
	if ((right && top) || (left && bottom)) { return Qt::SizeBDiagCursor; }
	if (left || right) { return Qt::SizeHorCursor; }
	return Qt::SizeVerCursor;
}

} // namespace




class SubWindow::EdgeResizeFilter : public QObject
{
public:
	using QObject::QObject;

	~EdgeResizeFilter() override { clearHover(); }

	bool eventFilter(QObject* watched, QEvent* event) override
	{
		switch (event->type())
		{
			case QEvent::MouseMove:
			case QEvent::MouseButtonPress:
			case QEvent::MouseButtonRelease:
			case QEvent::MouseButtonDblClick:
				return mouseEvent(watched, static_cast<QMouseEvent*>(event));
			case QEvent::Leave:
				if (watched == m_hovered) { clearHover(); }
				return false;
			default:
				return false;
		}
	}

private:
	bool mouseEvent(QObject* watched, QMouseEvent* me)
	{
		const QPoint globalPos = globalPosition(me);

		if (m_resizing)
		{
			switch (me->type())
			{
				case QEvent::MouseMove:
					applyResize(globalPos);
					break;
				case QEvent::MouseButtonRelease:
					if (me->button() == Qt::LeftButton)
					{
						m_resizing = nullptr;
						// The window may have ended up somewhere the cursor no longer grabs it
						updateHover(watched, globalPos);
					}
					break;
				default:
					break;
			}
			return true;
		}
		if (m_resizeLost)
		{
			// The window went away mid-drag: swallow the rest of that drag
			if (me->type() == QEvent::MouseButtonRelease && me->button() == Qt::LeftButton) { m_resizeLost = false; }
			return true;
		}

		// Ignore moves with a button held: some other drag is going on
		if (me->type() == QEvent::MouseMove && me->buttons() != Qt::NoButton) { return false; }

		auto [window, edges] = updateHover(watched, globalPos);
		if (!edges) { return false; }

		switch (me->type())
		{
			case QEvent::MouseMove:
				// Keep these from QMdiSubWindow, or it remembers the resize under its own thin frame and starts a
				// resize on a later press elsewhere
				return watched == window;
			case QEvent::MouseButtonPress:
				if (me->button() != Qt::LeftButton) { return false; }
				if (window->mdiArea()) { window->mdiArea()->setActiveSubWindow(window); }
				m_resizing = window;
				m_edges = edges;
				m_pressGlobalPos = globalPos;
				m_startGeometry = window->geometry();
				return true;
			case QEvent::MouseButtonDblClick:
				return true;
			default:
				return false;
		}
	}

	//! Finds the window under the mouse and the edges it would resize, and shows the matching cursor
	std::pair<SubWindow*, Qt::Edges> updateHover(QObject* watched, const QPoint& globalPos)
	{
		SubWindow* window = nullptr;
		for (auto w = qobject_cast<QWidget*>(watched); w; w = w->parentWidget())
		{
			if ((window = qobject_cast<SubWindow*>(w))) { break; }
			// Don't look past popups, dialogs and detached windows
			if (w->isWindow()) { break; }
		}

		Qt::Edges edges;
		const bool overTitleButton = window && qobject_cast<QPushButton*>(watched)
			&& static_cast<QWidget*>(watched)->parentWidget() == window;
		if (window && !overTitleButton && window->canEdgeResize())
		{
			edges = window->resizeEdgesAt(window->mapFromGlobal(globalPos));
		}

		if (!edges)
		{
			clearHover();
			return {window, edges};
		}

		const auto shape = cursorForEdges(edges);
		if (!m_overrideActive)
		{
			QGuiApplication::setOverrideCursor(shape);
			m_overrideActive = true;
		}
		else if (shape != m_overrideShape)
		{
			QGuiApplication::changeOverrideCursor(shape);
		}
		m_overrideShape = shape;
		m_hovered = window;
		return {window, edges};
	}

	void clearHover()
	{
		if (m_overrideActive && !m_resizing)
		{
			QGuiApplication::restoreOverrideCursor();
			m_overrideActive = false;
		}
		m_hovered = nullptr;
	}

	void applyResize(const QPoint& globalPos)
	{
		const auto window = m_resizing.data();
		if (!window)
		{
			m_resizeLost = true;
			clearHover();
			return;
		}

		const QSize minSize = window->minimumSize().isNull() ? window->minimumSizeHint() : window->minimumSize();
		const QSize maxSize = window->maximumSize();
		const auto clampWidth = [&](int w) { return std::clamp(w, minSize.width(), std::max(minSize.width(), maxSize.width())); };
		const auto clampHeight = [&](int h) { return std::clamp(h, minSize.height(), std::max(minSize.height(), maxSize.height())); };

		const QPoint delta = globalPos - m_pressGlobalPos;
		QRect geometry = m_startGeometry;
		if (m_edges & Qt::LeftEdge)
		{
			geometry.setLeft(m_startGeometry.right() + 1 - clampWidth(m_startGeometry.width() - delta.x()));
		}
		else if (m_edges & Qt::RightEdge)
		{
			geometry.setWidth(clampWidth(m_startGeometry.width() + delta.x()));
		}
		if (m_edges & Qt::TopEdge)
		{
			geometry.setTop(m_startGeometry.bottom() + 1 - clampHeight(m_startGeometry.height() - delta.y()));
		}
		else if (m_edges & Qt::BottomEdge)
		{
			geometry.setHeight(clampHeight(m_startGeometry.height() + delta.y()));
		}

		if (geometry != window->geometry()) { window->setGeometry(geometry); }
	}

	QPointer<SubWindow> m_hovered;
	QPointer<SubWindow> m_resizing;
	bool m_resizeLost = false;
	Qt::Edges m_edges;
	QPoint m_pressGlobalPos;
	QRect m_startGeometry;
	bool m_overrideActive = false;
	Qt::CursorShape m_overrideShape = Qt::ArrowCursor;
};



SubWindow::SubWindow(QWidget* parent, Qt::WindowFlags windowFlags)
	: QMdiSubWindow{parent, windowFlags}
	, m_buttonSize{17, 17}
	, m_titleBarHeight{titleBarHeight()}
	, m_hasFocus{false}
	, m_isDetachable{true}
{
	// initialize the tracked geometry to whatever Qt thinks the normal geometry currently is.
	// this should always work, since QMdiSubWindows will not start as maximized
	m_trackedNormalGeom = normalGeometry();

	// inits the colors
	m_activeColor = Qt::SolidPattern;
	m_textShadowColor = Qt::black;
	m_borderColor = Qt::black;

	// close, maximize, restore, and detach buttons
	auto createButton = [this](std::string_view iconName, const QString& tooltip) -> QPushButton* {
		auto button = new QPushButton{embed::getIcon(iconName), QString{}, this};
		button->resize(m_buttonSize);
		button->setFocusPolicy(Qt::NoFocus);
		button->setCursor(Qt::ArrowCursor);
		button->setAttribute(Qt::WA_NoMousePropagation);
		button->setToolTip(tooltip);
		return button;
	};
	m_closeBtn = createButton("close", tr("Close"));
	connect(m_closeBtn, &QPushButton::clicked, this, &QWidget::close);

	m_maximizeBtn = createButton("maximize", tr("Maximize"));
	connect(m_maximizeBtn, &QPushButton::clicked, this, &QWidget::showMaximized);

	m_restoreBtn = createButton("restore", tr("Restore"));
	connect(m_restoreBtn, &QPushButton::clicked, this, &QWidget::showNormal);

	m_detachBtn = createButton("detach", tr("Detach"));
	connect(m_detachBtn, &QPushButton::clicked, this, &SubWindow::detach);

	// QLabel for the window title. No drop shadow effect anymore - flat,
	// clean text reads better at small sizes.
	m_windowTitle = new QLabel( this );
	m_windowTitle->setFocusPolicy( Qt::NoFocus );
	m_windowTitle->setAttribute( Qt::WA_TransparentForMouseEvents, true );

	layout()->setSizeConstraint(QLayout::SetMinAndMaxSize);

	// Disable the minimize button and make sure that the custom window hint is set
	setWindowFlags((this->windowFlags() & ~Qt::WindowMinimizeButtonHint) | Qt::CustomizeWindowHint);

	addStayOnBottomAction();

	connect(mdiArea(), &QMdiArea::subWindowActivated, this, &SubWindow::focusChanged);

	// One filter serves every subwindow. It has to see events before the window's children do, since those
	// swallow the mouse moves (and so the hover cursor) near the window's edges.
	static const auto edgeResizeFilter = [] {
		auto filter = new EdgeResizeFilter{qApp};
		qApp->installEventFilter(filter);
		return filter;
	}();
	Q_UNUSED(edgeResizeFilter)
}




bool SubWindow::canEdgeResize() const
{
	const auto area = mdiArea();
	if (!area || !isVisible() || isDetached() || isMaximized() || isMinimized() || isShaded()) { return false; }
	if (windowFlags() & Qt::MSWindowsFixedSizeDialogHint) { return false; }

	// Tiles are resized by the gaps between them instead
	const auto tiling = area->findChild<TilingWindowManager*>(QString{}, Qt::FindDirectChildrenOnly);
	if (tiling && tiling->isEnabled()) { return false; }

	return minimumWidth() < maximumWidth() || minimumHeight() < maximumHeight();
}




Qt::Edges SubWindow::resizeEdgesAt(const QPoint& pos) const
{
	if (!rect().contains(pos)) { return {}; }

	const bool left = pos.x() < EdgeGrabWidth;
	const bool right = pos.x() >= width() - EdgeGrabWidth;
	const bool top = pos.y() < TopEdgeGrabWidth;
	const bool bottom = pos.y() >= height() - EdgeGrabWidth;

	Qt::Edges edges;
	if (left) { edges |= Qt::LeftEdge; }
	if (right) { edges |= Qt::RightEdge; }
	if (top) { edges |= Qt::TopEdge; }
	if (bottom) { edges |= Qt::BottomEdge; }

	// Near a corner, either edge resizes both ways
	if (left || right)
	{
		if (pos.y() < CornerGrabLength) { edges |= Qt::TopEdge; }
		else if (pos.y() >= height() - CornerGrabLength) { edges |= Qt::BottomEdge; }
	}
	if (top || bottom)
	{
		if (pos.x() < CornerGrabLength) { edges |= Qt::LeftEdge; }
		else if (pos.x() >= width() - CornerGrabLength) { edges |= Qt::RightEdge; }
	}

	// Leave out a direction the window can't be resized in
	if (minimumWidth() >= maximumWidth()) { edges &= ~(Qt::LeftEdge | Qt::RightEdge); }
	if (minimumHeight() >= maximumHeight()) { edges &= ~(Qt::TopEdge | Qt::BottomEdge); }

	// Can't grab opposite edges at once (a window narrower than the grab bands)
	if ((edges & Qt::LeftEdge) && (edges & Qt::RightEdge)) { edges &= ~Qt::LeftEdge; }
	if ((edges & Qt::TopEdge) && (edges & Qt::BottomEdge)) { edges &= ~Qt::TopEdge; }

	return edges;
}




void SubWindow::paintEvent( QPaintEvent * )
{
	// Without a title bar, the child content covers the whole window
	if (!hasTitleBar()) { return; }

	QPainter p( this );
	QRect rect( 0, 0, width(), m_titleBarHeight );

	const bool isActive = windowState() & Qt::WindowActive;

	p.fillRect( rect, isActive ? activeColor() : p.pen().brush() );
	if (isActive) { p.fillRect(0, 0, width(), 2, m_focusAccentColor); }

	// hairline under the title bar separates it from the content
	QColor separator = borderColor();
	separator.setAlpha(180);
	p.setPen(separator);
	p.drawLine(0, m_titleBarHeight - 1, width(), m_titleBarHeight - 1);

	// window border
	p.setPen( borderColor() );

	// bottom, left, and right lines
	p.drawLine( 0, height() - 1, width(), height() - 1 );
	p.drawLine( 0, m_titleBarHeight, 0, height() - 1 );
	p.drawLine( width() - 1, m_titleBarHeight, width() - 1, height() - 1 );

	// window icon
	if( widget() )
	{
		QPixmap winicon( widget()->windowIcon().pixmap( m_buttonSize ) );
		p.drawPixmap( 3, 3, m_buttonSize.width(), m_buttonSize.height(), winicon );
	}
}




void SubWindow::changeEvent( QEvent *event )
{
	QMdiSubWindow::changeEvent( event );

	if (event->type() == QEvent::WindowTitleChange || event->type() == QEvent::WindowStateChange)
	{
		adjustTitleBar();
	}
}




bool SubWindow::event(QEvent* event)
{
	const bool result = QMdiSubWindow::event(event);
	if (event->type() == QEvent::ZOrderChange) { lowerBottomWindows(); }
	return result;
}




void SubWindow::addStayOnBottomAction()
{
	const auto menu = systemMenu();
	if (!menu) { return; }

	// Qt doesn't give access to its "Stay on Top" action, but it's the only checkable one in the menu
	const auto actions = menu->actions();
	const auto it = std::find_if(actions.begin(), actions.end(), [](const QAction* a) { return a->isCheckable(); });
	QAction* before = nullptr;
	if (it != actions.end())
	{
		m_stayOnTopAction = *it;
		if (const auto next = it + 1; next != actions.end()) { before = *next; }
		connect(m_stayOnTopAction, &QAction::triggered, this, [this](bool on) {
			if (on) { setStaysOnBottom(false); }
		});
	}

	m_stayOnBottomAction = new QAction(tr("Stay on &Bottom"), menu);
	m_stayOnBottomAction->setCheckable(true);
	connect(m_stayOnBottomAction, &QAction::triggered, this, &SubWindow::setStaysOnBottom);
	menu->insertAction(before, m_stayOnBottomAction);
}




bool SubWindow::staysOnBottom() const
{
	// "Stay on Top" wins during the moment both are set while switching over
	return (windowFlags() & Qt::WindowStaysOnBottomHint) && !(windowFlags() & Qt::WindowStaysOnTopHint);
}




void SubWindow::setStaysOnBottom(bool on)
{
	if (m_stayOnBottomAction) { m_stayOnBottomAction->setChecked(on); }

	auto flags = windowFlags();
	flags.setFlag(Qt::WindowStaysOnBottomHint, on);
	if (on)
	{
		flags &= ~Qt::WindowStaysOnTopHint;
		if (m_stayOnTopAction) { m_stayOnTopAction->setChecked(false); }
	}
	if (flags == windowFlags()) { return; }

	setWindowFlags(flags);
	if (on) { lowerBottomWindows(); }
}




void SubWindow::lowerBottomWindows()
{
	// Lowering a window changes the stacking order, which gets us called again
	static bool s_lowering = false;
	if (s_lowering || !parentWidget()) { return; }

	// Children are ordered from the bottom up
	std::vector<SubWindow*> bottomWindows;
	bool otherBelow = false;
	bool misplaced = false;
	for (const auto child : parentWidget()->children())
	{
		const auto sub = qobject_cast<SubWindow*>(child);
		if (sub && sub->staysOnBottom())
		{
			bottomWindows.push_back(sub);
			misplaced |= otherBelow;
		}
		else if (qobject_cast<QMdiSubWindow*>(child)) { otherBelow = true; }
	}
	if (!misplaced) { return; }

	// Topmost first, so they keep their order among themselves
	s_lowering = true;
	for (auto it = bottomWindows.rbegin(); it != bottomWindows.rend(); ++it) { (*it)->lower(); }
	s_lowering = false;
}




void SubWindow::setVisible(bool visible)
{
	if (widget() && (isDetached() || visible))
	{
		// When detached, top-level window is the child widget itself. (This is janky and is best changed at some point.)
		// For that reason we forward show/hide to the child widget, and don't touch the hidden attached window frame.
		widget()->setVisible(visible);
	}
	if (!isDetached())
	{
		// When attached, visibility of the actual window is controlled by SubWindow.
		// Nevertheless, the subwindow contents still need to be visible, which is addressed above.
		QMdiSubWindow::setVisible(visible);
	}
}




void SubWindow::showEvent(QShowEvent* e)
{
	if (ConfigManager::inst()->value("ui", "detachbehavior", "show") == "detached") { detach(); }
	if (isDetached())
	{
		widget()->setWindowState((widget()->windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
	}
}




bool SubWindow::isDetachable() const
{
	return m_isDetachable;
}




void SubWindow::setDetachable(bool on)
{
	m_isDetachable = on;
}




bool SubWindow::isDetached() const
{
	return widget() && widget()->windowFlags().testFlag(Qt::Window);
}




void SubWindow::setDetached(bool on)
{
	if (on) { detach(); }
	else { attach(); }
}




void SubWindow::elideText( QLabel *label, QString text )
{
	QFontMetrics metrix( label->font() );
	int width = label->width() - 2;
	QString clippedText = metrix.elidedText( text, Qt::ElideRight, width );
	label->setText( clippedText );
}




/**
 * @brief SubWindow::getTrueNormalGeometry
 * 
 *  same as QWidet::normalGeometry, but works properly under X11
 *  see https://bugreports.qt.io/browse/QTBUG-256
 */
QRect SubWindow::getTrueNormalGeometry() const
{
	return m_trackedNormalGeom;
}




QBrush SubWindow::activeColor() const
{
	return m_activeColor;
}




QColor SubWindow::textShadowColor() const
{
	return m_textShadowColor;
}




QColor SubWindow::borderColor() const
{
	return m_borderColor;
}




void SubWindow::setActiveColor( const QBrush & b )
{
	m_activeColor = b;
}




void SubWindow::setTextShadowColor( const QColor & c )
{
	m_textShadowColor = c;
}




void SubWindow::setBorderColor( const QColor &c )
{
	m_borderColor = c;
}




void SubWindow::detach()
{
	if (!isDetachable() || isDetached()) { return; }

	// Detach at the normal size, so the window also comes back as a normal one when it's attached again
	if (isMaximized()) { setWindowState(windowState() & ~Qt::WindowMaximized); }

	const auto pos = mapToGlobal(widget()->pos());
	const bool shown = isVisible();

	auto flags = windowFlags();
	flags |= Qt::Window;
	flags &= ~Qt::SubWindow;
	flags |= Qt::WindowMinimizeButtonHint;
	// This is about the order inside the workspace. A detached window would get stuck behind the main window.
	flags &= ~Qt::WindowStaysOnBottomHint;

	hide();
	widget()->setWindowFlags(flags);

	if (shown) { widget()->show(); }

	widget()->move(pos);
}

void SubWindow::attach()
{
	if (!isDetached()) { return; }

	const bool shown = widget()->isVisible();

	auto frame = widget()->geometry();
	frame.moveTo(mdiArea()->mapFromGlobal(frame.topLeft()));
	frame += decorationMargins();

	// Make sure the window fully fits on screen
	frame.setSize({
		std::min(frame.width(), mdiArea()->width()),
		std::min(frame.height(), mdiArea()->height())
	});

	frame.moveTo(
		std::clamp(frame.left(), 0, mdiArea()->rect().width() - frame.width()),
		std::clamp(frame.top(), 0, mdiArea()->rect().height() - frame.height())
	);

	auto flags = windowFlags();
	flags &= ~Qt::Window;
	flags |= Qt::SubWindow;
	flags &= ~Qt::WindowMinimizeButtonHint;
	widget()->setWindowFlags(flags);

	if (shown)
	{
		widget()->show();
		show();
	}

	if (QGuiApplication::platformName() == "wayland")
	{
		// Workaround for wayland reporting position as 0-0
		// See https://doc.qt.io/qt-6.9/application-windows.html#wayland-peculiarities
		resize(frame.size());
	}
	else
	{
		setGeometry(frame);
	}
}



int SubWindow::titleBarHeight() const
{
	QStyleOptionTitleBar so;
	so.titleBarState = Qt::WindowActive; // kThemeStateActiv
	so.titleBarFlags = Qt::Window;
	return style()->pixelMetric(QStyle::PM_TitleBarHeight, &so, this);
}




int SubWindow::frameWidth() const
{
	QStyleOptionFrame so;
	return style()->pixelMetric(QStyle::PM_MdiSubWindowFrameWidth, &so, this);
}




QMargins SubWindow::decorationMargins() const
{
	return {
		frameWidth(),     // left
		titleBarHeight(), // top
		frameWidth(),     // right
		frameWidth()      // bottom
	};
}




void SubWindow::updateTitleBar()
{
	adjustTitleBar();
}


void SubWindow::moveEvent( QMoveEvent * event )
{
	QMdiSubWindow::moveEvent( event );
	// if the window was moved and ISN'T minimized/maximized/fullscreen,
	// then save the current position
	if( !isMaximized() && !isMinimized() && !isFullScreen() )
	{
		m_trackedNormalGeom.moveTopLeft( event->pos() );
	}
}




bool SubWindow::hasTitleBar() const
{
	// QMdiSubWindow reserves the space for the title bar with the top margin
	return !isMaximized() || contentsMargins().top() > 0;
}




void SubWindow::adjustTitleBar()
{
	// Don't show the title or any button if there's no title bar. Otherwise they
	// might show up behind the actual maximized content of the child widget.
	if (!hasTitleBar())
	{
		m_closeBtn->hide();
		m_maximizeBtn->hide();
		m_restoreBtn->hide();
		m_detachBtn->hide();
		m_windowTitle->hide();

		return;
	}

	// Title adjustments
	m_windowTitle->show();

	// button adjustments
	m_maximizeBtn->hide();
	m_restoreBtn->hide();
	m_detachBtn->hide();
	m_closeBtn->show();

	const int rightSpace = 3;
	const int buttonGap = 1;
	const int menuButtonSpace = 24;

	auto buttonPos = QPoint{width() - rightSpace - m_buttonSize.width(), 3};
	const auto buttonStep = QPoint{m_buttonSize.width() + buttonGap, 0};

	// the buttonBarWidth depends on the number of buttons.
	// we need it to calculate the width of window title label
	int buttonBarWidth = rightSpace + m_buttonSize.width();

	// set the buttons on their positions.
	// the close button is always needed and on the rightButtonPos
	m_closeBtn->move(buttonPos);
	buttonPos -= buttonStep;

	// here we ask: is the Subwindow maximizable and
	// then we set the buttons and show them if needed
	if ((windowFlags() & Qt::WindowMaximizeButtonHint) && !isMaximized())
	{
		buttonBarWidth = buttonBarWidth + m_buttonSize.width() + buttonGap;
		m_maximizeBtn->move(buttonPos);
		m_maximizeBtn->show();
		buttonPos -= buttonStep;
	}

	// A maximized window gets the restore button in place of the maximize button. Minimized windows
	// can still come from projects saved by older versions.
	if (isMaximized() || isMinimized())
	{
		buttonBarWidth = buttonBarWidth + m_buttonSize.width() + buttonGap;
		m_restoreBtn->move(buttonPos);
		m_restoreBtn->show();
		buttonPos -= buttonStep;
	}

	if (isDetachable())
	{
		m_detachBtn->move(buttonPos);
		m_detachBtn->show();
		buttonBarWidth = buttonBarWidth + m_buttonSize.width() + buttonGap;
	}

	if( widget() )
	{
		// title QLabel adjustments
		m_windowTitle->setAlignment( Qt::AlignHCenter );
		m_windowTitle->setFixedWidth( widget()->width() - ( menuButtonSpace + buttonBarWidth ) );
		m_windowTitle->move( menuButtonSpace,
			( m_titleBarHeight / 2 ) - ( m_windowTitle->sizeHint().height() / 2 ) - 1 );

		// if minimized we can't use widget()->width(). We have to hard code the width,
		// as the width of all minimized windows is the same.
		if( isMinimized() )
		{
			m_windowTitle->setFixedWidth( 120 );
		}

		// truncate the label string if the window is to small. Adds "..."
		elideText( m_windowTitle, widget()->windowTitle() );
		m_windowTitle->setTextInteractionFlags( Qt::NoTextInteraction );
		m_windowTitle->adjustSize();
	}
}



void SubWindow::focusChanged( QMdiSubWindow *subWindow )
{
	if( m_hasFocus && subWindow != this )
	{
		m_hasFocus = false;
		emit focusLost();
	}
	else if( subWindow == this )
	{
		m_hasFocus = true;
	}
}




void SubWindow::resizeEvent( QResizeEvent * event )
{
	// When the parent QMdiArea gets resized, maximized subwindows also gets resized, if any.
	// In that case, we should call QMdiSubWindow::resizeEvent first
	// to ensure we get the correct window state.
	QMdiSubWindow::resizeEvent( event );
	adjustTitleBar();

	// if the window was resized and ISN'T minimized/maximized/fullscreen,
	// then save the current size
	if( !isMaximized() && !isMinimized() && !isFullScreen() )
	{
		m_trackedNormalGeom.setSize( event->size() );
	}
}




bool SubWindow::eventFilter(QObject* obj, QEvent* event)
{
	if (obj != static_cast<QObject*>(widget()))
	{
		return QMdiSubWindow::eventFilter(obj, event);
	}

	switch (event->type())
	{
		case QEvent::Close:
			if (isDetached())
			{
				QString detachBehavior = ConfigManager::inst()->value("ui", "detachbehavior", "show");
				if (detachBehavior == "show")
				{
					attach();
					event->ignore();
					return true;
				}
				else if (detachBehavior == "hide")
				{
					attach();
					hide();
					event->ignore();
					return QMdiSubWindow::eventFilter(obj, event);
				}
				else if (detachBehavior == "detached")
				{
					event->accept();
					return QMdiSubWindow::eventFilter(obj, event);
				}
			}
			else
			{
				hide();
			}
			return QMdiSubWindow::eventFilter(obj, event);
			
		case QEvent::Hide:
			layout()->setSizeConstraint(QLayout::SetNoConstraint);
			return QMdiSubWindow::eventFilter(obj, event);

		case QEvent::Show:
			layout()->setSizeConstraint(QLayout::SetMinAndMaxSize);
			return QMdiSubWindow::eventFilter(obj, event);

		default:
			return QMdiSubWindow::eventFilter(obj, event);
	}
}


} // namespace lmms::gui
