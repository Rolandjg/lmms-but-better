/*
 * PluginFactory.cpp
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

#include "PluginFactory.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QLibrary>
#include <QRegularExpression>
#include <algorithm>
#include <memory>
#include "lmmsconfig.h"

#include "ConfigManager.h"
#include "Plugin.h"

// QT qHash specialization, needs to be in global namespace
qint64 qHash(const QFileInfo& fi)
{
	return qHash(fi.absoluteFilePath());
}

namespace lmms
{


#ifdef LMMS_BUILD_WIN32
	QStringList nameFilters("*.dll");
#else
	QStringList nameFilters("lib*.so");
#endif

std::unique_ptr<PluginFactory> PluginFactory::s_instance;

PluginFactory::PluginFactory()
{
	setupSearchPaths();
	scanCandidateFiles();
}

void PluginFactory::setupSearchPaths()
{
	// Adds a search path relative to the main executable if the path exists.
	auto addRelativeIfExists = [](const QString & path) {
		QDir dir(qApp->applicationDirPath());
		if (!path.isEmpty() && dir.cd(path)) {
			QDir::addSearchPath("plugins", dir.absolutePath());
		}
	};

	// We're either running LMMS installed on an Unixoid or we're running a
	// portable version like we do on Windows.
	// We want to find our plugins in both cases:
	//  (a) Installed (Unix):
	//      e.g. binary at /usr/bin/lmms - plugin dir at /usr/lib/lmms/
	//  (b) Portable:
	//      e.g. binary at "C:/Program Files/LMMS/lmms.exe"
	//           plugins at "C:/Program Files/LMMS/plugins/"

#ifndef LMMS_BUILD_WIN32
	addRelativeIfExists("../lib/lmms"); // Installed
#endif
	addRelativeIfExists("plugins"); // Portable
#ifdef PLUGIN_DIR // We may also have received a relative directory via a define
	addRelativeIfExists(PLUGIN_DIR);
#endif
	// Or via an environment variable:
	if (const char* env_path = std::getenv("LMMS_PLUGIN_DIR"))
		QDir::addSearchPath("plugins", env_path);

	QDir::addSearchPath("plugins", ConfigManager::inst()->workingDir() + "plugins");
}

PluginFactory* PluginFactory::instance()
{
	if (s_instance == nullptr)
		s_instance = std::make_unique<PluginFactory>();

	return s_instance.get();
}

PluginFactory* getPluginFactory()
{
	return PluginFactory::instance();
}

void PluginFactory::scanCandidateFiles() const
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);

	m_candidateFiles.clear();
	m_candidateFilesByName.clear();

	for (const QString& searchPath : QDir::searchPaths("plugins"))
	{
		auto discoveredPluginList = QDir(searchPath).entryInfoList(nameFilters);
		m_candidateFiles.unite(QSet<QFileInfo>(discoveredPluginList.begin(), discoveredPluginList.end()));
	}

	// Apply any plugin filters from environment LMMS_EXCLUDE_PLUGINS
	filterPlugins(m_candidateFiles);

	for (const QFileInfo& file : m_candidateFiles)
	{
		QString key = file.baseName();
		if (key.startsWith(QLatin1String("lib")))
		{
			key = key.mid(3);
		}
		m_candidateFilesByName.insert(key.toLower(), file);
	}
	m_candidatesScanned = true;
}

void PluginFactory::preloadSupportLibraries() const
{
	for (const QFileInfo& file : m_candidateFiles)
	{
		const QString base = file.baseName();
		if (base.endsWith(QLatin1String("Core"), Qt::CaseInsensitive)
			|| base.endsWith(QLatin1String("base"), Qt::CaseInsensitive))
		{
			loadPluginFile(file, false);
		}
	}
}

bool PluginFactory::loadPluginFile(const QFileInfo& file, bool recordError) const
{
	const QString absPath = file.absoluteFilePath();
	if (m_loadedFilePaths.contains(absPath)) { return true; }

	auto library = std::make_shared<QLibrary>(absPath);
	if (!library->load())
	{
		if (recordError)
		{
			m_errors[file.baseName()] = library->errorString();
			qWarning("%s", library->errorString().toLocal8Bit().data());
		}
		return false;
	}

	m_loadedFilePaths.insert(absPath);

	Plugin::Descriptor* pluginDescriptor = nullptr;
	if (library->resolve("lmms_plugin_main"))
	{
		QString descriptorName = file.baseName() + "_plugin_descriptor";
		if (descriptorName.left(3) == "lib")
		{
			descriptorName = descriptorName.mid(3);
		}

		pluginDescriptor = reinterpret_cast<Plugin::Descriptor*>(library->resolve(descriptorName.toUtf8().constData()));
		if (pluginDescriptor == nullptr)
		{
			qWarning() << qApp->translate("PluginFactory", "LMMS plugin %1 does not have a plugin descriptor named %2!")
				.arg(absPath).arg(descriptorName);
			return true;
		}
	}

	if (pluginDescriptor)
	{
		PluginInfo info;
		info.file = file;
		info.library = library;
		info.descriptor = pluginDescriptor;
		m_pluginInfos << info;
		m_pluginByName.insert(QString::fromUtf8(pluginDescriptor->name), info);

		auto addSupportedFileTypes =
			[this](QString supportedFileTypes,
				const PluginInfo& info,
				const Plugin::Descriptor::SubPluginFeatures::Key* key = nullptr)
		{
			if (!supportedFileTypes.isNull())
			{
				for (const QString& ext : supportedFileTypes.split(','))
				{
					PluginInfoAndKey infoAndKey;
					infoAndKey.info = info;
					infoAndKey.key = key
						? *key
						: Plugin::Descriptor::SubPluginFeatures::Key();
					m_pluginByExt.insert(ext, infoAndKey);
				}
			}
		};

		if (info.descriptor->supportedFileTypes)
		{
			addSupportedFileTypes(QString(info.descriptor->supportedFileTypes), info);
		}

		if (info.descriptor->subPluginFeatures
			&& info.descriptor->subPluginFeatures->hasAdditionalFileExtensions())
		{
			Plugin::Descriptor::SubPluginFeatures::KeyList subPluginKeys;
			info.descriptor->subPluginFeatures->listSubPluginKeys(
				info.descriptor,
				subPluginKeys);
			for (const Plugin::Descriptor::SubPluginFeatures::Key& key : subPluginKeys)
			{
				addSupportedFileTypes(key.additionalFileExtensions(), info, &key);
			}
		}

		m_descriptors.insert(info.descriptor->type, info.descriptor);
	}
	return true;
}

bool PluginFactory::discoverNextPluginImpl(QString* loadedName) const
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	if (m_allDiscovered) { return false; }
	if (!m_candidatesScanned) { scanCandidateFiles(); }

	if (!m_incrementalStarted)
	{
		// Single pass over all libraries, then one retry pass over only those whose
		// dependencies (such as libZynAddSubFxCore) were not loaded yet. Support
		// libraries go first so dependants usually succeed on the first pass.
		m_pendingFiles = m_candidateFiles.values();
		std::stable_sort(m_pendingFiles.begin(), m_pendingFiles.end(),
			[](const QFileInfo& a, const QFileInfo& b)
			{
				const auto isSupport = [](const QFileInfo& f)
				{
					const QString base = f.baseName();
					return base.endsWith(QLatin1String("Core"), Qt::CaseInsensitive)
						|| base.endsWith(QLatin1String("base"), Qt::CaseInsensitive);
				};
				const bool sa = isSupport(a);
				const bool sb = isSupport(b);
				if (sa != sb) { return sa; }
				return a.fileName().compare(b.fileName(), Qt::CaseInsensitive) < 0;
			});
		m_retryFiles.clear();
		m_retryPass = false;
		m_incrementalStarted = true;
	}

	if (m_pendingFiles.isEmpty() && !m_retryPass && !m_retryFiles.isEmpty())
	{
		m_pendingFiles = m_retryFiles;
		m_retryFiles.clear();
		m_retryPass = true;
	}

	if (!m_pendingFiles.isEmpty())
	{
		const QFileInfo file = m_pendingFiles.takeFirst();
		if (loadedName) { *loadedName = file.baseName(); }
		if (!loadPluginFile(file, m_retryPass) && !m_retryPass)
		{
			m_retryFiles.append(file);
		}
		if (!m_pendingFiles.isEmpty() || (!m_retryPass && !m_retryFiles.isEmpty())) { return true; }
	}

	m_allDiscovered = true;
	m_incrementalStarted = false;
	m_retryPass = false;
	m_retryFiles.clear();
	return false;
}

bool PluginFactory::discoverNextPlugin(QString* loadedName)
{
	return discoverNextPluginImpl(loadedName);
}

bool PluginFactory::isFullyDiscovered() const
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	return m_allDiscovered;
}

int PluginFactory::discoveryTotal() const
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	if (!m_candidatesScanned) { scanCandidateFiles(); }
	return static_cast<int>(m_candidateFiles.size());
}

int PluginFactory::discoveryDone() const
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	if (m_allDiscovered) { return discoveryTotal(); }
	if (!m_incrementalStarted) { return 0; }
	const int remaining = static_cast<int>(m_pendingFiles.size())
		+ (m_retryPass ? 0 : static_cast<int>(m_retryFiles.size()));
	return std::max(0, discoveryTotal() - remaining);
}

Plugin::DescriptorList PluginFactory::discoveredDescriptors(Plugin::Type type) const
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	return m_descriptors.values(type);
}

void PluginFactory::ensureAllDiscovered() const
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	while (discoverNextPluginImpl(nullptr)) {}
}

Plugin::DescriptorList PluginFactory::descriptors() const
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	ensureAllDiscovered();
	return m_descriptors.values();
}

Plugin::DescriptorList PluginFactory::descriptors(Plugin::Type type) const
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	ensureAllDiscovered();
	return m_descriptors.values(type);
}

const PluginFactory::PluginInfoList& PluginFactory::pluginInfos() const
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	ensureAllDiscovered();
	return m_pluginInfos;
}

PluginFactory::PluginInfoAndKey PluginFactory::pluginSupportingExtension(const QString& ext)
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	ensureAllDiscovered();
	return m_pluginByExt.value(ext, PluginInfoAndKey());
}

PluginFactory::PluginInfo PluginFactory::pluginInfo(const char* name) const
{
	if (!name || !*name) { return PluginInfo(); }

	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	const QString nameStr = QString::fromUtf8(name);
	if (const auto it = m_pluginByName.constFind(nameStr); it != m_pluginByName.constEnd())
	{
		return *it;
	}

	if (!m_allDiscovered)
	{
		if (!m_candidatesScanned) { scanCandidateFiles(); }

		// Fast path: load only the matching plugin library on demand instead of
		// dlopen-ing every plugin in the plugins directory at startup.
		if (const auto fileIt = m_candidateFilesByName.constFind(nameStr.toLower());
			fileIt != m_candidateFilesByName.constEnd())
		{
			if (!loadPluginFile(*fileIt, false))
			{
				preloadSupportLibraries();
				loadPluginFile(*fileIt, true);
			}
			if (const auto it = m_pluginByName.constFind(nameStr); it != m_pluginByName.constEnd())
			{
				return *it;
			}
		}

		// Fallback for plugins whose internal descriptor name does not match their filename
		ensureAllDiscovered();
		if (const auto it = m_pluginByName.constFind(nameStr); it != m_pluginByName.constEnd())
		{
			return *it;
		}
	}

	return PluginInfo();
}

QString PluginFactory::errorString(QString pluginName) const
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	ensureAllDiscovered();
	static QString notfound = qApp->translate("PluginFactory", "Plugin not found.");
	return m_errors.value(pluginName, notfound);
}

void PluginFactory::discoverPlugins()
{
	std::lock_guard<std::recursive_mutex> lock(m_mutex);
	m_descriptors.clear();
	m_pluginInfos.clear();
	m_pluginByName.clear();
	m_pluginByExt.clear();
	m_loadedFilePaths.clear();
	m_errors.clear();
	m_allDiscovered = false;
	m_candidatesScanned = false;
	m_incrementalStarted = false;
	m_retryPass = false;
	m_pendingFiles.clear();
	m_retryFiles.clear();

	scanCandidateFiles();
	ensureAllDiscovered();
}

// Builds QList<QRegularExpression> based on environment variable envVar
QList<QRegularExpression> PluginFactory::getExcludePatterns(const char* envVar) {
	QList<QRegularExpression> excludePatterns;
	QString excludePatternString = std::getenv(envVar);

	if (!excludePatternString.isEmpty()) {
		QStringList patterns = excludePatternString.split(',');
		for (const QString& pattern : patterns) {
			if (pattern.trimmed().isEmpty()) {
				continue;
			}
			QRegularExpression regex(pattern.trimmed());
			if (regex.isValid()) {
				excludePatterns << regex;
			} else {
				qWarning() << "Invalid regular expression:" << pattern;
			}
		}
	}
	return excludePatterns;
}

// Filter plugins based on environment variable, e.g. export LMMS_EXCLUDE_PLUGINS="libcarla"
void PluginFactory::filterPlugins(QSet<QFileInfo>& files) {
	// Get filter
	QList<QRegularExpression> excludePatterns = getExcludePatterns("LMMS_EXCLUDE_PLUGINS");
	if (excludePatterns.isEmpty()) {
		return;
	}

  	// Get files to remove
	QSet<QFileInfo> filesToRemove;
	for (const QFileInfo& fileInfo : files) {
		bool exclude = false;
		QString filePath = fileInfo.filePath();

		for (const QRegularExpression& pattern : excludePatterns) {
			if (pattern.match(filePath).hasMatch()) {
				exclude = true;
				break;
			}
		}

		if (exclude) {
			filesToRemove.insert(fileInfo);
		}
	}

	// Remove them
	for (const QFileInfo& fileInfo : filesToRemove) {
		files.remove(fileInfo);
	}
}

QString PluginFactory::PluginInfo::name() const
{
	return descriptor ? descriptor->name : QString();
}


} // namespace lmms
