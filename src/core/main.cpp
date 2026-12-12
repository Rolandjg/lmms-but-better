/*
 * main.cpp - just main.cpp which is starting up app...
 *
 * Copyright (c) 2004-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
 * Copyright (c) 2012-2013 Paul Giblock    <p/at/pgiblock.net>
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

#include "lmmsconfig.h"
#include "lmmsversion.h"
#include "versioninfo.h"

#include <array>
#include <exception>
#include <typeinfo>

#include <QDebug>
#include <QDateTime>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLocale>
#include <QLockFile>
#include <QTimer>
#include <QTranslator>
#include <QApplication>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QTextStream>
#include <QThread>

#ifdef LMMS_BUILD_WIN32
#include <windows.h>
#endif

#ifdef LMMS_HAVE_PROCESS_H
#include <process.h>
#endif

#ifdef LMMS_HAVE_UNISTD_H
#include <unistd.h>
#endif

#ifdef LMMS_HAVE_SYS_PRCTL_H
#include <sys/prctl.h>
#endif

#include <csignal>  // To register the signal handler

#include "MainApplication.h"
#include "ConfigManager.h"
#include "DataFile.h"
#include "NotePlayHandle.h"
#include "embed.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "Hardware.h"
#include "ImportFilter.h"
#include "MainWindow.h"
#include "MixHelpers.h"
#include "Oscillator.h"
#include "OutputSettings.h"
#include "ProjectRenderer.h"
#include "RenderManager.h"
#include "ScriptApi.h"
#include "ScriptRunner.h"
#include "ScriptServer.h"
#include "Song.h"

#ifdef LMMS_DEBUG_FPE
#include <fenv.h> // For feenableexcept
#include <execinfo.h> // For backtrace and backtrace_symbols_fd
#include <unistd.h> // For STDERR_FILENO
#endif


#ifdef LMMS_DEBUG_FPE
void sigfpeHandler(int signum)
{

	// Get a back trace
	void *array[10];
	size_t size;

	// get void*'s for all entries on the stack
	size = backtrace(array, 10);

	backtrace_symbols_fd(array, size, STDERR_FILENO);

	// cleanup and close up stuff here
	// terminate program

	exit(signum);
}
#endif

#ifndef LMMS_BUILD_WIN32
#ifdef LMMS_DEBUG_FPE
// sigfpeHandler owns SIGFPE in these builds
constexpr auto crashSaveSignals = std::array{SIGSEGV, SIGABRT, SIGBUS, SIGILL};
#else
constexpr auto crashSaveSignals = std::array{SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL};
#endif

static pthread_t s_guiThread;
static std::atomic<bool> s_crashHandled = false;
static std::atomic<bool> s_guiCrashSaveStarted = false;
static std::atomic<bool> s_guiCrashSaveDone = false;

static void writeToStderr(std::string_view message)
{
	[[maybe_unused]] const auto written = ::write(STDERR_FILENO, message.data(), message.size());
}

static void writeCrashSave(bool withGuiState)
{
	lmms::Song* song = lmms::Engine::getSong();
	if (song->isLoadingProject() || song->isSavingProject()) { return; }
	QSaveFile file(lmms::ConfigManager::inst()->recoveryFile());
	if (!file.open(QIODevice::WriteOnly)) { return; }
	QTextStream stream(&file);
	song->toDataFile(withGuiState, true).write(stream);
	stream.flush();
	if (file.commit()) { writeToStderr("Project saved to the recovery file\n"); }
}

//! Last chance to keep the user's work when LMMS crashes: save the project to the recovery file, which
//! is offered on the next launch. Nothing in here is async-signal-safe, so this is best effort. A crash
//! while saving just ends the process, an alarm kills a save that deadlocks, and QSaveFile leaves the
//! previous recovery file alone unless the new one is complete
static void crashSaveHandler(int signum)
{
	if (s_crashHandled.exchange(true))
	{
		// The GUI thread crashed while saving for another thread, nothing more to do
		if (pthread_equal(pthread_self(), s_guiThread)) { raise(signum); }
		// Another thread crashed as well; the first one ends the process when it's done saving
		for (;;) { pause(); }
	}

	alarm(30);
	lmms::Song* song = lmms::Engine::getSong();
	if (song != nullptr && !song->isLoadingProject() && !song->isSavingProject())
	{
		writeToStderr("LMMS crashed, saving the project to the recovery file...\n");
		if (pthread_equal(pthread_self(), s_guiThread)) { writeCrashSave(true); }
		else
		{
			// Widgets may only be used from the GUI thread, saving the project notes from here crashed the
			// save. When another thread crashes the GUI thread is usually fine, so it does the saving
			QMetaObject::invokeMethod(qApp, [] {
				s_guiCrashSaveStarted = true;
				writeCrashSave(true);
				s_guiCrashSaveDone = true;
			}, Qt::QueuedConnection);
			for (int waited = 0; !s_guiCrashSaveDone && (s_guiCrashSaveStarted || waited < 100); ++waited)
			{
				usleep(100 * 1000);
			}
			if (!s_guiCrashSaveStarted)
			{
				// The GUI thread is stuck, probably waiting for the thread that crashed
				writeToStderr("The GUI isn't responding, saving the project without the editors' state...\n");
				writeCrashSave(false);
			}
		}
	}
	raise(signum);
}

static void installCrashSaveHandler()
{
	struct sigaction sa = {};
	sa.sa_handler = crashSaveHandler;
	// one-shot, and let raise() deliver the signal again from inside the handler
	sa.sa_flags = SA_RESETHAND | SA_NODEFER;
	sigemptyset(&sa.sa_mask);
	for (int signum : crashSaveSignals)
	{
		sigaction(signum, &sa, nullptr);
	}
}

//! Once LMMS is shutting down the user has already saved or discarded the project, and the engine is being
//! torn down. A crash from here on must not write a stale or empty project to the recovery file
static void uninstallCrashSaveHandler()
{
	for (int signum : crashSaveSignals)
	{
		signal(signum, SIG_DFL);
	}
}
#endif // LMMS_BUILD_WIN32

static std::terminate_handler s_defaultTerminate = nullptr;

//! An exception escaping a thread ends LMMS with one line on stderr, gone with the terminal. Keep what was
//! thrown and on which thread in crash.log in the working directory, so the crash can be tracked down
static void logTerminate()
{
	QString what = "std::terminate without an exception";
	if (const auto exception = std::current_exception())
	{
		try { std::rethrow_exception(exception); }
		catch (const std::exception& e) { what = QString{"%1: %2"}.arg(typeid(e).name(), e.what()); }
		catch (...) { what = "non-std exception"; }
	}
	const QThread* thread = QThread::currentThread();
	QFile log(lmms::ConfigManager::inst()->workingDir() + "crash.log");
	if (log.open(QIODevice::Append | QIODevice::Text))
	{
		QTextStream(&log) << QDateTime::currentDateTime().toString(Qt::ISODate) << " uncaught exception in "
			<< (thread ? thread->metaObject()->className() : "unknown thread")
			<< (thread && !thread->objectName().isEmpty() ? " \"" + thread->objectName() + "\"" : QString{})
			<< ": " << what << "\n";
	}
	s_defaultTerminate(); // prints to stderr and aborts, which runs the crash save
}

//! A second instance sharing the recovery file would offer the first one's autosave as a crashed session,
//! autosave over it and delete it on exit. So every instance locks the recovery file it uses and takes the
//! next one if a running instance holds it. A crashed instance leaves a stale lock, which gets taken over,
//! so its recovery file is still offered on the next launch
//! Of the free slots, the one with the newest crashed session wins, so a crash is offered on the next launch
//! whichever slot it used, and not an older leftover just because its slot came first
static std::unique_ptr<QLockFile> claimRecoveryFile()
{
	auto* config = lmms::ConfigManager::inst();
	std::unique_ptr<QLockFile> best;
	QString bestName;
	QDateTime bestSession; // invalid while the best slot has no recovery file
	for (int slot = 1; slot <= 16; ++slot)
	{
		const auto name = slot == 1 ? QString{"recover.mmp"} : QString{"recover-%1.mmp"}.arg(slot);
		auto lock = std::make_unique<QLockFile>(config->workingDir() + name + ".lock");
		lock->setStaleLockTime(0); // only a dead owner makes the lock stale, not its age
		if (!lock->tryLock())
		{
			// Not another instance (e.g. no working dir), so the next slot won't do better
			if (lock->error() != QLockFile::LockFailedError) { break; }
			continue;
		}
		const auto session = QFileInfo{config->workingDir() + name};
		if (!best || (session.isFile() && (!bestSession.isValid() || session.lastModified() > bestSession)))
		{
			// Replacing best unlocks the slot it held
			best = std::move(lock);
			bestName = name;
			bestSession = session.isFile() ? session.lastModified() : QDateTime{};
		}
	}
	if (best) { config->setRecoveryFileName(bestName); }
	return best;
}

//! The recovered session autosaves over the recovery file. If the project then fails to load, or the user
//! cancels loading it, that would replace the only copy of their work with an empty project within two
//! autosaves. So load from a copy that nothing ever writes to
static QString keepRecoveryFile(const QString& recoveryFile)
{
	const auto info = QFileInfo{recoveryFile};
	const auto copy = info.absolutePath() + "/recovered-"
		+ info.lastModified().toString("yyyy-MM-dd-HHmmss") + ".mmp";
	// Same timestamp means the same autosave, e.g. recovering again after LMMS crashed while loading it
	if (QFileInfo::exists(copy) || QFile::copy(recoveryFile, copy)) { return copy; }
	return recoveryFile;
}

static inline QString baseName( const QString & file )
{
	return QFileInfo( file ).absolutePath() + "/" +
			QFileInfo( file ).completeBaseName();
}


#ifdef LMMS_BUILD_WIN32
// Workaround for old MinGW
#ifdef __MINGW32__
extern "C" _CRTIMP errno_t __cdecl freopen_s(FILE** _File,
	const char *_Filename, const char *_Mode, FILE *_Stream);
#endif

// For qInstallMessageHandler
void consoleMessageHandler(QtMsgType type,
	const QMessageLogContext &context, const QString &msg)
{
    QByteArray localMsg = msg.toLocal8Bit();
    fprintf(stderr, "%s\n", localMsg.constData());
}
#endif // LMMS_BUILD_WIN32


inline void loadTranslation( const QString & tname,
	const QString & dir = lmms::ConfigManager::inst()->localeDir() )
{
	auto t = new QTranslator(QCoreApplication::instance());
	QString name = tname + ".qm";

	if (t->load(name, dir))
	{
		QCoreApplication::instance()->installTranslator(t);
	}
}




void printVersion( char *executableName )
{
	printf("LMMS %s\n(%s %s, Qt %s, %s)\n\n"
		"Build options:\n%s\n\n"
		"Copyright (c) %s\n\n"
		"This program is free software; you can redistribute it and/or\n"
		"modify it under the terms of the GNU General Public\n"
		"License as published by the Free Software Foundation; either\n"
		"version 2 of the License, or (at your option) any later version.\n\n"
		"Try \"%s --help\" for more information.\n\n", LMMS_VERSION,
		LMMS_BUILDCONF_PLATFORM, LMMS_BUILDCONF_MACHINE, QT_VERSION_STR, LMMS_BUILDCONF_COMPILER_VERSION, LMMS_BUILD_OPTIONS,
		LMMS_PROJECT_COPYRIGHT, executableName);
}




void printHelp()
{
	printf( "LMMS %s\n"
		"Copyright (c) %s\n\n"
		"Usage: lmms [global options...] [<action> [action parameters...]]\n\n"
		"Actions:\n"
		"  <no action> [options...] [<project>]  Start LMMS in normal GUI mode\n"
		"  dump <in>                             Dump XML of compressed file <in>\n"
		"  compress <in>                         Compress file <in>\n"
		"  render <project> [options...]         Render given project file\n"
		"  rendertracks <project> [options...]   Render each track to a different file\n"
		"  upgrade <in> [out]                    Upgrade file <in> and save as <out>\n"
		"                                        Standard out is used if no output file\n"
		"                                        is specified\n"
		"  makebundle <in> [out]                 Make a project bundle from the project\n"
		"                                        file <in> saving the resulting bundle\n"
		"                                        as <out>\n"
		"  script <file.py> [args...]            Run a Python script without the GUI and\n"
		"                                        exit with its exit code (same as\n"
		"                                        --headless --script <file.py> -- args)\n"
		"\nGlobal options:\n"
		"      --allowroot                Bypass root user startup check (use with\n"
		"          caution).\n"
		"  -c, --config <configfile>      Get the configuration from <configfile>\n"
		"  -h, --help                     Show this usage information and exit.\n"
		"  -v, --version                  Show version information and exit.\n"
		"\nOptions if no action is given:\n"
		"      --geometry <geometry>      Specify the size and position of\n"
		"          the main window\n"
		"          geometry is <xsizexysize+xoffset+yoffsety>.\n"
		"      --import <in> [-e]         Import MIDI or Hydrogen file <in>.\n"
		"          If -e is specified lmms exits after importing the file.\n"
		"\nScripting options (see doc/SCRIPTING.md):\n"
		"      --script <file.py>         Run a Python script once LMMS has started.\n"
		"          Arguments after \"--\" are passed to the script.\n"
		"      --exit-after-script        Quit when the script ends (exit code = the script's).\n"
		"      --headless                 Don't start the GUI (with --script or --script-server).\n"
		"      --script-server            Accept scripting connections from other programs\n"
		"          (e.g. AI agents using the \"lmms\" Python module) and print the details.\n"
		"      --script-port <port>       Port for the script server (default: any free port).\n"
		"\nOptions for \"render\" and \"rendertracks\":\n"
		"  -a, --float                    Use 32bit float bit depth\n"
		"  -b, --bitrate <bitrate>        Specify output bitrate in KBit/s\n"
		"          Default: 160.\n"
		"  -f, --format <format>         Specify format of render-output where\n"
		"          Format is either 'wav', 'flac', 'ogg' or 'mp3'.\n"
		"  -l, --loop                     Render as a loop\n"
		"  -m, --mode                     Stereo mode used for MP3 export\n"
		"          Possible values: s, j, m\n"
		"            s: Stereo\n"
		"            j: Joint Stereo\n"
		"            m: Mono\n"
		"          Default: j\n"
		"  -o, --output <path>            Render into <path>\n"
		"          For \"render\", provide a file path\n"
		"          For \"rendertracks\", provide a directory path\n"
		"          If not specified, render will overwrite the input file\n"
		"          For \"rendertracks\", this might be required\n"
		"  -p, --profile <out>            Dump profiling information to file <out>\n"
		"  -s, --samplerate <samplerate>  Specify output samplerate in Hz\n"
		"          Range: 44100 (default) to 192000\n"
		"          Possible values: 1, 2, 4, 8\n"
		"          Default: 2\n\n",
		LMMS_VERSION, LMMS_PROJECT_COPYRIGHT );
}




void fileCheck( QString &file )
{
	QFileInfo fileToCheck( file );

	if( !fileToCheck.size() )
	{
		printf( "The file %s does not have any content.\n",
				file.toUtf8().constData() );
		exit( EXIT_FAILURE );
	}
	else if( fileToCheck.isDir() )
	{
		printf( "%s is a directory.\n",
				file.toUtf8().constData() );
		exit( EXIT_FAILURE );
	}
}

int usageError(const QString& message)
{
	qCritical().noquote() << QString("\n%1.\n\nTry \"%2 --help\" for more information.\n\n")
				   .arg( message ).arg( qApp->arguments()[0] );
	return EXIT_FAILURE;
}

int noInputFileError()
{
	return usageError( "No input file specified" );
}




//! Start the script server and/or run a script; returns false if that failed
bool startScripting(const QString& scriptFile, const QStringList& scriptArgs, bool announceServer,
	quint16 port, bool exitAfterScript)
{
	using namespace lmms::scripting;

	auto server = ScriptServer::instance();
	if (!server->start(port))
	{
		fprintf(stderr, "Could not start the script server on port %d\n", port);
		return false;
	}

	QObject::connect(ScriptApi::instance(), &ScriptApi::quitRequested, qApp, [](int code) {
		QCoreApplication::exit(code);
	});
	if (!lmms::gui::getGUI())
	{
		QObject::connect(ScriptApi::instance(), &ScriptApi::messagePosted, qApp, [](const QString& text) {
			printf("%s\n", text.toUtf8().constData());
			fflush(stdout);
		});
	}

	if (announceServer)
	{
		// one machine-readable line, so programs that launch LMMS can pick up port and token
		const auto info = QJsonDocument(server->connectionInfo()).toJson(QJsonDocument::Compact);
		printf("LMMS_SCRIPT_SERVER %s\n", info.constData());
		printf("Script server listening on 127.0.0.1:%d (details in %s)\n", server->port(),
			ScriptServer::connectionFile().toUtf8().constData());
		printf("Python module: %s\n", ScriptRunner::pythonModuleDir().toUtf8().constData());
		fflush(stdout);
	}

	if (scriptFile.isEmpty()) { return true; }

	auto runner = new ScriptRunner(qApp);
	QObject::connect(runner, &ScriptRunner::output, qApp, [](const QString& text, bool isError) {
		FILE* stream = isError ? stderr : stdout;
		fputs(text.toUtf8().constData(), stream);
		fflush(stream);
	});
	QObject::connect(runner, &ScriptRunner::finished, qApp, [exitAfterScript](int exitCode) {
		if (exitAfterScript) { QCoreApplication::exit(exitCode); }
	});
	if (lmms::gui::getGUI())
	{
		lmms::gui::getGUI()->mainWindow()->attachScriptRunner(runner);
	}
	QTimer::singleShot(0, runner, [runner, scriptFile, scriptArgs] {
		if (!runner->runFile(scriptFile, scriptArgs)) { emit runner->finished(EXIT_FAILURE); }
	});
	return true;
}


int main( int argc, char * * argv )
{
	using namespace lmms;

	s_defaultTerminate = std::set_terminate(logTerminate);

	bool coreOnly = false;
	bool fullscreen = true;
	bool exitAfterImport = false;
	bool allowRoot = false;
	bool renderLoop = false;
	bool renderTracks = false;
	bool headless = false;
	bool scriptServer = false;
	bool exitAfterScript = false;
	quint16 scriptPort = 0;
	QString scriptFile;
	QStringList scriptArgs;
	QString fileToLoad, fileToImport, renderOut, profilerOutputFile, configFile;

	// first of two command-line parsing stages
	for (int i = 1; i < argc; ++i)
	{
		QString arg = argv[i];

		if (arg == "--help" || arg == "-h")
		{
			printHelp();
			return EXIT_SUCCESS;
		}
		else if (arg == "--version" || arg == "-v")
		{
			printVersion(argv[0]);
			return EXIT_SUCCESS;
		}
		else if (arg == "render" || arg == "--render" || arg == "-r" )
		{
			coreOnly = true;
		}
		else if (arg == "rendertracks" || arg == "--rendertracks")
		{
			coreOnly = true;
			renderTracks = true;
		}
		else if (arg == "--")
		{
			break;
		}
		else if (arg == "script" || arg == "--headless")
		{
			coreOnly = true;
			headless = true;
			if (arg == "script") { break; }
		}
		else if (arg == "--allowroot")
		{
			allowRoot = true;
		}
		else if (arg == "--geometry" || arg == "-geometry")
		{
			if (arg == "--geometry") { argv[i]++; } // Delete the first "-" so Qt recognize the option
			// option -geometry is filtered by Qt later,
			// so we need to check its presence now to
			// determine, if the application should run in
			// fullscreen mode (default, no -geometry given).
			fullscreen = false;
		}
	}

#ifdef LMMS_DEBUG_FPE
	// Enable exceptions for certain floating point results
	// FE_UNDERFLOW is disabled for the time being
	feenableexcept( FE_INVALID   |
			FE_DIVBYZERO |
			FE_OVERFLOW  /*|
			FE_UNDERFLOW*/);

	// Install the trap handler
	// register signal SIGFPE and signal handler
	signal(SIGFPE, sigfpeHandler);
#endif
	signal(SIGINT, gui::GuiApplication::sigintHandler);

#ifdef LMMS_BUILD_WIN32
	// Don't touch redirected streams here
	// GetStdHandle should be called before AttachConsole
	HANDLE hStdIn = GetStdHandle(STD_INPUT_HANDLE);
	HANDLE hStdOut = GetStdHandle(STD_OUTPUT_HANDLE);
	HANDLE hStdErr = GetStdHandle(STD_ERROR_HANDLE);
	FILE *fIn, *fOut, *fErr;
	// Enable console output if available
	if (AttachConsole(ATTACH_PARENT_PROCESS))
	{
		if (!hStdIn)
		{
			freopen_s(&fIn, "CONIN$", "r", stdin);
		}
		if (!hStdOut)
		{
			freopen_s(&fOut, "CONOUT$", "w", stdout);
		}
		if (!hStdErr)
		{
			freopen_s(&fErr, "CONOUT$", "w", stderr);
		}
	}
	// Make Qt's debug message handlers work
	qInstallMessageHandler(consoleMessageHandler);
#endif

#if defined(LMMS_HAVE_SYS_PRCTL_H) && defined(PR_SET_CHILD_SUBREAPER)
	// Set the "child subreaper" attribute so that plugin child processes remain as lmms'
	// children even when some wrapper process exits, as it may happen with wine
	if (prctl(PR_SET_CHILD_SUBREAPER, 1))
	{
		perror("prctl(PR_SET_CHILD_SUBREAPER)");
	}
#endif

	// initialize memory managers
	NotePlayHandleManager::init();

	// initialize RNG
	srand( getpid() + time( 0 ) );

	disableDenormals();

#if !defined(LMMS_BUILD_WIN32) && !defined(LMMS_BUILD_HAIKU)
	if ( ( getuid() == 0 || geteuid() == 0 ) && !allowRoot )
	{
		printf( "LMMS cannot be run as root.\nUse \"--allowroot\" to override.\n\n" );
		return EXIT_FAILURE;
	}
#endif

#if (QT_VERSION < QT_VERSION_CHECK(6, 0, 0))
	// High-DPI scaling is always enabled in Qt >= 6.0
	QCoreApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
	// Let QIcon request device-resolution pixmaps (needed for sharp SVG icons on HiDPI screens)
	QCoreApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
#endif

	QCoreApplication * app = coreOnly ?
		new QCoreApplication( argc, argv ) :
				new gui::MainApplication(argc, argv);

	OutputSettings os(44100, 160, OutputSettings::BitDepth::Depth16Bit, OutputSettings::StereoMode::JointStereo);
	ProjectRenderer::ExportFileFormat eff = ProjectRenderer::ExportFileFormat::Wave;

	// second of two command-line parsing stages
	for( int i = 1; i < argc; ++i )
	{
		QString arg = argv[i];

		if (arg == "upgrade" || arg == "--upgrade" || arg  == "-u")
		{
			++i;

			if( i == argc )
			{
				return noInputFileError();
			}


			DataFile dataFile( QString::fromLocal8Bit( argv[i] ) );

			if( argc > i+1 ) // output file specified
			{
				dataFile.writeFile( QString::fromLocal8Bit( argv[i+1] ) );
			}
			else // no output file specified; use stdout
			{
				QTextStream ts( stdout );
				dataFile.write( ts );
				fflush( stdout );
			}

			return EXIT_SUCCESS;
		}
		else if (arg == "makebundle")
		{
			++i;

			if (i == argc)
			{
				return noInputFileError();
			}

			DataFile dataFile(QString::fromLocal8Bit(argv[i]));

			if (argc > i+1) // Project bundle file name given
			{
				printf("Making bundle\n");
				dataFile.writeFile(QString::fromLocal8Bit(argv[i+1]), true);
				return EXIT_SUCCESS;
			}
			else
			{
				return usageError("No project bundle name given");
			}
		}
		else if( arg == "--allowroot" )
		{
			// Ignore, processed earlier
#ifdef LMMS_BUILD_WIN32
			if( allowRoot )
			{
				printf( "\nOption \"--allowroot\" will be ignored on this platform.\n\n" );
			}
#endif

		}
		else if( arg == "dump" || arg == "--dump" || arg  == "-d" )
		{
			++i;

			if( i == argc )
			{
				return noInputFileError();
			}


			QFile f( QString::fromLocal8Bit( argv[i] ) );
			f.open( QIODevice::ReadOnly );
			QString d = qUncompress( f.readAll() );
			printf( "%s\n", d.toUtf8().constData() );

			return EXIT_SUCCESS;
		}
		else if( arg == "compress" || arg == "--compress" )
		{
			++i;

			if( i == argc )
			{
				return noInputFileError();
			}

			QFile f( QString::fromLocal8Bit( argv[i] ) );
			f.open( QIODevice::ReadOnly );
			QByteArray d = qCompress( f.readAll() ) ;
			fwrite( d.constData(), sizeof(char), d.size(), stdout );

			return EXIT_SUCCESS;
		}
		else if( arg == "render" || arg == "--render" || arg == "-r" ||
			arg == "rendertracks" || arg == "--rendertracks" )
		{
			++i;

			if( i == argc )
			{
				return noInputFileError();
			}


			fileToLoad = QString::fromLocal8Bit( argv[i] );
			renderOut = fileToLoad;
		}
		else if( arg == "--loop" || arg == "-l" )
		{
			renderLoop = true;
		}
		else if( arg == "--output" || arg == "-o" )
		{
			++i;

			if( i == argc )
			{
				return usageError( "No output file specified" );
			}


			renderOut = QString::fromLocal8Bit( argv[i] );
		}
		else if( arg == "--format" || arg == "-f" )
		{
			++i;

			if( i == argc )
			{
				return usageError( "No output format specified" );
			}


			const QString ext = QString( argv[i] );

			if( ext == "wav" )
			{
				eff = ProjectRenderer::ExportFileFormat::Wave;
			}
#ifdef LMMS_HAVE_OGGVORBIS
			else if( ext == "ogg" )
			{
				eff = ProjectRenderer::ExportFileFormat::Ogg;
			}
#endif
#ifdef LMMS_HAVE_MP3LAME
			else if( ext == "mp3" )
			{
				eff = ProjectRenderer::ExportFileFormat::MP3;
			}
#endif
			else if (ext == "flac")
			{
				eff = ProjectRenderer::ExportFileFormat::Flac;
			}
			else
			{
				return usageError( QString( "Invalid output format %1" ).arg( argv[i] ) );
			}
		}
		else if( arg == "--samplerate" || arg == "-s" )
		{
			++i;

			if( i == argc )
			{
				return usageError( "No samplerate specified" );
			}


			sample_rate_t sr = QString( argv[i] ).toUInt();
			if( sr >= 44100 && sr <= 192000 )
			{
				os.setSampleRate(sr);
			}
			else
			{
				return usageError( QString( "Invalid samplerate %1" ).arg( argv[i] ) );
			}
		}
		else if( arg == "--bitrate" || arg == "-b" )
		{
			++i;

			if( i == argc )
			{
				return usageError( "No bitrate specified" );
			}


			int br = QString( argv[i] ).toUInt();

			if( br >= 64 && br <= 384 )
			{
				os.setBitrate(br);
			}
			else
			{
				return usageError( QString( "Invalid bitrate %1" ).arg( argv[i] ) );
			}
		}
		else if( arg == "--mode" || arg == "-m" )
		{
			++i;

			if( i == argc )
			{
				return usageError( "No stereo mode specified" );
			}

			QString const mode( argv[i] );

			if( mode == "s" )
			{
				os.setStereoMode(OutputSettings::StereoMode::Stereo);
			}
			else if( mode == "j" )
			{
				os.setStereoMode(OutputSettings::StereoMode::JointStereo);
			}
			else if( mode == "m" )
			{
				os.setStereoMode(OutputSettings::StereoMode::Mono);
			}
			else
			{
				return usageError( QString( "Invalid stereo mode %1" ).arg( argv[i] ) );
			}
		}
		else if( arg =="--float" || arg == "-a" )
		{
			os.setBitDepth(OutputSettings::BitDepth::Depth32Bit);
		}
		else if (arg == "script" || arg == "--script")
		{
			++i;
			if (i == argc) { return usageError("No script file specified"); }
			scriptFile = QString::fromLocal8Bit(argv[i]);
			if (arg == "script")
			{
				exitAfterScript = true;
				for (++i; i < argc; ++i)
				{
					if (QString(argv[i]) != "--") { scriptArgs << QString::fromLocal8Bit(argv[i]); }
				}
			}
		}
		else if (arg == "--")
		{
			for (++i; i < argc; ++i) { scriptArgs << QString::fromLocal8Bit(argv[i]); }
		}
		else if (arg == "--headless")
		{
			exitAfterScript = true;
		}
		else if (arg == "--exit-after-script")
		{
			exitAfterScript = true;
		}
		else if (arg == "--script-server")
		{
			scriptServer = true;
		}
		else if (arg == "--script-port")
		{
			++i;
			if (i == argc) { return usageError("No port specified"); }
			scriptPort = QString(argv[i]).toUShort();
			scriptServer = true;
		}
		else if( arg == "--import" )
		{
			++i;

			if( i == argc )
			{
				return usageError( "No file specified for importing" );
			}

			fileToImport = QString::fromLocal8Bit( argv[i] );

			// exit after import? (only for debugging)
			if( QString( argv[i + 1] ) == "-e" )
			{
				exitAfterImport = true;
				++i;
			}
		}
		else if( arg == "--profile" || arg == "-p" )
		{
			++i;

			if( i == argc )
			{
				return usageError( "No profile specified" );
			}


			profilerOutputFile = QString::fromLocal8Bit( argv[i] );
		}
		else if( arg == "--config" || arg == "-c" )
		{
			++i;

			if( i == argc )
			{
				return usageError( "No configuration file specified" );
			}

			configFile = QString::fromLocal8Bit( argv[i] );
		}
		else
		{
			if( argv[i][0] == '-' )
			{
				return usageError( QString( "Invalid option %1" ).arg( argv[i] ) );
			}
			fileToLoad = QString::fromLocal8Bit( argv[i] );
		}
	}

	// Test file argument before continuing
	if( !fileToLoad.isEmpty() )
	{
		fileCheck( fileToLoad );
	}
	else if( !fileToImport.isEmpty() )
	{
		fileCheck( fileToImport );
	}

	ConfigManager::inst()->loadConfigFile(configFile);

	// The GUI claims a recovery file below, held until LMMS exits
	std::unique_ptr<QLockFile> recoveryLock;

	// set language
	QString pos = ConfigManager::inst()->value( "app", "language" );
	if( pos.isEmpty() )
	{
		pos = QLocale::system().name().left( 2 );
	}

	// load actual translation for LMMS
	loadTranslation( pos );

	// load translation for Qt-widgets/-dialogs
#ifdef QT_TRANSLATIONS_DIR
	// load from the original path first
	loadTranslation(QString("qt_") + pos, QT_TRANSLATIONS_DIR);
#endif
	// override it with bundled/custom one, if exists
	loadTranslation(QString("qt_") + pos, ConfigManager::inst()->localeDir());

#if _POSIX_C_SOURCE >= 1 || _XOPEN_SOURCE || _POSIX_SOURCE
	struct sigaction sa;
	sa.sa_handler = SIG_IGN;
	sa.sa_flags = SA_SIGINFO;
	if ( sigemptyset( &sa.sa_mask ) )
	{
		fprintf( stderr, "Signal initialization failed.\n" );
	}
	if ( sigaction( SIGPIPE, &sa, nullptr ) )
	{
		fprintf( stderr, "Signal initialization failed.\n" );
	}
#endif

	bool destroyEngine = false;

	// if we have an output file for rendering, just render the song
	// without starting the GUI
	if( !renderOut.isEmpty() )
	{
		Engine::init( true );
		destroyEngine = true;

		printf( "Loading project...\n" );
		Engine::getSong()->loadProject( fileToLoad );
		if( Engine::getSong()->isEmpty() )
		{
			printf("The project %s is empty, aborting!\n", fileToLoad.toUtf8().constData() );
			exit( EXIT_FAILURE );
		}
		printf( "Done\n" );

		Engine::getSong()->setExportLoop( renderLoop );

		// when rendering multiple tracks, renderOut is a directory
		// otherwise, it is a file, so we need to append the file extension
		if ( !renderTracks )
		{
			renderOut = baseName( renderOut ) +
				ProjectRenderer::getFileExtensionFromFormat(eff);
		}

		// create renderer
		auto r = new RenderManager(os, eff, renderOut);
		QObject::connect(r, &RenderManager::finished, qApp, [r] {
			const auto error = r->errorString();
			if (!error.isEmpty()) { fprintf(stderr, "\nExport failed: %s\n", error.toUtf8().constData()); }
			QCoreApplication::exit(error.isEmpty() ? EXIT_SUCCESS : EXIT_FAILURE);
		});

		// timer for progress-updates
		auto t = new QTimer(r);
		r->connect( t, SIGNAL(timeout()),
				SLOT(updateConsoleProgress()));
		t->start( 200 );

		if( profilerOutputFile.isEmpty() == false )
		{
			Engine::audioEngine()->profiler().setOutputFile( profilerOutputFile );
		}

		// start now!
		if ( renderTracks )
		{
			r->renderTracks();
		}
		else
		{
			r->renderProject();
		}
	}
	else if (headless)
	{
		if (scriptFile.isEmpty() && !scriptServer)
		{
			fprintf(stderr, "--headless needs --script <file.py> or --script-server. Try \"lmms --help\".\n");
			return EXIT_FAILURE;
		}
		// no GUI to route Ctrl+C through: let it terminate us
		signal(SIGINT, SIG_DFL);

		Engine::init(true);
		destroyEngine = true;

		if (!fileToLoad.isEmpty()) { Engine::getSong()->loadProject(fileToLoad); }
		else { Engine::getSong()->createNewProject(); }

		if (!startScripting(scriptFile, scriptArgs, scriptServer, scriptPort, exitAfterScript))
		{
			return EXIT_FAILURE;
		}
	}
	else // otherwise, start the GUI
	{
		using namespace lmms::gui;

		new GuiApplication();

		// re-intialize RNG - shared libraries might have srand() or
		// srandom() calls in their init procedure
		srand( getpid() + time( 0 ) );

		recoveryLock = claimRecoveryFile();

		// recover a file?
		QString recoveryFile = ConfigManager::inst()->recoveryFile();
		bool recovering = false;

		bool recoveryFilePresent = QFileInfo( recoveryFile ).exists() &&
				QFileInfo( recoveryFile ).isFile();
		bool autoSaveEnabled =
			ConfigManager::inst()->value("ui", "enableautosave", "1").toInt();
		if( recoveryFilePresent )
		{
			// Whatever gets clicked below, the crashed session stays in the autosave history
			MainWindow::keepAutoSaveHistory(recoveryFile, "recovered");

			// The file may be from any earlier session, not necessarily the one that just ended
			const auto savedAt = QFileInfo{recoveryFile}.lastModified();

			QMessageBox mb;
			mb.setWindowTitle( MainWindow::tr( "Project recovery" ) );
			mb.setText( QString(
				"<html>"
				"<p style=\"margin-left:6\">%1</p>"
				"<p style=\"margin-left:6\"><b>%6</b></p>"
				"<table cellpadding=\"3\">"
				"  <tr>"
				"    <td><b>%2</b></td>"
				"    <td>%3</td>"
				"  </tr>"
				"  <tr>"
				"    <td><b>%4</b></td>"
				"    <td>%5</td>"
				"  </tr>"
				"</table>"
				"</html>" ).arg(
				MainWindow::tr( "There is a recovery file present. "
					"It looks like the last session did not end "
					"properly or another instance of LMMS is "
					"already running. Do you want to recover the "
					"project of this session?" ),
				MainWindow::tr( "Recover" ),
				MainWindow::tr( "Recover the file. Please don't run "
					"multiple instances of LMMS when you do this." ),
				MainWindow::tr( "Discard" ),
				MainWindow::tr( "Launch a default session. The crashed session "
					"can still be opened with File > Open Autosave." ),
				MainWindow::tr( "Last saved %1" ).arg(QLocale().toString(savedAt, QLocale::LongFormat))
							) );

			mb.setIcon( QMessageBox::Warning );
			mb.setWindowIcon( embed::getIcon( "icon_small" ) );
			mb.setWindowFlags( Qt::WindowCloseButtonHint );

			// setting all buttons to the same roles allows us
			// to have a custom layout
			auto discard = mb.addButton(MainWindow::tr("Discard"), QMessageBox::AcceptRole);
			auto recover = mb.addButton(MainWindow::tr("Recover"), QMessageBox::AcceptRole);

			// have a hidden exit button
			auto exit = mb.addButton("", QMessageBox::RejectRole);
			exit->setVisible(false);

			// set icons
			recover->setIcon( embed::getIcon( "recover" ) );
			discard->setIcon( embed::getIcon( "discard" ) );

			mb.setDefaultButton( recover );
			mb.setEscapeButton( exit );

			mb.exec();
			if( mb.clickedButton() == discard )
			{
				getGUI()->mainWindow()->sessionCleanup();
			}
			else if( mb.clickedButton() == recover ) // Recover
			{
				fileToLoad = keepRecoveryFile(recoveryFile);
				recovering = true;
				getGUI()->mainWindow()->setSession( MainWindow::SessionState::Recover );
			}
			else // Exit
			{
				return EXIT_SUCCESS;
			}
		}

		// Handle macOS-style FileOpen QEvents
		QString queuedFile = static_cast<MainApplication *>( app )->queuedFile();
		if ( !queuedFile.isEmpty() ) {
			fileToLoad = queuedFile;
		}

		const auto showMainWindow = [fullscreen] {
			if (fullscreen)
			{
				getGUI()->mainWindow()->showMaximized();
			}
			else
			{
				getGUI()->mainWindow()->show();
			}
		};

		const bool openLastProject = fileToLoad.isEmpty() && fileToImport.isEmpty()
			&& ConfigManager::inst()->value("app", "openlastproject").toInt()
			&& !ConfigManager::inst()->recentlyOpenedProjects().isEmpty()
			&& !recoveryFilePresent;
		QString lastProjectFile;
		if (openLastProject)
		{
			const QString candidate = ConfigManager::inst()->recentlyOpenedProjects().first();
			const QFileInfo recentFile(candidate);
			if (recentFile.exists() && recentFile.suffix().toLower() != "mpt")
			{
				lastProjectFile = candidate;
			}
		}

		// When opening a user project or importing a file, show the Main Window first
		// so a slow load can present progress feedback parented to it.
		// When starting a fast default new project, populate it before showing the
		// Main Window so TrackViews are constructed while hidden (avoiding per-track
		// layout/paint/retile overhead and empty-window flicker).
		if (!fileToLoad.isEmpty() || !fileToImport.isEmpty() || !lastProjectFile.isEmpty())
		{
			showMainWindow();
		}

		if( !fileToLoad.isEmpty() )
		{
			if (recovering && queuedFile.isEmpty())
			{
				Engine::getSong()->createNewProjectFromTemplate( fileToLoad );
			}
			else
			{
				Engine::getSong()->loadProject( fileToLoad );
			}
		}
		else if( !fileToImport.isEmpty() )
		{
			ImportFilter::import( fileToImport, Engine::getSong() );
			if( exitAfterImport )
			{
				return EXIT_SUCCESS;
			}
		}
		else if (!lastProjectFile.isEmpty())
		{
			Engine::getSong()->loadProject(lastProjectFile);
		}
		else
		{
			Engine::getSong()->createNewProject();
			QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
			showMainWindow();
		}

		// Finally we start the auto save timer
		if( autoSaveEnabled )
		{
			gui::getGUI()->mainWindow()->autoSaveTimerReset();
		}

#ifndef LMMS_BUILD_WIN32
		// only now there is a complete project worth saving
		installCrashSaveHandler();
#endif

		QTimer::singleShot(0, app, [] {
			// Pre-warm Oscillator wavetables in the background after the first frame is ready,
			// avoiding CPU/cache contention during window construction and initial paint.
			Oscillator::waveTableInitAsync();
		});
		if (!scriptFile.isEmpty() || scriptServer)
		{
			if (!startScripting(scriptFile, scriptArgs, scriptServer, scriptPort, exitAfterScript))
			{
				return EXIT_FAILURE;
			}
		}
	}

	const int ret = app->exec();
#ifndef LMMS_BUILD_WIN32
	uninstallCrashSaveHandler();
#endif
	delete app;

	if( destroyEngine )
	{
		Engine::destroy();
	}

	// ProjectRenderer::updateConsoleProgress() doesn't return line after render
	if (coreOnly && !headless)
	{
		printf( "\n" );
	}

#ifdef LMMS_BUILD_WIN32
	// Cleanup console
	HWND hConsole = GetConsoleWindow();
	if (hConsole)
	{
		SendMessage(hConsole, WM_CHAR, (WPARAM)VK_RETURN, (LPARAM)0);
		FreeConsole();
	}
#endif


	NotePlayHandleManager::free();

	return ret;
}
