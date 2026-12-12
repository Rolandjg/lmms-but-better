/*
 * PluginFactory.h
 *
 * Copyright (c) 2015 Lukas W <lukaswhl/at/gmail.com>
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

#ifndef LMMS_PLUGIN_FACTORY_H
#define LMMS_PLUGIN_FACTORY_H

#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <QFileInfo>
#include <QHash>
#include <QList>
#include <QSet>
#include <QString>

#include "lmms_export.h"
#include "Plugin.h"

class QLibrary;  // IWYU pragma: keep

namespace lmms
{

class LMMS_EXPORT PluginFactory
{
public:
	struct PluginInfo
	{
		QString name() const;
		QFileInfo file;
		std::shared_ptr<QLibrary> library = nullptr;
		Plugin::Descriptor* descriptor = nullptr;

		bool isNull() const {return ! library;}
	};
	using PluginInfoList = QList<PluginInfo>;
	using DescriptorMap = QMultiMap<Plugin::Type, Plugin::Descriptor*>;

	PluginFactory();
	~PluginFactory() = default;

	static void setupSearchPaths();
	static QList<QRegularExpression> getExcludePatterns(const char* envVar);

	/// Returns the singleton instance of PluginFactory. You won't need to call
	/// this directly, use pluginFactory instead.
	static PluginFactory* instance();

	/// Returns a list of all found plugins' descriptors.
	Plugin::DescriptorList descriptors() const;
	Plugin::DescriptorList descriptors(Plugin::Type type) const;

	struct PluginInfoAndKey
	{
		PluginInfo info;
		Plugin::Descriptor::SubPluginFeatures::Key key;
		bool isNull() const { return info.isNull(); }
	};

	/// Returns a list of all found plugins' PluginFactory::PluginInfo objects.
	const PluginInfoList& pluginInfos() const;
	/// Returns a plugin that support the given file extension
	PluginInfoAndKey pluginSupportingExtension(const QString& ext);

	/// Returns the PluginInfo object of the plugin with the given name.
	/// If the plugin is not found, an empty PluginInfo is returned (use
	/// PluginInfo::isNull() to check this).
	PluginInfo pluginInfo(const char* name) const;

	/// When loading a library fails during discovery, the error string is saved.
	/// It can be retrieved by calling this function.
	QString errorString(QString pluginName) const;

	/// Incremental discovery: loads at most one pending plugin library and returns
	/// true if more work remains. Lets callers spread discovery over several event
	/// loop iterations (with progress feedback) instead of blocking the UI.
	/// \param loadedName receives the base name of the library that was processed
	bool discoverNextPlugin(QString* loadedName = nullptr);
	bool isFullyDiscovered() const;
	//! Number of plugin libraries processed so far / found in total
	int discoveryDone() const;
	int discoveryTotal() const;
	/// Descriptors discovered so far, without triggering any further discovery
	Plugin::DescriptorList discoveredDescriptors(Plugin::Type type) const;

public slots:
	void discoverPlugins();

private:
	void scanCandidateFiles() const;
	void ensureAllDiscovered() const;
	bool loadPluginFile(const QFileInfo& file, bool recordError) const;
	void preloadSupportLibraries() const;

	mutable std::recursive_mutex m_mutex;
	mutable bool m_candidatesScanned = false;
	mutable bool m_allDiscovered = false;
	mutable bool m_incrementalStarted = false;
	mutable bool m_retryPass = false;
	mutable QList<QFileInfo> m_pendingFiles;
	mutable QList<QFileInfo> m_retryFiles;
	bool discoverNextPluginImpl(QString* loadedName) const;
	mutable QSet<QFileInfo> m_candidateFiles;
	mutable QHash<QString, QFileInfo> m_candidateFilesByName;
	mutable QSet<QString> m_loadedFilePaths;

	mutable DescriptorMap m_descriptors;
	mutable PluginInfoList m_pluginInfos;
	mutable QHash<QString, PluginInfo> m_pluginByName;

	mutable QMap<QString, PluginInfoAndKey> m_pluginByExt;
	std::vector<std::string> m_garbage; //!< cleaned up at destruction

	mutable QHash<QString, QString> m_errors;

	static std::unique_ptr<PluginFactory> s_instance;

	static void filterPlugins(QSet<QFileInfo>& files);
};

//Short-hand function
LMMS_EXPORT PluginFactory* getPluginFactory();


} // namespace lmms

#endif // LMMS_PLUGIN_FACTORY_H
