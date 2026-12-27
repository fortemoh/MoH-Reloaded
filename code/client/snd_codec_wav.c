/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.
Copyright (C) 2005 Stuart Dalton (badcdev@gmail.com)

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

#include "client.h"
#include "snd_codec.h"
#include <limits.h>
#include <stdint.h>

/*
=================
FGetLittleLong
=================
*/
static qboolean FGetLittleLong( fileHandle_t f, int *out ) {
	int		v = 0;

	if( FS_Read( &v, sizeof(v), f ) != sizeof(v) )
		return qfalse;

	*out = LittleLong( v );
	return qtrue;
}

/*
=================
FGetLittleShort
=================
*/
static qboolean FGetLittleShort( fileHandle_t f, int *out ) {
	unsigned short	v = 0;

	if( FS_Read( &v, sizeof(v), f ) != sizeof(v) )
		return qfalse;

	*out = (unsigned short)LittleShort( (short)v );
	return qtrue;
}

/*
=================
S_ReadChunkInfo
=================
*/
static int S_ReadChunkInfo(fileHandle_t f, char *name)
{
	int len, r;

	name[4] = 0;

	r = FS_Read(name, 4, f);
	if(r != 4)
		return -1;

	if( !FGetLittleLong(f, &len) )
		return -1;
	if( len < 0 ) {
		Com_Printf( S_COLOR_YELLOW "WARNING: Negative chunk length\n" );
		return -1;
	}

	return len;
}

/*
=================
S_FindRIFFChunk

Returns the length of the data in the chunk, or -1 if not found
=================
*/
static int S_FindRIFFChunk( fileHandle_t f, char *chunk ) {
	char	name[5];
	int		len;

	while( ( len = S_ReadChunkInfo(f, name) ) >= 0 )
	{
		// If this is the right chunk, return
		if( !Q_strncmp( name, chunk, 4 ) )
			return len;

		if( len > INT_MAX - 1 )
			return -1;

		len = ( len + 1 ) & ~1;

		// Not the right chunk - skip it
		if( FS_Seek( f, len, FS_SEEK_CUR ) < 0 )
			return -1;
	}

	return -1;
}

/*
=================
S_ByteSwapRawSamples
=================
*/
static void S_ByteSwapRawSamples( int samples, int width, int s_channels, const byte *data ) {
	int		i;

	if ( width != 2 || samples <= 0 ) {
		return;
	}
	if ( LittleShort( 256 ) == 256 ) {
		return;
	}

	if ( s_channels == 2 ) {
		if ( samples > INT_MAX / 2 ) {
			return;
		}
		samples <<= 1;
	}
	for ( i = 0 ; i < samples ; i++ ) {
		((short *)data)[i] = LittleShort( ((short *)data)[i] );
	}
}

/*
=================
S_ReadRIFFHeader
=================
*/
static qboolean S_ReadRIFFHeader(fileHandle_t file, int fileLen, snd_info_t *info)
{
	char dump[16];
	int wav_format, channels, rate, avgbytes, bytealign, bits;
	int fmtlen = 0;
	int dataPos;
	int64_t samples;

	memset( info, 0, sizeof(*info) );

	// read and validate the RIFF/WAVE header
	if( FS_Read(dump, 12, file) != 12 || Q_strncmp(dump, "RIFF", 4) || Q_strncmp(dump + 8, "WAVE", 4) )
	{
		return qfalse;
	}

	// Scan for the format chunk
	if((fmtlen = S_FindRIFFChunk(file, "fmt ")) < 16)
	{
		Com_Printf( S_COLOR_RED "ERROR: Couldn't find \"fmt\" chunk\n");
		return qfalse;
	}

	// Save the parameters
	if( !FGetLittleShort(file, &wav_format)
		|| !FGetLittleShort(file, &channels)
		|| !FGetLittleLong(file, &rate)
		|| !FGetLittleLong(file, &avgbytes)
		|| !FGetLittleShort(file, &bytealign)
		|| !FGetLittleShort(file, &bits) )
	{
		return qfalse;
	}

	if( (wav_format != 1 && wav_format != 17) || (channels != 1 && channels != 2) || rate <= 0 || rate > 768000 )
	{
		return qfalse;
	}

	if( wav_format == 1 )
	{
		if( bits != 8 && bits != 16 )
			return qfalse;
		info->dataalign = 1;
	}
	else
	{
		if( bits != 4 || bytealign < 4 * channels || (bytealign % (4 * channels)) != 0 )
			return qfalse;
		info->dataalign = (bytealign / channels - 4) / 4 * 8 + 1;
		if( info->dataalign <= 1 )
			return qfalse;
	}

	info->channels = channels;
	info->rate = rate;
	info->width = bits / 8.0f;
	info->dataofs = 0;

	// Skip the rest of the format chunk if required (chunks are 2-byte aligned)
	if( fmtlen > INT_MAX - 1 )
		return qfalse;
	fmtlen = (fmtlen + 1) & ~1;
	if( fmtlen > 16 )
	{
		if( FS_Seek( file, fmtlen - 16, FS_SEEK_CUR ) < 0 )
			return qfalse;
	}

	// Scan for the data chunk
	if( (info->size = S_FindRIFFChunk(file, "data")) <= 0)
	{
		Com_Printf( S_COLOR_RED "ERROR: Couldn't find \"data\" chunk\n");
		return qfalse;
	}

	// Clamp to remaining file length so a truncated header cannot force huge allocations
	dataPos = FS_FTell( file );
	if( fileLen >= 0 && dataPos >= 0 )
	{
		int remaining = fileLen - dataPos;
		if( remaining <= 0 )
			return qfalse;
		if( info->size > remaining )
			info->size = remaining;
	}

	if( wav_format == 1 )
	{
		int frameBytes = (bits / 8) * channels;
		samples = info->size / frameBytes;
	}
	else
	{
		samples = ((int64_t)info->size * 2) / channels;
	}
	if( samples <= 0 || samples > INT_MAX )
		return qfalse;
	info->samples = (int)samples;

	return qtrue;
}

// WAV codec
snd_codec_t wav_codec =
{
	"wav",
	S_WAV_CodecLoad,
	S_WAV_CodecOpenStream,
	S_WAV_CodecReadStream,
	S_WAV_CodecCloseStream,
	NULL
};

/*
=================
S_WAV_CodecLoad
=================
*/
void *S_WAV_CodecLoad(const char *filename, snd_info_t *info)
{
	fileHandle_t file;
	void *buffer;
	int fileLen, got;

	if(!filename || !info)
	{
		return NULL;
	}

	// Try to open the file
	fileLen = FS_FOpenFileRead(filename, &file, qtrue, qtrue);
	if(!file)
	{
		return NULL;
	}

	// Read the RIFF header
	if(!S_ReadRIFFHeader(file, fileLen, info))
	{
		FS_FCloseFile(file);
		Com_Printf( S_COLOR_RED "ERROR: Incorrect/unsupported format in \"%s\"\n",
				filename);
		return NULL;
	}

	// Allocate some memory
	buffer = Hunk_AllocateTempMemory(info->size);
	if(!buffer)
	{
		FS_FCloseFile(file);
		Com_Printf( S_COLOR_RED "ERROR: Out of memory reading \"%s\"\n",
				filename);
		return NULL;
	}

	// Read, byteswap
	got = FS_Read(buffer, info->size, file);
	if( got <= 0 )
	{
		Hunk_FreeTempMemory(buffer);
		FS_FCloseFile(file);
		return NULL;
	}
	if( got < info->size )
	{
		info->size = got;
		info->samples = info->width >= 1.0f ? (int)(got / ((int)info->width * info->channels))
		                                    : (int)(((int64_t)got * 2) / info->channels);
	}
	S_ByteSwapRawSamples(info->samples, (int)info->width, info->channels, (byte *)buffer);

	// Close and return
	FS_FCloseFile(file);
	return buffer;
}

/*
=================
S_WAV_CodecOpenStream
=================
*/
snd_stream_t *S_WAV_CodecOpenStream(const char *filename)
{
	snd_stream_t *rv;

	// Open
	rv = S_CodecUtilOpen(filename, &wav_codec);
	if(!rv)
		return NULL;

	// Read the RIFF header
	if(!S_ReadRIFFHeader(rv->file, rv->length, &rv->info))
	{
		S_CodecUtilClose(&rv);
		return NULL;
	}

	return rv;
}

/*
=================
S_WAV_CodecCloseStream
=================
*/
void S_WAV_CodecCloseStream(snd_stream_t *stream)
{
	S_CodecUtilClose(&stream);
}

/*
=================
S_WAV_CodecReadStream
=================
*/
int S_WAV_CodecReadStream(snd_stream_t *stream, int bytes, void *buffer)
{
	int remaining;
	int samples;

	if(!stream || !buffer || bytes <= 0 || stream->info.channels <= 0 || stream->info.width <= 0.0f)
		return 0;
	remaining = stream->info.size - stream->pos;
	if(remaining <= 0)
		return 0;
	if(bytes > remaining)
		bytes = remaining;
	bytes = FS_Read(buffer, bytes, stream->file);
	if(bytes <= 0)
		return 0;
	stream->pos += bytes;
	if(stream->info.width >= 1.0f)
	{
		samples = bytes / ((int)stream->info.width * stream->info.channels);
		S_ByteSwapRawSamples(samples, (int)stream->info.width, stream->info.channels, buffer);
	}
	return bytes;
}
