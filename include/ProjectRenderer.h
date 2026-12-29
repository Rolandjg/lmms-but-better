/*
 * ProjectRenderer.h - ProjectRenderer class for easily rendering projects
 *
 * Copyright (c) 2008-2009 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#ifndef LMMS_PROJECT_RENDERER_H
#define LMMS_PROJECT_RENDERER_H

#include <atomic>
#include <span>

#include "AudioFileDevice.h"
#include "AudioEngine.h"
#include "OutputSettings.h"
#include "TimePos.h"

#include "lmms_export.h"

namespace lmms
{


class LMMS_EXPORT ProjectRenderer : public QThread
{
	Q_OBJECT
public:
	enum class ExportFileFormat : int
	{
		Wave,
		Flac,
		Ogg,
		MP3,
		Count
	} ;
	constexpr static auto NumFileFormats = static_cast<std::size_t>(ExportFileFormat::Count);

	struct FileEncodeDevice
	{
		bool isAvailable() const { return m_getDevInst != nullptr; }

		ExportFileFormat m_fileFormat;
		const char * m_description;
		const char * m_extension;
		AudioFileDeviceInstantiaton m_getDevInst;
	} ;

	ProjectRenderer(const OutputSettings& _os, ExportFileFormat _file_format, const QString& _out_file,
		TimePos begin = TimePos{-1}, TimePos end = TimePos{-1});
	~ProjectRenderer() override = default;

	bool isReady() const
	{
		return m_fileDev != nullptr;
	}

	//! Why the file could not be created or completely written; empty on success and after an abort.
	//! A failed render deletes its incomplete file. Valid once the thread has finished.
	QString errorString() const { return m_error; }
	bool failed() const { return !m_error.isEmpty(); }

	static ExportFileFormat getFileFormatFromExtension(
							const QString & _ext );

	static QString getFileExtensionFromFormat( ExportFileFormat fmt );

	static const std::array<FileEncodeDevice, 5> fileEncodeDevices;

public slots:
	void startProcessing();
	void abortProcessing();

	void updateConsoleProgress();

	//! Keep rendering after the end until reverb/delay tails fade to silence. Nothing new is started
	//! during the tail: notes and samples already sounding at the end decay, later clips stay silent.
	void setRenderTail(bool tail) { m_renderTail = tail; }


signals:
	void progressChanged( int );


private:
	void run() override;
	//! Render a period, making sure that clips following the tempo are in time
	std::span<const SampleFrame> renderPeriod();

	AudioFileDevice * m_fileDev;
	TimePos m_begin;
	TimePos m_end;

	std::atomic<int> m_progress;
	std::atomic<bool> m_abort;
	bool m_renderTail = false;
	f_cnt_t m_framesSinceTempoUpdate = 0;
	QString m_error;

} ;


} // namespace lmms

#endif // LMMS_PROJECT_RENDERER_H
