/*
 * BandLimitedWave.cpp - helper functions for band-limited
 *                    	waveform generation
 *
 * Copyright (c) 2014 Vesa Kivimäki <contact/dot/diizy/at/nbl/dot/fi>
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

#include "BandLimitedWave.h"

#include <bit>
#include <cstring>
#include <mutex>

#include <QDataStream>
#include <QtEndian>

namespace lmms
{

namespace
{

std::mutex s_bandLimitedWaveMutex;

bool loadWaveMipMapFast(QFile& file, WaveMipMap& waveMipMap)
{
	if (!file.open(QIODevice::ReadOnly)) { return false; }
	const QByteArray bytes = file.readAll();
	file.close();

	static const int kTotalSamples = [] {
		int sum = 0;
		for (int tbl = 0; tbl <= MAXTBL; ++tbl) { sum += TLENS[tbl]; }
		return sum;
	}();

	// QDataStream serializes sample_t as big-endian IEEE 754 doubles by default.
	if (bytes.size() == kTotalSamples * static_cast<int>(sizeof(double)))
	{
		const auto* ptr = reinterpret_cast<const uchar*>(bytes.constData());
		for (int tbl = 0; tbl <= MAXTBL; ++tbl)
		{
			const int len = TLENS[tbl];
			for (int i = 0; i < len; ++i)
			{
				const quint64 bits = qFromBigEndian<quint64>(ptr);
				ptr += sizeof(double);
				waveMipMap.setSampleAt(tbl, i, static_cast<sample_t>(std::bit_cast<double>(bits)));
			}
		}
		return true;
	}

	QDataStream in(bytes);
	in >> waveMipMap;
	return true;
}

} // namespace

std::array<WaveMipMap, BandLimitedWave::NumWaveforms> BandLimitedWave::s_waveforms = {  };
std::atomic<bool> BandLimitedWave::s_wavesGenerated{false};
QString BandLimitedWave::s_wavetableDir = "";


QDataStream& operator<< ( QDataStream &out, WaveMipMap &waveMipMap )
{
	for( int tbl = 0; tbl <= MAXTBL; tbl++ )
	{
		for( int i = 0; i < TLENS[tbl]; i++ )
		{
			out << waveMipMap.sampleAt( tbl, i );
		}
	}
    return out;
}

QDataStream& operator>> ( QDataStream &in, WaveMipMap &waveMipMap )
{
	for( int tbl = 0; tbl <= MAXTBL; tbl++ )
	{
		for( int i = 0; i < TLENS[tbl]; i++ )
		{
			sample_t sample;
			in >> sample;
			waveMipMap.setSampleAt( tbl, i, sample );
		}
	}
    return in;
}


void BandLimitedWave::generateWaves()
{
	using namespace std::numbers;
	// Fast lock-free check when already initialized
	if (s_wavesGenerated.load(std::memory_order_acquire)) { return; }

	std::lock_guard<std::mutex> lock(s_bandLimitedWaveMutex);
	if (s_wavesGenerated.load(std::memory_order_relaxed)) { return; }


	// set wavetable directory
	s_wavetableDir = "data:wavetables/";

// set wavetable files
	QFile saw_file( s_wavetableDir + "saw.bin" );
	QFile sqr_file( s_wavetableDir + "sqr.bin" );
	QFile tri_file( s_wavetableDir + "tri.bin" );
	QFile moog_file( s_wavetableDir + "moog.bin" );

// saw wave - BLSaw
// check for file and use it if exists
	if( saw_file.exists() )
	{
		loadWaveMipMapFast(saw_file, s_waveforms[static_cast<std::size_t>(BandLimitedWave::Waveform::BLSaw)]);
	}
	else
	{
		for (int i = 0; i <= MAXTBL; i++)
		{
			const int len = TLENS[i];
			//const double om = 1.0 / len;
			double max = 0.0;

			for( int ph = 0; ph < len; ph++ )
			{
				int harm = 1;
				double s = 0.0f;
				double hlen;
				do
				{
					hlen = static_cast<double>( len ) / static_cast<double>( harm );
					const double amp = -1.0 / static_cast<double>( harm );
					//const double a2 = std::cos(om * harm * 2 * pi_v<float>);
					s += amp * /*a2 **/ std::sin(static_cast<double>(ph * harm) / static_cast<double>(len) * 2 * pi_v<float>);
					harm++;
				} while( hlen > 2.0 );
				s_waveforms[static_cast<std::size_t>(BandLimitedWave::Waveform::BLSaw)].setSampleAt( i, ph, s );
				max = std::max(max, std::abs(s));
			}
			// normalize
			for( int ph = 0; ph < len; ph++ )
			{
				sample_t s = s_waveforms[static_cast<std::size_t>(BandLimitedWave::Waveform::BLSaw)].sampleAt( i, ph ) / max;
				s_waveforms[static_cast<std::size_t>(BandLimitedWave::Waveform::BLSaw)].setSampleAt( i, ph, s );
			}
		}
	}

// square wave - BLSquare
// check for file and use it if exists
	if( sqr_file.exists() )
	{
		loadWaveMipMapFast(sqr_file, s_waveforms[static_cast<std::size_t>(BandLimitedWave::Waveform::BLSquare)]);
	}
	else
	{
		for (int i = 0; i <= MAXTBL; i++)
		{
			const int len = TLENS[i];
			//const double om = 1.0 / len;
			double max = 0.0;

			for( int ph = 0; ph < len; ph++ )
			{
				int harm = 1;
				double s = 0.0f;
				double hlen;
				do
				{
					hlen = static_cast<double>( len ) / static_cast<double>( harm );
					const double amp = 1.0 / static_cast<double>( harm );
					//const double a2 = std::cos(om * harm * 2 * pi_v<float>);
					s += amp * /*a2 **/ std::sin(static_cast<double>(ph * harm) / static_cast<double>(len) * 2 * pi_v<float>);
					harm += 2;
				} while( hlen > 2.0 );
				s_waveforms[static_cast<std::size_t>(BandLimitedWave::Waveform::BLSquare)].setSampleAt( i, ph, s );
				max = std::max(max, std::abs(s));
			}
			// normalize
			for( int ph = 0; ph < len; ph++ )
			{
				sample_t s = s_waveforms[static_cast<std::size_t>(BandLimitedWave::Waveform::BLSquare)].sampleAt( i, ph ) / max;
				s_waveforms[static_cast<std::size_t>(BandLimitedWave::Waveform::BLSquare)].setSampleAt( i, ph, s );
			}
		}
	}

// triangle wave - BLTriangle
	if( tri_file.exists() )
	{
		loadWaveMipMapFast(tri_file, s_waveforms[static_cast<std::size_t>(BandLimitedWave::Waveform::BLTriangle)]);
	}
	else
	{
		for (int i = 0; i <= MAXTBL; i++)
		{
			const int len = TLENS[i];
			//const double om = 1.0 / len;
			double max = 0.0;

			for( int ph = 0; ph < len; ph++ )
			{
				int harm = 1;
				double s = 0.0f;
				double hlen;
				do
				{
					hlen = static_cast<double>( len ) / static_cast<double>( harm );
					const double amp = 1.0 / static_cast<double>( harm * harm );
					//const double a2 = std::cos(om * harm * 2 * pi_v<float>);
					s += amp * /*a2 **/ std::sin((static_cast<double>(ph * harm) / static_cast<double>(len) +
							((harm + 1) % 4 == 0 ? 0.5 : 0.0)) * 2 * pi_v<float>);
					harm += 2;
				} while( hlen > 2.0 );
				s_waveforms[static_cast<std::size_t>(BandLimitedWave::Waveform::BLTriangle)].setSampleAt( i, ph, s );
				max = std::max(max, std::abs(s));
			}
			// normalize
			for( int ph = 0; ph < len; ph++ )
			{
				sample_t s = s_waveforms[static_cast<std::size_t>(BandLimitedWave::Waveform::BLTriangle)].sampleAt( i, ph ) / max;
				s_waveforms[static_cast<std::size_t>(BandLimitedWave::Waveform::BLTriangle)].setSampleAt( i, ph, s );
			}
		}
	}

// moog saw wave - BLMoog
// basically, just add in triangle + 270-phase saw
	if( moog_file.exists() )
	{
		loadWaveMipMapFast(moog_file, s_waveforms[static_cast<std::size_t>(BandLimitedWave::Waveform::BLMoog)]);
	}
	else
	{
		for (int i = 0; i <= MAXTBL; i++)
		{
			const int len = TLENS[i];

			for( int ph = 0; ph < len; ph++ )
			{
				const int sawph = ( ph + static_cast<int>( len * 0.75 ) ) % len;
				const sample_t saw = s_waveforms[static_cast<std::size_t>(BandLimitedWave::Waveform::BLSaw)].sampleAt( i, sawph );
				const sample_t tri = s_waveforms[static_cast<std::size_t>(BandLimitedWave::Waveform::BLTriangle)].sampleAt( i, ph );
				s_waveforms[static_cast<std::size_t>(BandLimitedWave::Waveform::BLMoog)].setSampleAt( i, ph, ( saw + tri ) * 0.5f );
			}
		}
	}

// set the generated flag so we don't load/generate them again needlessly
	s_wavesGenerated.store(true, std::memory_order_release);


// generate files, serialize mipmaps as QDataStreams and save them on disk
//
// normally these are now provided with LMMS as pre-generated so we don't have to do this,
// but I'm leaving the code here in case it's needed in the future
// (maybe we add more waveforms or change the generation code or mipmap format, etc.)

/*

// if you want to generate the files, you need to set the filenames and paths here -
// can't use the usual wavetable directory here as it can require permissions on
// some systems...

QFile sawfile( "path-to-wavetables/saw.bin" );
QFile sqrfile( "path-to-wavetables/sqr.bin" );
QFile trifile( "path-to-wavetables/tri.bin" );
QFile moogfile( "path-to-wavetables/moog.bin" );

sawfile.open( QIODevice::WriteOnly );
QDataStream sawout( &sawfile );
sawout << s_waveforms[static_cast<std::size_t>(BandLimitedWave::Waveform::BLSaw)];
sawfile.close();

sqrfile.open( QIODevice::WriteOnly );
QDataStream sqrout( &sqrfile );
sqrout << s_waveforms[static_cast<std::size_t>(BandLimitedWave::Waveform::BLSquare)];
sqrfile.close();

trifile.open( QIODevice::WriteOnly );
QDataStream triout( &trifile );
triout << s_waveforms[static_cast<std::size_t>(BandLimitedWave::Waveform::BLTriangle)];
trifile.close();

moogfile.open( QIODevice::WriteOnly );
QDataStream moogout( &moogfile );
moogout << s_waveforms[static_cast<std::size_t>(BandLimitedWave::Waveform::BLMoog)];
moogfile.close();

*/

}

} // namespace lmms
