/*
 * MainWindow.cpp - implementation of LMMS-main-window
 *
 * Copyright (c) 2004-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include "MainWindow.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>

#include <QApplication>
#include <QCloseEvent>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QDomElement>
#include <QFileInfo>
#include <QMdiArea>
#include <QMenuBar>
#include <QMessageBox>
#include <QSaveFile>
#include <QShortcut>
#include <QSplitter>

#include "AboutDialog.h"
#include "AudioRecorder.h"
#include "AudioRecorderWindow.h"
#include "AutomationEditor.h"
#include "CommandPalette.h"
#include "ControllerRackView.h"
#include "DeprecationHelper.h"
#include "embed.h"
#include "Engine.h"
#include "ExportProjectDialog.h"
#include "FileBrowser.h"
#include "FileDialog.h"
#include "Metronome.h"
#include "MidiCapture.h"
#include "Mixer.h"
#include "MixerView.h"
#include "GuiApplication.h"
#include "ImportFilter.h"
#include "InstrumentTrackView.h"
#include "InstrumentTrackWindow.h"
#include "MicrotunerConfig.h"
#include "PathUtil.h"
#include "PatternEditor.h"
#include "PianoRoll.h"
#include "PianoView.h"
#include "PluginBrowser.h"
#include "PluginFactory.h"
#include "PluginView.h"
#include "ProjectJournal.h"
#include "ProjectNotes.h"
#include "ScriptConsole.h"
#include "ProjectHealthDialog.h"
#include "ProjectRenderer.h"
#include "RecentProjectsMenu.h"
#include "RemotePluginBase.h"
#include "SetupDialog.h"
#include "SideBar.h"
#include "SongEditor.h"
#include "SubWindow.h"
#include "TemplatesMenu.h"
#include "TextFloat.h"
#include "TilingWindowManager.h"
#include "ToolButton.h"
#include "ToolPlugin.h"
#include "VersionedSaveDialog.h"

#include "lmmsversion.h"


namespace lmms::gui
{

namespace
{

//! Ctrl+\p key written the way this platform does it: "Ctrl+1", or "⌘1" on macOS
QString ctrlShortcutText(Qt::Key key)
{
	return keySequence(Qt::CTRL, key).toString(QKeySequence::NativeText);
}

} // namespace


MainWindow::MainWindow() :
	m_workspace( nullptr ),
	m_tiling( nullptr ),
	m_toolsMenu( nullptr ),
	m_autoSaveTimer( this ),
	m_viewMenu( nullptr ),
	m_metronomeToggle( 0 ),
	m_session( SessionState::Normal )
{
	setAttribute( Qt::WA_DeleteOnClose );

	auto main_widget = new QWidget(this);
	auto vbox = new QVBoxLayout(main_widget);
	vbox->setSpacing( 0 );
	vbox->setContentsMargins(0, 0, 0, 0);

	auto w = new QWidget(main_widget);
	auto hbox = new QHBoxLayout(w);
	hbox->setSpacing( 0 );
	hbox->setContentsMargins(0, 0, 0, 0);

	auto sideBar = new SideBar(Qt::Vertical, w);

	auto splitter = new QSplitter(Qt::Horizontal, w);
	splitter->setChildrenCollapsible( false );

	ConfigManager* confMgr = ConfigManager::inst();
	bool sideBarOnRight = confMgr->value("ui", "sidebaronright").toInt();

	auto placeInSplitter = [splitter, sideBarOnRight](SideBarWidget* widget) -> SideBarWidget*
	{
		if (widget && !sideBarOnRight)
		{
			splitter->insertWidget(0, widget);
		}
		return widget;
	};

	// Defer constructing sidebar browser widgets until a tab is actually opened,
	// avoiding upfront plugin discovery and 6 filesystem scans during boot.
	const QTransform rotate90 = QTransform().rotate(90);

	sideBar->appendTab(tr("Instrument Plugins"),
		embed::getIconPixmap("plugins").transformed(rotate90),
		[splitter, placeInSplitter]() -> SideBarWidget* {
			return placeInSplitter(new PluginBrowser(splitter));
		});

	sideBar->appendTab(QStringLiteral("My Favorites"),
		embed::getIconPixmap("star").transformed(rotate90),
		[splitter, placeInSplitter]() -> SideBarWidget* {
			return placeInSplitter(new FileBrowser(FileBrowser::Type::Favorites,
				ConfigManager::inst()->favoriteItems().join("*"), FileItem::defaultFilters(),
				"My Favorites", embed::getIconPixmap("star").transformed(QTransform().rotate(90)),
				splitter, false, "", ""));
		});

	sideBar->appendTab(tr("My Projects"),
		embed::getIconPixmap("project_file").transformed(rotate90),
		[splitter, confMgr, placeInSplitter]() -> SideBarWidget* {
			return placeInSplitter(new FileBrowser(FileBrowser::Type::Normal,
				confMgr->userProjectsDir() + "*" + confMgr->factoryProjectsDir(),
				"*.mmp *.mmpz *.xml *.mid *.mpt", tr("My Projects"),
				embed::getIconPixmap("project_file").transformed(QTransform().rotate(90)),
				splitter, false, confMgr->userProjectsDir(), confMgr->factoryProjectsDir()));
		});

	sideBar->appendTab(tr("My Samples"),
		embed::getIconPixmap("sample_file").transformed(rotate90),
		[splitter, confMgr, placeInSplitter]() -> SideBarWidget* {
			return placeInSplitter(new FileBrowser(FileBrowser::Type::Normal,
				confMgr->userSamplesDir() + "*" + confMgr->factorySamplesDir(),
				FileItem::defaultFilters(), tr("My Samples"),
				embed::getIconPixmap("sample_file").transformed(QTransform().rotate(90)),
				splitter, false, confMgr->userSamplesDir(), confMgr->factorySamplesDir()));
		});

	sideBar->appendTab(tr("My Presets"),
		embed::getIconPixmap("preset_file").transformed(rotate90),
		[splitter, confMgr, placeInSplitter]() -> SideBarWidget* {
			return placeInSplitter(new FileBrowser(FileBrowser::Type::Normal,
				confMgr->userPresetsDir() + "*" + confMgr->factoryPresetsDir(),
				"*.xpf *.cs.xml *.xiz *.lv2", tr("My Presets"),
				embed::getIconPixmap("preset_file").transformed(QTransform().rotate(90)),
				splitter, false, confMgr->userPresetsDir(), confMgr->factoryPresetsDir()));
		});

	sideBar->appendTab(tr("My Home"),
		embed::getIconPixmap("home").transformed(rotate90),
		[splitter, placeInSplitter]() -> SideBarWidget* {
			return placeInSplitter(new FileBrowser(FileBrowser::Type::Normal,
				QDir::homePath(), FileItem::defaultFilters(), tr("My Home"),
				embed::getIconPixmap("home").transformed(QTransform().rotate(90)),
				splitter, false));
		});

	QString title = tr("Root Directory");
	bool dirs_as_items = false;
#ifdef LMMS_BUILD_APPLE
	title = tr("Volumes");
#elif defined(LMMS_BUILD_WIN32)
	title = tr("My Computer");
	dirs_as_items = true;
#endif
	sideBar->appendTab(title,
		embed::getIconPixmap("computer").transformed(rotate90),
		[splitter, title, dirs_as_items, placeInSplitter]() -> SideBarWidget* {
			QStringList root_paths;
#ifdef LMMS_BUILD_APPLE
			root_paths += "/Volumes";
#else
			for (const QFileInfo& drive : QDir::drives())
			{
				root_paths += drive.absolutePath();
			}
#endif
			return placeInSplitter(new FileBrowser(FileBrowser::Type::Normal,
				root_paths.join("*"), FileItem::defaultFilters(), title,
				embed::getIconPixmap("computer").transformed(QTransform().rotate(90)),
				splitter, dirs_as_items));
		});

	m_workspace = new MovableQMdiArea(splitter);

	// Load background
	emit initProgress(tr("Loading background picture"));
	QString backgroundPicFile = ConfigManager::inst()->backgroundPicFile();
	QImage backgroundPic;
	if( !backgroundPicFile.isEmpty() )
	{
		backgroundPic = QImage( backgroundPicFile );
	}
	if( !backgroundPicFile.isNull() )
	{
		m_workspace->setBackground( backgroundPic );
	}
	else
	{
		m_workspace->setBackground( Qt::NoBrush );
	}

	m_workspace->setOption( QMdiArea::DontMaximizeSubWindowOnActivation );
	m_workspace->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	m_workspace->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

	m_tiling = new TilingWindowManager(m_workspace);
	m_tiling->setEnabled(confMgr->value("ui", "tilingwindows").toInt());
	connect(m_tiling, &TilingWindowManager::enabledChanged, this, [](bool enabled) {
		ConfigManager::inst()->setValue("ui", "tilingwindows", QString::number(enabled));
	});

	hbox->addWidget(sideBar);
	hbox->addWidget(splitter);
	// If the user wants the sidebar on the right, we move the workspace and
	// the splitter to the "left" side, or the first widgets in their list
	if (sideBarOnRight)
	{
		splitter->insertWidget(0, m_workspace);
		hbox->insertWidget(0, splitter);
	}

	// create global-toolbar at the top of our window
	m_toolBar = new QWidget( main_widget );
	m_toolBar->setObjectName( "mainToolbar" );
	m_toolBar->setFixedHeight( 72 );
	m_toolBar->move( 0, 0 );

	// add layout for organizing quite complex toolbar-layouting
	m_toolBarLayout = new QGridLayout( m_toolBar/*, 2, 1*/ );
	m_toolBarLayout->setContentsMargins(0, 0, 0, 0);
	m_toolBarLayout->setSpacing( 0 );

	vbox->addWidget( m_toolBar );
	vbox->addWidget( w );
	setCentralWidget( main_widget );

	m_updateTimer.start( 1000 / 60, this );  // 60 fps
	setFunMode(ConfigManager::inst()->value("ui", "funmode", "0").toInt());

	// Same default as the setup dialog, or a config without the key has autosave silently off
	if (ConfigManager::inst()->value("ui", "enableautosave", "1").toInt())
	{
		// connect auto save. autoSave() restarts the timer when it's done, so a save that waits on a modal
		// error dialog can't be re-entered by the next timeout
		m_autoSaveTimer.setSingleShot(true);
		connect(&m_autoSaveTimer, SIGNAL(timeout()), this, SLOT(autoSave()));
		m_autoSaveInterval = ConfigManager::inst()->value(
					"ui", "saveinterval" ).toInt() < 1 ?
						DEFAULT_AUTO_SAVE_INTERVAL :
				ConfigManager::inst()->value(
					"ui", "saveinterval" ).toInt();

		// The auto save function mustn't run until there is a project
		// to save or it will run over recover.mmp if you hesitate at the
		// recover messagebox for a minute. It is now started in main.
		// See autoSaveTimerReset() in MainWindow.h
	}

	connect( Engine::getSong(), SIGNAL(playbackStateChanged()),
				this, SLOT(updatePlayPauseIcons()));

	connect(Engine::getSong(), SIGNAL(modified()), SLOT(onSongModified()));
	connect(Engine::getSong(), SIGNAL(projectFileNameChanged()), SLOT(onProjectFileNameChanged()));

	maximized = isMaximized();
	new QShortcut(QKeySequence(Qt::Key_F11), this, SLOT(toggleFullscreen()));

	if (ConfigManager::inst()->value("tooltips", "disabled").toInt())
	{
		qApp->installEventFilter(this);
	}

	installEventFilter(this);
}




MainWindow::~MainWindow()
{
	for( PluginView *view : m_tools )
	{
		if (view)
		{
			delete view->model();
			delete view;
		}
	}
	// TODO: Close tools
	// dependencies are such that the editors must be destroyed BEFORE Song is deletect in Engine::destroy
	//   see issue #2015 on github
	delete m_audioRecorderWindow;
	m_audioRecorderWindow = nullptr;
	delete m_audioRecorder;
	m_audioRecorder = nullptr;
	delete getGUI()->automationEditorIfCreated();
	delete getGUI()->pianoRollIfCreated();
	delete getGUI()->songEditor();
	// Stop background plugin browser loader threads BEFORE Engine::destroy() tears down
	// LADSPA/LV2 managers and ConfigManager (child widgets are destroyed after ~MainWindow()).
	for (auto* browser : findChildren<PluginBrowser*>())
	{
		browser->stopLoader();
	}
	// destroy engine which will do further cleanups etc.
	Engine::destroy();
}




void MainWindow::finalize()
{
	resetWindowTitle();
	setWindowIcon( embed::getIcon( "icon_small" ) );

	auto addAction = [this](QMenu* menu, std::string_view icon, const QString& text,
		const QKeySequence& shortcut, auto(MainWindow::* slot)()) -> QAction*
	{
#if (QT_VERSION >= QT_VERSION_CHECK(6, 3, 0))
		return menu->addAction(embed::getIcon(icon), text, shortcut, this, slot);
#else
		return menu->addAction(embed::getIcon(icon), text, this, slot, shortcut);
#endif
	};

	// project-popup-menu
	auto project_menu = new QMenu(this);
	menuBar()->addMenu( project_menu )->setText( tr( "&File" ) );

	addAction(project_menu, "project_new", tr("&New"),
		QKeySequence::New, &MainWindow::createNewProject);

	auto templates_menu = new TemplatesMenu( this );
	project_menu->addMenu(templates_menu);

	addAction(project_menu, "project_open", tr("&Open..."),
		QKeySequence::Open, &MainWindow::openProject);

	project_menu->addMenu(new RecentProjectsMenu(this));

	project_menu->addAction(embed::getIcon("recover"), tr("Open A&utosave..."),
		this, &MainWindow::openAutoSave);

	addAction(project_menu, "project_save", tr("&Save"),
		QKeySequence::Save, &MainWindow::saveProject);

	addAction(project_menu, "project_save", tr("Save &As..."),
		keySequence(Qt::CTRL, Qt::SHIFT, Qt::Key_S), &MainWindow::saveProjectAs);

	addAction(project_menu, "project_save", tr("Save as New &Version"),
		keySequence(Qt::CTRL, Qt::ALT, Qt::Key_S), &MainWindow::saveProjectAsNewVersion);

	project_menu->addAction(embed::getIcon("project_save"), tr("Save as default template"),
		this, &MainWindow::saveProjectAsDefaultTemplate);

	project_menu->addSeparator();

	project_menu->addAction(embed::getIcon("project_import"), tr("Import..."),
		this, &MainWindow::onImportProject);

	addAction(project_menu, "project_export", tr("E&xport..."),
		keySequence(Qt::CTRL, Qt::Key_E), &MainWindow::onExportProject);

	addAction(project_menu, "project_export", tr("Export &Tracks..."),
		keySequence(Qt::CTRL, Qt::SHIFT, Qt::Key_E), &MainWindow::onExportProjectTracks);

	addAction(project_menu, "midi_file", tr("Export &MIDI..."),
		keySequence(Qt::CTRL, Qt::Key_M), &MainWindow::onExportProjectMidi);

	project_menu->addSeparator();

	// what the project needs besides the project file (samples, plugins), what's missing, what won't travel
	project_menu->addAction(tr("Project &Health..."), this, [this] {
		ProjectHealthDialog dialog(this);
		dialog.exec();
	});

	project_menu->addSeparator();

	project_menu->addAction(embed::getIcon("exit"), tr("&Quit"),
		qApp, SLOT(closeAllWindows()))->setShortcut(keySequence(Qt::CTRL, Qt::Key_Q));

	auto edit_menu = new QMenu(this);
	menuBar()->addMenu( edit_menu )->setText( tr( "&Edit" ) );

	m_undoAction = addAction(edit_menu, "edit_undo", tr("Undo"),
		QKeySequence::Undo, &MainWindow::undo);

	m_redoAction = addAction(edit_menu, "edit_redo", tr("Redo"),
		QKeySequence::Redo, &MainWindow::redo);

	m_undoAction->setShortcutContext(Qt::ApplicationShortcut);
	m_redoAction->setShortcutContext(Qt::ApplicationShortcut);

	edit_menu->addSeparator();
	m_commandPalette = new CommandPalette(this);
	auto commandPaletteAction = edit_menu->addAction(embed::getIcon("tool"), tr("Command palette..."),
		this, &MainWindow::showCommandPalette);
	commandPaletteAction->setShortcuts({keySequence(Qt::CTRL, Qt::Key_K), keySequence(Qt::CTRL, Qt::SHIFT, Qt::Key_P)});
	commandPaletteAction->setShortcutContext(Qt::ApplicationShortcut);
	m_midiCapture = new MidiCapture(this);
	auto captureAction = edit_menu->addAction(embed::getIcon("midi_capture"), tr("Capture MIDI"),
		this, &MainWindow::captureMidi);
	captureAction->setShortcut(keySequence(Qt::CTRL, Qt::SHIFT, Qt::Key_R));
	captureAction->setShortcutContext(Qt::ApplicationShortcut);
	edit_menu->addSeparator();
	m_scriptConsoleAction = new QAction(embed::getIcon("script"), tr("Script Console"), this);
	m_scriptConsoleAction->setShortcut(keySequence(Qt::CTRL, Qt::Key_8));
	m_scriptConsoleAction->setShortcutContext(Qt::ApplicationShortcut);
	connect(m_scriptConsoleAction, &QAction::triggered, this, &MainWindow::toggleScriptConsole);
	QWidget::addAction(m_scriptConsoleAction);

	m_audioRecorderAction = new QAction(embed::getIcon("record"), tr("Audio Recorder"), this);
	m_audioRecorderAction->setShortcut(keySequence(Qt::CTRL, Qt::Key_9));
	m_audioRecorderAction->setShortcutContext(Qt::ApplicationShortcut);
	connect(m_audioRecorderAction, &QAction::triggered, this, &MainWindow::toggleAudioRecorderWin);
	QWidget::addAction(m_audioRecorderAction);
	edit_menu->addAction(embed::getIcon("microtuner"), tr("Scales and keymaps"),
		this, SLOT(toggleMicrotunerWin()));
	edit_menu->addAction(embed::getIcon("setup_general"), tr("Settings"),
		this, SLOT(showSettingsDialog()));

	connect(edit_menu, SIGNAL(aboutToShow()), this, SLOT(updateUndoRedoButtons()));

	m_viewMenu = new QMenu( this );
	menuBar()->addMenu( m_viewMenu )->setText( tr( "&View" ) );
	connect( m_viewMenu, SIGNAL(aboutToShow()),
		 this, SLOT(updateViewMenu()));
	connect( m_viewMenu, SIGNAL(triggered(QAction*)), this,
		SLOT(updateConfig(QAction*)));
	updateViewMenu();


	// Populate Tools menu lazily on first open and instantiate each ToolPlugin only when clicked.
	m_toolsMenu = new QMenu(this);
	menuBar()->addMenu(m_toolsMenu)->setText(tr("&Tools"));
	connect(m_toolsMenu, &QMenu::aboutToShow, this, &MainWindow::populateToolsMenu);
	connect(m_toolsMenu, SIGNAL(triggered(QAction*)), this, SLOT(showTool(QAction*)));


	// help-popup-menu
	auto help_menu = new QMenu(this);
	menuBar()->addMenu( help_menu )->setText( tr( "&Help" ) );
	// May use offline help
	if( true )
	{
		help_menu->addAction( embed::getIcon( "help" ),
						tr( "Online Help" ),
						this, SLOT(browseHelp()));
	}
	else
	{
		help_menu->addAction( embed::getIcon( "help" ),
							tr( "Help" ),
							this, SLOT(help()));
	}

	help_menu->addSeparator();
	help_menu->addAction( embed::getIcon( "icon_small" ), tr( "About" ),
				  this, SLOT(aboutLMMS()));

	// create tool-buttons
	auto project_new = new ToolButton(
		embed::getIcon("project_new"), tr("Create new project"), this, SLOT(createNewProject()), m_toolBar);

	auto project_new_from_template = new ToolButton(embed::getIcon("project_new_from_template"),
		tr("Create new project from template"), this, SLOT(emptySlot()), m_toolBar);
	project_new_from_template->setMenu( templates_menu );
	project_new_from_template->setPopupMode( ToolButton::InstantPopup );

	auto project_open = new ToolButton(
		embed::getIcon("project_open"), tr("Open existing project"), this, SLOT(openProject()), m_toolBar);

	auto project_open_recent = new ToolButton(embed::getIcon("project_open_recent"),
		tr("Recently opened projects"), this, SLOT(emptySlot()), m_toolBar);
	project_open_recent->setMenu( new RecentProjectsMenu(this) );
	project_open_recent->setPopupMode( ToolButton::InstantPopup );

	auto project_save = new ToolButton(
		embed::getIcon("project_save"), tr("Save current project"), this, SLOT(saveProject()), m_toolBar);

	auto project_export = new ToolButton(
		embed::getIcon("project_export"), tr("Export current project"), this, SLOT(onExportProject()), m_toolBar);

	m_metronomeToggle = new ToolButton(
				embed::getIcon( "metronome" ),
				tr( "Metronome" ),
				this, SLOT(onToggleMetronome()),
							m_toolBar );
	m_metronomeToggle->setObjectName("metronomeToggle");
	m_metronomeToggle->setCheckable(true);
	m_metronomeToggle->setChecked(Engine::getSong()->metronome().active());

	// Not a record button: it recovers what was already played. It stays clickable and its tooltip says
	// what it would recover (or why there's nothing yet).
	auto captureButton = new ToolButton(embed::getIcon("midi_capture"), QString{},
		this, SLOT(captureMidi()), m_toolBar);
	captureButton->setObjectName("midiCaptureButton");
	const auto updateCaptureTip = [this, captureButton] {
		const auto keys = keySequence(Qt::CTRL, Qt::SHIFT, Qt::Key_R).toString(QKeySequence::NativeText);
		captureButton->setToolTip(tr("Capture MIDI (%1)").arg(keys) + "\n" + m_midiCapture->pendingDescription());
	};
	updateCaptureTip();
	connect(m_midiCapture, &MidiCapture::pendingChanged, captureButton, updateCaptureTip);

	m_toolBarLayout->setColumnMinimumWidth( 0, 5 );
	m_toolBarLayout->addWidget( project_new, 0, 1 );
	m_toolBarLayout->addWidget( project_new_from_template, 0, 2 );
	m_toolBarLayout->addWidget( project_open, 0, 3 );
	m_toolBarLayout->addWidget( project_open_recent, 0, 4 );
	m_toolBarLayout->addWidget( project_save, 0, 5 );
	m_toolBarLayout->addWidget( project_export, 0, 6 );
	m_toolBarLayout->addWidget( m_metronomeToggle, 0, 7 );
	// Column 8 is the spacer the song editor put before the tempo display; keep a gap after it
	m_toolBarLayout->addWidget( captureButton, 0, 8, Qt::AlignLeft );
	m_toolBarLayout->setColumnMinimumWidth( 10, 24 );


	// window-toolbar
	auto song_editor_window = new ToolButton(embed::getIcon("songeditor"), tr("Song Editor") + " (" + ctrlShortcutText(Qt::Key_1) + ")", this,
		SLOT(toggleSongEditorWin()), m_toolBar);
	song_editor_window->setShortcut(keySequence(Qt::CTRL, Qt::Key_1));

	auto pattern_editor_window = new ToolButton(embed::getIcon("pattern_track_btn"),
		tr("Pattern Editor") + " (" + ctrlShortcutText(Qt::Key_2) + ")", this, SLOT(togglePatternEditorWin()), m_toolBar);
	pattern_editor_window->setShortcut(keySequence(Qt::CTRL, Qt::Key_2));

	auto piano_roll_window = new ToolButton(
		embed::getIcon("piano"), tr("Piano Roll") + " (" + ctrlShortcutText(Qt::Key_3) + ")", this, SLOT(togglePianoRollWin()), m_toolBar);
	piano_roll_window->setShortcut(keySequence(Qt::CTRL, Qt::Key_3));

	auto automation_editor_window = new ToolButton(embed::getIcon("automation"),
		tr("Automation Editor") + " (" + ctrlShortcutText(Qt::Key_4) + ")", this, SLOT(toggleAutomationEditorWin()), m_toolBar);
	automation_editor_window->setShortcut(keySequence(Qt::CTRL, Qt::Key_4));

	auto mixer_window = new ToolButton(
		embed::getIcon("mixer"), tr("Mixer") + " (" + ctrlShortcutText(Qt::Key_5) + ")", this, SLOT(toggleMixerWin()), m_toolBar);
	mixer_window->setShortcut(keySequence(Qt::CTRL, Qt::Key_5));

	auto controllers_window = new ToolButton(embed::getIcon("controller"),
		tr("Show/hide controller rack") + " (" + ctrlShortcutText(Qt::Key_6) + ")", this, SLOT(toggleControllerRack()), m_toolBar);
	controllers_window->setShortcut(keySequence(Qt::CTRL, Qt::Key_6));

	auto project_notes_window = new ToolButton(embed::getIcon("project_notes"),
		tr("Show/hide project notes") + " (" + ctrlShortcutText(Qt::Key_7) + ")", this, SLOT(toggleProjectNotesWin()), m_toolBar);
	project_notes_window->setShortcut(keySequence(Qt::CTRL, Qt::Key_7));

	auto audio_recorder_window = new ToolButton(embed::getIcon("record"),
		tr("Show/hide Audio Recorder (Microphone)") + " (" + ctrlShortcutText(Qt::Key_9) + ")", this, SLOT(toggleAudioRecorderWin()), m_toolBar);
	audio_recorder_window->setObjectName(QStringLiteral("audioRecorderButton"));

	m_toolBarLayout->addWidget( song_editor_window, 1, 1 );
	m_toolBarLayout->addWidget( pattern_editor_window, 1, 2 );
	m_toolBarLayout->addWidget( piano_roll_window, 1, 3 );
	m_toolBarLayout->addWidget( automation_editor_window, 1, 4 );
	m_toolBarLayout->addWidget( mixer_window, 1, 5 );
	m_toolBarLayout->addWidget( controllers_window, 1, 6 );
	m_toolBarLayout->addWidget( project_notes_window, 1, 7 );
	m_toolBarLayout->addWidget( audio_recorder_window, 1, 8 );

	auto tileWindowsButton = new ToolButton(embed::getIcon("tile_windows"),
		tr("Tile windows: arrange the windows side by side instead of letting them float"), nullptr, nullptr, m_toolBar);
	tileWindowsButton->setCheckable(true);
	tileWindowsButton->setChecked(m_tiling->isEnabled());
	connect(tileWindowsButton, &ToolButton::toggled, m_tiling, &TilingWindowManager::setEnabled);
	connect(m_tiling, &TilingWindowManager::enabledChanged, tileWindowsButton, &ToolButton::setChecked);
	m_toolBarLayout->addWidget(tileWindowsButton, 1, 9, Qt::AlignLeft);
	m_toolBarLayout->setColumnStretch( 100, 1 );

	auto commandPaletteButton = new CommandPaletteButton(m_toolBar);
	connect(commandPaletteButton, &CommandPaletteButton::clicked, this, &MainWindow::showCommandPalette);
	// Right-aligned after the stretch column, past everything the editors placed on the toolbar
	const int paletteCol = std::max(m_toolBarLayout->columnCount(), 101) + 1;
	m_toolBarLayout->addWidget(commandPaletteButton, 0, paletteCol, 2, 1, Qt::AlignVCenter | Qt::AlignRight);
	m_toolBarLayout->setColumnMinimumWidth(paletteCol + 1, 6);

	// setup-dialog opened before?
	if( !ConfigManager::inst()->value( "app", "configured" ).toInt() )
	{
		ConfigManager::inst()->setValue( "app", "configured", "1" );
		// no, so show it that user can setup everything
		SetupDialog sd;
		sd.exec();
	}
	// look whether the audio engine failed to start the audio device selected by the
	// user and is using AudioDummy as a fallback
	// or the audio device is set to invalid one
	else if( Engine::audioEngine()->audioDevStartFailed() || !AudioEngine::isAudioDevNameValid(
		ConfigManager::inst()->value( "audioengine", "audiodev" ) ) )
	{
		QMessageBox::critical(nullptr, "Audio device setup failed",
			tr("Failed to setup audio device for playback. Try adjusting your audio device settings (e.g. the sample rate), then restart LMMS."));

		// if so, offer the audio settings section of the setup dialog
		SetupDialog sd( SetupDialog::ConfigTab::AudioSettings );
		sd.exec();
	}

	// Add eager editor subwindows (PianoRoll and AutomationEditor are created and added lazily on first use)
	addWindowedWidget(getGUI()->patternEditor());
	addWindowedWidget(getGUI()->songEditor());

	getGUI()->patternEditor()->parentWidget()->move(610, 5);
	getGUI()->patternEditor()->parentWidget()->hide();
	getGUI()->songEditor()->parentWidget()->move(5, 5);
	getGUI()->songEditor()->parentWidget()->show();

	// reset window title every time we change the state of a subwindow to show the correct title
	for( const QMdiSubWindow * subWindow : workspace()->subWindowList() )
	{
		connect( subWindow, SIGNAL(windowStateChanged(Qt::WindowStates,Qt::WindowStates)), this, SLOT(resetWindowTitle()));
	}
}


int MainWindow::addWidgetToToolBar( QWidget * _w, int _row, int _col )
{
	int col = ( _col == -1 ) ? m_toolBarLayout->columnCount() + 7 : _col;
	if( _w->height() > 32 || _row == -1 )
	{
		m_toolBarLayout->addWidget( _w, 0, col, 2, 1 );
	}
	else
	{
		m_toolBarLayout->addWidget( _w, _row, col );
	}
	return( col );
}




void MainWindow::addSpacingToToolBar( int _size )
{
	m_toolBarLayout->setColumnMinimumWidth( m_toolBarLayout->columnCount() +
								7, _size );
}




SubWindow* MainWindow::addWindowedWidget(QWidget *w, Qt::WindowFlags windowFlags)
{
	// wrap the widget in our own *custom* window that patches some errors in QMdiSubWindow
	auto win = new SubWindow(m_workspace->viewport(), windowFlags);
	connect(this, &MainWindow::detachAllSubWindows, win, &SubWindow::setDetached);
	// Register the empty SubWindow in the workspace before attaching w so QMdiArea::addSubWindow
	// does not re-reparent and re-polish w's entire child widget hierarchy a second time.
	m_workspace->addSubWindow(win);
	win->setWidget(w);

	if (w)
	{
		// TODO: somehow make this work on any setWidget
		connect(w, &QWidget::destroyed, win, &SubWindow::deleteLater);

		const QSize hint = w->sizeHint();
		if (hint.isValid())
		{
			auto titleBarHeight = win->titleBarHeight();
			auto frameWidth = win->frameWidth();
			QSize delta(2* frameWidth, titleBarHeight + frameWidth);
			win->resize(delta + hint);
		}
	}

	return win;
}



void MainWindow::setAllSubWindowsDetached(bool detached)
{
	emit detachAllSubWindows(detached);
}


void MainWindow::resetWindowTitle()
{
	QString title(tr( "Untitled" ));

	if( Engine::getSong()->projectFileName() != "" )
	{
		title = QFileInfo( Engine::getSong()->projectFileName()
							).completeBaseName();
	}

	if( Engine::getSong()->isModified() )
	{
		title += '*';
	}

	if( getSession() == SessionState::Recover )
	{
		title += " - " + tr( "Recover session. Please save your work!" );
	}

	if (m_autoSaveStalled)
	{
		title += " - " + tr("Autosave isn't working, save your work!");
	}

	setWindowTitle( title + " - " + tr( "LMMS %1" ).arg( LMMS_VERSION ) );
}




bool MainWindow::mayChangeProject(bool stopPlayback)
{
	if( stopPlayback )
	{
		Engine::getSong()->stop();
	}

	if( !Engine::getSong()->isModified() && getSession() != SessionState::Recover )
	{
		return( true );
	}

	// Separate message strings for modified and recovered files
	QString messageTitleRecovered = tr( "Recovered project not saved" );
	QString messageRecovered = tr( "This project was recovered from the "
					"previous session. It is currently "
					"unsaved and will be lost if you don't "
					"save it. Do you want to save it now?" );

	QString messageTitleUnsaved = tr( "Project not saved" );
	QString messageUnsaved = tr( "The current project was modified since "
					"last saving. Do you want to save it "
								"now?" );

	const auto& title = getSession() == SessionState::Recover
		? messageTitleRecovered
		: messageTitleUnsaved;

	const auto& text = getSession() == SessionState::Recover
		? messageRecovered
		: messageUnsaved;

	const auto buttons = QMessageBox::Save
		| QMessageBox::Discard
		| QMessageBox::Cancel;

	auto mb = QMessageBox{QMessageBox::Question, title, text, buttons, this};
	int answer = mb.exec();

	if( answer == QMessageBox::Save )
	{
		return( saveProject() );
	}
	else if( answer == QMessageBox::Discard )
	{
		if( getSession() == SessionState::Recover )
		{
			sessionCleanup();
		}
		return( true );
	}

	return( false );
}




void MainWindow::clearKeyModifiers()
{
	m_keyMods.m_ctrl = false;
	m_keyMods.m_shift = false;
	m_keyMods.m_alt = false;
}




void MainWindow::saveWidgetState(QWidget* w, QDomElement& de)
{
	// TODO: Only use one of these
	auto win = qobject_cast<SubWindow*>(w);
	if (!win)
	{
		// Fall back on parent
		win = qobject_cast<SubWindow*>(w->parentWidget());
		if (!win)
		{
			// Still could not find the window - soft fail
			return;
		}
	}

	de.setAttribute("visible", bool{win->widget() && win->widget()->isVisible()});
	de.setAttribute("maximized", win->isMaximized());

	QRect normalGeometry = win->getTrueNormalGeometry();
	de.setAttribute("x", normalGeometry.x());
	de.setAttribute("y", normalGeometry.y() );
	de.setAttribute("width", normalGeometry.width());
	de.setAttribute("height", normalGeometry.height());
}

void MainWindow::restoreWidgetState(QWidget* w, const QDomElement& de)
{
	// TODO: Only use one of these
	auto win = qobject_cast<SubWindow*>(w);
	if (!win)
	{
		// Fall back on parent
		win = qobject_cast<SubWindow*>(w->parentWidget());

		// Still could not find the window - soft fail
		if (!win) { return; }
	}

	const auto normalGeometry = QRect{
		de.attribute("x").toInt(),
		de.attribute("y").toInt(),
		de.attribute("width").toInt(),
		de.attribute("height").toInt(),
	};

	// First restore the window, as attempting to resize a maximized window can cause graphical glitches.
	win->setWindowState(win->windowState() & ~(Qt::WindowMaximized | Qt::WindowMinimized));

	// Then resize it. `QWidget::setGeometry` adjusts the size if it is invalid / under the minimum size.
	win->setGeometry(normalGeometry);

	// Set the window to its correct "maximized?" state.
	auto winState = win->windowState();
	winState.setFlag(Qt::WindowMaximized, de.attribute("maximized").toInt());
	win->setWindowState(winState);

	if (const auto visible = de.attribute("visible"); !visible.isEmpty())
	{
		win->setVisible(visible.toInt());
	}
}

void MainWindow::emptySlot()
{
}



void MainWindow::createNewProject()
{
	if( mayChangeProject(true) )
	{
		Engine::getSong()->createNewProject();
	}
}




void MainWindow::openProject()
{
	if( mayChangeProject(false) )
	{
		FileDialog ofd( this, tr( "Open Project" ), "", tr( "LMMS (*.mmp *.mmpz)" ) );

		ofd.setDirectory( ConfigManager::inst()->userProjectsDir() );
		ofd.setFileMode( FileDialog::ExistingFiles );
		if( ofd.exec () == QDialog::Accepted &&
						!ofd.selectedFiles().isEmpty() )
		{
			Song *song = Engine::getSong();

			song->stop();
			setCursor( Qt::WaitCursor );
			song->loadProject( ofd.selectedFiles()[0] );
			setCursor( Qt::ArrowCursor );
		}
	}
}




bool MainWindow::saveProject()
{
	if( Engine::getSong()->projectFileName() == "" )
	{
		return( saveProjectAs() );
	}
	else if( this->guiSaveProject() )
	{
		if( getSession() == SessionState::Recover )
		{
			sessionCleanup();
		}
		return true;
	}
	return false;
}




bool MainWindow::saveProjectAs()
{
	auto optionsWidget = new SaveOptionsWidget(Engine::getSong()->getSaveOptions());
	VersionedSaveDialog sfd( this, optionsWidget, tr( "Save Project" ), "",
			tr( "LMMS Project" ) + " (*.mmpz *.mmp);;" +
				tr( "LMMS Project Template" ) + " (*.mpt)" );
	QString f = Engine::getSong()->projectFileName();
	if( f != "" )
	{
		sfd.setDirectory( QFileInfo( f ).absolutePath() );
		sfd.selectFile( QFileInfo( f ).fileName() );
	}
	else
	{
		sfd.setDirectory( ConfigManager::inst()->userProjectsDir() );
	}

	// Don't write over file with suffix if no suffix is provided.
	QString suffix = ConfigManager::inst()->value( "app",
							"nommpz" ).toInt() == 0
						? "mmpz"
						: "mmp" ;
	sfd.setDefaultSuffix( suffix );

	if( sfd.exec () == FileDialog::Accepted &&
		!sfd.selectedFiles().isEmpty() && sfd.selectedFiles()[0] != "" )
	{
		QString fname = sfd.selectedFiles()[0] ;
		if( sfd.selectedNameFilter().contains( "(*.mpt)" ) )
		{
			// Remove the default suffix
			fname.remove( "." + suffix );
			if( !sfd.selectedFiles()[0].endsWith( ".mpt" ) )
			{
				if( VersionedSaveDialog::fileExistsQuery( fname + ".mpt",
						tr( "Save project template" ) ) )
				{
					fname += ".mpt";
				}
			}
		}
		if( this->guiSaveProjectAs( fname ) )
		{
			if( getSession() == SessionState::Recover )
			{
				sessionCleanup();
			}
			return true;
		}
	}
	// A cancelled or failed Save As must not leave one-shot options (e.g. "save as bundle") set for the next save
	Engine::getSong()->getSaveOptions().setDefaultOptions();
	return false;
}




bool MainWindow::saveProjectAsNewVersion()
{
	QString fileName = Engine::getSong()->projectFileName();
	if( fileName == "" )
	{
		return saveProjectAs();
	}
	else
	{
		do 		VersionedSaveDialog::changeFileNameVersion( fileName, true );
		while 	( QFile( fileName ).exists() );

		return this->guiSaveProjectAs( fileName );
	}
}




void MainWindow::saveProjectAsDefaultTemplate()
{
	QString defaultTemplate = ConfigManager::inst()->userTemplateDir() + "default.mpt";

	QFileInfo fileInfo(defaultTemplate);
	if (fileInfo.exists())
	{
		if (QMessageBox::warning(this,
					 tr("Overwrite default template?"),
					 tr("This will overwrite your current default template."),
					 QMessageBox::Ok,
					 QMessageBox::Cancel) != QMessageBox::Ok)
		{
			return;
		}
	}

	Engine::getSong()->saveProjectFile( defaultTemplate );
}




void MainWindow::showCommandPalette()
{
	if (m_commandPalette->isVisible()) { m_commandPalette->hide(); }
	else { m_commandPalette->popup(); }
}




void MainWindow::captureMidi()
{
	QString message;
	if (auto clip = m_midiCapture->capture(&message))
	{
		auto pianoRoll = getGUI()->pianoRoll();
		pianoRoll->setCurrentMidiClip(clip);
		pianoRoll->parentWidget()->show();
		pianoRoll->show();
		pianoRoll->setFocus();
	}
	TextFloat::displayMessage(tr("MIDI Capture"), message, embed::getIconPixmap("midi_capture"), 3000);
}




void MainWindow::showSettingsDialog()
{
	SetupDialog sd;
	sd.exec();
}




void MainWindow::aboutLMMS()
{
	AboutDialog(this).exec();
}




void MainWindow::help()
{
	QMessageBox::information( this, tr( "Help not available" ),
				  tr( "Currently there's no help "
						  "available in LMMS.\n"
						  "Please visit "
						  "http://lmms.sf.net/wiki "
						  "for documentation on LMMS." ),
				  QMessageBox::Ok );
}




void MainWindow::toggleWindow( QWidget *window, bool forceShow )
{
	// All "windows" should be inside a SubWindow, because the use of activeSubWindow() depends on it
	auto parent = dynamic_cast<QMdiSubWindow*>(window->parentWidget());
	if (parent == nullptr) { return; }

	if( forceShow ||
		m_workspace->activeSubWindow() != parent ||
		parent->isHidden() )
	{
		parent->show();
		window->show();
		if (window->isEnabled()) { window->setFocus(); }
		else { m_workspace->setActiveSubWindow(parent); }
	}
	else
	{
		parent->hide();
		refocus();
	}
}



void MainWindow::toggleFullscreen()
{
	if ( !isFullScreen() )
	{
		maximized = isMaximized();
		showFullScreen();
	}
	else
	{
		maximized ? showMaximized() : showNormal();
	}
}



/*
 * When an editor window with focus is toggled off, attempt to set focus
 * to the next visible editor window, or if none are visible, set focus
 * to the parent window.
 */
void MainWindow::refocus()
{
	const auto gui = getGUI();

	// Attempt to set the focus on the first of these editors that is not hidden...
	const std::array<QWidget*, 4> editorParents = {
		gui->songEditor() ? gui->songEditor()->parentWidget() : nullptr,
		gui->patternEditor() ? gui->patternEditor()->parentWidget() : nullptr,
		gui->pianoRollIfCreated() ? gui->pianoRollIfCreated()->parentWidget() : nullptr,
		gui->automationEditorIfCreated() ? gui->automationEditorIfCreated()->parentWidget() : nullptr
	};
	for (auto editorParent : editorParents)
	{
		if (editorParent && !editorParent->isHidden())
		{
			editorParent->setFocus();
			return;
		}
	}

	// ... otherwise set the focus on the main window.
	this->setFocus();
}




void MainWindow::togglePatternEditorWin( bool forceShow )
{
	toggleWindow( getGUI()->patternEditor(), forceShow );
}




void MainWindow::toggleSongEditorWin()
{
	toggleWindow( getGUI()->songEditor() );
}




void MainWindow::toggleProjectNotesWin()
{
	toggleWindow( getGUI()->getProjectNotes() );
}




void MainWindow::togglePianoRollWin()
{
	toggleWindow( getGUI()->pianoRoll() );
}




void MainWindow::toggleAutomationEditorWin()
{
	toggleWindow( getGUI()->automationEditor() );
}




void MainWindow::toggleMixerWin()
{
	toggleWindow( getGUI()->mixerView() );
}



void MainWindow::toggleMicrotunerWin()
{
	toggleWindow( getGUI()->getMicrotunerConfig() );
}




ScriptConsole* MainWindow::scriptConsole()
{
	if (!m_scriptConsole) { m_scriptConsole = new ScriptConsole; }
	return m_scriptConsole;
}




void MainWindow::toggleScriptConsole()
{
	toggleWindow(scriptConsole());
}




void MainWindow::attachScriptRunner(scripting::ScriptRunner* runner)
{
	scriptConsole()->attachRunner(runner);
}




AudioRecorder* MainWindow::audioRecorder()
{
	if (!m_audioRecorder)
	{
		m_audioRecorder = new AudioRecorder(this);
	}
	return m_audioRecorder;
}




AudioRecorderWindow* MainWindow::audioRecorderWindow()
{
	if (!m_audioRecorderWindow)
	{
		m_audioRecorderWindow = new AudioRecorderWindow(audioRecorder());
		auto* sub = addWindowedWidget(m_audioRecorderWindow);
		sub->hide();
	}
	return m_audioRecorderWindow;
}




void MainWindow::toggleAudioRecorderWin()
{
	toggleWindow(audioRecorderWindow());
}




void MainWindow::updateViewMenu()
{
	m_viewMenu->clear();
	// TODO: get current visibility for these and indicate in menu?
	// Not that it's straight visible <-> invisible, more like
	// not on top -> top <-> invisible
	m_viewMenu->addAction(embed::getIcon( "songeditor" ),
			      tr( "Song Editor" ) + "\t" + ctrlShortcutText(Qt::Key_1),
			      this, SLOT(toggleSongEditorWin())
		);
	m_viewMenu->addAction(embed::getIcon("pattern_track"),
					tr("Pattern Editor") + "\t" + ctrlShortcutText(Qt::Key_2),
					this, SLOT(togglePatternEditorWin())
		);
	m_viewMenu->addAction(embed::getIcon( "piano" ),
			      tr( "Piano Roll" ) + "\t" + ctrlShortcutText(Qt::Key_3),
			      this, SLOT(togglePianoRollWin())
		);
	m_viewMenu->addAction(embed::getIcon( "automation" ),
			      tr( "Automation Editor" ) + "\t" + ctrlShortcutText(Qt::Key_4),
			      this,
			      SLOT(toggleAutomationEditorWin())
		);
	m_viewMenu->addAction(embed::getIcon( "mixer" ),
			      tr( "Mixer" ) + "\t" + ctrlShortcutText(Qt::Key_5),
			      this, SLOT(toggleMixerWin())
		);
	m_viewMenu->addAction(embed::getIcon( "controller" ),
			      tr( "Controller Rack" ) + "\t" + ctrlShortcutText(Qt::Key_6),
			      this, SLOT(toggleControllerRack())
		);
	m_viewMenu->addAction(embed::getIcon( "project_notes" ),
			      tr( "Project Notes" ) + "\t" + ctrlShortcutText(Qt::Key_7),
			      this, SLOT(toggleProjectNotesWin())
		);
	m_viewMenu->addAction(m_scriptConsoleAction);
	m_viewMenu->addAction(m_audioRecorderAction);

	m_viewMenu->addSeparator();
	
	m_viewMenu->addAction(embed::getIcon( "fullscreen" ),
				tr( "Fullscreen" ) + "\tF11",
				this, SLOT(toggleFullscreen())
		);

	m_viewMenu->addSeparator();

	auto detachAllAction = m_viewMenu->addAction(embed::getIcon("detach"),
		tr("Detach all subwindows"),
		this, [this](){ setAllSubWindowsDetached(true); },
		QKeySequence{Qt::CTRL | Qt::SHIFT | Qt::Key_D}
	);
	auto attachAllAction = m_viewMenu->addAction(embed::getIcon("detach"),
		tr("Attach all subwindows"),
		this, [this](){ setAllSubWindowsDetached(false); },
		QKeySequence{Qt::CTRL | Qt::ALT | Qt::SHIFT | Qt::Key_D}
	);

	detachAllAction->setShortcutContext(Qt::ApplicationShortcut);
	attachAllAction->setShortcutContext(Qt::ApplicationShortcut);

	auto tileAction = m_viewMenu->addAction(embed::getIcon("tile_windows"), tr("Tile windows"));
	tileAction->setCheckable(true);
	tileAction->setChecked(m_tiling->isEnabled());
	connect(tileAction, &QAction::toggled, m_tiling, &TilingWindowManager::setEnabled);

	m_viewMenu->addSeparator();

	// Here we should put all look&feel -stuff from configmanager
	// that is safe to change on the fly. There is probably some
	// more elegant way to do this.
	auto qa = new QAction(tr("Smooth scroll"), this);
	qa->setData("smoothscroll");
	qa->setCheckable( true );
	qa->setChecked( ConfigManager::inst()->value( "ui", "smoothscroll" ).toInt() );
	m_viewMenu->addAction(qa);

	// Not yet.
	/* qa = new QAction(tr( "One instrument track window" ), this);
	qa->setData("oneinstrument");
	qa->setCheckable( true );
	qa->setChecked( ConfigManager::inst()->value( "ui", "oneinstrumenttrackwindow" ).toInt() );
	m_viewMenu->addAction(qa);
	*/

	qa = new QAction(tr( "Enable note labels in piano roll" ), this);
	qa->setData("printnotelabels");
	qa->setCheckable( true );
	qa->setChecked( ConfigManager::inst()->value( "ui", "printnotelabels" ).toInt() );
	m_viewMenu->addAction(qa);

}




void MainWindow::updateConfig( QAction * _who )
{
	QString tag = _who->data().toString();
	bool checked = _who->isChecked();

	if (tag == "tooltips")
	{
		ConfigManager::inst()->setValue( "tooltips", "disabled",
						 QString::number(!checked) );

		if (checked) { qApp->removeEventFilter(this); }
		else { qApp->installEventFilter(this); }

	}
	else if ( tag == "smoothscroll" )
	{
		ConfigManager::inst()->setValue( "ui", "smoothscroll",
						 QString::number(checked) );
	}
	else if ( tag == "oneinstrument" )
	{
		ConfigManager::inst()->setValue( "ui", "oneinstrumenttrackwindow",
						 QString::number(checked) );
	}
	else if ( tag == "printnotelabels" )
	{
		ConfigManager::inst()->setValue( "ui", "printnotelabels",
						 QString::number(checked) );
	}
}



void MainWindow::onToggleMetronome()
{
	Engine::getSong()->metronome().setActive(m_metronomeToggle->isChecked());
}




void MainWindow::toggleControllerRack()
{
	toggleWindow( getGUI()->getControllerRackView() );
}




void MainWindow::updatePlayPauseIcons()
{
	getGUI()->songEditor()->setPauseIcon( false );
	if (auto* ae = getGUI()->automationEditorIfCreated()) { ae->setPauseIcon( false ); }
	getGUI()->patternEditor()->setPauseIcon( false );
	if (auto* pr = getGUI()->pianoRollIfCreated()) { pr->setPauseIcon( false ); }

	if( Engine::getSong()->isPlaying() )
	{
		switch( Engine::getSong()->playMode() )
		{
			case Song::PlayMode::Song:
				getGUI()->songEditor()->setPauseIcon( true );
				break;

			case Song::PlayMode::AutomationClip:
				if (auto* ae = getGUI()->automationEditorIfCreated()) { ae->setPauseIcon( true ); }
				break;

			case Song::PlayMode::Pattern:
				getGUI()->patternEditor()->setPauseIcon( true );
				break;

			case Song::PlayMode::MidiClip:
				if (auto* pr = getGUI()->pianoRollIfCreated()) { pr->setPauseIcon( true ); }
				break;

			default:
				break;
		}
	}
}


void MainWindow::updateUndoRedoButtons()
{
	// when the edit menu is shown, grey out the undo/redo buttons if there's nothing to undo/redo
	// else, un-grey them
	m_undoAction->setEnabled(Engine::projectJournal()->canUndo());
	m_redoAction->setEnabled(Engine::projectJournal()->canRedo());
}



void MainWindow::undo()
{
	if (QApplication::activeModalWidget() || QApplication::activePopupWidget())
	{
		return;
	}
	Engine::projectJournal()->undo();
}




void MainWindow::redo()
{
	if (QApplication::activeModalWidget() || QApplication::activePopupWidget())
	{
		return;
	}
	Engine::projectJournal()->redo();
}




void MainWindow::closeEvent( QCloseEvent * _ce )
{
	if( mayChangeProject(true) )
	{
		// delete recovery file. Not only with autosave on, the crash handler writes it too
		sessionCleanup();
		_ce->accept();
	}
	else
	{
		_ce->ignore();
	}
}




void MainWindow::sessionCleanup()
{
	// delete recover session files
	QFile::remove( ConfigManager::inst()->recoveryFile() );
	setSession( SessionState::Normal );
}




bool MainWindow::eventFilter(QObject* watched, QEvent* event)
{
	const auto isWinDeactivate = [](QEvent* event) -> bool
	{
		if (event->type() == QEvent::WindowDeactivate) { return true; }

		if (event->type() == QEvent::FocusOut)
		{
			auto* fe = static_cast<QFocusEvent*>(event);
			switch (fe->reason())
			{
			case Qt::ActiveWindowFocusReason: [[fallthrough]];
			case Qt::PopupFocusReason: [[fallthrough]];
			case Qt::OtherFocusReason:
				return true;
			default:
				break;
			}
		}

		return false;
	};

	// Clear modifiers when the window has been unfocused (install event filter on the window itself)
	if (dynamic_cast<MainWindow*>(watched) != nullptr && isWinDeactivate(event))
	{
		clearKeyModifiers();
		return QObject::eventFilter(watched, event);
	}

	// Block tooltips globally (install event filter on QApplication instance)
	if (event->type() == QEvent::ToolTip) { return true; }

	return QObject::eventFilter(watched, event);
}




void MainWindow::keyPressEvent( QKeyEvent * _ke )
{
	switch( _ke->key() )
	{
		case Qt::Key_Control: m_keyMods.m_ctrl = true; break;
		case Qt::Key_Shift: m_keyMods.m_shift = true; break;
		case Qt::Key_Alt: m_keyMods.m_alt = true; break;
		case Qt::Key_Space:
		{
			if (Editor::lastPlayedEditor() != nullptr)
			{
				if (m_keyMods.m_shift) { Editor::lastPlayedEditor()->togglePause(); }
				else { Editor::lastPlayedEditor()->togglePlayStop(); }
			}
			break;
		}
		default:
		{
			InstrumentTrackWindow * w =
						InstrumentTrackView::topLevelInstrumentTrackWindow();
			if( w )
			{
				w->pianoView()->keyPressEvent( _ke );
			}
			if( !_ke->isAccepted() )
			{
				QMainWindow::keyPressEvent( _ke );
			}
		}
	}
}




void MainWindow::keyReleaseEvent( QKeyEvent * _ke )
{
	switch( _ke->key() )
	{
		case Qt::Key_Control: m_keyMods.m_ctrl = false; break;
		case Qt::Key_Shift: m_keyMods.m_shift = false; break;
		case Qt::Key_Alt: m_keyMods.m_alt = false; break;
		default:
			if( InstrumentTrackView::topLevelInstrumentTrackWindow() )
			{
				InstrumentTrackView::topLevelInstrumentTrackWindow()->
					pianoView()->keyReleaseEvent( _ke );
			}
			if( !_ke->isAccepted() )
			{
				QMainWindow::keyReleaseEvent( _ke );
			}
	}
}




void MainWindow::timerEvent( QTimerEvent * _te)
{
	emit periodicUpdate();
	updateFunMode();
}




void MainWindow::setFunMode(bool enabled)
{
	m_funMode = enabled;
	if (!enabled && m_workspace && m_shakeOffset != QPoint())
	{
		m_workspace->move(m_shakeBase);
		m_shakeOffset = QPoint();
	}
	m_shake = 0.0f;
}




void MainWindow::updateFunMode()
{
	if (!m_funMode || !m_workspace) { return; }

	const float level = Engine::mixer()->bassLevel();
	// A hit is a rise over the quietest level of the last ~80 ms, measured in dB so it works the same for a
	// quiet bass and one sitting at full scale (where a new note only adds a couple of dB). Sustained bass
	// has no rise, so it stays still.
	const float recentMin = *std::min_element(std::begin(m_bassHistory), std::end(m_bassHistory));
	const float riseDb = 20.0f * std::log10((level + 1e-4f) / (recentMin + 1e-4f));

	if (level > 0.05f && riseDb > 1.2f)
	{
		// every detected hit moves the window visibly; quieter bass shakes less
		const float strength = std::min(1.0f, 0.5f + riseDb / 8.0f) * std::min(1.0f, level / 0.3f);
		m_shake = std::max(m_shake, strength);
		// count this rise once, so a hit spread over several frames doesn't keep re-triggering
		std::fill(std::begin(m_bassHistory), std::end(m_bassHistory), level);
	}

	m_bassHistory[m_bassHistoryPos] = level;
	m_bassHistoryPos = (m_bassHistoryPos + 1) % std::size(m_bassHistory);
	m_shake *= 0.80f; // ~100 ms decay at 60 fps
					  //
	if (m_shake < 0.05f) { m_shake = 0.0f; }

	// the splitter may have laid the workspace out again since the last frame
	const QPoint pos = m_workspace->pos();

	if (m_shakeOffset == QPoint() || pos != m_shakeBase + m_shakeOffset) { m_shakeBase = pos; }

	constexpr float MaxPx = 2.5f;
	const auto jitter = [] { return static_cast<float>(std::rand()) / RAND_MAX * 2.0f - 1.0f; };
	const QPoint offset(qRound(m_shake * MaxPx * jitter() * 0.6f), qRound(m_shake * MaxPx * (0.5f + 0.5f * jitter())));

	if (offset != m_shakeOffset)
	{
		m_shakeOffset = offset;
		m_workspace->move(m_shakeBase + offset);
	}
}


void MainWindow::populateToolsMenu()
{
	if (m_toolsMenuPopulated) { return; }
	m_toolsMenuPopulated = true;

	for (const Plugin::Descriptor* desc : getPluginFactory()->descriptors(Plugin::Type::Tool))
	{
		QAction* action = m_toolsMenu->addAction(desc->logo->icon(), desc->displayName);
		action->setData(QString::fromUtf8(desc->name));
		m_tools.push_back(nullptr);
	}
}




void MainWindow::showTool( QAction * _idx )
{
	populateToolsMenu();
	const int index = m_toolsMenu->actions().indexOf(_idx);
	if (index < 0 || index >= m_tools.size()) { return; }

	if (!m_tools[index])
	{
		const QString pluginName = _idx->data().toString();
		auto* tool = ToolPlugin::instantiate(pluginName, /*this*/nullptr);
		if (!tool) { return; }
		m_tools[index] = tool->createView(this);
	}

	PluginView * p = m_tools[index];
	p->show();
	p->parentWidget()->show();
	p->setFocus();
}




void MainWindow::browseHelp()
{
	// file:// alternative for offline help
	QString url = "https://lmms.io/documentation/";
	QDesktopServices::openUrl( url );
	// TODO: Handle error
}




void MainWindow::autoSave()
{
	Song* song = Engine::getSong();
	// Saving now would write a half loaded project or re-enter a busy plugin, so these always wait
	const bool mustWait = song->isExporting() || song->isLoadingProject() || RemotePluginBase::isMainThreadWaiting();
	// These only avoid a hiccup while playing or dragging. They can last the whole session (a song that's
	// always playing, a mouse release Qt never saw), so they're ignored once the save is overdue
	const bool preferWait = QApplication::mouseButtons() != Qt::NoButton
		|| (!ConfigManager::inst()->value("ui", "enablerunningautosave").toInt() && song->isPlaying());
	const bool overdue = m_autoSaveSkipped.isValid() && m_autoSaveSkipped.elapsed() >= autoSaveInterval();

	if (!mustWait && (!preferWait || overdue))
	{
		const bool saved = song->saveProjectFile(ConfigManager::inst()->recoveryFile());
		if (saved)
		{
			m_autoSaveSkipped.invalidate();
			keepAutoSaveHistory(ConfigManager::inst()->recoveryFile(),
				QFileInfo{song->projectFileName()}.completeBaseName());
		}
		setAutoSaveStalled(!saved);
		autoSaveTimerReset();  // Reset timer
		return;
	}

	if (!m_autoSaveSkipped.isValid()) { m_autoSaveSkipped.start(); }
	if (overdue) { setAutoSaveStalled(true); }

	// try again in 10 seconds
	autoSaveTimerReset(m_autoSaveShortTime);
}

//! The recovery file alone doesn't keep work safe: it's deleted when LMMS closes normally, replaced by the
//! next autosave, and "Discard" in the recovery dialog removes it. Recovering the wrong session, or closing a
//! recovered one without saving, lost the work for good. So every distinct autosave is also kept in the
//! autosave folder, newest first, until there are too many
void MainWindow::keepAutoSaveHistory(const QString& file, const QString& projectName)
{
	constexpr int MinKept = 10;
	constexpr int MaxKept = 200;
	constexpr qint64 MaxKeptBytes = 500ll * 1024 * 1024;
	// Projects are saved with a fixed hash seed, so an unchanged project gives the same bytes
	static QByteArray s_lastHash;

	QFile in(file);
	if (!in.open(QIODevice::ReadOnly)) { return; }
	const QByteArray xml = in.readAll();
	if (xml.isEmpty()) { return; }

	const auto hash = QCryptographicHash::hash(xml, QCryptographicHash::Sha1);
	if (hash == s_lastHash) { return; }

	const QDir dir{ConfigManager::inst()->autoSaveHistoryDir()};
	if (!dir.mkpath(".")) { return; }

	const auto name = QString{"%1-%2.mmpz"}.arg(projectName.isEmpty() ? QString{"untitled"} : projectName,
		QDateTime::currentDateTime().toString("yyyy-MM-dd-HHmmss"));
	QSaveFile out(dir.filePath(name));
	if (!out.open(QIODevice::WriteOnly)) { return; }
	out.write(qCompress(xml));
	if (!out.commit()) { return; }
	s_lastHash = hash;

	const auto kept = dir.entryInfoList({"*.mmpz"}, QDir::Files, QDir::Time);
	qint64 bytes = 0;
	for (int i = 0; i < kept.size(); ++i)
	{
		bytes += kept[i].size();
		if (i >= MinKept && (i >= MaxKept || bytes > MaxKeptBytes)) { QFile::remove(kept[i].absoluteFilePath()); }
	}
}

void MainWindow::openAutoSave()
{
	if (!mayChangeProject(false)) { return; }

	FileDialog ofd(this, tr("Open Autosave"), ConfigManager::inst()->autoSaveHistoryDir(),
		tr("LMMS (*.mmp *.mmpz)"));
	ofd.setFileMode(FileDialog::ExistingFile);
	if (ofd.exec() != QDialog::Accepted || ofd.selectedFiles().isEmpty()) { return; }

	Song* song = Engine::getSong();
	song->stop();
	setCursor(Qt::WaitCursor);
	// As a new project, so saving asks for a name instead of writing into the autosave folder
	song->createNewProjectFromTemplate(ofd.selectedFiles()[0]);
	setCursor(Qt::ArrowCursor);
}

void MainWindow::setAutoSaveStalled(bool stalled)
{
	if (stalled == m_autoSaveStalled) { return; }
	m_autoSaveStalled = stalled;
	resetWindowTitle();
	if (stalled)
	{
		TextFloat::displayMessage(tr("Autosave failed"),
			tr("LMMS hasn't been able to autosave for a while. Save your project now!"),
			embed::getIconPixmap("error"), 10000);
	}
}

void MainWindow::onExportProjectMidi()
{
	FileDialog efd( this );

	efd.setFileMode( FileDialog::AnyFile );

	QStringList types;
	types << tr("MIDI File (*.mid)");
	efd.setNameFilters( types );
	QString base_filename;
	QString const & projectFileName = Engine::getSong()->projectFileName();
	if( !projectFileName.isEmpty() )
	{
		efd.setDirectory( QFileInfo( projectFileName ).absolutePath() );
		base_filename = QFileInfo( projectFileName ).completeBaseName();
	}
	else
	{
		efd.setDirectory( ConfigManager::inst()->userProjectsDir() );
		base_filename = tr( "untitled" );
	}
	efd.selectFile( base_filename + ".mid" );
	efd.setDefaultSuffix( "mid");
	efd.setWindowTitle( tr( "Select file for project-export..." ) );

	efd.setAcceptMode( FileDialog::AcceptSave );


	if( efd.exec() == QDialog::Accepted && !efd.selectedFiles().isEmpty() && !efd.selectedFiles()[0].isEmpty() )
	{
		const QString suffix = ".mid";

		QString export_filename = efd.selectedFiles()[0];
		if (!export_filename.endsWith(suffix)) export_filename += suffix;

		Engine::getSong()->exportProjectMidi(PathUtil::stringToPath(export_filename));
	}
}

void MainWindow::exportProject(bool multiExport)
{
	QString const & projectFileName = Engine::getSong()->projectFileName();

	FileDialog efd( getGUI()->mainWindow() );

	if ( multiExport )
	{
		efd.setFileMode( FileDialog::Directory);
		efd.setWindowTitle( tr( "Select directory for writing exported tracks..." ) );
		if( !projectFileName.isEmpty() )
		{
			efd.setDirectory( QFileInfo( projectFileName ).absolutePath() );
		}
	}
	else
	{
		efd.setFileMode( FileDialog::AnyFile );
		int idx = 0;
		QStringList types;
		while( ProjectRenderer::fileEncodeDevices[idx].m_fileFormat != ProjectRenderer::ExportFileFormat::Count)
		{
			if(ProjectRenderer::fileEncodeDevices[idx].isAvailable()) {
				types << tr(ProjectRenderer::fileEncodeDevices[idx].m_description);
			}
			++idx;
		}
		efd.setNameFilters( types );
		QString baseFilename;
		if( !projectFileName.isEmpty() )
		{
			efd.setDirectory( QFileInfo( projectFileName ).absolutePath() );
			baseFilename = QFileInfo( projectFileName ).completeBaseName();
		}
		else
		{
			efd.setDirectory( ConfigManager::inst()->userProjectsDir() );
			baseFilename = tr( "untitled" );
		}
		efd.selectFile( baseFilename + ProjectRenderer::fileEncodeDevices[0].m_extension );
		efd.setWindowTitle( tr( "Select file for project-export..." ) );
	}

	QString suffix = "wav";
	efd.setDefaultSuffix( suffix );
	efd.setAcceptMode( FileDialog::AcceptSave );

	if( efd.exec() == QDialog::Accepted && !efd.selectedFiles().isEmpty() &&
					 !efd.selectedFiles()[0].isEmpty() )
	{

		QString exportFileName = efd.selectedFiles()[0];
		if ( !multiExport )
		{
			int stx = efd.selectedNameFilter().indexOf( "(*." );
			int etx = efd.selectedNameFilter().indexOf( ")" );

			if ( stx > 0 && etx > stx )
			{
				// Get first extension from selected dropdown.
				// i.e. ".wav" from "WAV-File (*.wav), Dummy-File (*.dum)"
				suffix = efd.selectedNameFilter().mid( stx + 2, etx - stx - 2 ).split( " " )[0].trimmed();

				Qt::CaseSensitivity cs = Qt::CaseSensitive;
#if defined(LMMS_BUILD_APPLE) || defined(LMMS_BUILD_WIN32)
				cs = Qt::CaseInsensitive;
#endif
				exportFileName.remove( "." + suffix, cs );
				if ( efd.selectedFiles()[0].endsWith( suffix ) )
				{
					if( VersionedSaveDialog::fileExistsQuery( exportFileName + suffix,
							tr( "Save project" ) ) )
					{
						exportFileName += suffix;
					}
				}
			}
		}

		ExportProjectDialog epd(exportFileName,
			multiExport ? ExportProjectDialog::Mode::ExportTracks : ExportProjectDialog::Mode::ExportProject,
			getGUI()->mainWindow());
		epd.exec();
	}
}

void MainWindow::handleSaveResult(QString const & filename, bool songSavedSuccessfully)
{
	if (songSavedSuccessfully)
	{
		TextFloat::displayMessage( tr( "Project saved" ), tr( "The project %1 is now saved.").arg( filename ),
				embed::getIconPixmap( "project_save", 24, 24 ), 2000 );
		ConfigManager::inst()->addRecentlyOpenedProject(filename);
		resetWindowTitle();
	}
	else
	{
		TextFloat::displayMessage( tr( "Project NOT saved." ), tr( "The project %1 was not saved!" ).arg(filename),
				embed::getIconPixmap( "error" ), 4000 );
	}
}

bool MainWindow::guiSaveProject()
{
	Song * song = Engine::getSong();
	bool const songSaveResult = song->guiSaveProject();
	handleSaveResult(song->projectFileName(), songSaveResult);

	return songSaveResult;
}

bool MainWindow::guiSaveProjectAs( const QString & filename )
{
	Song * song = Engine::getSong();
	bool const songSaveResult = song->guiSaveProjectAs(filename);
	handleSaveResult(filename, songSaveResult);

	return songSaveResult;
}

void MainWindow::onExportProject()
{
	this->exportProject();
}

void MainWindow::onExportProjectTracks()
{
	this->exportProject(true);
}

void MainWindow::onImportProject()
{
	Song * song = Engine::getSong();

	if (song)
	{
		FileDialog ofd( nullptr, tr( "Import file" ),
				ConfigManager::inst()->userProjectsDir(),
				tr("MIDI sequences") +
				" (*.mid *.midi *.rmi);;" +
				tr("Hydrogen projects") +
				" (*.h2song);;" +
				tr("All file types") +
				" (*.*)");

		ofd.setFileMode( FileDialog::ExistingFiles );
		if( ofd.exec () == QDialog::Accepted && !ofd.selectedFiles().isEmpty() )
		{
			ImportFilter::import( ofd.selectedFiles()[0], song );
		}

		song->setLoadOnLaunch(false);
	}
}

void MainWindow::onSongModified()
{
	// Only update the window title if the code is executed from the GUI main thread.
	// The assumption seems to be that the Song can also be set as modified from other
	// threads. This is not a good design! Copied from the original implementation of
	// Song::setModified.
	if(QThread::currentThread() == this->thread())
	{
		this->resetWindowTitle();
	}
}

void MainWindow::onProjectFileNameChanged()
{
	this->resetWindowTitle();
}


MainWindow::MovableQMdiArea::MovableQMdiArea(QWidget* parent) :
	QMdiArea(parent),
	m_isBeingMoved(false),
	m_lastX(0),
	m_lastY(0)
{}

void MainWindow::MovableQMdiArea::mousePressEvent(QMouseEvent* event)
{
	const auto pos = position(event);
	m_lastX = pos.x();
	m_lastY = pos.y();
	m_isBeingMoved = true;
	setCursor(Qt::ClosedHandCursor);
}

void MainWindow::MovableQMdiArea::mouseMoveEvent(QMouseEvent* event)
{
	if (m_isBeingMoved == false) { return; }

	int minXBoundary = window()->width() - 100;
	int maxXBoundary = 100;
	int minYBoundary = window()->height() - 100;
	int maxYBoundary = 100;

	int minX = minXBoundary;
	int maxX = maxXBoundary;
	int minY = minYBoundary;
	int maxY = maxYBoundary;

	auto subWindows = subWindowList();
	for (auto* curWindow : subWindows)
	{
		if (curWindow->isVisible())
		{
			minX = std::min(minX, curWindow->x());
			maxX = std::max(maxX, curWindow->x() + curWindow->width());
			minY = std::min(minY, curWindow->y());
			maxY = std::max(maxY, curWindow->y() + curWindow->height());
		}
	}

	const auto pos = position(event);
	int scrollX = m_lastX - pos.x();
	int scrollY = m_lastY - pos.y();

	scrollX = scrollX < 0 && minX >= minXBoundary ? 0 : scrollX;
	scrollX = scrollX > 0 && maxX <= maxXBoundary ? 0 : scrollX;
	scrollY = scrollY < 0 && minY >= minYBoundary ? 0 : scrollY;
	scrollY = scrollY > 0 && maxY <= maxYBoundary ? 0 : scrollY;

	for (auto* curWindow : subWindows)
	{
		// if widgets are maximized, then they shouldn't be moved
		// moving a maximized window's normalGeometry is not implemented because of difficulties
		if (curWindow->isMaximized() == false)
		{
			curWindow->move(curWindow->x() - scrollX, curWindow->y() - scrollY);
		}
	}

	m_lastX = pos.x();
	m_lastY = pos.y();
}

void MainWindow::MovableQMdiArea::mouseReleaseEvent(QMouseEvent* event)
{
	setCursor(Qt::ArrowCursor);
	m_isBeingMoved = false;
}

} // namespace lmms::gui
