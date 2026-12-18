/*
 * Vst3Manager.cpp - discovery of installed VST3 plugins
 *
 * Copyright (c) 2026 LMMS developers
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

#include "Vst3Manager.h"

#ifndef Q_OS_WIN
#include <dlfcn.h>
#endif

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QProcess>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QThread>
#include <algorithm>
#include <atomic>
#include <iterator>
#include <thread>

#include "ConfigManager.h"
#include "Vst3Module.h"
#include "Vst3NativeModule.h"

namespace lmms::vst3
{

namespace
{

#ifdef Q_OS_WIN
constexpr auto ExecutableSuffix = ".exe";
#else
constexpr auto ExecutableSuffix = "";
#endif

//! Path of the library containing this code (vst3base)
QString libraryPath()
{
#ifdef Q_OS_WIN
	HMODULE module = nullptr;
	if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		reinterpret_cast<LPCWSTR>(&libraryPath), &module)) { return {}; }
	wchar_t buffer[32768];
	const DWORD length = GetModuleFileNameW(module, buffer, static_cast<DWORD>(std::size(buffer)));
	if (length == 0 || length >= std::size(buffer)) { return {}; }
	return QDir::fromNativeSeparators(QString::fromWCharArray(buffer, static_cast<int>(length)));
#else
	Dl_info library{};
	if (!dladdr(reinterpret_cast<void*>(&libraryPath), &library)) { return {}; }
	return QString::fromLocal8Bit(library.dli_fname);
#endif
}

QString cacheFilePath()
{
	QString dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
	if (dir.isEmpty())
	{
		dir = ConfigManager::inst()->workingDir();
	}
	if (dir.isEmpty()) { return {}; }
	return QDir(dir).filePath(QStringLiteral("vst3-scan-cache-v1.json"));
}

QString resolveScannerExecutable()
{
	// The scanner lives in the plugin directory. That is usually beside this
	// library, but bundlers such as linuxdeploy may also copy the library into
	// lib/ and the plugins then load that copy, so fall back to the plugin
	// search path. Do not fall back to loading untrusted modules in the UI
	// process when the scanner is missing.
	const QString scannerName = QStringLiteral("Vst3Scanner") + ExecutableSuffix;
	const QString library = libraryPath();
	QString scanner = library.isEmpty() ? QString{} : QFileInfo{library}.absolutePath() + "/" + scannerName;
	if (scanner.isEmpty() || !QFileInfo::exists(scanner))
	{
		scanner = QFileInfo{"plugins:" + scannerName}.absoluteFilePath();
	}
	if (!QFileInfo::exists(scanner))
	{
		qWarning() << "VST3: cannot find" << scannerName << "beside" << library << "or in the plugin directory";
		return {};
	}
	return scanner;
}

Vst3ClassInfo parseClassObject(const QJsonObject& object, const QString& canonical)
{
	Vst3ClassInfo info;
	info.uid = object.value("uid").toString();
	info.name = object.value("name").toString();
	info.vendor = object.value("vendor").toString();
	info.version = object.value("version").toString();
	info.subCategories = object.value("categories").toString();
	info.modulePath = canonical;
	const auto categories = info.subCategories.split('|');
	info.isInstrument = categories.contains("Instrument") || info.subCategories.isEmpty();
	info.isFx = categories.contains("Fx") || !info.isInstrument || info.subCategories.isEmpty();
	return info;
}

QProcessEnvironment buildScannerEnvironment()
{
	// The scanner sits in the plugin directory, but bundled Qt plugins are
	// found through the qt.conf beside the main executable (AppImage) or sit
	// beside lmms.exe (Windows), so point the scanner at LMMS's Qt plugins.
	auto environment = QProcessEnvironment::systemEnvironment();
	QStringList qtPluginPaths;
	for (const auto& dir : QCoreApplication::libraryPaths()) { qtPluginPaths << QDir::toNativeSeparators(dir); }
	environment.insert("QT_PLUGIN_PATH", qtPluginPaths.join(QDir::listSeparator()));
#ifdef Q_OS_LINUX
	if (!environment.contains("QT_QPA_PLATFORM")
		&& environment.value("DISPLAY").isEmpty()
		&& environment.value("WAYLAND_DISPLAY").isEmpty())
	{
		environment.insert("QT_QPA_PLATFORM", "offscreen");
	}
#endif
#ifdef Q_OS_WIN
	// Windows does not search the plugin directory for Qt's DLLs either
	environment.insert("PATH", QDir::toNativeSeparators(QCoreApplication::applicationDirPath())
		+ QDir::listSeparator() + environment.value("PATH"));
#endif
	return environment;
}

bool runScannerSubprocess(const QString& scanner, const QProcessEnvironment& environment,
	const QString& path, const QString& canonical, const QString& binary,
	std::vector<Vst3ClassInfo>& outClasses)
{
	QTemporaryFile result;
	if (binary.isEmpty() || !result.open()) { return false; }

	QProcess process;
	process.setProcessChannelMode(QProcess::MergedChannels);
	process.setProcessEnvironment(environment);
	process.start(scanner, {binary, result.fileName()});
	if (!process.waitForStarted(5000) || !process.waitForFinished(30000))
	{
#ifdef Q_OS_LINUX
		// LMMS is a child subreaper, so Wine hosts the scanner leaves behind
		// would become ours and outlive LMMS if they hang
		const auto scannerPid = static_cast<pid_t>(process.processId());
		for (const pid_t host : Vst3StuckHostReaper::yabridgeHosts(scannerPid, false))
		{
			::kill(host, SIGKILL);
		}
#endif
		process.kill();
		process.waitForFinished(1000);
		qWarning() << "VST3: scanner could not finish for" << path << process.errorString();
		return false;
	}
	if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
	{
		qWarning() << "VST3: skipping failed plugin" << path << process.readAll().right(2048);
		return false;
	}
	const auto json = QJsonDocument::fromJson(result.readAll());
	if (!json.isArray()) { return false; }
	for (const auto& value : json.array())
	{
		outClasses.push_back(parseClassObject(value.toObject(), canonical));
	}
	return true;
}

} // namespace


Vst3Manager* Vst3Manager::instance()
{
	static Vst3Manager s_instance;
	return &s_instance;
}




QStringList Vst3Manager::searchPaths()
{
	QStringList paths;

	const QString envPath = QProcessEnvironment::systemEnvironment().value("VST3_PATH");
	if (!envPath.isEmpty())
	{
		for (const auto& p : envPath.split(QDir::listSeparator(), Qt::SkipEmptyParts)) { paths << p; }
	}

#if defined(Q_OS_MACOS)
	paths << QDir::homePath() + "/Library/Audio/Plug-Ins/VST3";
	paths << "/Library/Audio/Plug-Ins/VST3";
#elif defined(Q_OS_WIN)
	// per-user and system-wide locations from the VST3 specification
	const QString localAppData = qEnvironmentVariable("LOCALAPPDATA");
	if (!localAppData.isEmpty()) { paths << QDir::fromNativeSeparators(localAppData) + "/Programs/Common/VST3"; }
	const QString commonFiles = qEnvironmentVariable("COMMONPROGRAMFILES", "C:/Program Files/Common Files");
	paths << QDir::fromNativeSeparators(commonFiles) + "/VST3";
#else
	paths << QDir::homePath() + "/.vst3";
	paths << "/usr/lib/vst3" << "/usr/local/lib/vst3";
#endif
	const auto config = ConfigManager::inst();
	paths << config->vstDir() << config->userLadspaDir();
#ifdef Q_OS_WIN
	// drive letters contain colons; LMMS separates these with commas
	paths << config->ladspaDir().split(',', Qt::SkipEmptyParts);
#else
	paths << config->ladspaDir().split(':', Qt::SkipEmptyParts);
#endif
	paths.removeAll(QString());
	paths.removeDuplicates();

	return paths;
}




std::vector<Vst3ClassInfo> Vst3Manager::classes()
{
	std::lock_guard<std::recursive_mutex> lock{m_mutex};
	scanIfNeeded();
	return m_classes;
}




std::optional<Vst3ClassInfo> Vst3Manager::findByUid(const QString& uid, const QString& fileHint)
{
	std::lock_guard<std::recursive_mutex> lock{m_mutex};
	if (uid.isEmpty()) { return std::nullopt; }
	// Prefer the project/browser's exact module: native and bridged builds
	// may share a class UID. Also avoids scanning unrelated plugins when
	// loading a known module directly.
	if (!fileHint.isEmpty() && QFileInfo::exists(fileHint))
	{
		const QString canonical = QFileInfo{Vst3Module::hostPath(fileHint)}.canonicalFilePath();
		scanModule(canonical);
		for (const auto& info : m_classes)
		{
			if (info.uid == uid && info.modulePath == canonical) { return info; }
		}
	}

	scanIfNeeded();
	for (const auto& info : m_classes)
	{
		if (info.uid == uid) { return info; }
	}

	return std::nullopt;
}




std::vector<Vst3ClassInfo> Vst3Manager::classesInFile(const QString& path)
{
	std::lock_guard<std::recursive_mutex> lock{m_mutex};
	scanModule(path);

	const QString canonical = QFileInfo{Vst3Module::hostPath(path)}.canonicalFilePath();
	std::vector<Vst3ClassInfo> result;
	for (const auto& info : m_classes)
	{
		if (info.modulePath == canonical) { result.push_back(info); }
	}
	return result;
}




void Vst3Manager::rescan()
{
	std::lock_guard<std::recursive_mutex> lock{m_mutex};
	m_classes.clear();
	m_attemptedModules.clear();
	m_diskCache.clear();
	m_cacheLoaded = true;
	m_cacheDirty = true;
	m_scanned = false;
	scanIfNeeded();
}




void Vst3Manager::loadCacheIfNeeded()
{
	if (m_cacheLoaded) { return; }
	m_cacheLoaded = true;

	const QString path = cacheFilePath();
	if (path.isEmpty()) { return; }

	QFile file(path);
	if (!file.open(QIODevice::ReadOnly)) { return; }

	const auto doc = QJsonDocument::fromJson(file.readAll());
	if (!doc.isObject()) { return; }
	const auto root = doc.object();
	if (root.value("version").toInt() != 1) { return; }

	const auto modules = root.value("modules").toObject();
	for (auto it = modules.constBegin(); it != modules.constEnd(); ++it)
	{
		const auto entryObj = it.value().toObject();
		CachedModule entry;
		entry.binaryPath = entryObj.value("binary").toString();
		entry.mtimeMs = static_cast<qint64>(entryObj.value("mtime").toDouble());
		entry.size = static_cast<qint64>(entryObj.value("size").toDouble());
		for (const auto& clsVal : entryObj.value("classes").toArray())
		{
			entry.classes.push_back(parseClassObject(clsVal.toObject(), it.key()));
		}
		m_diskCache.insert(it.key(), std::move(entry));
	}
}




void Vst3Manager::saveCache() const
{
	const QString path = cacheFilePath();
	if (path.isEmpty()) { return; }

	QDir().mkpath(QFileInfo(path).absolutePath());

	QJsonObject modules;
	for (auto it = m_diskCache.constBegin(); it != m_diskCache.constEnd(); ++it)
	{
		QJsonArray classesArr;
		for (const auto& info : it.value().classes)
		{
			classesArr.append(QJsonObject{
				{"uid", info.uid},
				{"name", info.name},
				{"vendor", info.vendor},
				{"version", info.version},
				{"categories", info.subCategories}
			});
		}
		modules.insert(it.key(), QJsonObject{
			{"binary", it.value().binaryPath},
			{"mtime", static_cast<double>(it.value().mtimeMs)},
			{"size", static_cast<double>(it.value().size)},
			{"classes", classesArr}
		});
	}

	QSaveFile out(path);
	if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) { return; }
	out.write(QJsonDocument(QJsonObject{{"version", 1}, {"modules", modules}}).toJson(QJsonDocument::Compact));
	out.commit();
}




bool Vst3Manager::tryLoadFromCache(const QString& canonical, const QString& binary, qint64 mtimeMs, qint64 size)
{
	if (qEnvironmentVariableIsSet("LMMS_TEST_VST3_CRASH")) { return false; }

	loadCacheIfNeeded();
	const auto it = m_diskCache.constFind(canonical);
	if (it == m_diskCache.constEnd()) { return false; }
	if (it->binaryPath != binary || it->mtimeMs != mtimeMs || it->size != size) { return false; }

	for (const auto& info : it->classes)
	{
		m_classes.push_back(info);
	}
	return true;
}




void Vst3Manager::scanIfNeeded()
{
	if (m_scanned) { return; }
	m_scanned = true;
	loadCacheIfNeeded();

	struct PendingScan
	{
		QString path;
		QString canonical;
		QString binary;
		qint64 mtimeMs = 0;
		qint64 size = 0;
		bool ok = false;
		std::vector<Vst3ClassInfo> classes;
	};
	std::vector<PendingScan> pending;

	for (const auto& root : searchPaths())
	{
		if (!QFileInfo::exists(root)) { continue; }

		QDirIterator it{root, {"*.vst3"}, QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot,
			QDirIterator::Subdirectories | QDirIterator::FollowSymlinks};
		while (it.hasNext())
		{
			const QString path = it.next();
			const QString canonical = QFileInfo{Vst3Module::hostPath(path)}.canonicalFilePath();
			if (canonical.isEmpty() || m_attemptedModules.contains(canonical)) { continue; }
			m_attemptedModules.insert(canonical);

			const QString binary = Vst3Module::resolveModulePath(canonical);
			if (binary.isEmpty()) { continue; }

			const QFileInfo binInfo{binary};
			const qint64 mtimeMs = binInfo.lastModified().toMSecsSinceEpoch();
			const qint64 size = binInfo.size();
			if (tryLoadFromCache(canonical, binary, mtimeMs, size)) { continue; }

			pending.push_back(PendingScan{path, canonical, binary, mtimeMs, size, false, {}});
		}
	}

	if (!pending.empty())
	{
		const QString scanner = resolveScannerExecutable();
		if (!scanner.isEmpty())
		{
			const QProcessEnvironment scannerEnv = buildScannerEnvironment();
			if (pending.size() == 1)
			{
				pending[0].ok = runScannerSubprocess(scanner, scannerEnv, pending[0].path, pending[0].canonical,
					pending[0].binary, pending[0].classes);
			}
			else
			{
				const std::size_t workerCount = std::min<std::size_t>(
					pending.size(),
					static_cast<std::size_t>(std::clamp(QThread::idealThreadCount(), 1, 4)));
				std::atomic<std::size_t> nextIndex{0};
				std::vector<std::thread> workers;
				workers.reserve(workerCount);
				for (std::size_t w = 0; w < workerCount; ++w)
				{
					workers.emplace_back([&]() {
						for (;;)
						{
							const std::size_t idx = nextIndex.fetch_add(1, std::memory_order_relaxed);
							if (idx >= pending.size()) { break; }
							pending[idx].ok = runScannerSubprocess(scanner, scannerEnv, pending[idx].path,
								pending[idx].canonical, pending[idx].binary, pending[idx].classes);
						}
					});
				}
				for (auto& t : workers) { t.join(); }
			}

			for (auto& item : pending)
			{
				if (!item.ok) { continue; }
				for (const auto& info : item.classes) { m_classes.push_back(info); }
				m_diskCache.insert(item.canonical, CachedModule{item.binary, item.mtimeMs, item.size, std::move(item.classes)});
				m_cacheDirty = true;
			}
		}
	}

	if (m_cacheDirty)
	{
		saveCache();
		m_cacheDirty = false;
	}
}




void Vst3Manager::scanModule(const QString& path, bool saveCacheImmediately)
{
	const QString canonical = QFileInfo{Vst3Module::hostPath(path)}.canonicalFilePath();
	if (canonical.isEmpty()) { return; }

	if (m_attemptedModules.contains(canonical)) { return; }
	m_attemptedModules.insert(canonical);

	const QString binary = Vst3Module::resolveModulePath(canonical);
	if (binary.isEmpty()) { return; }

	const QFileInfo binInfo{binary};
	const qint64 mtimeMs = binInfo.lastModified().toMSecsSinceEpoch();
	const qint64 size = binInfo.size();
	if (tryLoadFromCache(canonical, binary, mtimeMs, size)) { return; }

	const QString scanner = resolveScannerExecutable();
	if (scanner.isEmpty()) { return; }

	std::vector<Vst3ClassInfo> classes;
	if (!runScannerSubprocess(scanner, buildScannerEnvironment(), path, canonical, binary, classes)) { return; }

	for (const auto& info : classes)
	{
		m_classes.push_back(info);
	}
	m_diskCache.insert(canonical, CachedModule{binary, mtimeMs, size, std::move(classes)});
	m_cacheDirty = true;
	if (saveCacheImmediately)
	{
		saveCache();
		m_cacheDirty = false;
	}
}


} // namespace lmms::vst3
