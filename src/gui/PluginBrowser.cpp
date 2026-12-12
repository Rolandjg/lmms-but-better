/*
 * PluginBrowser.cpp - implementation of the plugin-browser
 *
 * Copyright (c) 2005-2009 Tobias Doerffel <tobydox/at/users.sourceforge.net>
 *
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

#include "PluginBrowser.h"

#include <algorithm>
#include <vector>

#include <QCoreApplication>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QSet>
#include <QStyleOption>
#include <QTimer>
#include <QTreeWidget>

#include "embed.h"
#include "Engine.h"
#include "InstrumentTrack.h"
#include "Song.h"
#include "StringPairDrag.h"
#include "TrackContainerView.h"
#include "PluginFactory.h"

namespace lmms::gui
{


PluginBrowser::PluginBrowser( QWidget * _parent ) :
	SideBarWidget( tr( "Instrument Plugins" ),
				embed::getIconPixmap( "plugins" ).transformed( QTransform().rotate( 90 ) ), _parent )
{
	setWindowTitle( tr( "Instrument browser" ) );
	m_view = new QWidget( contentParent() );
	//m_view->setFrameShape( QFrame::NoFrame );

	addContentWidget( m_view );

	auto view_layout = new QVBoxLayout(m_view);
	view_layout->setContentsMargins(5, 5, 5, 5);
	view_layout->setSpacing( 5 );


	auto hint = new QLabel( tr( "Drag an instrument "
					"into either the Song Editor, the "
					"Pattern Editor or an "
					"existing instrument track." ),
								m_view );
	hint->setWordWrap( true );

	m_searchBar = new QLineEdit(m_view);
	m_searchBar->setPlaceholderText(tr("Search"));
	m_searchBar->setMaxLength(64);
	m_searchBar->setClearButtonEnabled(true);
	m_searchBar->addAction(embed::getIcon("zoom"), QLineEdit::LeadingPosition);

	m_loadingContainer = new QWidget(m_view);
	auto loadingLayout = new QVBoxLayout(m_loadingContainer);
	loadingLayout->setContentsMargins(0, 2, 0, 2);
	loadingLayout->setSpacing(3);

	m_loadingLabel = new QLabel(tr("Loading plugins..."), m_loadingContainer);
	m_loadingLabel->setWordWrap(true);

	m_loadingBar = new QProgressBar(m_loadingContainer);
	m_loadingBar->setTextVisible(false);
	m_loadingBar->setFixedHeight(6);
	m_loadingBar->setRange(0, 0);

	loadingLayout->addWidget(m_loadingLabel);
	loadingLayout->addWidget(m_loadingBar);

	m_descTree = new QTreeWidget( m_view );
	m_descTree->setColumnCount( 1 );
	m_descTree->header()->setVisible( false );
	m_descTree->setIndentation( 10 );
	m_descTree->setSelectionMode( QAbstractItemView::NoSelection );

	connect( m_searchBar, SIGNAL( textEdited( const QString& ) ),
			this, SLOT( onFilterChanged( const QString& ) ) );

	view_layout->addWidget( hint );
	view_layout->addWidget( m_searchBar );
	view_layout->addWidget( m_loadingContainer );
	view_layout->addWidget( m_descTree );

	// Add a root node to the tree for native LMMS plugins
	m_lmmsRoot = new QTreeWidgetItem();
	m_lmmsRoot->setText(0, QStringLiteral("LMMS"));
	m_descTree->addTopLevelItem(m_lmmsRoot);
	m_lmmsRoot->setExpanded(true);
	m_lmmsRoot->setHidden(true);

	// Resize
	m_descTree->header()->setSectionResizeMode( QHeaderView::ResizeToContents );

	m_populateTimer = new QTimer(this);
	m_populateTimer->setInterval(0);
	connect(m_populateTimer, &QTimer::timeout, this, &PluginBrowser::drainPendingUiBatch);

	if (auto* app = QCoreApplication::instance())
	{
		connect(app, &QCoreApplication::aboutToQuit, this, &PluginBrowser::stopLoader);
	}

	// Discover and populate plugins asynchronously so opening the panel never hangs the UI
	startAsyncLoad();
}


PluginBrowser::~PluginBrowser()
{
	stopLoader();
}


void PluginBrowser::stopLoader()
{
	m_cancelLoader.store(true, std::memory_order_release);
	if (m_loaderThread.joinable())
	{
		m_loaderThread.join();
	}
	if (m_populateTimer)
	{
		m_populateTimer->stop();
	}
}


void PluginBrowser::startAsyncLoad()
{
	m_loaderThread = std::thread([this]()
	{
		auto* factory = getPluginFactory();
		QSet<const Plugin::Descriptor*> seen;
		std::vector<const Plugin::Descriptor*> subPluginDescs;

		const auto processDiscovered = [&]()
		{
			const auto descs = factory->discoveredDescriptors(Plugin::Type::Instrument);
			for (const auto* desc : descs)
			{
				if (!desc || seen.contains(desc)) { continue; }
				seen.insert(desc);
				if (desc->subPluginFeatures)
				{
					subPluginDescs.push_back(desc);
				}
				else
				{
					QMetaObject::invokeMethod(this, [this, desc]()
					{
						onNativePluginDiscovered(desc);
					}, Qt::QueuedConnection);
				}
			}
		};

		// Emit any instrument plugins already loaded on demand
		processDiscovered();

		if (!factory->isFullyDiscovered())
		{
			int total = factory->discoveryTotal();
			int done = factory->discoveryDone();
			QMetaObject::invokeMethod(this, [this, done, total]()
			{
				onLoadProgress(done, total,
					total > 0 ? tr("Loading plugins (%1/%2)...").arg(done).arg(total)
					          : tr("Loading plugins..."));
			}, Qt::QueuedConnection);

			QString loadedName;
			while (!m_cancelLoader.load(std::memory_order_acquire)
				&& factory->discoverNextPlugin(&loadedName))
			{
				processDiscovered();
				done = factory->discoveryDone();
				total = factory->discoveryTotal();
				const QString nameCopy = loadedName;
				QMetaObject::invokeMethod(this, [this, done, total, nameCopy]()
				{
					onLoadProgress(done, total,
						total > 0 ? tr("Loading plugins (%1/%2)...").arg(done).arg(total)
						          : tr("Loading %1...").arg(nameCopy));
				}, Qt::QueuedConnection);
			}
		}

		if (!m_cancelLoader.load(std::memory_order_acquire))
		{
			processDiscovered();

			std::sort(subPluginDescs.begin(), subPluginDescs.end(),
				[](const Plugin::Descriptor* d1, const Plugin::Descriptor* d2)
				{
					return qstricmp(d1->displayName, d2->displayName) < 0;
				});

			for (const auto* desc : subPluginDescs)
			{
				if (m_cancelLoader.load(std::memory_order_acquire)) { break; }

				const QString displayName = QString::fromUtf8(desc->displayName);
				QMetaObject::invokeMethod(this, [this, displayName]()
				{
					onLoadProgress(0, 0, tr("Scanning %1 plugins...").arg(displayName));
				}, Qt::QueuedConnection);

				Plugin::Descriptor::SubPluginFeatures::KeyList subPluginKeys;
				desc->subPluginFeatures->listSubPluginKeys(desc, subPluginKeys);
				if (m_cancelLoader.load(std::memory_order_acquire)) { break; }

				std::sort(subPluginKeys.begin(), subPluginKeys.end(),
					[](const auto& l, const auto& r)
					{
						return QString::compare(l.displayName(), r.displayName(), Qt::CaseInsensitive) < 0;
					});

				QMetaObject::invokeMethod(this, [this, desc, keys = std::move(subPluginKeys)]() mutable
				{
					onSubPluginsDiscovered(desc, std::move(keys));
				}, Qt::QueuedConnection);
			}
		}

		if (!m_cancelLoader.load(std::memory_order_acquire))
		{
			QMetaObject::invokeMethod(this, [this]()
			{
				onLoaderFinished();
			}, Qt::QueuedConnection);
		}
	});
}


void PluginBrowser::onLoadProgress(int done, int total, const QString& status)
{
	if (m_loadingLabel)
	{
		m_loadingLabel->setText(status);
	}
	if (m_loadingBar)
	{
		if (total > 0)
		{
			if (m_loadingBar->maximum() != total)
			{
				m_loadingBar->setRange(0, total);
			}
			m_loadingBar->setValue(done);
		}
		else
		{
			m_loadingBar->setRange(0, 0);
		}
	}
}


QTreeWidgetItem* PluginBrowser::addPluginItem(
	const Plugin::Descriptor::SubPluginFeatures::Key& key,
	QTreeWidgetItem* root, int insertIndex)
{
	auto* item = new QTreeWidgetItem();
	auto* widget = new PluginDescWidget(key, m_descTree);
	item->setData(0, Qt::UserRole, widget->name());
	if (insertIndex >= 0 && insertIndex < root->childCount())
	{
		root->insertChild(insertIndex, item);
	}
	else
	{
		root->addChild(item);
	}
	m_descTree->setItemWidget(item, 0, widget);
	applyFilterToItem(item, m_searchBar->text());
	return item;
}


QTreeWidgetItem* PluginBrowser::findOrCreateSortedRoot(const QString& label)
{
	// Keep "LMMS" at index 0; insert subplugin roots alphabetically after it
	const int count = m_descTree->topLevelItemCount();
	int insertIndex = count;
	for (int i = 1; i < count; ++i)
	{
		auto* existing = m_descTree->topLevelItem(i);
		const int cmp = QString::compare(label, existing->text(0), Qt::CaseInsensitive);
		if (cmp == 0) { return existing; }
		if (cmp < 0)
		{
			insertIndex = i;
			break;
		}
	}
	auto* root = new QTreeWidgetItem();
	root->setText(0, label);
	m_descTree->insertTopLevelItem(insertIndex, root);
	return root;
}


void PluginBrowser::onNativePluginDiscovered(const Plugin::Descriptor* desc)
{
	const auto key = Plugin::Descriptor::SubPluginFeatures::Key(desc, desc->name);
	const QString newName = key.displayName();

	int insertIndex = m_lmmsRoot->childCount();
	for (int i = 0; i < m_lmmsRoot->childCount(); ++i)
	{
		const QString existingName = m_lmmsRoot->child(i)->data(0, Qt::UserRole).toString();
		if (QString::compare(newName, existingName, Qt::CaseInsensitive) < 0)
		{
			insertIndex = i;
			break;
		}
	}

	addPluginItem(key, m_lmmsRoot, insertIndex);
	m_lmmsRoot->setHidden(false);
	m_lmmsRoot->setExpanded(true);
}


void PluginBrowser::onSubPluginsDiscovered(const Plugin::Descriptor* desc,
	Plugin::Descriptor::SubPluginFeatures::KeyList keys)
{
	if (keys.empty()) { return; }

	auto* root = findOrCreateSortedRoot(QString::fromUtf8(desc->displayName));
	m_pendingGroups.push_back(PendingGroup{root, std::move(keys), 0});
	if (!m_populateTimer->isActive())
	{
		m_populateTimer->start();
	}
}


void PluginBrowser::drainPendingUiBatch()
{
	constexpr int BATCH_SIZE = 25;
	int inserted = 0;

	while (!m_pendingGroups.empty() && inserted < BATCH_SIZE)
	{
		auto& group = m_pendingGroups.front();
		while (group.nextIndex < group.keys.size() && inserted < BATCH_SIZE)
		{
			addPluginItem(group.keys[group.nextIndex], group.rootItem);
			++group.nextIndex;
			++inserted;
		}
		group.rootItem->setHidden(group.rootItem->childCount() == 0);
		if (group.nextIndex >= group.keys.size())
		{
			m_pendingGroups.pop_front();
		}
	}

	if (m_pendingGroups.empty())
	{
		m_populateTimer->stop();
		finishLoadingIfReady();
	}
}


void PluginBrowser::onLoaderFinished()
{
	m_loaderDone = true;
	finishLoadingIfReady();
}


void PluginBrowser::finishLoadingIfReady()
{
	if (!m_loaderDone || !m_pendingGroups.empty()) { return; }

	if (m_loadingContainer)
	{
		m_loadingContainer->hide();
	}
	updateRootVisibilities();
}


void PluginBrowser::updateRootVisibility( int rootIndex )
{
	QTreeWidgetItem * root = m_descTree->topLevelItem( rootIndex );
	root->setHidden( !root->childCount() );
}


void PluginBrowser::updateRootVisibilities()
{
	int rootCount = m_descTree->topLevelItemCount();
	for (int rootIndex = 0; rootIndex < rootCount; ++rootIndex)
	{
		updateRootVisibility( rootIndex );
	}
}


void PluginBrowser::applyFilterToItem(QTreeWidgetItem* item, const QString& filter)
{
	auto* descWidget = static_cast<PluginDescWidget*>(m_descTree->itemWidget(item, 0));
	if (!descWidget) { return; }
	item->setHidden(!filter.isEmpty() && !descWidget->name().contains(filter, Qt::CaseInsensitive));
}


void PluginBrowser::onFilterChanged( const QString & filter )
{
	int rootCount = m_descTree->topLevelItemCount();
	for (int rootIndex = 0; rootIndex < rootCount; ++rootIndex)
	{
		QTreeWidgetItem * root = m_descTree->topLevelItem( rootIndex );

		int itemCount = root->childCount();
		for (int itemIndex = 0; itemIndex < itemCount; ++itemIndex)
		{
			applyFilterToItem(root->child(itemIndex), filter);
		}
	}
}




PluginDescWidget::PluginDescWidget(const PluginKey &_pk,
							QWidget * _parent ) :
	QWidget( _parent ),
	m_pluginKey( _pk ),
	m_logo( _pk.logo()->pixmap() ),
	m_mouseOver( false )
{
	setFixedHeight( DEFAULT_HEIGHT );
	setMouseTracking( true );
	setCursor( Qt::PointingHandCursor );
	setToolTip(_pk.desc->subPluginFeatures
		? _pk.description()
		: tr(_pk.desc->description));
}




QString PluginDescWidget::name() const
{
	return m_pluginKey.displayName();
}




void PluginDescWidget::paintEvent( QPaintEvent * )
{

	QPainter p( this );

	// Paint everything according to the style sheet
	QStyleOption o;
	o.initFrom( this );
	style()->drawPrimitive( QStyle::PE_Widget, &o, &p, this );

	// Draw the rest
	const int s = 16 + ( 32 * ( qBound( 24, height(), 60 ) - 24 ) ) /
								( 60 - 24 );
	const QSize logo_size( s, s );
	QPixmap logo = m_logo.scaled( logo_size, Qt::KeepAspectRatio,
						Qt::SmoothTransformation );
	p.drawPixmap( 4, 4, logo );

	QFont f = p.font();
	if ( m_mouseOver )
	{
		f.setBold( true );
	}

	p.setFont( f );
	p.drawText( 10 + logo_size.width(), 15, m_pluginKey.displayName());
}


#if (QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))
void PluginDescWidget::enterEvent(QEnterEvent* event)
#else
void PluginDescWidget::enterEvent(QEvent* event)
#endif
{
	m_mouseOver = true;

	QWidget::enterEvent(event);
}




void PluginDescWidget::leaveEvent( QEvent * _e )
{
	m_mouseOver = false;

	QWidget::leaveEvent( _e );
}




void PluginDescWidget::mousePressEvent( QMouseEvent * _me )
{
	Engine::setDndPluginKey(&m_pluginKey);
	if ( _me->button() == Qt::LeftButton )
	{
		new StringPairDrag("instrument",
			QString::fromUtf8(m_pluginKey.desc->name), m_logo, this);
		leaveEvent( _me );
	}
}


void PluginDescWidget::contextMenuEvent(QContextMenuEvent* e)
{
	QMenu contextMenu(this);
	contextMenu.addAction(
		tr("Send to new instrument track"),
		[=, this]{ openInNewInstrumentTrack(m_pluginKey.desc->name); }
	);
	contextMenu.exec(e->globalPos());
}


void PluginDescWidget::openInNewInstrumentTrack(QString value)
{
	TrackContainer* tc = Engine::getSong();
	auto it = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, tc));
	it->loadInstrument(value, nullptr, true /* DnD */);
}


} // namespace lmms::gui
