/* Copyright (c) 2026 LMMS developers. SPDX-License-Identifier: GPL-2.0-or-later */
#include <QtTest>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>

//! End-to-end smoke tests that launch the real `lmms` binary as a subprocess
//! with a clean config & environment, covering cold boot, CLI render,
//! compress/dump, and full offscreen GUI startup.
class AppBootSmokeTest : public QObject
{
	Q_OBJECT

	static QString lmmsExecutable()
	{
		return QString::fromUtf8(LMMS_TEST_EXECUTABLE);
	}

	static QProcessEnvironment cleanEnv(const QTemporaryDir& tempDir)
	{
		auto env = QProcessEnvironment::systemEnvironment();
		env.insert("QT_QPA_PLATFORM", "offscreen");
		env.insert("HOME", tempDir.path());
		env.insert("XDG_CONFIG_HOME", tempDir.filePath("xdg_config"));
		env.insert("XDG_DATA_HOME", tempDir.filePath("xdg_data"));
		return env;
	}

	static QString writeDummyConfig(const QTemporaryDir& tempDir)
	{
		const QString workDir = tempDir.filePath("work");
		QDir().mkpath(workDir);
		const QString cfgPath = tempDir.filePath("lmmsrc.xml");
		QFile cfg(cfgPath);
		if (cfg.open(QIODevice::WriteOnly | QIODevice::Truncate))
		{
			const QByteArray xml = QStringLiteral(
				"<?xml version=\"1.0\"?>\n"
				"<lmms version=\"1.3.0-alpha\">\n"
				"  <app configured=\"1\" nommpz=\"0\"/>\n"
				"  <audioengine audiodev=\"Dummy (no sound output)\"/>\n"
				"  <paths workingdir=\"%1/\"/>\n"
				"  <ui enableautosave=\"0\"/>\n"
				"</lmms>\n").arg(workDir).toUtf8();
			cfg.write(xml);
			cfg.close();
		}
		return cfgPath;
	}

	static bool runLmms(const QStringList& args, const QTemporaryDir& tempDir,
		int timeoutMs, int& exitCode, QByteArray& stdOut, QByteArray& stdErr)
	{
		QProcess proc;
		proc.setProcessEnvironment(cleanEnv(tempDir));
		proc.start(lmmsExecutable(), args);
		if (!proc.waitForStarted(10000))
		{
			stdErr = "Failed to start lmms process: " + proc.errorString().toUtf8();
			return false;
		}
		if (!proc.waitForFinished(timeoutMs))
		{
			proc.kill();
			proc.waitForFinished(3000);
			stdErr = "Timed out waiting for lmms:\n" + proc.readAllStandardError();
			return false;
		}
		exitCode = proc.exitCode();
		stdOut = proc.readAllStandardOutput();
		stdErr = proc.readAllStandardError();
		return proc.exitStatus() == QProcess::NormalExit;
	}

private slots:
	void versionFlagExitsCleanly()
	{
		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		QVERIFY2(QFileInfo::exists(lmmsExecutable()), qPrintable("Missing lmms binary: " + lmmsExecutable()));

		int code = -1;
		QByteArray out, err;
		QVERIFY2(runLmms({"--version"}, dir, 15000, code, out, err), err.constData());
		QCOMPARE(code, 0);
		QVERIFY2(out.contains("LMMS"), out.constData());
	}

	void coldStartCliRenderAndCompressDump()
	{
		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		const QString freshConfig = dir.filePath("fresh_lmmsrc.xml");
		const QString projectPath = QString::fromUtf8(LMMS_TEST_EMPTY_PROJECT);
		const QString wavPath = dir.filePath("rendered.wav");
		const QString mmpzPath = dir.filePath("compressed.mmpz");

		// 1. Render a project with a brand-new, non-existent config file
		int code = -1;
		QByteArray out, err;
		QVERIFY2(runLmms({"-c", freshConfig, "render", projectPath, "-f", "wav", "-o", wavPath},
			dir, 30000, code, out, err), err.constData());
		QCOMPARE(code, 0);
		QVERIFY2(QFileInfo::exists(wavPath) && QFileInfo(wavPath).size() > 44,
			"Rendered WAV file missing or empty");

		// 2. Compress .mmp -> .mmpz, then dump .mmpz back to XML
		QVERIFY2(runLmms({"-c", freshConfig, "compress", projectPath}, dir, 15000, code, out, err), err.constData());
		QCOMPARE(code, 0);
		QVERIFY(!out.isEmpty());
		QFile compressed(mmpzPath);
		QVERIFY(compressed.open(QIODevice::WriteOnly));
		compressed.write(out);
		compressed.close();

		QVERIFY2(runLmms({"-c", freshConfig, "dump", mmpzPath}, dir, 15000, code, out, err), err.constData());
		QCOMPARE(code, 0);
		QVERIFY2(out.contains("<lmms-project") || out.contains("<multimedia-project"), out.constData());
	}

	void fullGuiBootAndScriptSmokeTest()
	{
		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		const QString cfgPath = writeDummyConfig(dir);

		// Script runs after full GUI initialization, exercises basic song/track/note creation, then exits.
		const QString scriptPath = dir.filePath("boot_smoke.py");
		QFile script(scriptPath);
		QVERIFY(script.open(QIODevice::WriteOnly | QIODevice::Truncate));
		script.write(
			"import lmms\n"
			"song = lmms.song\n"
			"song.new(empty=True)\n"
			"song.tempo = 128\n"
			"assert song.tempo == 128\n"
			"track = song.add_instrument_track('tripleoscillator', name='Smoke')\n"
			"clip = track.add_midi_clip(start=0, length=lmms.bars(1))\n"
			"clip.add_notes([('C4', 0, 1), ('E4', 1, 1), ('G4', 2, 1)])\n"
			"print('LMMS_GUI_BOOT_OK')\n");
		script.close();

		int code = -1;
		QByteArray out, err;
		QVERIFY2(runLmms({"-c", cfgPath, "--script", scriptPath, "--exit-after-script"},
			dir, 45000, code, out, err), err.constData());
		QVERIFY2(code == 0,
			qPrintable(QString("Expected exit 0, got %1.\nstdout:\n%2\nstderr:\n%3")
				.arg(code).arg(QString::fromUtf8(out), QString::fromUtf8(err))));
		QVERIFY2(out.contains("LMMS_GUI_BOOT_OK"),
			qPrintable(QString("Expected boot marker in stdout.\nstdout:\n%1\nstderr:\n%2")
				.arg(QString::fromUtf8(out), QString::fromUtf8(err))));
	}
};

QTEST_GUILESS_MAIN(AppBootSmokeTest)
#include "AppBootSmokeTest.moc"
