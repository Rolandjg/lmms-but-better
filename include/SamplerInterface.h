/*
 * SamplerInterface.h - lets an instrument use a sampler instrument as a building block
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

#ifndef LMMS_SAMPLER_INTERFACE_H
#define LMMS_SAMPLER_INTERFACE_H

#include <memory>

#include "lmms_export.h"

namespace lmms
{

class BoolModel;
class FloatModel;
class IntModel;
class Sample;
class SampleBuffer;

//! Implemented by samplers that can play inside another instrument, which instantiates them with its own
//! track and forwards notes to them (Gopher has an AudioFileProcessor for every sample).
//! The implementing Instrument also has the signals sampleUpdated() and slicesChanged(). The latter is emitted
//! when sliceCount() may have changed.
class LMMS_EXPORT SamplerInterface
{
public:
	virtual ~SamplerInterface();

	//! Embed the sampler: @p key plays the sample unchanged, instead of the base note of the track, and is the key
	//! of the first slice. An embedded sampler leaves the settings of the track alone and keeps the
	//! name of its sample in displayName().
	virtual void setRootKey(int key) = 0;

	//! The loaded audio, null if there is none
	virtual std::shared_ptr<const SampleBuffer> sourceBuffer() const = 0;
	//! Let go of the audio, but keep the settings
	virtual void unload() = 0;
	//! What is played: the source with stretching, start and end points etc. applied
	virtual const Sample& sample() const = 0;
	//! Number of slices on the keys from the root key up, 0 when not slicing
	virtual int sliceCount() const = 0;

	//! Position in sample() of the note rendered last, and a counter that increases when a note makes sound
	virtual int playFrame() const = 0;
	virtual unsigned playTick() const = 0;

	virtual FloatModel& ampModel() = 0;       //!< percent
	virtual FloatModel& transposeModel() = 0; //!< semitones
	virtual FloatModel& tuneModel() = 0;      //!< cents
	virtual BoolModel& oneShotModel() = 0;
};

} // namespace lmms

#endif // LMMS_SAMPLER_INTERFACE_H
