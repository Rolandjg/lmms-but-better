/*
 * PluginBrowser.h - include file for PluginBrowser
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

#ifndef LMMS_GUI_PLUGIN_BROWSER_H
#define LMMS_GUI_PLUGIN_BROWSER_H

#include <atomic>
#include <deque>
#include <thread>

#include <QPixmap>

#include "SideBarWidget.h"
#include "Plugin.h"

class QLabel;
class QLineEdit;
class QProgressBar;
class QTimer;
class QTreeWidget;
class QTreeWidgetItem;

namespace lmms::gui
{

class PluginBrowser : public SideBarWidget
{
	Q_OBJECT
public:
	PluginBrowser( QWidget * _parent );
	~PluginBrowser() override;

	void stopLoader();

private slots:
	void onFilterChanged( const QString & filter );

private:
	struct PendingGroup
	{
		QTreeWidgetItem* rootItem = nullptr;
		Plugin::Descriptor::SubPluginFeatures::KeyList keys;
		decltype(keys.size()) nextIndex = 0;
	};

	void startAsyncLoad();
	void onLoadProgress(int done, int total, const QString& status);
	void onNativePluginDiscovered(const Plugin::Descriptor* desc);
	void onSubPluginsDiscovered(const Plugin::Descriptor* desc,
		Plugin::Descriptor::SubPluginFeatures::KeyList keys);
	void onLoaderFinished();
	void drainPendingUiBatch();
	void finishLoadingIfReady();

	QTreeWidgetItem* addPluginItem(const Plugin::Descriptor::SubPluginFeatures::Key& key,
		QTreeWidgetItem* root, int insertIndex = -1);
	QTreeWidgetItem* findOrCreateSortedRoot(const QString& label);
	void applyFilterToItem(QTreeWidgetItem* item, const QString& filter);
	void updateRootVisibility( int index );
	void updateRootVisibilities();

	QWidget * m_view;
	QLineEdit * m_searchBar;
	QWidget * m_loadingContainer;
	QLabel * m_loadingLabel;
	QProgressBar * m_loadingBar;
	QTreeWidget * m_descTree;
	QTreeWidgetItem * m_lmmsRoot;

	std::deque<PendingGroup> m_pendingGroups;
	QTimer * m_populateTimer;
	bool m_loaderDone = false;

	std::atomic<bool> m_cancelLoader{false};
	std::thread m_loaderThread;
};


class PluginDescWidget : public QWidget
{
	Q_OBJECT
public:
	using PluginKey = Plugin::Descriptor::SubPluginFeatures::Key;
	PluginDescWidget( const PluginKey & _pk, QWidget * _parent );
	QString name() const;
	void openInNewInstrumentTrack(QString value);

protected:
#if (QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))
	void enterEvent(QEnterEvent* event) override;
#else
	void enterEvent(QEvent* event) override;
#endif
	void leaveEvent( QEvent * _e ) override;
	void mousePressEvent( QMouseEvent * _me ) override;
	void paintEvent( QPaintEvent * _pe ) override;
	void contextMenuEvent(QContextMenuEvent* e) override;

private:
	constexpr static int DEFAULT_HEIGHT{24};

	PluginKey m_pluginKey;
	QPixmap m_logo;

	bool m_mouseOver;
};


} // namespace lmms::gui

#endif // LMMS_GUI_PLUGIN_BROWSER_H
