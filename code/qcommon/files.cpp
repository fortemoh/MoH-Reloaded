/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.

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
/*****************************************************************************
 * name:		files.c
 *
 * desc:		handle based filesystem for Quake III Arena 
 *
 * $Archive: /MissionPack/code/qcommon/files.c $
 *
 *****************************************************************************/


#include "q_shared.h"
#include "qcommon.h"
#include "unzip.h"
#include "script_fs_policy.h"
#include <errno.h>
#include <limits.h>

#ifdef _WIN32
#   ifndef WIN32_LEAN_AND_MEAN
#       define WIN32_LEAN_AND_MEAN
#   endif
#   ifndef NOMINMAX
#       define NOMINMAX
#   endif
#   include <windows.h>
#   include <direct.h>
#   include <fcntl.h>
#   include <io.h>
#else
#   include <sys/types.h>
#   include <sys/stat.h>
#   include <dirent.h>
#   include <fcntl.h>
#   include <unistd.h>
#   ifndef O_CLOEXEC
#       define O_CLOEXEC 0
#   endif
#endif

/*
=============================================================================

QUAKE3 FILESYSTEM

All of Quake's data access is through a hierarchical file system, but the contents of 
the file system can be transparently merged from several sources.

A "qpath" is a reference to game file data.  MAX_ZPATH is 256 characters, which must include
a terminating zero. "..", "\\", and ":" are explicitly illegal in qpaths to prevent any
references outside the quake directory system.

The "base path" is the path to the directory holding all the game directories and usually
the executable.  It defaults to ".", but can be overridden with a "+set fs_basepath c:\quake3"
command line to allow code debugging in a different directory.  Basepath cannot
be modified at all after startup.  Any files that are created (demos, screenshots,
etc) will be created relative to the base path, so base path should usually be writable.

The "home path" is the path used for all write access. On win32 systems we have "base path"
== "home path", but on *nix systems the base installation is usually readonly, and
"home path" points to ~/.q3a or similar

The user can also install custom mods and content in "home path", so it should be searched
along with "home path" and "cd path" for game content.


The "base game" is the directory under the paths where data comes from by default, and
can be either "baseq3" or "demoq3".

The "current game" may be the same as the base game, or it may be the name of another
directory under the paths that should be searched for files before looking in the base game.
This is the basis for addons.

Clients automatically set the game directory after receiving a gamestate from a server,
so only servers need to worry about +set fs_game.

No other directories outside of the base game and current game will ever be referenced by
filesystem functions.

To save disk space and speed loading, directory trees can be collapsed into zip files.
The files use a ".pk3" extension to prevent users from unzipping them accidentally, but
otherwise the are simply normal uncompressed zip files.  A game directory can have multiple
zip files of the form "pak0.pk3", "pak1.pk3", etc.  Zip files are searched in decending order
from the highest number to the lowest, and will always take precedence over the filesystem.
This allows a pk3 distributed as a patch to override all existing data.

Because we will have updated executables freely available online, there is no point to
trying to restrict demo / oem versions of the game with code changes.  Demo / oem versions
should be exactly the same executables as release versions, but with different data that
automatically restricts where game media can come from to prevent add-ons from working.

File search order: when FS_FOpenFileRead gets called it will go through the fs_searchpaths
structure and stop on the first successful hit. fs_searchpaths is built with successive
calls to FS_AddGameDirectory

Additionally, we search in several subdirectories:
current game is the current mode
base game is a variable to allow mods based on other mods
(such as baseq3 + missionpack content combination in a mod for instance)
BASEGAME is the hardcoded base game ("baseq3")

e.g. the qpath "sound/newstuff/test.wav" would be searched for in the following places:

home path + current game's zip files
home path + current game's directory
base path + current game's zip files
base path + current game's directory
cd path + current game's zip files
cd path + current game's directory

home path + base game's zip file
home path + base game's directory
base path + base game's zip file
base path + base game's directory
cd path + base game's zip file
cd path + base game's directory

home path + BASEGAME's zip file
home path + BASEGAME's directory
base path + BASEGAME's zip file
base path + BASEGAME's directory
cd path + BASEGAME's zip file
cd path + BASEGAME's directory

server download, to be written to home path + current game's directory


The filesystem can be safely shutdown and reinitialized with different
basedir / cddir / game combinations, but all other subsystems that rely on it
(sound, video) must also be forced to restart.

Because the same files are loaded by both the clip model (CM_) and renderer (TR_)
subsystems, a simple single-file caching scheme is used.  The CM_ subsystems will
load the file with a request to cache.  Only one file will be kept cached at a time,
so any models that are going to be referenced by both subsystems should alternate
between the CM_ load function and the ref load function.

TODO: A qpath that starts with a leading slash will always refer to the base game, even if another
game is currently active.  This allows character models, skins, and sounds to be downloaded
to a common directory no matter which game is active.

How to prevent downloading zip files?
Pass pk3 file names in systeminfo, and download before FS_Restart()?

Aborting a download disconnects the client from the server.

How to mark files as downloadable?  Commercial add-ons won't be downloadable.

Non-commercial downloads will want to download the entire zip file.
the game would have to be reset to actually read the zip in

Auto-update information

Path separators

Casing

  separate server gamedir and client gamedir, so if the user starts
  a local game after having connected to a network game, it won't stick
  with the network game.

  allow menu options for game selection?

Read / write config to floppy option.

Different version coexistance?

When building a pak file, make sure a q3config.cfg isn't present in it,
or configs will never get loaded from disk!

  todo:

  downloading (outside fs?)
  game directory passing and restarting

=============================================================================

*/

// every time a new demo pk3 file is built, this checksum must be updated.
// the easiest way to get it is to just run the game and see what it spits out
#ifndef STANDALONE
#define	DEMO_PAK0_CHECKSUM	2985612116u
static const unsigned pak_checksums[] = {
	301277748u,
	450555014u,
	3689002325u,
	755737592u,
	1893706666u,
	2666463710u
	//3864678703,
	//908855077u,
	//977125798u
};
#endif

// if this is defined, the executable positively won't work with any paks other
// than the demo pak, even if productid is present.  This is only used for our
// last demo release to prevent the mac and linux users from using the demo
// executable with the production windows pak before the mac/linux products
// hit the shelves a little later
// NOW defined in build files
//#define PRE_RELEASE_TADEMO

#define MAX_ZPATH			256
#define	MAX_SEARCH_PATHS	4096
#define MAX_FILEHASH_SIZE	1024

typedef struct fileInPack_s {
	char					*name;		// name of the file
    unsigned long			pos;		// file info position in zip
    unsigned long			len;		// uncompress file size
	struct	fileInPack_s*	next;		// next file in the hash
} fileInPack_t;

typedef struct {
	char			pakPathname[MAX_OSPATH];	// c:\quake3\baseq3
	char			pakFilename[MAX_OSPATH];	// c:\quake3\baseq3\pak0.pk3
	char			pakBasename[MAX_OSPATH];	// pak0
	char			pakGamename[MAX_OSPATH];	// baseq3
	unzFile			handle;						// handle to zip file
	unsigned int	checksum;					// regular checksum
	int				pure_checksum;				// checksum for pure
	int				numfiles;					// number of files in pk3
	int				referenced;					// referenced file flags
	int				hashSize;					// hash table size (power of 2)
	fileInPack_t*	*hashTable;					// hash table
	fileInPack_t*	buildBuffer;				// buffer with the filenames etc.
} pack_t;

typedef struct {
    char		path[MAX_OSPATH];		// c:\quake3
    char		fullpath[MAX_OSPATH];		// c:\quake3\baseq3
	char		gamedir[MAX_OSPATH];	// baseq3
	int			caseSensitive;			// 0 = case-insensitive FS (cached at mount)
} directory_t;

typedef struct searchpath_s {
	struct searchpath_s *next;

	pack_t		*pack;		// only one of pack / dir will be non NULL
	directory_t	*dir;
} searchpath_t;

static	char		fs_gamedir[MAX_OSPATH];	// this will be a single file name with no separators
cvar_t				*fs_debug;
static	cvar_t		*fs_homeconfigpath;
static	cvar_t		*fs_homedatapath;
static	cvar_t		*fs_homestatepath;

static	cvar_t		*fs_apppath;
static	cvar_t		*fs_steampath;
static	cvar_t		*fs_gogpath;
static	cvar_t		*fs_microsoftstorepath;

static	cvar_t		*fs_basepath;
static	cvar_t		*fs_basegame;
static	searchpath_t	*fs_searchpaths;
static	int			fs_readCount;			// total bytes read
static	int			fs_loadCount;			// total files read
static	int			fs_loadStack;			// total files in memory
static	int			fs_packFiles = 0;		// total number of files in packs

static cvar_t *fs_pathVars[16];

static int fs_checksumFeed;

static cvar_t* fs_gamedirvar;
static cvar_t* fs_restrict;
static cvar_t* fs_filedir;
cvar_t* fs_mapdir;

typedef union qfile_gus {
	FILE*		o;
	unzFile		z;
} qfile_gut;

typedef struct qfile_us {
	qfile_gut	file;
	qboolean	unique;
} qfile_ut;

typedef struct {
	qfile_ut	handleFiles;
	qboolean	handleSync;
	qboolean	readError;
	int			baseOffset;
	int			fileSize;
	int			zipFilePos;
	int			zipFileLen;
	qboolean	zipFile;
	const byte	*memData;
	long		memLen;
	long		memPos;
	char		name[MAX_ZPATH];
} fileHandleData_t;

typedef struct {
	char			qpath[MAX_ZPATH];
	unsigned int	pakChecksum;
	unsigned long	pakPos;
	long			len;
	byte			*data;
	int				refCount;
} fsBspCache_t;

static fsBspCache_t fs_bspCache;

static void FS_ClearBspCache( void ) {
	if ( fs_bspCache.data && fs_bspCache.refCount == 0 ) {
		free( fs_bspCache.data );
		Com_Memset( &fs_bspCache, 0, sizeof( fs_bspCache ) );
	}
}

static fileHandleData_t	fsh[MAX_FILE_HANDLES];

void FS_ReleaseBspCache( qboolean forceCloseHandles ) {
	if ( forceCloseHandles ) {
		int i;
		for ( i = 1; i < MAX_FILE_HANDLES; i++ ) {
			if ( fsh[i].memData ) {
				Com_Memset( &fsh[i], 0, sizeof( fsh[i] ) );
			}
		}
		fs_bspCache.refCount = 0;
	}
	FS_ClearBspCache();
}

// TTimo - https://zerowing.idsoftware.com/bugzilla/show_bug.cgi?id=540
// whether we did a reorder on the current search path when joining the server
static qboolean fs_reordered;

// never load anything from pk3 files that are not present at the server when pure
static int			fs_numServerPaks = 0;
static unsigned int	fs_serverPaks[MAX_SEARCH_PATHS];				// checksums
static char			*fs_serverPakNames[MAX_SEARCH_PATHS];			// pk3 names

// only used for autodownload, to make sure the client has at least
// all the pk3 files that are referenced at the server side
static int			fs_numServerReferencedPaks;
static unsigned int	fs_serverReferencedPaks[MAX_SEARCH_PATHS];			// checksums
static char			*fs_serverReferencedPakNames[MAX_SEARCH_PATHS];		// pk3 names

// last valid game folder used
char lastValidBase[MAX_OSPATH];
char lastValidComBaseGame[MAX_OSPATH];
char lastValidFsBaseGame[MAX_OSPATH];
char lastValidGame[MAX_OSPATH];

static const char* fs_originalPaks_main[] =
{
	"Pak0.pk3",
	"Pak1.pk3",
	"Pak2.pk3",
	"Pak3.pk3",
	"Pak4.pk3",
	"Pak5.pk3",
	"Pak6.pk3"
};

static const char* fs_originalPaks_mainta[] =
{
	"pak1.pk3",
	"pak2.pk3",
	"pak3.pk3",
	"pak4.pk3",
	"pak5.pk3"
};

static const char* fs_originalPaks_maintt[] =
{
	"pak1.pk3",
	"pak2.pk3",
	"pak3.pk3",
	"pak4.pk3"
};

#ifdef FS_MISSING
FILE*		missingFiles = NULL;
#endif

/* C99 defines __func__ */
#if __STDC_VERSION__ < 199901L
#  if __GNUC__ >= 2 || _MSC_VER >= 1300
#    define __func__ __FUNCTION__
#  else
#    define __func__ "(unknown)"
#  endif
#endif

/*
==============
FS_Initialized
==============
*/

qboolean FS_Initialized( void ) {
	return (fs_searchpaths != NULL);
}

/*
=================
FS_PakIsPure
=================
*/
qboolean FS_PakIsPure( pack_t *pack ) {
	int i;

	if ( fs_numServerPaks ) {
		for ( i = 0 ; i < fs_numServerPaks ; i++ ) {
			// FIXME: also use hashed file names
			// NOTE TTimo: a pk3 with same checksum but different name would be validated too
            //   I don't see this as allowing for any exploit, it would only happen if the client does manips of its file names 'not a bug'
			if ( pack->checksum == fs_serverPaks[i] ) {
				return qtrue;		// on the aproved list
			}
		}
		return qfalse;	// not on the pure server pak list
	}
	return qtrue;
}


/*
=================
FS_LoadStack
return load stack
=================
*/
int FS_LoadStack( void )
{
	return fs_loadStack;
}

/*
================
return a hash value for the filename
================
*/
static long FS_HashFileName( const char *fname, int hashSize ) {
	int		i;
	long	hash;
	char	letter;

	hash = 0;
	i = 0;
	while (fname[i] != '\0') {
		letter = tolower(fname[i]);
		if (letter =='.') break;				// don't include extension
		if (letter =='\\') letter = '/';		// damn path names
		if (letter == PATH_SEP) letter = '/';		// damn path names
		hash+=(long)(letter)*(i+119);
		i++;
	}
	hash = (hash ^ (hash >> 10) ^ (hash >> 20));
	hash &= (hashSize-1);
	return hash;
}

static fileHandle_t FS_TryHandleForFile( void ) {
	int i;

	for ( i = 1 ; i < MAX_FILE_HANDLES ; i++ ) {
		if ( fsh[i].handleFiles.file.o == NULL && fsh[i].memData == NULL ) {
			return i;
		}
	}
	return 0;
}

static fileHandle_t	FS_HandleForFile(void) {
	fileHandle_t f = FS_TryHandleForFile();

	if ( !f ) {
		Com_Error( ERR_DROP, "FS_HandleForFile: none free" );
	}
	return f;
}

static FILE	*FS_FileForHandle( fileHandle_t f ) {
	if ( f < 1 || f >= MAX_FILE_HANDLES ) {
		Com_Error( ERR_DROP, "FS_FileForHandle: out of range" );
	}
	if (fsh[f].zipFile == qtrue) {
		Com_Error( ERR_DROP, "FS_FileForHandle: can't get FILE on zip file" );
	}
	if ( ! fsh[f].handleFiles.file.o ) {
		Com_Error( ERR_DROP, "FS_FileForHandle: NULL" );
	}
	
	return fsh[f].handleFiles.file.o;
}

void	FS_ForceFlush( fileHandle_t f ) {
	FILE *file;

	file = FS_FileForHandle(f);
	setvbuf( file, NULL, _IONBF, 0 );
}

/*
================
FS_fplength
================
*/

long FS_fplength(FILE *h)
{
	long		pos;
	long		end;

	pos = ftell(h);
	fseek(h, 0, SEEK_END);
	end = ftell(h);
	fseek(h, pos, SEEK_SET);

	return end;
}

/*
================
FS_filelength

If this is called on a non-unique FILE (from a pak file),
it will return the size of the pak file, not the expected
size of the file.
================
*/
long FS_filelength(fileHandle_t f)
{
	FILE	*h;

	if ( f > 0 && f < MAX_FILE_HANDLES && fsh[f].memData ) {
		return fsh[f].memLen;
	}

	h = FS_FileForHandle(f);
	
	if(h == NULL)
		return -1;
	else
		return FS_fplength(h);
}

/*
====================
FS_ReplaceSeparators

Fix things up differently for win/unix/mac
====================
*/
static void FS_ReplaceSeparators( char *path ) {
	char	*s;
	qboolean lastCharWasSep = qfalse;

	for ( s = path ; *s ; s++ ) {
		if ( *s == '/' || *s == '\\' ) {
			if ( !lastCharWasSep ) {
				*s = PATH_SEP;
				lastCharWasSep = qtrue;
			} else {
				memmove (s, s + 1, strlen (s));
			}
		} else {
			lastCharWasSep = qfalse;
		}
	}
}

/*
====================
check_filecase
====================
*/
static int check_filecase( char *Path ) {
    int retval;

#ifdef _WIN32
    retval = 0;
#else
	char *ptr;
	char *filename;
	const char *basedir;
    DIR* dir;

    retval = 0;
    ptr = strrchr(Path, '/');
    filename = Path;

    if (ptr) {
        filename = ptr + 1;
    }

    basedir = ".";
    if (ptr)
    {
        basedir = Path;
        *ptr = 0;
    }

#ifdef _PC_CASE_SENSITIVE
    // Added in the Metal port
    //  On a case-insensitive volume access() already ignores case, so a name it can't find
    //  exists in no other case: skip the directory scan (it cost every file read from a pk3,
    //  which misses the directory search paths first)
    if (pathconf(basedir, _PC_CASE_SENSITIVE) == 0) {
        if (ptr) {
            *ptr = '/';
        }
        return 0;
    }
#endif

    dir = opendir(basedir);
    if (dir)
    {
        dirent* ent;

        for (ent = readdir(dir); ent && !retval; ent = readdir(dir)) {
            if (!Q_stricmp(ent->d_name, filename)) {
                strcpy(filename, ent->d_name);
                retval = 1;
            }
        }

        closedir(dir);
    }

    if (ptr) {
        *ptr = '/';
    }
#endif
    return retval;
}

/*
===================
FS_CorrectCase
===================
*/
void FS_CorrectCase( char *path ) {
	int		getOut;
	char	*ptr;
	char	*cuts[MAX_OSPATH];
	int		numCuts, low, high, mid;
	qboolean	missing;

	if( !access( path, 0 ) ) {
		return;
	}

	getOut = 0;

	if( *path == '/' ) {
		ptr = path + 1;
	} else {
		ptr = path;
	}

	// Added in the Metal port
	//  The walk below changes nothing while access() finds the prefix, and a prefix it can't find makes every
	//  longer one fail too: find the first such prefix by bisection (~4 access() calls instead of one per
	//  component from the root, for every file that misses a directory search path), then walk from there
	//  (that prefix known to be missing)
	numCuts = 0;
	for( char *cut = strchr( ptr, '/' ); cut && numCuts < MAX_OSPATH; cut = strchr( cut + 1, '/' ) ) {
		cuts[numCuts++] = cut;
	}
	// the prefix ending at cuts[i] for i < numCuts, the whole path (known to fail) for i == numCuts
	low = 0;
	high = numCuts;
	while( low < high ) {
		mid = ( low + high ) / 2;
		*cuts[mid] = 0;
		if( access( path, 0 ) ) {
			high = mid;
		} else {
			low = mid + 1;
		}
		*cuts[mid] = '/';
	}
	if( low > 0 ) {
		ptr = cuts[low - 1] + 1;
	}
	missing = qtrue;

	do
	{
		ptr = strchr( ptr, '/' );

		if( ptr ) {
			*ptr = 0;
		}

		if( missing || access(path, 0) ) {
			getOut = !check_filecase( path );
		}
		missing = qfalse;

		if( !ptr ) {
			break;
		}

		*ptr++ = '/';

	} while( !getOut );
}

static char *FS_BuildOSPathRaw( const char *base, const char *game, const char *qpath ) {
	char	temp[MAX_OSPATH];
	static char ospath[2][MAX_OSPATH];
	static int toggle;

	toggle ^= 1;

	if( !game || !game[ 0 ] ) {
		game = fs_gamedir;
	}

	Com_sprintf( temp, sizeof( temp ), "/%s/%s", game, qpath );
	FS_ReplaceSeparators( temp );
	Com_sprintf( ospath[toggle], sizeof( ospath[0] ), "%s%s", base, temp );

	return ospath[ toggle ];
}

static int FS_DirIsCaseSensitive( const char *fullpath, const char *basepath ) {
#ifdef _WIN32
	(void)fullpath;
	(void)basepath;
	return 0;
#elif defined(_PC_CASE_SENSITIVE)
	long cs = pathconf( fullpath, _PC_CASE_SENSITIVE );
	if ( cs < 0 && basepath && basepath[0] ) {
		cs = pathconf( basepath, _PC_CASE_SENSITIVE );
	}
	return ( cs == 0 ) ? 0 : 1;
#else
	(void)fullpath;
	(void)basepath;
	return 1;
#endif
}

/*
===================
FS_BuildOSPath

Qpath may have either forward or backwards slashes
===================
*/
char *FS_BuildOSPath( const char *base, const char *game, const char *qpath ) {
	char	temp[MAX_OSPATH];
	static char ospath[2][MAX_OSPATH];
	static int toggle;

	toggle ^= 1;		// flip-flop to allow two returns without clash

	if( !game || !game[ 0 ] ) {
		game = fs_gamedir;
	}

	Com_sprintf( temp, sizeof( temp ), "/%s/%s", game, qpath );
	FS_ReplaceSeparators( temp );
	Com_sprintf( ospath[toggle], sizeof( ospath[0] ), "%s%s", base, temp );
	FS_CorrectCase( ospath[ toggle ] );

	return ospath[ toggle ];
}

/*
===================
FS_BaseDir_BuildOSPath

Qpath may have either forward or backwards slashes
===================
*/
char *FS_BaseDir_BuildOSPath( const char *base, const char *qpath ) {
	char *ospath = FS_BuildOSPath(base, qpath, "");
	size_t len = strlen(ospath);
	if (len > 0) {
		ospath[len - 1] = '\0';
	}

	return ospath;
}

// Added: the files compiled in, a list ending with a NULL name
static const builtinFile_t *fs_builtinFiles;

void FS_SetBuiltinFiles( const builtinFile_t *files ) {
	fs_builtinFiles = files;
}

// Added: the one compiled in of a name
static const builtinFile_t *FS_BuiltinFile( const char *qpath ) {
	const builtinFile_t *f;

	for ( f = fs_builtinFiles; f && f->name; f++ ) {
		if ( !FS_FilenameCompare( f->name, qpath ) ) {
			return f;
		}
	}
	return NULL;
}

/*
============
FS_CreatePath

Creates any directories needed to store the given filename
============
*/
qboolean FS_CreatePath (const char *OSPath) {
	char	*ofs;
	char	path[MAX_OSPATH];
	
	if (!OSPath || !*OSPath) {
		return qfalse;
	}

	// make absolutely sure that it can't back up the path
	// FIXME: is c: allowed???
	if ( strstr( OSPath, ".." ) || strstr( OSPath, "::" ) ) {
		Com_Printf( "WARNING: refusing to create relative path \"%s\"\n", OSPath );
		return qtrue;
	}

	Q_strncpyz( path, OSPath, sizeof( path ) );
	FS_ReplaceSeparators( path );

	// Skip creation of the root directory as it will always be there
	ofs = strchr( path, PATH_SEP );
	if ( ofs != NULL ) {
		ofs++;
	}

	for (; ofs != NULL && *ofs ; ofs++) {
		if (*ofs == PATH_SEP) {
			// create the directory
			*ofs = 0;
			if (!Sys_Mkdir (path)) {
				Com_Error( ERR_FATAL, "FS_CreatePath: failed to create path \"%s\"",
					path );
			}
			*ofs = PATH_SEP;
		}
	}

	return qfalse;
}

/*
=================
FS_CheckFilenameIsMutable

ERR_FATAL if trying to maniuplate a file with the platform library, QVM, or pk3 extension
=================
 */
static void FS_CheckFilenameIsMutable( const char *filename,
		const char *function )
{
	// Check if the filename ends with the library, QVM, or pk3 extension
	if( Sys_DllExtension( filename )
		|| COM_CompareExtension( filename, ".qvm" )
		|| COM_CompareExtension( filename, ".pk3" ) )
	{
		Com_Error( ERR_FATAL, "%s: Not allowed to manipulate '%s' due "
			"to %s extension", function, filename, COM_GetExtension( filename ) );
	}
}

/*
===========
FS_Remove

===========
*/
void FS_Remove( const char *osPath ) {
	FS_CheckFilenameIsMutable( osPath, __func__ );

	remove( osPath );
}

/*
===========
FS_Remove_HomeData

===========
*/
void FS_Remove_HomeData( const char *homePath ) {
	FS_CheckFilenameIsMutable( homePath, __func__ );

	remove( FS_BuildOSPath( fs_homedatapath->string,
			fs_gamedir, homePath ) );
}

typedef enum {
	FS_SCRIPT_OK       = 0,
	FS_SCRIPT_NOTFOUND = 1,
	FS_SCRIPT_ERROR    = 2,
	FS_SCRIPT_POLICY   = 3,
	FS_SCRIPT_EXISTS   = 4
} fsScriptStatus_t;

static int FS_CloseFile( fileHandle_t f );

static int FS_ScriptRefused( const char *op, const char *path, int code ) {
	Com_Printf( S_COLOR_YELLOW "WARNING: script %s refused for \"%s\"\n", op, path ? path : "" );
	return code;
}

static qboolean FS_ScriptIsProtectedFile( const char *normalizedQpath ) {
	const char *banFile;
	char        normBan[MAX_QPATH];

	if ( ScriptFS_IsBlockedFile( normalizedQpath ) ) {
		return qtrue;
	}
	if ( !FS_FilenameCompare( normalizedQpath, "serverbans.dat" ) ) {
		return qtrue;
	}
	banFile = Cvar_VariableString( "sv_banFile" );
	if ( banFile && banFile[0] ) {
		while ( *banFile == '/' || *banFile == '\\' ) {
			banFile++;
		}
		while ( banFile[0] == '.' && ( banFile[1] == '/' || banFile[1] == '\\' ) ) {
			banFile += 2;
		}
		if ( banFile[0] ) {
			if ( !FS_FilenameCompare( normalizedQpath, banFile ) ) {
				return qtrue;
			}
			if ( ScriptFS_NormalizePath( banFile, fs_gamedir, qfalse, qfalse, qfalse, normBan, sizeof( normBan ) )
				&& !FS_FilenameCompare( normalizedQpath, normBan ) ) {
				return qtrue;
			}
			if ( ScriptFS_NormalizePath( banFile, fs_gamedir, qtrue, qfalse, qfalse, normBan, sizeof( normBan ) )
				&& !FS_FilenameCompare( normalizedQpath, normBan ) ) {
				return qtrue;
			}
		}
	}
	return qfalse;
}

static qboolean FS_ScriptNormalizeHomePath(
	const char *rawPath,
	qboolean    stripGamedir,
	qboolean    isDir,
	char       *outQpath,
	size_t      outSize
) {
	if ( !fs_searchpaths || !fs_homedatapath || !fs_homedatapath->string[0] ) {
		return qfalse;
	}
	if ( !ScriptFS_NormalizePath( rawPath, fs_gamedir, stripGamedir, qfalse, isDir, outQpath, outSize ) ) {
		return qfalse;
	}
	return ( isDir ? ScriptFS_IsBlockedDir( outQpath ) : FS_ScriptIsProtectedFile( outQpath ) ) ? qfalse : qtrue;
}

static void FS_ScriptBindFileHandle( fileHandle_t f, FILE *fp, const char *qpath ) {
	Com_Memset( &fsh[f], 0, sizeof( fsh[f] ) );
	fsh[f].zipFile            = qfalse;
	fsh[f].handleSync         = qfalse;
	fsh[f].handleFiles.file.o = fp;
	Q_strncpyz( fsh[f].name, qpath, sizeof( fsh[f].name ) );
}

static qboolean FS_ScriptParseMode( const char *mode, char *outMode, size_t outSize, qboolean *isReadOnly, qboolean *needsCreate ) {
	qboolean    hasPlus = qfalse, hasBT = qfalse;
	const char *p;

	if ( !mode || ( mode[0] != 'r' && mode[0] != 'w' && mode[0] != 'a' ) || !outMode || outSize < 4 ) {
		return qfalse;
	}
	for ( p = mode + 1; *p; p++ ) {
		if ( *p == '+' && !hasPlus ) {
			hasPlus = qtrue;
		} else if ( ( *p == 'b' || *p == 't' ) && !hasBT ) {
			hasBT = qtrue;
		} else {
			return qfalse;
		}
	}

	*isReadOnly  = ( mode[0] == 'r' && !hasPlus ) ? qtrue : qfalse;
	*needsCreate = ( mode[0] != 'r' ) ? qtrue : qfalse;
	Q_strncpyz( outMode, mode, outSize );
	return qtrue;
}

#ifndef _WIN32

static qboolean FS_ScriptIsSymlinkAt( int dirFd, const char *name ) {
	struct stat st;
	return ( fstatat( dirFd, name, &st, AT_SYMLINK_NOFOLLOW ) == 0 && S_ISLNK( st.st_mode ) ) ? qtrue : qfalse;
}

static qboolean FS_ScriptFindCaseMatchAt( int dirFd, const char *name, char *matched, size_t matchedSize ) {
	int            scanFd;
	DIR           *dir;
	struct dirent *ent;

	scanFd = dup( dirFd );
	if ( scanFd < 0 ) {
		return qfalse;
	}
	dir = fdopendir( scanFd );
	if ( !dir ) {
		close( scanFd );
		return qfalse;
	}
	rewinddir( dir );
	while ( ( ent = readdir( dir ) ) != NULL ) {
		if ( !Q_stricmp( ent->d_name, name ) ) {
			Q_strncpyz( matched, ent->d_name, matchedSize );
			closedir( dir );
			return qtrue;
		}
	}
	closedir( dir );
	return qfalse;
}

static fsScriptStatus_t FS_ScriptTryEnterDirAt( int *dirFd, const char *name ) {
	int nextFd = openat( *dirFd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC );
	if ( nextFd >= 0 ) {
		close( *dirFd );
		*dirFd = nextFd;
		return FS_SCRIPT_OK;
	}
	if ( errno == ELOOP || FS_ScriptIsSymlinkAt( *dirFd, name ) ) {
		return FS_SCRIPT_POLICY;
	}
	return ( errno == ENOENT ) ? FS_SCRIPT_NOTFOUND : FS_SCRIPT_ERROR;
}

static fsScriptStatus_t FS_ScriptEnterDirAt( int *dirFd, const char *seg, qboolean createIfMissing ) {
	char             matched[MAX_QPATH];
	fsScriptStatus_t st;

	st = FS_ScriptTryEnterDirAt( dirFd, seg );
	if ( st != FS_SCRIPT_NOTFOUND ) {
		return st;
	}

	if ( FS_ScriptFindCaseMatchAt( *dirFd, seg, matched, sizeof( matched ) ) ) {
		st = FS_ScriptTryEnterDirAt( dirFd, matched );
		return ( st == FS_SCRIPT_NOTFOUND ) ? FS_SCRIPT_ERROR : st;
	}

	if ( !createIfMissing ) {
		return FS_SCRIPT_NOTFOUND;
	}
	if ( mkdirat( *dirFd, seg, 0750 ) != 0 && errno != EEXIST ) {
		return FS_SCRIPT_ERROR;
	}
	st = FS_ScriptTryEnterDirAt( dirFd, seg );
	return ( st == FS_SCRIPT_NOTFOUND ) ? FS_SCRIPT_ERROR : st;
}

// Walks base -> gamedir -> parent directories of qpath using O_NOFOLLOW | O_DIRECTORY.
// When outLeaf is NULL, also enters the final component of qpath as a directory.
static fsScriptStatus_t FS_ScriptWalkDirPosix(
	const char *base,
	const char *gamedir,
	const char *qpath,
	qboolean    createIfMissing,
	int        *outDirFd,
	char       *outLeaf,
	size_t      outLeafSize
) {
	int              fd;
	fsScriptStatus_t st;
	const char      *p;

	if ( !base || !base[0] || !gamedir || !gamedir[0] ) {
		return FS_SCRIPT_ERROR;
	}

	fd = open( base, O_RDONLY | O_DIRECTORY | O_CLOEXEC );
	if ( fd < 0 && errno == ENOENT && createIfMissing && Sys_Mkdir( base ) ) {
		fd = open( base, O_RDONLY | O_DIRECTORY | O_CLOEXEC );
	}
	if ( fd < 0 ) {
		return ( errno == ENOENT ) ? FS_SCRIPT_NOTFOUND : FS_SCRIPT_ERROR;
	}

	st = FS_ScriptEnterDirAt( &fd, gamedir, createIfMissing );
	if ( st != FS_SCRIPT_OK ) {
		close( fd );
		return st;
	}

	p = qpath ? qpath : "";
	while ( *p ) {
		const char *slash = strchr( p, '/' );
		char        seg[MAX_QPATH];
		size_t      segLen;

		if ( !slash && outLeaf ) {
			if ( strlen( p ) >= outLeafSize ) {
				close( fd );
				return FS_SCRIPT_ERROR;
			}
			Q_strncpyz( outLeaf, p, outLeafSize );
			*outDirFd = fd;
			return FS_SCRIPT_OK;
		}

		segLen = slash ? (size_t)( slash - p ) : strlen( p );
		if ( segLen == 0 || segLen >= sizeof( seg ) ) {
			close( fd );
			return FS_SCRIPT_ERROR;
		}
		memcpy( seg, p, segLen );
		seg[segLen] = '\0';

		st = FS_ScriptEnterDirAt( &fd, seg, createIfMissing );
		if ( st != FS_SCRIPT_OK ) {
			close( fd );
			return st;
		}
		if ( !slash ) {
			break;
		}
		p = slash + 1;
	}

	if ( outLeaf && outLeafSize > 0 ) {
		outLeaf[0] = '\0';
	}
	*outDirFd = fd;
	return FS_SCRIPT_OK;
}

static fsScriptStatus_t FS_ScriptResolveLeafAt(
	int          parentFd,
	const char  *leaf,
	char        *resolved,
	size_t       resolvedSize,
	struct stat *outSt,
	qboolean    *outExists
) {
	if ( fstatat( parentFd, leaf, outSt, AT_SYMLINK_NOFOLLOW ) == 0 ) {
		if ( S_ISLNK( outSt->st_mode ) ) {
			return FS_SCRIPT_POLICY;
		}
		Q_strncpyz( resolved, leaf, resolvedSize );
		*outExists = qtrue;
		return FS_SCRIPT_OK;
	}
	if ( errno != ENOENT ) {
		return FS_SCRIPT_ERROR;
	}

	if ( FS_ScriptFindCaseMatchAt( parentFd, leaf, resolved, resolvedSize ) ) {
		if ( fstatat( parentFd, resolved, outSt, AT_SYMLINK_NOFOLLOW ) != 0 ) {
			if ( errno == ENOENT ) {
				Q_strncpyz( resolved, leaf, resolvedSize );
				*outExists = qfalse;
				return FS_SCRIPT_OK;
			}
			return FS_SCRIPT_ERROR;
		}
		if ( S_ISLNK( outSt->st_mode ) ) {
			return FS_SCRIPT_POLICY;
		}
		*outExists = qtrue;
		return FS_SCRIPT_OK;
	}

	Q_strncpyz( resolved, leaf, resolvedSize );
	*outExists = qfalse;
	return FS_SCRIPT_OK;
}

static fsScriptStatus_t FS_ScriptOpenFileNoFollow(
	const char *base,
	const char *gamedir,
	const char *qpath,
	const char *safeMode,
	qboolean    createParents,
	qboolean    excl,
	FILE      **outFile,
	long       *outLen
) {
	int              parentFd = -1;
	int              fd;
	char             leaf[MAX_QPATH];
	char             targetLeaf[MAX_QPATH];
	char             fdopenMode[8];
	size_t           mi = 0;
	struct stat      st;
	qboolean         exists = qfalse;
	qboolean         hasPlus = ( strchr( safeMode, '+' ) != NULL ) ? qtrue : qfalse;
	qboolean         needsCreate = ( safeMode[0] != 'r' || excl ) ? qtrue : qfalse;
	int              oflags = O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK;
	fsScriptStatus_t status;

	status = FS_ScriptWalkDirPosix( base, gamedir, qpath, createParents, &parentFd, leaf, sizeof( leaf ) );
	if ( status != FS_SCRIPT_OK ) {
		return status;
	}

	status = FS_ScriptResolveLeafAt( parentFd, leaf, targetLeaf, sizeof( targetLeaf ), &st, &exists );
	if ( status != FS_SCRIPT_OK ) {
		close( parentFd );
		return status;
	}
	if ( exists && !S_ISREG( st.st_mode ) ) {
		close( parentFd );
		return FS_SCRIPT_ERROR;
	}
	if ( !exists && !needsCreate ) {
		close( parentFd );
		return FS_SCRIPT_NOTFOUND;
	}

	if ( safeMode[0] == 'r' ) {
		oflags |= hasPlus ? O_RDWR : O_RDONLY;
	} else if ( safeMode[0] == 'w' ) {
		oflags |= ( hasPlus ? O_RDWR : O_WRONLY ) | O_CREAT | ( excl ? O_EXCL : O_TRUNC );
	} else {
		oflags |= ( hasPlus ? O_RDWR : O_WRONLY ) | O_CREAT | O_APPEND;
	}

	fd = openat( parentFd, targetLeaf, oflags, 0666 );
	close( parentFd );
	if ( fd < 0 ) {
		if ( errno == ELOOP ) {
			return FS_SCRIPT_POLICY;
		}
		if ( errno == EEXIST ) {
			return FS_SCRIPT_EXISTS;
		}
		if ( errno == ENOENT ) {
			return FS_SCRIPT_NOTFOUND;
		}
		return FS_SCRIPT_ERROR;
	}

	if ( fstat( fd, &st ) != 0 || !S_ISREG( st.st_mode ) ) {
		close( fd );
		return FS_SCRIPT_ERROR;
	}
	if ( oflags & O_NONBLOCK ) {
		int fl = fcntl( fd, F_GETFL );
		if ( fl >= 0 ) {
			fcntl( fd, F_SETFL, fl & ~O_NONBLOCK );
		}
	}
	if ( safeMode[0] == 'a' && lseek( fd, 0, SEEK_END ) == (off_t)-1 ) {
		close( fd );
		return FS_SCRIPT_ERROR;
	}
	if ( outLen ) {
		if ( st.st_size < 0 || st.st_size > LONG_MAX ) {
			close( fd );
			return FS_SCRIPT_ERROR;
		}
		*outLen = (long)st.st_size;
	}
	if ( !outFile ) {
		close( fd );
		return FS_SCRIPT_OK;
	}

	// Strip Windows-only 't' mode flag for POSIX fdopen portability.
	for ( const char *p = safeMode; *p && mi + 1 < sizeof( fdopenMode ); p++ ) {
		if ( *p != 't' ) {
			fdopenMode[mi++] = *p;
		}
	}
	fdopenMode[mi] = '\0';

	*outFile = fdopen( fd, fdopenMode );
	if ( !*outFile ) {
		close( fd );
		return FS_SCRIPT_ERROR;
	}
	return FS_SCRIPT_OK;
}

static fsScriptStatus_t FS_ScriptResolveHomeLeafPosix(
	const char *qpath,
	qboolean    createParents,
	qboolean    requireRegular,
	qboolean    requireExists,
	int        *outParentFd,
	char       *outLeaf,
	size_t      outLeafSize
) {
	int              parentFd = -1;
	char             leaf[MAX_QPATH];
	struct stat      st;
	qboolean         exists = qfalse;
	fsScriptStatus_t status;

	status = FS_ScriptWalkDirPosix( fs_homedatapath->string, fs_gamedir, qpath, createParents, &parentFd, leaf, sizeof( leaf ) );
	if ( status != FS_SCRIPT_OK ) {
		return status;
	}

	status = FS_ScriptResolveLeafAt( parentFd, leaf, outLeaf, outLeafSize, &st, &exists );
	if ( status == FS_SCRIPT_OK && exists && requireRegular && !S_ISREG( st.st_mode ) ) {
		status = FS_SCRIPT_POLICY;
	} else if ( status == FS_SCRIPT_OK && requireExists && !exists ) {
		status = FS_SCRIPT_NOTFOUND;
	}
	if ( status != FS_SCRIPT_OK ) {
		close( parentFd );
		return status;
	}

	*outParentFd = parentFd;
	return FS_SCRIPT_OK;
}

#else

static qboolean FS_ScriptWinPathWithin( const char *rootPath, const char *candPath ) {
	size_t rootLen = strlen( rootPath );

	while ( rootLen > 0 && ( rootPath[rootLen - 1] == '\\' || rootPath[rootLen - 1] == '/' ) ) {
		rootLen--;
	}
	if ( rootLen == 0 || Q_stricmpn( candPath, rootPath, (int)rootLen ) != 0 ) {
		return qfalse;
	}
	return ( candPath[rootLen] == '\\' || candPath[rootLen] == '/' || candPath[rootLen] == '\0' ) ? qtrue : qfalse;
}

static fsScriptStatus_t FS_ScriptWinCheckSegment(
	char       *cur,
	size_t      curSize,
	const char *seg,
	size_t      segLen,
	qboolean    mustBeDir,
	qboolean    createIfMissing,
	DWORD      *outAttrs
) {
	size_t curLen = strlen( cur );
	DWORD  attrs;

	if ( curLen + 1 + segLen >= curSize ) {
		return FS_SCRIPT_ERROR;
	}
	if ( curLen == 0 || cur[curLen - 1] != PATH_SEP ) {
		cur[curLen++] = PATH_SEP;
	}
	memcpy( cur + curLen, seg, segLen );
	cur[curLen + segLen] = '\0';

	attrs = GetFileAttributesA( cur );
	if ( outAttrs ) {
		*outAttrs = attrs;
	}
	if ( attrs != INVALID_FILE_ATTRIBUTES ) {
		if ( attrs & FILE_ATTRIBUTE_REPARSE_POINT ) {
			return FS_SCRIPT_POLICY;
		}
		if ( mustBeDir && !( attrs & FILE_ATTRIBUTE_DIRECTORY ) ) {
			return FS_SCRIPT_ERROR;
		}
		return FS_SCRIPT_OK;
	}

	if ( !mustBeDir ) {
		return FS_SCRIPT_OK;
	}
	if ( !createIfMissing ) {
		return FS_SCRIPT_NOTFOUND;
	}
	if ( !Sys_Mkdir( cur ) ) {
		return FS_SCRIPT_ERROR;
	}
	attrs = GetFileAttributesA( cur );
	if ( outAttrs ) {
		*outAttrs = attrs;
	}
	if ( attrs == INVALID_FILE_ATTRIBUTES ) {
		return FS_SCRIPT_ERROR;
	}
	if ( attrs & FILE_ATTRIBUTE_REPARSE_POINT ) {
		return FS_SCRIPT_POLICY;
	}
	return ( attrs & FILE_ATTRIBUTE_DIRECTORY ) ? FS_SCRIPT_OK : FS_SCRIPT_ERROR;
}

static fsScriptStatus_t FS_ScriptWinBuildCheckedPath(
	const char *base,
	const char *gamedir,
	const char *qpath,
	qboolean    createParents,
	qboolean    leafMustBeDir,
	char       *outOspath,
	size_t      outSize,
	char       *outRootDir,
	size_t      outRootDirSize,
	DWORD      *outLeafAttrs
) {
	char             cur[MAX_OSPATH];
	fsScriptStatus_t status;
	const char      *p;

	if ( !base || !base[0] || !gamedir || !gamedir[0] || strlen( base ) >= sizeof( cur ) ) {
		return FS_SCRIPT_ERROR;
	}

	Q_strncpyz( cur, base, sizeof( cur ) );
	FS_ReplaceSeparators( cur );
	{
		size_t n = strlen( cur );
		while ( n > 1 && cur[n - 1] == PATH_SEP && cur[n - 2] != ':' ) {
			cur[--n] = '\0';
		}
	}

	if ( createParents && GetFileAttributesA( cur ) == INVALID_FILE_ATTRIBUTES ) {
		Sys_Mkdir( cur );
	}

	p = qpath ? qpath : "";
	status = FS_ScriptWinCheckSegment(
		cur, sizeof( cur ), gamedir, strlen( gamedir ), qtrue, createParents, *p ? NULL : outLeafAttrs
	);
	if ( status != FS_SCRIPT_OK ) {
		return status;
	}
	if ( outRootDir ) {
		Q_strncpyz( outRootDir, cur, outRootDirSize );
	}

	while ( *p ) {
		const char *slash = strchr( p, '/' );
		size_t      segLen = slash ? (size_t)( slash - p ) : strlen( p );
		qboolean    isIntermediate = slash ? qtrue : qfalse;

		status = FS_ScriptWinCheckSegment(
			cur,
			sizeof( cur ),
			p,
			segLen,
			( isIntermediate || leafMustBeDir ) ? qtrue : qfalse,
			isIntermediate ? createParents : qfalse,
			isIntermediate ? NULL : outLeafAttrs
		);
		if ( status != FS_SCRIPT_OK ) {
			return status;
		}
		if ( !slash ) {
			break;
		}
		p = slash + 1;
	}

	if ( strlen( cur ) >= outSize ) {
		return FS_SCRIPT_ERROR;
	}
	Q_strncpyz( outOspath, cur, outSize );
	return FS_SCRIPT_OK;
}

static qboolean FS_ScriptWinVerifyHandleWithin( HANDLE hFile, const char *rootDir ) {
	HANDLE                     hRoot;
	BY_HANDLE_FILE_INFORMATION rootInfo;
	char                       rootFinal[MAX_OSPATH * 2];
	char                       fileFinal[MAX_OSPATH * 2];
	DWORD                      rootLen, fileLen;

	hRoot = CreateFileA(
		rootDir,
		FILE_READ_ATTRIBUTES,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		NULL,
		OPEN_EXISTING,
		FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
		NULL
	);
	if ( hRoot == INVALID_HANDLE_VALUE ) {
		return qfalse;
	}
	if ( !GetFileInformationByHandle( hRoot, &rootInfo )
		|| ( rootInfo.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT )
		|| !( rootInfo.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ) ) {
		CloseHandle( hRoot );
		return qfalse;
	}
	rootLen = GetFinalPathNameByHandleA( hRoot, rootFinal, (DWORD)sizeof( rootFinal ), FILE_NAME_NORMALIZED );
	CloseHandle( hRoot );
	if ( rootLen == 0 || rootLen >= sizeof( rootFinal ) ) {
		return qfalse;
	}

	fileLen = GetFinalPathNameByHandleA( hFile, fileFinal, (DWORD)sizeof( fileFinal ), FILE_NAME_NORMALIZED );
	if ( fileLen == 0 || fileLen >= sizeof( fileFinal ) ) {
		return qfalse;
	}

	return FS_ScriptWinPathWithin( rootFinal, fileFinal );
}

static fsScriptStatus_t FS_ScriptOpenFileNoFollowWin(
	const char *base,
	const char *gamedir,
	const char *qpath,
	const char *safeMode,
	qboolean    createParents,
	qboolean    excl,
	FILE      **outFile,
	long       *outLen,
	char       *outOspath,
	size_t      outOspathSize
) {
	char                       ospath[MAX_OSPATH];
	char                       rootDir[MAX_OSPATH];
	DWORD                      attrs = INVALID_FILE_ATTRIBUTES;
	DWORD                      accessFlags;
	DWORD                      disp;
	HANDLE                     hFile;
	BY_HANDLE_FILE_INFORMATION info;
	LARGE_INTEGER              fileSize;
	qboolean                   hasPlus = ( strchr( safeMode, '+' ) != NULL ) ? qtrue : qfalse;
	qboolean                   isBinary = ( strchr( safeMode, 'b' ) != NULL ) ? qtrue : qfalse;
	qboolean                   needsCreate = ( safeMode[0] != 'r' || excl ) ? qtrue : qfalse;
	int                        crtFlags;
	int                        crtFd;
	fsScriptStatus_t           status;

	status = FS_ScriptWinBuildCheckedPath(
		base, gamedir, qpath, createParents, qfalse, ospath, sizeof( ospath ), rootDir, sizeof( rootDir ), &attrs
	);
	if ( status != FS_SCRIPT_OK ) {
		return status;
	}

	if ( attrs != INVALID_FILE_ATTRIBUTES ) {
		if ( attrs & FILE_ATTRIBUTE_REPARSE_POINT ) {
			return FS_SCRIPT_POLICY;
		}
		if ( attrs & FILE_ATTRIBUTE_DIRECTORY ) {
			return FS_SCRIPT_ERROR;
		}
	} else if ( !needsCreate ) {
		return FS_SCRIPT_NOTFOUND;
	}

	if ( safeMode[0] == 'r' ) {
		accessFlags = hasPlus ? ( GENERIC_READ | GENERIC_WRITE ) : GENERIC_READ;
		disp        = OPEN_EXISTING;
		crtFlags    = ( hasPlus ? _O_RDWR : _O_RDONLY ) | ( isBinary ? _O_BINARY : _O_TEXT );
	} else if ( safeMode[0] == 'w' ) {
		accessFlags = ( hasPlus ? ( GENERIC_READ | GENERIC_WRITE ) : GENERIC_WRITE ) | FILE_READ_ATTRIBUTES;
		disp        = excl ? CREATE_NEW : OPEN_ALWAYS;
		crtFlags    = ( hasPlus ? _O_RDWR : _O_WRONLY ) | ( isBinary ? _O_BINARY : _O_TEXT );
	} else {
		accessFlags = ( hasPlus ? ( GENERIC_READ | GENERIC_WRITE ) : GENERIC_WRITE ) | FILE_READ_ATTRIBUTES;
		disp        = OPEN_ALWAYS;
		crtFlags    = ( hasPlus ? _O_RDWR : _O_WRONLY ) | _O_APPEND | ( isBinary ? _O_BINARY : _O_TEXT );
	}

	hFile = CreateFileA(
		ospath,
		accessFlags,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		NULL,
		disp,
		FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
		NULL
	);
	if ( hFile == INVALID_HANDLE_VALUE ) {
		DWORD err = GetLastError();
		if ( err == ERROR_FILE_EXISTS || err == ERROR_ALREADY_EXISTS ) {
			return FS_SCRIPT_EXISTS;
		}
		if ( err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND ) {
			return FS_SCRIPT_NOTFOUND;
		}
		return FS_SCRIPT_ERROR;
	}

	if ( !GetFileInformationByHandle( hFile, &info ) ) {
		CloseHandle( hFile );
		return FS_SCRIPT_ERROR;
	}
	if ( info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT ) {
		CloseHandle( hFile );
		return FS_SCRIPT_POLICY;
	}
	if ( info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ) {
		CloseHandle( hFile );
		return FS_SCRIPT_ERROR;
	}
	if ( !FS_ScriptWinVerifyHandleWithin( hFile, rootDir ) ) {
		CloseHandle( hFile );
		return FS_SCRIPT_POLICY;
	}

	if ( safeMode[0] == 'w' && !excl ) {
		if ( !SetEndOfFile( hFile ) ) {
			CloseHandle( hFile );
			return FS_SCRIPT_ERROR;
		}
	} else if ( safeMode[0] == 'a' ) {
		LARGE_INTEGER zero;
		zero.QuadPart = 0;
		if ( !SetFilePointerEx( hFile, zero, NULL, FILE_END ) ) {
			CloseHandle( hFile );
			return FS_SCRIPT_ERROR;
		}
	}

	if ( outLen ) {
		if ( !GetFileSizeEx( hFile, &fileSize ) || fileSize.QuadPart < 0 || fileSize.QuadPart > LONG_MAX ) {
			CloseHandle( hFile );
			return FS_SCRIPT_ERROR;
		}
		*outLen = (long)fileSize.QuadPart;
	}

	if ( !outFile ) {
		CloseHandle( hFile );
		if ( outOspath && outOspathSize > 0 ) {
			Q_strncpyz( outOspath, ospath, outOspathSize );
		}
		return FS_SCRIPT_OK;
	}

	crtFd = _open_osfhandle( (intptr_t)hFile, crtFlags );
	if ( crtFd == -1 ) {
		CloseHandle( hFile );
		return FS_SCRIPT_ERROR;
	}
	*outFile = _fdopen( crtFd, safeMode );
	if ( !*outFile ) {
		_close( crtFd );
		return FS_SCRIPT_ERROR;
	}
	if ( outOspath && outOspathSize > 0 ) {
		Q_strncpyz( outOspath, ospath, outOspathSize );
	}
	return FS_SCRIPT_OK;
}

static fsScriptStatus_t FS_ScriptOpenFileNoFollow(
	const char *base,
	const char *gamedir,
	const char *qpath,
	const char *safeMode,
	qboolean    createParents,
	qboolean    excl,
	FILE      **outFile,
	long       *outLen
) {
	return FS_ScriptOpenFileNoFollowWin(
		base, gamedir, qpath, safeMode, createParents, excl, outFile, outLen, NULL, 0
	);
}

static fsScriptStatus_t FS_ScriptResolveHomeLeafWin(
	const char *qpath,
	qboolean    createParents,
	qboolean    requireRegular,
	qboolean    requireExists,
	char       *outOspath,
	size_t      outOspathSize
) {
	DWORD            attrs = INVALID_FILE_ATTRIBUTES;
	fsScriptStatus_t status;

	status = FS_ScriptWinBuildCheckedPath(
		fs_homedatapath->string, fs_gamedir, qpath, createParents, qfalse, outOspath, outOspathSize, NULL, 0, &attrs
	);
	if ( status != FS_SCRIPT_OK ) {
		return status;
	}

	if ( attrs == INVALID_FILE_ATTRIBUTES ) {
		return requireExists ? FS_SCRIPT_NOTFOUND : FS_SCRIPT_OK;
	}
	if ( ( attrs & FILE_ATTRIBUTE_REPARSE_POINT ) || ( requireRegular && ( attrs & FILE_ATTRIBUTE_DIRECTORY ) ) ) {
		return FS_SCRIPT_POLICY;
	}
	return FS_SCRIPT_OK;
}

#endif

// Resolves a normalized, policy-checked script read across all search paths (PK3s and loose dirs)
// without fatal/drop errors and with physical no-follow containment on every directory root.
static fsScriptStatus_t FS_ScriptOpenReadHandle(
	const char   *qpath,
	const char   *safeMode,
	fileHandle_t *outHandle,
	long         *outLen
) {
	searchpath_t *search;

	if ( outHandle ) {
		*outHandle = 0;
	}
	if ( outLen ) {
		*outLen = 0;
	}

	for ( search = fs_searchpaths; search; search = search->next ) {
		if ( search->pack ) {
			pack_t       *pak = search->pack;
			long          hash;
			fileInPack_t *pakFile;

			if ( !FS_PakIsPure( pak ) ) {
				continue;
			}
			hash = FS_HashFileName( qpath, pak->hashSize );
			for ( pakFile = pak->hashTable[hash]; pakFile != NULL; pakFile = pakFile->next ) {
				if ( !FS_FilenameCompare( pakFile->name, qpath ) ) {
					if ( pakFile->len > (unsigned long)INT_MAX || pakFile->pos > (unsigned long)INT_MAX ) {
						return FS_SCRIPT_ERROR;
					}
					if ( !outHandle ) {
						if ( outLen ) {
							*outLen = (long)pakFile->len;
						}
						return FS_SCRIPT_OK;
					}

					fileHandle_t f = FS_TryHandleForFile();
					if ( !f ) {
						Com_Printf( S_COLOR_YELLOW "WARNING: script file open failed: no free file handles\n" );
						return FS_SCRIPT_ERROR;
					}

					unzFile z = unzOpen( pak->pakFilename );
					if ( !z ) {
						return FS_SCRIPT_ERROR;
					}
					if ( unzSetOffset( z, pakFile->pos ) != UNZ_OK || unzOpenCurrentFile( z ) != UNZ_OK ) {
						unzClose( z );
						return FS_SCRIPT_ERROR;
					}

					Com_Memset( &fsh[f], 0, sizeof( fsh[f] ) );
					fsh[f].handleFiles.file.z = z;
					fsh[f].handleFiles.unique = qtrue;
					fsh[f].zipFile            = qtrue;
					fsh[f].zipFilePos         = (int)pakFile->pos;
					fsh[f].zipFileLen         = (int)pakFile->len;
					Q_strncpyz( fsh[f].name, qpath, sizeof( fsh[f].name ) );

					*outHandle = f;
					if ( outLen ) {
						*outLen = (long)pakFile->len;
					}
					return FS_SCRIPT_OK;
				}
			}
		} else if ( search->dir ) {
			FILE            *fp = NULL;
			long             fileLen = 0;
			fsScriptStatus_t st = FS_ScriptOpenFileNoFollow(
				search->dir->path,
				search->dir->gamedir,
				qpath,
				safeMode,
				qfalse,
				qfalse,
				outHandle ? &fp : NULL,
				&fileLen
			);

			if ( st == FS_SCRIPT_POLICY ) {
				return FS_SCRIPT_POLICY;
			}
			if ( st == FS_SCRIPT_OK ) {
				if ( !outHandle ) {
					if ( outLen ) {
						*outLen = fileLen;
					}
					return FS_SCRIPT_OK;
				}

				fileHandle_t f = FS_TryHandleForFile();
				if ( !f ) {
					fclose( fp );
					Com_Printf( S_COLOR_YELLOW "WARNING: script file open failed: no free file handles\n" );
					return FS_SCRIPT_ERROR;
				}

				FS_ScriptBindFileHandle( f, fp, qpath );
				*outHandle = f;
				if ( outLen ) {
					*outLen = fileLen;
				}
				return FS_SCRIPT_OK;
			}
		}
	}

	return FS_SCRIPT_NOTFOUND;
}

/*
===========
FS_ScriptOpen

Sandboxed file open for map scripts.
Returns > 0 on success, 0 if an allowed file could not be opened, or -1 on policy violation.
===========
*/
fileHandle_t FS_ScriptOpen( const char *path, const char *mode, qboolean stripGamedir ) {
	char             qpath[MAX_QPATH];
	char             safeMode[8];
	qboolean         isReadOnly  = qfalse;
	qboolean         needsCreate = qfalse;
	fileHandle_t     f = 0;
	FILE            *fp = NULL;
	fsScriptStatus_t st;

	if ( !fs_searchpaths ) {
		return -1;
	}

	if ( !FS_ScriptParseMode( mode, safeMode, sizeof( safeMode ), &isReadOnly, &needsCreate ) ) {
		Com_Printf( S_COLOR_YELLOW "WARNING: script file open refused (invalid mode \"%s\")\n", mode ? mode : "" );
		return -1;
	}

	if ( !ScriptFS_NormalizePath( path, fs_gamedir, stripGamedir, qfalse, qfalse, qpath, sizeof( qpath ) )
		|| FS_ScriptIsProtectedFile( qpath ) ) {
		return FS_ScriptRefused( isReadOnly ? "file read" : "file write", path, -1 );
	}

	if ( isReadOnly ) {
		st = FS_ScriptOpenReadHandle( qpath, safeMode, &f, NULL );
		if ( st == FS_SCRIPT_POLICY ) {
			return FS_ScriptRefused( "file read", path, -1 );
		}
		return ( st == FS_SCRIPT_OK ) ? f : 0;
	}

	if ( !fs_homedatapath || !fs_homedatapath->string[0] ) {
		return -1;
	}

	f = FS_TryHandleForFile();
	if ( !f ) {
		Com_Printf( S_COLOR_YELLOW "WARNING: script file open failed: no free file handles\n" );
		return 0;
	}

	st = FS_ScriptOpenFileNoFollow( fs_homedatapath->string, fs_gamedir, qpath, safeMode, needsCreate, qfalse, &fp, NULL );
	if ( st == FS_SCRIPT_POLICY ) {
		return FS_ScriptRefused( "file write", path, -1 );
	}
	if ( st != FS_SCRIPT_OK || !fp ) {
		return 0;
	}

	FS_ScriptBindFileHandle( f, fp, qpath );
	return f;
}

/*
===========
FS_ScriptExists

Returns 1 if allowed file exists, 0 if not found, -1 on policy violation.
===========
*/
int FS_ScriptExists( const char *path, qboolean stripGamedir ) {
	char             qpath[MAX_QPATH];
	fsScriptStatus_t st;

	if ( !fs_searchpaths
		|| !ScriptFS_NormalizePath( path, fs_gamedir, stripGamedir, qfalse, qfalse, qpath, sizeof( qpath ) )
		|| FS_ScriptIsProtectedFile( qpath ) ) {
		return FS_ScriptRefused( "fexists", path, -1 );
	}

	st = FS_ScriptOpenReadHandle( qpath, "rb", NULL, NULL );
	if ( st == FS_SCRIPT_POLICY ) {
		return FS_ScriptRefused( "fexists", path, -1 );
	}
	return ( st == FS_SCRIPT_OK ) ? 1 : 0;
}

/*
===========
FS_ScriptRemove

Returns 0 on success, -1 on OS error, -2 on policy violation.
===========
*/
int FS_ScriptRemove( const char *path, qboolean stripGamedir ) {
	char             qpath[MAX_QPATH];
	fsScriptStatus_t status;

	if ( !FS_ScriptNormalizeHomePath( path, stripGamedir, qfalse, qpath, sizeof( qpath ) ) ) {
		return FS_ScriptRefused( "fremove", path, -2 );
	}

#ifndef _WIN32
	int  parentFd = -1;
	char targetLeaf[MAX_QPATH];

	status = FS_ScriptResolveHomeLeafPosix( qpath, qfalse, qtrue, qtrue, &parentFd, targetLeaf, sizeof( targetLeaf ) );
	if ( status == FS_SCRIPT_POLICY ) {
		return FS_ScriptRefused( "fremove", path, -2 );
	}
	if ( status != FS_SCRIPT_OK ) {
		return -1;
	}
	int ret = unlinkat( parentFd, targetLeaf, 0 );
	close( parentFd );
	return ret;
#else
	char ospath[MAX_OSPATH];

	status = FS_ScriptResolveHomeLeafWin( qpath, qfalse, qtrue, qtrue, ospath, sizeof( ospath ) );
	if ( status == FS_SCRIPT_POLICY ) {
		return FS_ScriptRefused( "fremove", path, -2 );
	}
	return ( status == FS_SCRIPT_OK ) ? remove( ospath ) : -1;
#endif
}

/*
===========
FS_ScriptRename

Returns 0 on success, -1 on OS error, -2 on policy violation.
===========
*/
int FS_ScriptRename( const char *oldPath, const char *newPath, qboolean stripGamedir ) {
	char             oldQpath[MAX_QPATH], newQpath[MAX_QPATH];
	fsScriptStatus_t stOld, stNew;

	if ( !FS_ScriptNormalizeHomePath( oldPath, stripGamedir, qfalse, oldQpath, sizeof( oldQpath ) )
		|| !FS_ScriptNormalizeHomePath( newPath, stripGamedir, qfalse, newQpath, sizeof( newQpath ) ) ) {
		Com_Printf( S_COLOR_YELLOW "WARNING: script frename refused for \"%s\" -> \"%s\"\n",
			oldPath ? oldPath : "", newPath ? newPath : "" );
		return -2;
	}

#ifndef _WIN32
	int  oldParentFd = -1, newParentFd = -1;
	char oldTarget[MAX_QPATH], newTarget[MAX_QPATH];

	stOld = FS_ScriptResolveHomeLeafPosix( oldQpath, qfalse, qtrue, qtrue, &oldParentFd, oldTarget, sizeof( oldTarget ) );
	stNew = FS_ScriptResolveHomeLeafPosix( newQpath, qfalse, qtrue, qfalse, &newParentFd, newTarget, sizeof( newTarget ) );
	if ( stOld != FS_SCRIPT_OK || stNew != FS_SCRIPT_OK ) {
		if ( oldParentFd >= 0 ) close( oldParentFd );
		if ( newParentFd >= 0 ) close( newParentFd );
		if ( stOld == FS_SCRIPT_POLICY || stNew == FS_SCRIPT_POLICY ) {
			Com_Printf( S_COLOR_YELLOW "WARNING: script frename refused for \"%s\" -> \"%s\"\n", oldPath, newPath );
			return -2;
		}
		return -1;
	}

	int ret = renameat( oldParentFd, oldTarget, newParentFd, newTarget );
	close( oldParentFd );
	close( newParentFd );
	return ret;
#else
	char oldOspath[MAX_OSPATH], newOspath[MAX_OSPATH];

	stOld = FS_ScriptResolveHomeLeafWin( oldQpath, qfalse, qtrue, qtrue, oldOspath, sizeof( oldOspath ) );
	stNew = FS_ScriptResolveHomeLeafWin( newQpath, qfalse, qtrue, qfalse, newOspath, sizeof( newOspath ) );
	if ( stOld == FS_SCRIPT_POLICY || stNew == FS_SCRIPT_POLICY ) {
		Com_Printf( S_COLOR_YELLOW "WARNING: script frename refused for \"%s\" -> \"%s\"\n", oldPath, newPath );
		return -2;
	}
	return ( stOld == FS_SCRIPT_OK && stNew == FS_SCRIPT_OK ) ? rename( oldOspath, newOspath ) : -1;
#endif
}

static bool FS_ScriptCopyStream( fileHandle_t srcHandle, FILE *dstFile, long remaining ) {
	byte buffer[4096];

	while ( remaining > 0 ) {
		size_t n = (size_t)remaining < sizeof( buffer ) ? (size_t)remaining : sizeof( buffer );
		if ( FS_Read( buffer, n, srcHandle ) != n || fwrite( buffer, 1, n, dstFile ) != n ) {
			break;
		}
		remaining -= (long)n;
	}

	bool complete    = remaining == 0 && FS_Read( buffer, 1, srcHandle ) == 0 && !ferror( dstFile );
	int  readStatus  = FS_CloseFile( srcHandle );
	int  writeStatus = fclose( dstFile );
	return complete && readStatus == 0 && writeStatus == 0;
}

/*
===========
FS_ScriptCopy

Returns 0 on success, -1 if source open fails, -2 on policy violation,
-3 if destination open fails, -4 on I/O error.
===========
*/
int FS_ScriptCopy( const char *srcPath, const char *dstPath, qboolean stripGamedir ) {
	char             srcQpath[MAX_QPATH], dstQpath[MAX_QPATH];
	fileHandle_t     srcHandle = 0;
	long             remaining = 0;
	const long       maxCopyBytes = 64 * 1024 * 1024;
	fsScriptStatus_t st;

	if ( !fs_searchpaths
		|| !ScriptFS_NormalizePath( srcPath, fs_gamedir, stripGamedir, qfalse, qfalse, srcQpath, sizeof( srcQpath ) )
		|| FS_ScriptIsProtectedFile( srcQpath ) ) {
		return FS_ScriptRefused( "fcopy source", srcPath, -2 );
	}
	if ( !FS_ScriptNormalizeHomePath( dstPath, stripGamedir, qfalse, dstQpath, sizeof( dstQpath ) ) ) {
		return FS_ScriptRefused( "fcopy destination", dstPath, -2 );
	}
	if ( !FS_FilenameCompare( srcQpath, dstQpath ) ) {
		return -4;
	}

	st = FS_ScriptOpenReadHandle( srcQpath, "rb", &srcHandle, &remaining );
	if ( st == FS_SCRIPT_POLICY ) {
		return FS_ScriptRefused( "fcopy source", srcPath, -2 );
	}
	if ( st != FS_SCRIPT_OK || !srcHandle ) {
		return -1;
	}
	if ( remaining < 0 || remaining > maxCopyBytes ) {
		FS_CloseFile( srcHandle );
		return -4;
	}

#ifndef _WIN32
	int   dstParentFd = -1;
	char  resolvedDst[MAX_QPATH], tempLeaf[MAX_QPATH];
	FILE *dstFile = NULL;

	st = FS_ScriptResolveHomeLeafPosix( dstQpath, qtrue, qtrue, qfalse, &dstParentFd, resolvedDst, sizeof( resolvedDst ) );
	if ( st != FS_SCRIPT_OK ) {
		FS_CloseFile( srcHandle );
		return ( st == FS_SCRIPT_POLICY ) ? FS_ScriptRefused( "fcopy destination", dstPath, -2 ) : -3;
	}

	// Create a sibling exclusively inside the validated parent directory so a failed copy never modifies destination.
	for ( int i = 0; i < 16; ++i ) {
		int len = snprintf( tempLeaf, sizeof( tempLeaf ), "%s.tmp%d", resolvedDst, i );
		if ( len < 0 || (size_t)len >= sizeof( tempLeaf ) ) {
			break;
		}
		int fd = openat( dstParentFd, tempLeaf, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0666 );
		if ( fd >= 0 ) {
			dstFile = fdopen( fd, "wb" );
			if ( !dstFile ) {
				close( fd );
				unlinkat( dstParentFd, tempLeaf, 0 );
			}
			break;
		}
		if ( errno != EEXIST ) {
			break;
		}
	}
	if ( !dstFile ) {
		close( dstParentFd );
		FS_CloseFile( srcHandle );
		return -3;
	}

	if ( FS_ScriptCopyStream( srcHandle, dstFile, remaining )
		&& renameat( dstParentFd, tempLeaf, dstParentFd, resolvedDst ) == 0 ) {
		close( dstParentFd );
		return 0;
	}
	unlinkat( dstParentFd, tempLeaf, 0 );
	close( dstParentFd );
	return -4;
#else
	char  dstOspath[MAX_OSPATH], tempQpath[MAX_QPATH], tempOspath[MAX_OSPATH];
	FILE *dstFile = NULL;

	st = FS_ScriptResolveHomeLeafWin( dstQpath, qtrue, qtrue, qfalse, dstOspath, sizeof( dstOspath ) );
	if ( st != FS_SCRIPT_OK ) {
		FS_CloseFile( srcHandle );
		return ( st == FS_SCRIPT_POLICY ) ? FS_ScriptRefused( "fcopy destination", dstPath, -2 ) : -3;
	}

	for ( int i = 0; i < 16; ++i ) {
		int len = snprintf( tempQpath, sizeof( tempQpath ), "%s.tmp%d", dstQpath, i );
		if ( len < 0 || (size_t)len >= sizeof( tempQpath ) ) {
			break;
		}
		st = FS_ScriptOpenFileNoFollowWin(
			fs_homedatapath->string, fs_gamedir, tempQpath, "wb", qtrue, qtrue, &dstFile, NULL, tempOspath, sizeof( tempOspath )
		);
		if ( st == FS_SCRIPT_OK || st != FS_SCRIPT_EXISTS ) {
			break;
		}
	}
	if ( !dstFile ) {
		FS_CloseFile( srcHandle );
		return -3;
	}

	if ( FS_ScriptCopyStream( srcHandle, dstFile, remaining ) ) {
		DWORD dstAttrs = GetFileAttributesA( dstOspath );
		if ( ( dstAttrs == INVALID_FILE_ATTRIBUTES || !( dstAttrs & ( FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY ) ) )
			&& MoveFileExA( tempOspath, dstOspath, MOVEFILE_REPLACE_EXISTING ) ) {
			return 0;
		}
	}
	remove( tempOspath );
	return -4;
#endif
}

/*
===========
FS_ScriptMkdir

Returns 0 on success, -1 on OS error, -2 on policy violation.
===========
*/
int FS_ScriptMkdir( const char *path, qboolean stripGamedir ) {
	char             qpath[MAX_QPATH];
	fsScriptStatus_t status;

	if ( !FS_ScriptNormalizeHomePath( path, stripGamedir, qtrue, qpath, sizeof( qpath ) ) ) {
		return FS_ScriptRefused( "fnewdir", path, -2 );
	}

#ifndef _WIN32
	int  parentFd = -1;
	char resolvedLeaf[MAX_QPATH];

	status = FS_ScriptResolveHomeLeafPosix( qpath, qtrue, qfalse, qfalse, &parentFd, resolvedLeaf, sizeof( resolvedLeaf ) );
	if ( status == FS_SCRIPT_POLICY ) {
		return FS_ScriptRefused( "fnewdir", path, -2 );
	}
	if ( status != FS_SCRIPT_OK ) {
		return -1;
	}
	int ret = mkdirat( parentFd, resolvedLeaf, 0750 );
	close( parentFd );
	return ret;
#else
	char ospath[MAX_OSPATH];

	status = FS_ScriptResolveHomeLeafWin( qpath, qtrue, qfalse, qfalse, ospath, sizeof( ospath ) );
	if ( status == FS_SCRIPT_POLICY ) {
		return FS_ScriptRefused( "fnewdir", path, -2 );
	}
	return ( status == FS_SCRIPT_OK ) ? _mkdir( ospath ) : -1;
#endif
}

/*
===========
FS_ScriptRmdir

Returns 0 on success, -1 on OS error, -2 on policy violation.
===========
*/
int FS_ScriptRmdir( const char *path, qboolean stripGamedir ) {
	char             qpath[MAX_QPATH];
	fsScriptStatus_t status;

	if ( !FS_ScriptNormalizeHomePath( path, stripGamedir, qtrue, qpath, sizeof( qpath ) ) ) {
		return FS_ScriptRefused( "fremovedir", path, -2 );
	}

#ifndef _WIN32
	int  parentFd = -1;
	char resolvedLeaf[MAX_QPATH];

	status = FS_ScriptResolveHomeLeafPosix( qpath, qfalse, qfalse, qtrue, &parentFd, resolvedLeaf, sizeof( resolvedLeaf ) );
	if ( status == FS_SCRIPT_POLICY ) {
		return FS_ScriptRefused( "fremovedir", path, -2 );
	}
	if ( status != FS_SCRIPT_OK ) {
		return -1;
	}
	int ret = unlinkat( parentFd, resolvedLeaf, AT_REMOVEDIR );
	close( parentFd );
	return ret;
#else
	char ospath[MAX_OSPATH];

	status = FS_ScriptResolveHomeLeafWin( qpath, qfalse, qfalse, qtrue, ospath, sizeof( ospath ) );
	if ( status == FS_SCRIPT_POLICY ) {
		return FS_ScriptRefused( "fremovedir", path, -2 );
	}
	return ( status == FS_SCRIPT_OK ) ? _rmdir( ospath ) : -1;
#endif
}

/*
===========
FS_ScriptReadFile

Bounded, sandboxed whole-file reader for map scripts.
Returns >= 0 on success (caller frees *buffer with FS_FreeFile), -1 on not-found/oversized/IO error,
or -2 on policy/containment violation.
===========
*/
long FS_ScriptReadFile( const char *path, void **buffer, size_t maxBytes ) {
	char             qpath[MAX_QPATH];
	fileHandle_t     h = 0;
	long             len = 0;
	byte            *buf;
	size_t           got;
	int              closeStatus;
	fsScriptStatus_t st;

	if ( buffer ) {
		*buffer = NULL;
	}
	if ( !fs_searchpaths || !path || !path[0]
		|| !ScriptFS_NormalizePath( path, fs_gamedir, qfalse, qfalse, qfalse, qpath, sizeof( qpath ) )
		|| FS_ScriptIsProtectedFile( qpath ) ) {
		return FS_ScriptRefused( "file read", path, -2 );
	}

	st = FS_ScriptOpenReadHandle( qpath, "rb", &h, &len );
	if ( st == FS_SCRIPT_POLICY ) {
		return FS_ScriptRefused( "file read", path, -2 );
	}
	if ( st != FS_SCRIPT_OK || !h ) {
		return -1;
	}

	if ( len < 0 || (size_t)len > maxBytes || len >= INT_MAX ) {
		FS_CloseFile( h );
		return -1;
	}

	if ( !buffer ) {
		FS_CloseFile( h );
		return len;
	}

	buf = (byte *)Hunk_AllocateTempMemory( (int)len + 1 );
	got = len > 0 ? FS_Read( buf, (size_t)len, h ) : 0;
	closeStatus = FS_CloseFile( h );
	if ( got != (size_t)len || closeStatus != 0 ) {
		Hunk_FreeTempMemory( buf );
		return -1;
	}

	buf[len] = 0;
	fs_loadCount++;
	fs_loadStack++;
	*buffer = buf;
	return len;
}

/*
================
FS_FileInPathExists

Tests if path and file exists
================
*/
qboolean FS_FileInPathExists(const char *testpath)
{
	FILE *filep;

	filep = Sys_FOpen(testpath, "rb");
	
	if(filep)
	{
		fclose(filep);
		return qtrue;
	}
	
	return qfalse;
}

/*
================
FS_FileExists_HomeConfig
================
*/
qboolean FS_FileExists_HomeConfig(const char *file)
{
	return FS_FileInPathExists(FS_BuildOSPath(fs_homeconfigpath->string, fs_gamedir, file));
}

/*
================
FS_FileExists_HomeData

Tests if the file exists in the current gamedir, this DOES NOT
search the paths.  This is to determine if opening a file to write
(which always goes into the current gamedir) will cause any overwrites.
NOTE TTimo: this goes with FS_FOpenFileWrite for opening the file afterwards
================
*/
qboolean FS_FileExists_HomeData(const char *file)
{
	return FS_FileInPathExists(FS_BuildOSPath(fs_homedatapath->string, fs_gamedir, file));
}

/*
================
FS_FileExists_HomeState
================
*/
qboolean FS_FileExists_HomeState(const char *file)
{
	return FS_FileInPathExists(FS_BuildOSPath(fs_homestatepath->string, fs_gamedir, file));
}

/*
================
FS_BaseDir_FileExists_HomeData

Tests if the file exists
================
*/
static qboolean FS_BaseDir_FileExists_HomeData( const char *file )
{
	return FS_FileInPathExists(FS_BaseDir_BuildOSPath(fs_homedatapath->string, file));
}

/*
===========
FS_OSPath_FOpenFileWrite
===========
*/
static fileHandle_t FS_OSPath_FOpenFileWrite( const char *ospath, const char *filename ) {
	fileHandle_t	f;

	if ( !fs_searchpaths ) {
		Com_Error( ERR_FATAL, "Filesystem call made without initialization" );
	}

	f = FS_HandleForFile();
	fsh[f].zipFile = qfalse;

	if ( fs_debug->integer ) {
		Com_Printf( "FS_OSPath_FOpenFileWrite: %s\n", ospath );
	}

	FS_CheckFilenameIsMutable( ospath, __func__ );

	if( FS_CreatePath( ospath ) ) {
		return 0;
	}

	fsh[f].handleFiles.file.o = Sys_FOpen( ospath, "wb" );

	Q_strncpyz( fsh[f].name, filename, sizeof( fsh[f].name ) );

	fsh[f].handleSync = qfalse;
	if (!fsh[f].handleFiles.file.o) {
		f = 0;
	}
	return f;
}

/*
===========
FS_BaseDir_FOpenFileWrite_HomeConfig
===========
*/
fileHandle_t FS_BaseDir_FOpenFileWrite_HomeConfig( const char *filename ) {
	return FS_OSPath_FOpenFileWrite(
		FS_BaseDir_BuildOSPath(fs_homeconfigpath->string, filename), filename);
}

static qboolean FS_BaseDirPathFits( const char *base, const char *qpath ) {
	size_t baseLen, qpathLen;

	if ( !base || !base[0] || !qpath || !qpath[0] ) {
		return qfalse;
	}
	baseLen  = strlen( base );
	qpathLen = strlen( qpath );
	return ( qpathLen + 2 < MAX_OSPATH && baseLen + qpathLen + 2 < MAX_OSPATH ) ? qtrue : qfalse;
}

/*
===========
FS_BaseDir_FOpenFileWrite_HomeData
===========
*/
fileHandle_t FS_BaseDir_FOpenFileWrite_HomeData( const char *filename ) {
	if ( !fs_homedatapath || !FS_BaseDirPathFits( fs_homedatapath->string, filename ) ) {
		return 0;
	}
	return FS_OSPath_FOpenFileWrite(
		FS_BaseDir_BuildOSPath(fs_homedatapath->string, filename), filename);
}

/*
===========
FS_BaseDir_FOpenFileWrite_HomeState
===========
*/
fileHandle_t FS_BaseDir_FOpenFileWrite_HomeState( const char *filename ) {
	return FS_OSPath_FOpenFileWrite(
		FS_BaseDir_BuildOSPath(fs_homestatepath->string, filename), filename);
}

/*
===========
FS_BaseDir_FOpenFileRead

Search for a file somewhere below the home path then base path
in that order
===========
*/
long FS_BaseDir_FOpenFileRead(const char *filename, fileHandle_t *fp)
{
	char *ospath;
	fileHandle_t f = 0;

	if ( !fs_searchpaths ) {
		Com_Error( ERR_FATAL, "Filesystem call made without initialization" );
	}

	f = FS_HandleForFile();
	fsh[f].zipFile = qfalse;

	Q_strncpyz( fsh[f].name, filename, sizeof( fsh[f].name ) );

	// don't let sound stutter
	S_ClearSoundBuffer();

	for(int i = 0; i < ARRAY_LEN( fs_pathVars ) && !fsh[f].handleFiles.file.o; i++) {
		const cvar_t *pathVar = fs_pathVars[i];

		if (!pathVar || !pathVar->string[0]) {
			continue;
		}

		ospath = FS_BaseDir_BuildOSPath( pathVar->string, filename );

		if ( fs_debug->integer )
		{
			Com_Printf( "FS_BaseDir_FOpenFileRead (%s): %s\n", pathVar->name, ospath );
		}

		fsh[f].handleFiles.file.o = Sys_FOpen( ospath, "rb" );
		fsh[f].handleSync = qfalse;
	}

	if (!fsh[f].handleFiles.file.o)
	{
		f = 0;
	}

	*fp = f;
	if (f) {
		return FS_filelength(f);
	}

	return -1;
}


/*
===========
FS_BaseDir_Rename_HomeData

===========
*/
qboolean FS_BaseDir_Rename_HomeData( const char *from, const char *to, qboolean safe ) {
	char			*from_ospath, *to_ospath;

	if ( !fs_searchpaths ) {
		Com_Error( ERR_FATAL, "Filesystem call made without initialization\n" );
	}
	if ( !fs_homedatapath
		|| !FS_BaseDirPathFits( fs_homedatapath->string, from )
		|| !FS_BaseDirPathFits( fs_homedatapath->string, to ) ) {
		return qfalse;
	}

	// don't let sound stutter
	S_ClearSoundBuffer();

	from_ospath = FS_BaseDir_BuildOSPath( fs_homedatapath->string, from );
	to_ospath = FS_BaseDir_BuildOSPath( fs_homedatapath->string, to );

	if ( fs_debug->integer ) {
		Com_Printf( "FS_BaseDir_Rename_HomeData: %s --> %s\n", from_ospath, to_ospath );
	}

	if ( safe ) {
		FS_CheckFilenameIsMutable( to_ospath, __func__ );
	}

#ifdef _WIN32
	return MoveFileExA( from_ospath, to_ospath, MOVEFILE_REPLACE_EXISTING ) ? qtrue : qfalse;
#else
	return rename( from_ospath, to_ospath ) == 0 ? qtrue : qfalse;
#endif
}

void FS_BaseDir_Remove_HomeData( const char *filename ) {
	if ( !fs_searchpaths || !fs_homedatapath || !FS_BaseDirPathFits( fs_homedatapath->string, filename ) ) {
		return;
	}
	FS_CheckFilenameIsMutable( filename, __func__ );
	remove( FS_BaseDir_BuildOSPath( fs_homedatapath->string, filename ) );
}

/*
==============
FS_FCloseFile

If the FILE pointer is an open pak file, leave it open.

For some reason, other dll's can't just cal fclose()
on files returned by FS_FOpenFile...
==============
*/
static int FS_CloseFile( fileHandle_t f ) {
	int status = 0;
	if ( !fs_searchpaths ) {
		Com_Error( ERR_FATAL, "Filesystem call made without initialization" );
	}

	if ( f > 0 && f < MAX_FILE_HANDLES && fsh[f].memData ) {
		if ( fs_bspCache.refCount > 0 ) {
			fs_bspCache.refCount--;
		}
		Com_Memset( &fsh[f], 0, sizeof( fsh[f] ) );
		return 0;
	}

	if ( fsh[f].zipFile ) {
		status = unzCloseCurrentFile( fsh[f].handleFiles.file.z ) || fsh[f].readError;
		if ( fsh[f].handleFiles.unique ) {
			unzClose( fsh[f].handleFiles.file.z );
		}
	} else if ( fsh[f].handleFiles.file.o ) {
		FILE *file = fsh[f].handleFiles.file.o;
		int error = ferror( file ) || fsh[f].readError;
		status = fclose( file ) || error;
	}
	Com_Memset( &fsh[f], 0, sizeof( fsh[f] ) );
	return status;
}

int FS_FCloseFileChecked( fileHandle_t f ) {
	return FS_CloseFile( f );
}

void FS_FCloseFile( fileHandle_t f ) {
	FS_CloseFile( f );
}

/*
===========
FS_FOpenFileWrite_HomeConfig
===========
*/
fileHandle_t FS_FOpenFileWrite_HomeConfig( const char *filename ) {
	return FS_OSPath_FOpenFileWrite(
		FS_BuildOSPath(fs_homeconfigpath->string, fs_gamedir, filename), filename);
}

/*
===========
FS_FOpenFileWrite_HomeData
===========
*/
fileHandle_t FS_FOpenFileWrite_HomeData( const char *filename ) {
	return FS_OSPath_FOpenFileWrite(
		FS_BuildOSPath(fs_homedatapath->string, fs_gamedir, filename), filename);
}

/*
===========
FS_FOpenFileWrite_HomeState
===========
*/
fileHandle_t FS_FOpenFileWrite_HomeState( const char *filename ) {
	return FS_OSPath_FOpenFileWrite(
		FS_BuildOSPath(fs_homestatepath->string, fs_gamedir, filename), filename);
}

/*
===========
FS_FOpenFileAppend_HomeData

===========
*/
fileHandle_t FS_FOpenFileAppend_HomeData( const char *filename ) {
	char			*ospath;
	fileHandle_t	f;

	if ( !fs_searchpaths ) {
		Com_Error( ERR_FATAL, "Filesystem call made without initialization" );
	}

	f = FS_HandleForFile();
	fsh[f].zipFile = qfalse;

	Q_strncpyz( fsh[f].name, filename, sizeof( fsh[f].name ) );

	// don't let sound stutter
	S_ClearSoundBuffer();

	ospath = FS_BuildOSPath( fs_homedatapath->string, fs_gamedir, filename );

	if ( fs_debug->integer ) {
		Com_Printf( "FS_FOpenFileAppend_HomeData: %s\n", ospath );
	}

	FS_CheckFilenameIsMutable( ospath, __func__ );

	if( FS_CreatePath( ospath ) ) {
		return 0;
	}

	fsh[f].handleFiles.file.o = Sys_FOpen( ospath, "ab" );
	fsh[f].handleSync = qfalse;
	if (!fsh[f].handleFiles.file.o) {
		f = 0;
	}
	return f;
}

/*
===========
FS_FCreateOpenPipeFile

===========
*/
fileHandle_t FS_FCreateOpenPipeFile( const char *filename ) {
	char	    		*ospath;
	FILE					*fifo;
	fileHandle_t	f;

	if ( !fs_searchpaths ) {
		Com_Error( ERR_FATAL, "Filesystem call made without initialization" );
	}

	f = FS_HandleForFile();
	fsh[f].zipFile = qfalse;

	Q_strncpyz( fsh[f].name, filename, sizeof( fsh[f].name ) );

	// don't let sound stutter
	S_ClearSoundBuffer();

	ospath = FS_BuildOSPath( fs_homedatapath->string, fs_gamedir, filename );

	if ( fs_debug->integer ) {
		Com_Printf( "FS_FCreateOpenPipeFile: %s\n", ospath );
	}

	FS_CheckFilenameIsMutable( ospath, __func__ );

	fifo = Sys_Mkfifo( ospath );
	if( fifo ) {
		fsh[f].handleFiles.file.o = fifo;
		fsh[f].handleSync = qfalse;
	}
	else
	{
		Com_Printf( S_COLOR_YELLOW "WARNING: Could not create new com_pipefile at %s. "
			"com_pipefile will not be used.\n", ospath );
		f = 0;
	}

	return f;
}



/*
===========
FS_OSPath_FOpenTextFileWrite
===========
*/
static fileHandle_t FS_OSPath_FOpenTextFileWrite( const char *ospath, const char *filename ) {
	fileHandle_t	f;

	if ( !fs_searchpaths ) {
		Com_Error( ERR_FATAL, "Filesystem call made without initialization" );
	}

	f = FS_HandleForFile();
	fsh[f].zipFile = qfalse;

	if ( fs_debug->integer ) {
		Com_Printf( "FS_OSPath_FOpenTextFileWrite: %s\n", ospath );
	}

	FS_CheckFilenameIsMutable( ospath, __func__ );

	if( FS_CreatePath( ospath ) ) {
		return 0;
	}

	fsh[f].handleFiles.file.o = Sys_FOpen( ospath, "wt" );

	Q_strncpyz( fsh[f].name, filename, sizeof( fsh[f].name ) );

	fsh[f].handleSync = qfalse;
	if (!fsh[f].handleFiles.file.o) {
		f = 0;
	}
	return f;
}

/*
===========
FS_FOpenTextFileWrite_HomeConfig

===========
*/
fileHandle_t FS_FOpenTextFileWrite_HomeConfig( const char *filename ) {
	return FS_OSPath_FOpenTextFileWrite(
		FS_BaseDir_BuildOSPath(fs_homeconfigpath->string, filename), filename);
}

/*
===========
FS_FOpenTextFileWrite_HomeData

===========
*/
fileHandle_t FS_FOpenTextFileWrite_HomeData( const char *filename ) {
	return FS_OSPath_FOpenTextFileWrite(
		FS_BaseDir_BuildOSPath(fs_homedatapath->string, filename), filename);
}

/*
===========
FS_FOpenTextFileWrite_HomeState

===========
*/
fileHandle_t FS_FOpenTextFileWrite_HomeState( const char *filename ) {
	return FS_OSPath_FOpenTextFileWrite(
		FS_BaseDir_BuildOSPath(fs_homestatepath->string, filename), filename);
}

/*
===========
FS_FilenameCompare

Ignore case and seprator char distinctions
===========
*/
qboolean FS_FilenameCompare( const char *s1, const char *s2 ) {
	int		c1, c2;

	do {
		c1 = *s1++;
		c2 = *s2++;

		if (c1 >= 'a' && c1 <= 'z') {
			c1 -= ('a' - 'A');
		}
		if (c2 >= 'a' && c2 <= 'z') {
			c2 -= ('a' - 'A');
		}

		if ( c1 == '\\' || c1 == ':' ) {
			c1 = '/';
		}
		if ( c2 == '\\' || c2 == ':' ) {
			c2 = '/';
		}

		if (c1 != c2) {
			return qtrue;		// strings not equal
		}
	} while (c1);

	return qfalse;		// strings are equal
}

/*
===========
FS_IsExt

Return qtrue if ext matches file extension filename
===========
*/

qboolean FS_IsExt(const char *filename, const char *ext, int namelen)
{
	int extlen;

	extlen = strlen(ext);

	if(extlen > namelen)
		return qfalse;

	filename += namelen - extlen;

	return !Q_stricmp(filename, ext);
}

/*
===========
FS_IsDemoExt

Return qtrue if filename has a demo extension
===========
*/

qboolean FS_IsDemoExt(const char *filename, int namelen)
{
	const char *ext_test;
	int index, protocol;

	ext_test = strrchr(filename, '.');
	if(ext_test && !Q_stricmpn(ext_test + 1, DEMOEXT, ARRAY_LEN(DEMOEXT) - 1))
	{
		protocol = atoi(ext_test + ARRAY_LEN(DEMOEXT));

		if(protocol == com_protocol->integer)
			return qtrue;

#ifdef LEGACY_PROTOCOL
		if(protocol == com_legacyprotocol->integer)
			return qtrue;
#endif

		for(index = 0; demo_protocols[index]; index++)
		{
			if(demo_protocols[index] == protocol)
			return qtrue;
		}
	}

	return qfalse;
}

/*
===========
FS_FOpenFileReadDir

Tries opening file "filename" in searchpath "search"
Returns filesize and an open FILE pointer.
===========
*/
extern qboolean		com_fullyInitialized;

long FS_FOpenFileReadDir(const char *filename, searchpath_t *search, fileHandle_t *file, qboolean uniqueFILE, qboolean unpure)
{
	long			hash;
	pack_t		*pak;
	fileInPack_t	*pakFile;
	directory_t	*dir;
	char		*netpath;
	FILE		*filep;
	int			len;

	if(filename == NULL)
		Com_Error(ERR_FATAL, "FS_FOpenFileRead: NULL 'filename' parameter passed");

	// qpaths are not supposed to have a leading slash
	if(filename[0] == '/' || filename[0] == '\\')
		filename++;

	// make absolutely sure that it can't back up the path.
	// The searchpaths do guarantee that something will always
	// be prepended, so we don't need to worry about "c:" or "//limbo" 
	if(strstr(filename, ".." ) || strstr(filename, "::"))
	{
		if(file == NULL)
			return qfalse;

		*file = 0;
		return -1;
	}

	// make sure the q3key file is only readable by the quake3.exe at initialization
	// any other time the key should only be accessed in memory using the provided functions
	if(com_fullyInitialized && strstr(filename, "q3key"))
	{
		if(file == NULL)
			return qfalse;

		*file = 0;
		return -1;
	}

	if(file == NULL)
	{
		// just wants to see if file is there

		// is the element a pak file?
		if(search->pack)
		{
			hash = FS_HashFileName(filename, search->pack->hashSize);

			if(search->pack->hashTable[hash])
			{
				// look through all the pak file elements
				pak = search->pack;
				pakFile = pak->hashTable[hash];

				do
				{
					// case and separator insensitive comparisons
					if(!FS_FilenameCompare(pakFile->name, filename))
					{
						// found it!
						if(pakFile->len)
							return pakFile->len;
						else
						{
							// It's not nice, but legacy code depends
							// on positive value if file exists no matter
							// what size
							return 1;
						}
					}

					pakFile = pakFile->next;
				} while(pakFile != NULL);
			}
		}
		else if(search->dir)
		{
			dir = search->dir;

			netpath = dir->caseSensitive
				? FS_BuildOSPath(dir->path, dir->gamedir, filename)
				: FS_BuildOSPathRaw(dir->path, dir->gamedir, filename);
			filep = Sys_FOpen(netpath, "rb");

			if(filep)
			{
				len = FS_fplength(filep);
				fclose(filep);

				if(len)
					return len;
				else
					return 1;
			}
		}

		return 0;
	}

	*file = FS_HandleForFile();
	fsh[*file].handleFiles.unique = uniqueFILE;

	// is the element a pak file?
	if(search->pack)
	{
		hash = FS_HashFileName(filename, search->pack->hashSize);

		if(search->pack->hashTable[hash])
		{
			// disregard if it doesn't match one of the allowed pure pak files
			if(!unpure && !FS_PakIsPure(search->pack))
			{
				*file = 0;
				return -1;
			}

			// look through all the pak file elements
			pak = search->pack;
			pakFile = pak->hashTable[hash];

			do
			{
				// case and separator insensitive comparisons
				if(!FS_FilenameCompare(pakFile->name, filename))
				{
					// found it!

					// mark the pak as having been referenced and mark specifics on cgame and ui
					// shaders, txt, arena files  by themselves do not count as a reference as 
					// these are loaded from all pk3s 
					// from every pk3 file.. 
					len = strlen(filename);

					if (!(pak->referenced & FS_GENERAL_REF))
					{
						if(!FS_IsExt(filename, ".shader", len) &&
						   !FS_IsExt(filename, ".txt", len) &&
						   !FS_IsExt(filename, ".cfg", len) &&
						   !FS_IsExt(filename, ".config", len) &&
						   !FS_IsExt(filename, ".bot", len) &&
						   !FS_IsExt(filename, ".arena", len) &&
						   !FS_IsExt(filename, ".menu", len) &&
						   Q_stricmp(filename, "vm/qagame.qvm") != 0 &&
						   !strstr(filename, "levelshots"))
						{
							pak->referenced |= FS_GENERAL_REF;
						}
					}

					if(strstr(filename, "cgame.qvm"))
						pak->referenced |= FS_CGAME_REF;
					if(strstr(filename, "ui.qvm"))
						pak->referenced |= FS_UI_REF;

					// Single-read shared memory cache for .bsp files inside PK3s:
					// eliminates 10-12x zlib re-inflation across CM_LoadMap, NavigationBSP, and RE_LoadWorldMap.
					if (FS_IsExt(filename, ".bsp", len) && pakFile->len > 0 && pakFile->len <= 128u * 1024u * 1024u)
					{
						qboolean hit = (fs_bspCache.data != NULL
							&& fs_bspCache.len == (long)pakFile->len
							&& fs_bspCache.pakChecksum == pak->checksum
							&& fs_bspCache.pakPos == pakFile->pos
							&& !FS_FilenameCompare(fs_bspCache.qpath, filename));

						if (!hit && fs_bspCache.refCount == 0)
						{
							unzFile zf = uniqueFILE ? unzOpen(pak->pakFilename) : pak->handle;
							if (zf != NULL)
							{
								if (unzSetOffset(zf, pakFile->pos) == UNZ_OK && unzOpenCurrentFile(zf) == UNZ_OK)
								{
									byte *buf = (byte *)malloc(pakFile->len);
									int got = -1;
									int closeErr;
									if (buf != NULL)
									{
										got = unzReadCurrentFile(zf, buf, (unsigned int)pakFile->len);
									}
									closeErr = unzCloseCurrentFile(zf);
									if (buf != NULL && got == (int)pakFile->len && closeErr == UNZ_OK)
									{
										if (fs_bspCache.data) {
											free(fs_bspCache.data);
										}
										Q_strncpyz(fs_bspCache.qpath, filename, sizeof(fs_bspCache.qpath));
										fs_bspCache.pakChecksum = pak->checksum;
										fs_bspCache.pakPos = pakFile->pos;
										fs_bspCache.len = (long)pakFile->len;
										fs_bspCache.data = buf;
										hit = qtrue;
									}
									else
									{
										free(buf);
									}
								}
								if (uniqueFILE) {
									unzClose(zf);
								}
							}
						}

						if (hit)
						{
							Q_strncpyz(fsh[*file].name, filename, sizeof(fsh[*file].name));
							fsh[*file].zipFile = qfalse;
							fsh[*file].memData = fs_bspCache.data;
							fsh[*file].memLen = fs_bspCache.len;
							fsh[*file].memPos = 0;
							fs_bspCache.refCount++;
							return pakFile->len;
						}
					}

					if(uniqueFILE)
					{
						// open a new file on the pakfile
						fsh[*file].handleFiles.file.z = unzOpen(pak->pakFilename);

						if(fsh[*file].handleFiles.file.z == NULL)
							Com_Error(ERR_FATAL, "Couldn't open %s", pak->pakFilename);
					}
					else
						fsh[*file].handleFiles.file.z = pak->handle;

					Q_strncpyz(fsh[*file].name, filename, sizeof(fsh[*file].name));
					fsh[*file].zipFile = qtrue;

					// set the file position in the zip file (also sets the current file info)
					unzSetOffset(fsh[*file].handleFiles.file.z, pakFile->pos);

					// open the file in the zip
					unzOpenCurrentFile(fsh[*file].handleFiles.file.z);
					fsh[*file].zipFilePos = pakFile->pos;
					fsh[*file].zipFileLen = pakFile->len;

					if(fs_debug->integer)
					{
						Com_Printf("FS_FOpenFileRead: %s (found in '%s')\n", 
								filename, pak->pakFilename);
					}

					return pakFile->len;
				}

				pakFile = pakFile->next;
			} while(pakFile != NULL);
		}
	}
	else if(search->dir)
	{
		// check a file in the directory tree

		// if we are running restricted, the only files we
		// will allow to come from the directory are .cfg files
		len = strlen(filename);
		// FIXME TTimo I'm not sure about the fs_numServerPaks test
		// if you are using FS_ReadFile to find out if a file exists,
		//   this test can make the search fail although the file is in the directory
		// I had the problem on https://zerowing.idsoftware.com/bugzilla/show_bug.cgi?id=8
		// turned out I used FS_FileExists_HomeData instead
		if(!unpure && fs_numServerPaks)
		{
			if(!FS_IsExt(filename, ".cfg", len) &&		// for config files
			   !FS_IsExt(filename, ".menu", len) &&		// menu files
			   !FS_IsExt(filename, ".game", len) &&		// menu files
			   !FS_IsExt(filename, ".dat", len) &&		// for journal files
			   !FS_IsExt(filename, ".wav", len) &&		// sound files
			   !FS_IsExt(filename, ".mp3", len) &&		// sound files
			   !FS_IsExt(filename, ".ogg", len) &&		// sound files
			   !FS_IsDemoExt(filename, len)			// demos
				)
			{
				*file = 0;
				return -1;
			}
		}

		dir = search->dir;

		netpath = dir->caseSensitive
			? FS_BuildOSPath(dir->path, dir->gamedir, filename)
			: FS_BuildOSPathRaw(dir->path, dir->gamedir, filename);
		filep = Sys_FOpen(netpath, "rb");

		if (filep == NULL)
		{
			*file = 0;
			return -1;
		}

		Q_strncpyz(fsh[*file].name, filename, sizeof(fsh[*file].name));
		fsh[*file].zipFile = qfalse;

		if(fs_debug->integer)
		{
			Com_Printf("FS_FOpenFileRead: %s (found in '%s%c%s')\n", filename,
					dir->path, PATH_SEP, dir->gamedir);
		}

		fsh[*file].handleFiles.file.o = filep;
		return FS_fplength(filep);
	}

	*file = 0;
	return -1;
}

/*
===========
FS_FOpenFileRead

Finds the file in the search path.
Returns filesize and an open FILE pointer.
Used for streaming data out of either a
separate file or a ZIP file.
===========
*/
long FS_FOpenFileRead(const char *filename, fileHandle_t *file, qboolean uniqueFILE, qboolean quiet)
{
	searchpath_t *search;
	long len;
	qboolean isLocalConfig;

	if(!fs_searchpaths)
		Com_Error(ERR_FATAL, "Filesystem call made without initialization");

	isLocalConfig = !Q_stricmp(filename, "autoexec.cfg")
		|| (!Q_stricmpn(filename, "configs", 7) && (filename[7] == '/' || filename[7] == '\\'));
	for(search = fs_searchpaths; search; search = search->next)
	{
		// autoexec.cfg and the configs (configs/omconfig.cfg) can only be loaded outside of pk3 files.
		if (isLocalConfig && search->pack)
			continue;

		len = FS_FOpenFileReadDir(filename, search, file, uniqueFILE, qfalse);

		if(file == NULL)
		{
			if(len > 0)
				return len;
		}
		else if (*file)
		{
			if(len >= 0)
				return len;
			FS_FCloseFile(*file);
		}
	}
	
#ifdef FS_MISSING
	if(missingFiles)
		fprintf(missingFiles, "%s\n", filename);
#endif

    if (!quiet) {
        Com_DPrintf("^~^~^ Can't find %s\n", filename);
    }

	if(file)
	{
		*file = 0;
		return -1;
	}
	else
	{
		// When file is NULL, we're querying the existence of the file
		// If we've got here, it doesn't exist
		return 0;
	}
}

size_t FS_Read( void *buffer, size_t len, fileHandle_t f ) {
	size_t	block, remaining;
	size_t	read;
	byte	*buf;
	int		tries;

	if ( !fs_searchpaths ) {
		Com_Error( ERR_FATAL, "Filesystem call made without initialization\n" );
	}

	if ( !f ) {
		return 0;
	}

	buf = (byte *)buffer;
	fs_readCount += len;

	if (f > 0 && f < MAX_FILE_HANDLES && fsh[f].memData) {
		long avail = fsh[f].memLen - fsh[f].memPos;
		size_t toCopy = (avail > 0) ? ((len < (size_t)avail) ? len : (size_t)avail) : 0;
		if (toCopy > 0) {
			Com_Memcpy(buffer, fsh[f].memData + fsh[f].memPos, toCopy);
			fsh[f].memPos += (long)toCopy;
		}
		return toCopy;
	}

	if (fsh[f].zipFile == qfalse) {
		remaining = len;
		tries = 0;
		while (remaining) {
			block = remaining;
			read = fread (buf, 1, block, fsh[f].handleFiles.file.o);
			if (read == 0) {
				// we might have been trying to read from a CD, which
				// sometimes returns a 0 read on windows
				if (!tries) {
					tries = 1;
				} else {
					return len-remaining;	//Com_Error (ERR_FATAL, "FS_Read: 0 bytes read");
				}
			}

			if (read == -1) {
				Com_Error (ERR_FATAL, "FS_Read: -1 bytes read");
			}

			remaining -= read;
			buf += read;
		}
		return len;
	} else {
		size_t totalRead = 0;

		while ( totalRead < len ) {
			size_t       chunk = len - totalRead;
			unsigned int req   = chunk > (size_t)INT_MAX ? (unsigned int)INT_MAX : (unsigned int)chunk;
			int          r     = unzReadCurrentFile( fsh[f].handleFiles.file.z, buf + totalRead, req );

			if ( r < 0 ) {
				fsh[f].readError = qtrue;
				return 0;
			}
			if ( r == 0 ) {
				break;
			}
			totalRead += (size_t)r;
		}
		return totalRead;
	}
}

/*
=================
FS_Write

Properly handles partial writes
=================
*/
size_t FS_Write( const void *buffer, size_t len, fileHandle_t h ) {
	size_t	block, remaining;
	size_t	written;
	byte	*buf;
	int		tries;
	FILE	*f;

	if ( !fs_searchpaths ) {
		Com_Error( ERR_FATAL, "Filesystem call made without initialization\n" );
	}

	if ( !h ) {
		return 0;
	}

	f = FS_FileForHandle(h);
	buf = (byte *)buffer;

	remaining = len;
	tries = 0;
	while (remaining) {
		block = remaining;
		written = fwrite (buf, 1, block, f);
		if (written == 0) {
			if (!tries) {
				tries = 1;
			} else {
				Com_Printf( "FS_Write: 0 bytes written\n" );
				return 0;
			}
		}

		if (written == -1) {
			Com_Printf( "FS_Write: -1 bytes written\n" );
			return 0;
		}

		remaining -= written;
		buf += written;
	}
	if ( fsh[h].handleSync ) {
		fflush( f );
	}
	return len;
}

void QDECL FS_Printf( fileHandle_t h, const char *fmt, ... ) {
	va_list		argptr;
	char		msg[MAXPRINTMSG];

	va_start (argptr,fmt);
	Q_vsnprintf (msg, sizeof(msg), fmt, argptr);
	va_end (argptr);

	FS_Write(msg, strlen(msg), h);
}

#define PK3_SEEK_BUFFER_SIZE 65536

/*
=================
FS_Seek

=================
*/
int FS_Seek( fileHandle_t f, long offset, int origin ) {
	if ( !fs_searchpaths ) {
		Com_Error( ERR_FATAL, "Filesystem call made without initialization" );
		return -1;
	}

	if (f > 0 && f < MAX_FILE_HANDLES && fsh[f].memData) {
		long newPos;
		switch (origin) {
			case FS_SEEK_SET:
				if (offset < 0 || offset > fsh[f].memLen) {
					return -1;
				}
				newPos = offset;
				break;
			case FS_SEEK_CUR:
				if (offset < -fsh[f].memPos || offset > fsh[f].memLen - fsh[f].memPos) {
					return -1;
				}
				newPos = fsh[f].memPos + offset;
				break;
			case FS_SEEK_END:
				if (offset > 0 || offset < -fsh[f].memLen) {
					return -1;
				}
				newPos = fsh[f].memLen + offset;
				break;
			default:
				Com_Error( ERR_FATAL, "Bad origin in FS_Seek" );
				return -1;
		}
		fsh[f].memPos = newPos;
		return 0;
	}

	if (fsh[f].zipFile == qtrue) {
		byte	buffer[PK3_SEEK_BUFFER_SIZE];
		int64_t	currentPosition = FS_FTell( f );
		int64_t	fileLen         = (int64_t)fsh[f].zipFileLen;
		int64_t	target          = 0;
		int64_t	remainder;

		if ( currentPosition < 0 || fsh[f].zipFileLen < 0 ) {
			return -1;
		}

		switch ( origin ) {
			case FS_SEEK_SET:
				target = (int64_t)offset;
				break;

			case FS_SEEK_CUR:
				if ( ( offset > 0 && currentPosition > INT64_MAX - (int64_t)offset )
					|| ( offset < 0 && currentPosition < INT64_MIN - (int64_t)offset ) ) {
					return -1;
				}
				target = currentPosition + (int64_t)offset;
				break;

			case FS_SEEK_END:
				if ( ( offset > 0 && fileLen > INT64_MAX - (int64_t)offset )
					|| ( offset < 0 && fileLen < INT64_MIN - (int64_t)offset ) ) {
					return -1;
				}
				target = fileLen + (int64_t)offset;
				break;

			default:
				Com_Error( ERR_FATAL, "Bad origin in FS_Seek" );
				return -1;
		}

		if ( target < 0 || target > fileLen ) {
			return -1;
		}

		if ( target == currentPosition ) {
			return 0;
		}

		if ( target < currentPosition ) {
			if ( unzSetOffset( fsh[f].handleFiles.file.z, fsh[f].zipFilePos ) != UNZ_OK
				|| unzOpenCurrentFile( fsh[f].handleFiles.file.z ) != UNZ_OK ) {
				return -1;
			}
			fsh[f].readError = qfalse;
			remainder = target;
		} else {
			remainder = target - currentPosition;
		}

		while ( remainder > 0 ) {
			size_t chunk = remainder > PK3_SEEK_BUFFER_SIZE ? PK3_SEEK_BUFFER_SIZE : (size_t)remainder;
			if ( FS_Read( buffer, chunk, f ) != chunk ) {
				return -1;
			}
			remainder -= (int64_t)chunk;
		}
		return 0;
	} else {
		FILE *file;
		file = FS_FileForHandle(f);
		int _origin = SEEK_SET;
		switch( origin ) {
		case FS_SEEK_CUR:
			_origin = SEEK_CUR;
			break;
		case FS_SEEK_END:
			_origin = SEEK_END;
			break;
		case FS_SEEK_SET:
			_origin = SEEK_SET;
			break;
		default:
			Com_Error( ERR_FATAL, "Bad origin in FS_Seek" );
			break;
		}

		return fseek( file, offset, _origin );
	}
}


/*
======================================================================================

CONVENIENCE FUNCTIONS FOR ENTIRE FILES

======================================================================================
*/

int	FS_FileIsInPAK(const char *filename, int *pChecksum ) {
	searchpath_t	*search;
	pack_t			*pak;
	fileInPack_t	*pakFile;
	long			hash = 0;

	if ( !fs_searchpaths ) {
		Com_Error( ERR_FATAL, "Filesystem call made without initialization\n" );
	}

	if ( !filename ) {
		Com_Error( ERR_FATAL, "FS_FOpenFileRead: NULL 'filename' parameter passed\n" );
	}

	// qpaths are not supposed to have a leading slash
	if ( filename[0] == '/' || filename[0] == '\\' ) {
		filename++;
	}

	// make absolutely sure that it can't back up the path.
	// The searchpaths do guarantee that something will always
	// be prepended, so we don't need to worry about "c:" or "//limbo"
	if ( strstr( filename, ".." ) || strstr( filename, "::" ) ) {
		return -1;
	}

	//
	// search through the path, one element at a time
	//

	for ( search = fs_searchpaths ; search ; search = search->next ) {
		//
		if (search->pack) {
			hash = FS_HashFileName(filename, search->pack->hashSize);
		}
		// is the element a pak file?
		if ( search->pack && search->pack->hashTable[hash] ) {
			// disregard if it doesn't match one of the allowed pure pak files
			if ( !FS_PakIsPure(search->pack) ) {
				continue;
			}

			// look through all the pak file elements
			pak = search->pack;
			pakFile = pak->hashTable[hash];
			do {
				// case and separator insensitive comparisons
				if ( !FS_FilenameCompare( pakFile->name, filename ) ) {
					if (pChecksum) {
						*pChecksum = pak->pure_checksum;
					}
					return 1;
				}
				pakFile = pakFile->next;
			} while(pakFile != NULL);
		}
	}
	return -1;
}

/*
============
FS_ReadFileEx

Filename are relative to the quake search path
a null buffer will just return the file length without loading
============
*/
long FS_ReadFileEx( const char *qpath, void **buffer, qboolean quiet ) {
	fileHandle_t	h;
	byte*			buf;
	qboolean		isConfig;
	int				len;
	const builtinFile_t	*f;

	if ( !fs_searchpaths ) {
		Com_Error( ERR_FATAL, "Filesystem call made without initialization\n" );
	}

	if ( !qpath || !qpath[0] ) {
		//assert(0);
		//Com_Error( ERR_FATAL, "FS_ReadFile with empty name\n" );

        // Changed in 2.0
        //  The game no longer throws a fatal error for an empty name.
        Com_DPrintf("FS_ReadFile with empty name\n");
        return -1;
	}

	buf = NULL;	// quiet compiler warning

	// if this is a .cfg file and we are playing back a journal, read
	// it from the journal file
	if ( strstr( qpath, ".cfg" ) ) {
		isConfig = qtrue;
		if ( com_journal && com_journal->integer == 2 ) {
			size_t r;

			Com_DPrintf( "Loading %s from journal file.\n", qpath );
			r = FS_Read( &len, sizeof( len ), com_journalDataFile );
			if ( r != sizeof( len ) ) {
				if (buffer != NULL) *buffer = NULL;
				return -1;
			}
			// if the file didn't exist when the journal was created
			if (!len) {
				if (buffer == NULL) {
					return 1;			// hack for old journal files
				}
				*buffer = NULL;
				return -1;
			}
			if (buffer == NULL) {
				return len;
			}

			buf = (byte*)Hunk_AllocateTempMemory(len+1);
			*buffer = buf;

			r = FS_Read( buf, len, com_journalDataFile );
			if ( r != len ) {
				Com_Error( ERR_FATAL, "Read from journalDataFile failed" );
			}

			fs_loadCount++;
			fs_loadStack++;

			// guarantee that it will have a trailing 0 for string operations
			buf[len] = 0;

			return len;
		}
	} else {
		isConfig = qfalse;
	}

	// look for it in the filesystem or pack files
	len = FS_FOpenFileRead( qpath, &h, qfalse, qtrue );
	if ( h == 0 && ( f = FS_BuiltinFile( qpath ) ) ) {
		// Added: one compiled in
		if ( buffer ) {
			fs_loadCount++;
			fs_loadStack++;
			buf = (byte*)Hunk_AllocateTempMemory( f->size + 1 );
			Com_Memcpy( buf, f->data, f->size );
			buf[f->size] = 0;
			*buffer = buf;
		}
		return f->size;
	}
	if ( h == 0 ) {
		if ( buffer ) {
			*buffer = NULL;
		}
		// if we are journalling and it is a config file, write a zero to the journal file
		if ( isConfig && com_journal && com_journal->integer == 1 ) {
			Com_DPrintf( "Writing zero for %s to journal file.\n", qpath );
			len = 0;
			FS_Write( &len, sizeof( len ), com_journalDataFile );
			FS_Flush( com_journalDataFile );
		}
		return -1;
	}

	if ( !buffer ) {
		if ( isConfig && com_journal && com_journal->integer == 1 ) {
			Com_DPrintf( "Writing len for %s to journal file.\n", qpath );
			FS_Write( &len, sizeof( len ), com_journalDataFile );
			FS_Flush( com_journalDataFile );
		}
		FS_FCloseFile( h);
		return len;
	}

	fs_loadCount++;
	fs_loadStack++;

	buf = (byte*)Hunk_AllocateTempMemory(len+1);
	*buffer = buf;

	FS_Read (buf, len, h);

	// guarantee that it will have a trailing 0 for string operations
	buf[len] = 0;
	FS_FCloseFile( h );

	// if we are journalling and it is a config file, write it to the journal file
	if ( isConfig && com_journal && com_journal->integer == 1 ) {
		Com_DPrintf( "Writing %s to journal file.\n", qpath );
		FS_Write( &len, sizeof( len ), com_journalDataFile );
		FS_Write( buf, len, com_journalDataFile );
		FS_Flush( com_journalDataFile );
	}
	return len;
}

/*
============
FS_ReadFile

Filename are relative to the quake search path
a null buffer will just return the file length without loading
============
*/
long FS_ReadFile( const char *qpath, void **buffer ) {
	return FS_ReadFileEx( qpath, buffer, qfalse );
}

/*
============
FS_Gamedir

Filename are relative to the quake search path
a null buffer will just return the file length without loading
============
*/
const char *FS_Gamedir( void )
{
	return fs_gamedir;
}

/*
=============
FS_FreeFile
=============
*/
void FS_FreeFile( void *buffer ) {
	if ( !fs_searchpaths ) {
		Com_Error( ERR_FATAL, "Filesystem call made without initialization\n" );
	}
	if ( !buffer ) {
		Com_Error( ERR_FATAL, "FS_FreeFile( NULL )" );
	}
	fs_loadStack--;

	Hunk_FreeTempMemory( buffer );

	//// Can't understand how Quake III lived with this code
	//
	// if all of our temp files are free, clear all of our space
	//if ( fs_loadStack == 0 ) {
	//	Hunk_ClearTempMemory();
	//}
}

/*
============
FS_PrepFileWrite
============
*/
const char *FS_PrepFileWrite( const char *filename ) {
	static char ospath[ 256 ];

	Com_sprintf( ospath, sizeof( ospath ), "%s/%s", fs_gamedir, filename );
	FS_ReplaceSeparators( ospath );
	FS_CreatePath( ospath );
	return ospath;
}

/*
============
FS_WriteFile

Filename are reletive to the quake search path
============
*/
int FS_WriteFile( const char *qpath, const void *buffer, int size ) {
	fileHandle_t f;
	size_t len;

	if ( !fs_searchpaths ) {
		Com_Error( ERR_FATAL, "Filesystem call made without initialization\n" );
	}

	if ( !qpath || !buffer ) {
		Com_Error( ERR_FATAL, "FS_WriteFile: NULL parameter" );
	}

	f = FS_FOpenFileWrite_HomeData( qpath );
	if ( !f ) {
		Com_Printf( "Failed to open %s\n", qpath );
		return 0;
	}

	len = FS_Write( buffer, size, f );

	FS_FCloseFile( f );

	return len;
}

/*
============
FS_WriteTextFile

Filename are reletive to the quake search path
============
*/
void FS_WriteTextFile( const char *qpath, const void *buffer, int size ) {
	fileHandle_t f;

	f = FS_FOpenTextFileWrite_HomeData( qpath );
	if( !f ) {
		Com_Printf( "Failed to open %s\n", qpath );
		return;
	}

	FS_Write( buffer, size, f );
	FS_FCloseFile( f );
}


/*
==========================================================================

ZIP FILE LOADING

==========================================================================
*/

/*
=================
FS_LoadZipFile

Creates a new pak_t in the search chain for the contents
of a zip file.
=================
*/
static pack_t *FS_LoadZipFile( const char *zipfile, const char *basename )
{
	fileInPack_t	*buildBuffer;
	pack_t			*pack;
	unzFile			uf;
	int				err;
	unz_global_info gi;
	char			filename_inzip[MAX_ZPATH];
	unz_file_info	file_info;
	int				i;
	size_t			len;
	long			hash;
	int				fs_numHeaderLongs;
	int				*fs_headerLongs;
	char			*namePtr;

	fs_numHeaderLongs = 0;

	uf = unzOpen(zipfile);
	err = unzGetGlobalInfo (uf,&gi);

	if (err != UNZ_OK || gi.number_entry > 0x100000u) {
		if (uf != NULL) {
			unzClose(uf);
		}
		return NULL;
	}

	len = 0;
	if (gi.number_entry > 0 && unzGoToFirstFile(uf) != UNZ_OK) {
		unzClose(uf);
		return NULL;
	}
	for (uLong entryIdx = 0; entryIdx < gi.number_entry; entryIdx++)
	{
		err = unzGetCurrentFileInfo(uf, &file_info, filename_inzip, sizeof(filename_inzip), NULL, 0, NULL, 0);
		if (err != UNZ_OK || file_info.size_filename >= sizeof(filename_inzip)) {
			unzClose(uf);
			return NULL;
		}
		filename_inzip[sizeof(filename_inzip) - 1] = '\0';
		len += strlen(filename_inzip) + 1;
		if (entryIdx + 1 < gi.number_entry && unzGoToNextFile(uf) != UNZ_OK) {
			unzClose(uf);
			return NULL;
		}
	}

	buildBuffer = (fileInPack_t*)Z_Malloc( (gi.number_entry * sizeof( fileInPack_t )) + len );
	namePtr = ((char *) buildBuffer) + gi.number_entry * sizeof( fileInPack_t );
	char *nameEnd = namePtr + len;
	fs_headerLongs = (int*)Z_Malloc( ( gi.number_entry + 1 ) * sizeof(int) );
	fs_headerLongs[ fs_numHeaderLongs++ ] = LittleLong( fs_checksumFeed );

	// get the hash table size from the number of files in the zip
	// because lots of custom pk3 files have less than 32 or 64 files
	for (i = 1; i <= MAX_FILEHASH_SIZE; i <<= 1) {
		if ((uLong)i > gi.number_entry) {
			break;
		}
	}

	pack = (pack_t*)Z_Malloc( sizeof( pack_t ) + i * sizeof(fileInPack_t *) );
	pack->hashSize = i;
	pack->hashTable = (fileInPack_t **) (((char *) pack) + sizeof( pack_t ));
	for(i = 0; i < pack->hashSize; i++) {
		pack->hashTable[i] = NULL;
	}

	Q_strncpyz( pack->pakFilename, zipfile, sizeof( pack->pakFilename ) );
	Q_strncpyz( pack->pakBasename, basename, sizeof( pack->pakBasename ) );

	// strip .pk3 if needed
	if ( strlen( pack->pakBasename ) > 4 && !Q_stricmp( pack->pakBasename + strlen( pack->pakBasename ) - 4, ".pk3" ) ) {
		pack->pakBasename[strlen( pack->pakBasename ) - 4] = 0;
	}

	pack->handle = uf;
	pack->numfiles = (int)gi.number_entry;
	if (gi.number_entry > 0 && unzGoToFirstFile(uf) != UNZ_OK) {
		Z_Free(fs_headerLongs);
		Z_Free(pack);
		Z_Free(buildBuffer);
		unzClose(uf);
		return NULL;
	}

	for (uLong entryIdx = 0; entryIdx < gi.number_entry; entryIdx++)
	{
		size_t nameLen;
		err = unzGetCurrentFileInfo(uf, &file_info, filename_inzip, sizeof(filename_inzip), NULL, 0, NULL, 0);
		if (err != UNZ_OK || file_info.size_filename >= sizeof(filename_inzip)) {
			Z_Free(fs_headerLongs);
			Z_Free(pack);
			Z_Free(buildBuffer);
			unzClose(uf);
			return NULL;
		}
		filename_inzip[sizeof(filename_inzip) - 1] = '\0';
		if (file_info.uncompressed_size > 0) {
			fs_headerLongs[fs_numHeaderLongs++] = LittleLong(file_info.crc);
		}
		Q_strlwr( filename_inzip );
		nameLen = strlen(filename_inzip);
		if (nameLen + 1 > (size_t)(nameEnd - namePtr)) {
			Z_Free(fs_headerLongs);
			Z_Free(pack);
			Z_Free(buildBuffer);
			unzClose(uf);
			return NULL;
		}
		hash = FS_HashFileName(filename_inzip, pack->hashSize);
		buildBuffer[entryIdx].name = namePtr;
		memcpy( buildBuffer[entryIdx].name, filename_inzip, nameLen + 1 );
		namePtr += nameLen + 1;
		// store the file position in the zip
		//unzGetCurrentFileInfoPosition(uf, &buildBuffer[entryIdx].pos);
		buildBuffer[entryIdx].pos = unzGetOffset(uf);
		buildBuffer[entryIdx].len = file_info.uncompressed_size;
		//
		buildBuffer[entryIdx].next = pack->hashTable[hash];
		pack->hashTable[hash] = &buildBuffer[entryIdx];
		if (entryIdx + 1 < gi.number_entry && unzGoToNextFile(uf) != UNZ_OK) {
			Z_Free(fs_headerLongs);
			Z_Free(pack);
			Z_Free(buildBuffer);
			unzClose(uf);
			return NULL;
		}
	}

	pack->checksum = Com_BlockChecksum( &fs_headerLongs[ 1 ], 4 * ( fs_numHeaderLongs - 1 ) );
	pack->pure_checksum = Com_BlockChecksum( fs_headerLongs, 4 * fs_numHeaderLongs );
	pack->checksum = LittleLong( pack->checksum );
	pack->pure_checksum = LittleLong( pack->pure_checksum );

	Z_Free(fs_headerLongs);

	pack->buildBuffer = buildBuffer;
	return pack;
}

/*
=================
FS_FreePak

Frees a pak structure and releases all associated resources
=================
*/

static void FS_FreePak(pack_t *thepak)
{
	unzClose(thepak->handle);
	Z_Free(thepak->buildBuffer);
	Z_Free(thepak);
}

/*
=================
FS_GetZipChecksum

Compares whether the given pak file matches a referenced checksum
=================
*/
qboolean FS_CompareZipChecksum(const char *zipfile)
{
	pack_t *thepak;
	int index;
	unsigned int checksum;

	thepak = FS_LoadZipFile(zipfile, "");

	if(!thepak)
		return qfalse;

	checksum = thepak->checksum;
	FS_FreePak(thepak);

	for(index = 0; index < fs_numServerReferencedPaks; index++)
	{
		if(checksum == fs_serverReferencedPaks[index])
			return qtrue;
	}

	return qfalse;
}

/*
=================================================================================

DIRECTORY SCANNING FUNCTIONS

=================================================================================
*/

#define	MAX_FOUND_FILES	0x1000

static int FS_ReturnPath( const char *zname, char *zpath, int *depth ) {
	int len, at, newdep;

	newdep = 0;
	zpath[0] = 0;
	len = 0;
	at = 0;

	while(zname[at] != 0)
	{
		if (zname[at]=='/' || zname[at]=='\\') {
			len = at;
			if (zname[at + 1]) {
				newdep++;
			}
		}
		at++;
	}
	strcpy(zpath, zname);
	zpath[len] = 0;
	*depth = newdep;

	return len;
}

/*
==================
FS_AddFileToList
==================
*/
static int FS_AddFileToList( char *name, char **list, int nfiles ) {
	int		i;

	if ( nfiles == MAX_FOUND_FILES - 1 ) {
		return nfiles;
	}
	for ( i = 0 ; i < nfiles ; i++ ) {
		if ( !Q_stricmp( name, list[i] ) ) {
			return nfiles;		// allready in list
		}
	}
	list[nfiles] = CopyString( name );
	nfiles++;

	return nfiles;
}

/*
===============
FS_ListFilteredFiles

Returns a uniqued list of files that match the given criteria
from all search paths
===============
*/
char **FS_ListFilteredFiles( const char *path, const char *extension, const char *filter, qboolean wantSubs, int *numfiles, qboolean allowNonPureFilesOnDisk ) {
	int				nfiles;
	char			**listCopy;
	char			*list[MAX_FOUND_FILES];
	searchpath_t	*search;
	int				i;
	int				pathLength;
	int				extensionLength;
	int				length, pathDepth, temp;
	pack_t			*pak;
	fileInPack_t	*buildBuffer;
	char			zpath[MAX_ZPATH];
	qboolean		bDirSearch;
	const char		*pExtToken;
	const char		*pExtension;
	char			currentExtension[MAX_ZPATH];

	if ( !fs_searchpaths ) {
		Com_Error( ERR_FATAL, "Filesystem call made without initialization" );
	}

	if ( !path ) {
		*numfiles = 0;
		return NULL;
	}
	pExtension = extension;
	if ( !pExtension ) {
		pExtension = "";
	}

	pathLength = strlen( path );
	if ( path[pathLength-1] == '\\' || path[pathLength-1] == '/' ) {
		pathLength--;
	}
	extensionLength = strlen( extension );
	nfiles = 0;
	FS_ReturnPath(path, zpath, &pathDepth);

	do {
		// enumerate extensions
		pExtToken = strstr(pExtension, ";");
		if (pExtToken) {
			extensionLength = pExtToken - pExtension;
			strncpy(currentExtension, pExtension, extensionLength);
			currentExtension[extensionLength] = 0;
			pExtToken++;
		}
		else {
			strcpy(currentExtension, pExtension);
			extensionLength = strlen(currentExtension);
		}

		bDirSearch = qfalse;
		if (currentExtension[0] == '/') {
			bDirSearch = extension[1] == 0;
		}

		//
		// search through the path, one element at a time, adding to list
		//
		for (search = fs_searchpaths ; search ; search = search->next) {
			// is the element a pak file?
			if (search->pack) {

				//ZOID:  If we are pure, don't search for files on paks that
				// aren't on the pure list
				if ( !FS_PakIsPure(search->pack) ) {
					continue;
				}

				// look through all the pak file elements
				pak = search->pack;
				buildBuffer = pak->buildBuffer;
				for (i = 0; i < pak->numfiles; i++) {
					char	*name;
					int		zpathLen, depth;

					// check for directory match
					name = buildBuffer[i].name;
					
					zpathLen = FS_ReturnPath(name, zpath, &depth);

					if ( pathLength > (zpathLen + 1) || Q_stricmpn( name, path, pathLength ) || ((!wantSubs || bDirSearch) && depth - pathDepth != 1) ) {
						continue;
					}

					//
					if (filter) {
						if (zpathLen) {
							strcpy(zpath, name + zpathLen + 1);
						}
						else {
							strcpy(zpath, name);
						}
						// case insensitive
						if (!Com_FilterPath( filter, zpath, qfalse ))
							continue;
						// unique the match
						nfiles = FS_AddFileToList( zpath, list, nfiles );
					}
					else {
						// check for extension match
						length = strlen( name );
						if ( length < extensionLength ) {
							continue;
						}

						if ( Q_stricmp( name + length - extensionLength, extension ) ) {
							continue;
						}
						// unique the match

						temp = pathLength;
						if (pathLength) {
							temp++; // include the '/'
						}

						if (bDirSearch) {
							strcpy(zpath, name + temp);
							zpath[length - temp - 1] = 0;
							nfiles = FS_AddFileToList(zpath, list, nfiles);
						}
						else {
							nfiles = FS_AddFileToList(name + temp, list, nfiles);
						}
					}
				}
			} else if (search->dir) { // scan for files in the filesystem
				char	*netpath;
				int		numSysFiles;
				char	**sysFiles;
				char	*name;

				// don't scan directories for files if we are pure or restricted
				if ( fs_numServerPaks && !allowNonPureFilesOnDisk ) {
					continue;
				} else {
					netpath = FS_BuildOSPath( search->dir->path, search->dir->gamedir, path );
					sysFiles = Sys_ListFiles( netpath, extension, filter, &numSysFiles, wantSubs );
					for ( i = 0 ; i < numSysFiles ; i++ ) {
						// unique the match
						name = sysFiles[i];
						nfiles = FS_AddFileToList( name, list, nfiles );
					}
					Sys_FreeFileList( sysFiles );
				}
			}
		}

		// Added: the files compiled in
		for ( const builtinFile_t *f = fs_builtinFiles; f && f->name && !bDirSearch; f++ ) {
			const int nameLength = strlen( f->name );
			int depth;

			FS_ReturnPath( f->name, zpath, &depth );
			if ( Q_stricmpn( f->name, path, pathLength ) || ( pathLength && f->name[pathLength] != '/' )
				|| ( !wantSubs && depth - pathDepth != 1 ) || nameLength < extensionLength
				|| Q_stricmp( f->name + nameLength - extensionLength, currentExtension ) ) {
				continue;
			}
			if ( filter && !Com_FilterPath( filter, f->name + pathLength + ( pathLength ? 1 : 0 ), qfalse ) ) {
				continue;
			}
			nfiles = FS_AddFileToList( (char *)f->name + pathLength + ( pathLength ? 1 : 0 ), list, nfiles );
		}

		pExtension = pExtToken;
	} while (pExtToken);

	// return a copy of the list
	*numfiles = nfiles;

	if ( !nfiles ) {
		return NULL;
	}

	listCopy = (char**)Z_Malloc( ( nfiles + 1 ) * sizeof( *listCopy ) );
	for ( i = 0 ; i < nfiles ; i++ ) {
		listCopy[i] = list[i];
	}
	listCopy[i] = NULL;

	return listCopy;
}

/*
=================
FS_ListFiles
=================
*/
char **FS_ListFiles( const char *path, const char *extension, qboolean wantSubs, int *numfiles ) {
	return FS_ListFilteredFiles( path, extension, NULL, wantSubs, numfiles, qtrue );
}

static qboolean FS_ScriptEntryAllowed( const char *basePath, const char *entry, qboolean isDir ) {
	char fullPath[MAX_QPATH];
	int  len;

	if ( !entry || !entry[0] ) {
		return qfalse;
	}
	if ( basePath && basePath[0] ) {
		len = snprintf( fullPath, sizeof( fullPath ), "%s/%s", basePath, entry );
	} else {
		len = snprintf( fullPath, sizeof( fullPath ), "%s", entry );
	}
	if ( len < 0 || (size_t)len >= sizeof( fullPath ) ) {
		return qfalse;
	}
	for ( char *p = fullPath; *p; p++ ) {
		if ( *p == '\\' ) {
			*p = '/';
		}
	}
	return isDir ? ( ScriptFS_IsBlockedDir( fullPath ) ? qfalse : qtrue )
	             : ( FS_ScriptIsProtectedFile( fullPath ) ? qfalse : qtrue );
}

#ifndef _WIN32
static void FS_ScriptListDirPosix(
	int         dirFd,
	const char *basePath,
	const char *subdirs,
	const char *pattern,
	qboolean    bDirSearch,
	qboolean    wantSubs,
	int         depth,
	char      **list,
	int        *nfiles
) {
	DIR           *dir;
	struct dirent *ent;

	if ( depth > 64 || *nfiles >= MAX_FOUND_FILES - 1 ) {
		close( dirFd );
		return;
	}

	dir = fdopendir( dirFd );
	if ( !dir ) {
		close( dirFd );
		return;
	}

	while ( ( ent = readdir( dir ) ) != NULL && *nfiles < MAX_FOUND_FILES - 1 ) {
		struct stat st;
		char        relEntry[MAX_QPATH];
		int         relLen;

		if ( !Q_stricmp( ent->d_name, "." ) || !Q_stricmp( ent->d_name, ".." ) || !Q_stricmp( ent->d_name, "cvs" ) ) {
			continue;
		}
		if ( fstatat( dirfd( dir ), ent->d_name, &st, AT_SYMLINK_NOFOLLOW ) != 0 || S_ISLNK( st.st_mode ) ) {
			continue;
		}

		if ( subdirs[0] ) {
			relLen = snprintf( relEntry, sizeof( relEntry ), "%s/%s", subdirs, ent->d_name );
		} else {
			relLen = snprintf( relEntry, sizeof( relEntry ), "%s", ent->d_name );
		}
		if ( relLen < 0 || (size_t)relLen >= sizeof( relEntry ) ) {
			continue;
		}

		if ( S_ISDIR( st.st_mode ) ) {
			if ( !FS_ScriptEntryAllowed( basePath, relEntry, qtrue ) ) {
				continue;
			}
			if ( bDirSearch ) {
				*nfiles = FS_AddFileToList( relEntry, list, *nfiles );
				continue;
			}
			if ( wantSubs ) {
				int subFd = openat( dirfd( dir ), ent->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC );
				if ( subFd >= 0 ) {
					FS_ScriptListDirPosix( subFd, basePath, relEntry, pattern, qfalse, qtrue, depth + 1, list, nfiles );
				}
			}
			if ( *nfiles < MAX_FOUND_FILES - 1
				&& FS_ScriptEntryAllowed( basePath, relEntry, qfalse )
				&& Com_FilterPath( pattern, relEntry, qfalse ) ) {
				*nfiles = FS_AddFileToList( relEntry, list, *nfiles );
			}
		} else if ( S_ISREG( st.st_mode ) && !bDirSearch ) {
			if ( FS_ScriptEntryAllowed( basePath, relEntry, qfalse )
				&& Com_FilterPath( pattern, relEntry, qfalse ) ) {
				*nfiles = FS_AddFileToList( relEntry, list, *nfiles );
			}
		}
	}

	closedir( dir );
}
#else
static void FS_ScriptListDirWin(
	const char *osDir,
	const char *basePath,
	const char *subdirs,
	const char *pattern,
	qboolean    bDirSearch,
	qboolean    wantSubs,
	int         depth,
	char      **list,
	int        *nfiles
) {
	char             search[MAX_OSPATH];
	WIN32_FIND_DATAA findData;
	HANDLE           hFind;

	if ( depth > 64 || *nfiles >= MAX_FOUND_FILES - 1 ) {
		return;
	}
	{
		int searchLen = snprintf( search, sizeof( search ), "%s\\*", osDir );
		if ( searchLen < 0 || (size_t)searchLen >= sizeof( search ) ) {
			return;
		}
	}

	hFind = FindFirstFileA( search, &findData );
	if ( hFind == INVALID_HANDLE_VALUE ) {
		return;
	}

	do {
		char relEntry[MAX_QPATH];
		int  relLen;

		if ( !Q_stricmp( findData.cFileName, "." ) || !Q_stricmp( findData.cFileName, ".." )
			|| !Q_stricmp( findData.cFileName, "cvs" ) ) {
			continue;
		}
		if ( findData.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT ) {
			continue;
		}

		if ( subdirs[0] ) {
			relLen = snprintf( relEntry, sizeof( relEntry ), "%s/%s", subdirs, findData.cFileName );
		} else {
			relLen = snprintf( relEntry, sizeof( relEntry ), "%s", findData.cFileName );
		}
		if ( relLen < 0 || (size_t)relLen >= sizeof( relEntry ) ) {
			continue;
		}

		if ( findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ) {
			if ( !FS_ScriptEntryAllowed( basePath, relEntry, qtrue ) ) {
				continue;
			}
			if ( bDirSearch ) {
				*nfiles = FS_AddFileToList( relEntry, list, *nfiles );
				continue;
			}
			if ( wantSubs ) {
				char subOsDir[MAX_OSPATH];
				int  subLen = snprintf( subOsDir, sizeof( subOsDir ), "%s\\%s", osDir, findData.cFileName );
				if ( subLen >= 0 && (size_t)subLen < sizeof( subOsDir ) ) {
					FS_ScriptListDirWin( subOsDir, basePath, relEntry, pattern, qfalse, qtrue, depth + 1, list, nfiles );
				}
			}
			if ( *nfiles < MAX_FOUND_FILES - 1
				&& FS_ScriptEntryAllowed( basePath, relEntry, qfalse )
				&& Com_FilterPath( pattern, relEntry, qfalse ) ) {
				*nfiles = FS_AddFileToList( relEntry, list, *nfiles );
			}
		} else if ( !bDirSearch ) {
			if ( FS_ScriptEntryAllowed( basePath, relEntry, qfalse )
				&& Com_FilterPath( pattern, relEntry, qfalse ) ) {
				*nfiles = FS_AddFileToList( relEntry, list, *nfiles );
			}
		}
	} while ( *nfiles < MAX_FOUND_FILES - 1 && FindNextFileA( hFind, &findData ) );

	FindClose( hFind );
}
#endif

/*
=================
FS_ScriptListFiles

Sandboxed directory listing for map scripts (flist).
Enforces physical no-follow containment on every loose search root (including gamedir)
and hides symlinks, reparse points, and protected files/directories.
Sets *numfiles = -1 and returns NULL on policy violation.
=================
*/
char **FS_ScriptListFiles( const char *path, const char *extension, qboolean wantSubs, int *numfiles ) {
	char          normPath[MAX_QPATH];
	char         *list[MAX_FOUND_FILES];
	char        **listCopy;
	int           nfiles = 0;
	int           i;
	size_t        pathLength;
	const char   *pExtension;
	const char   *pExtToken;
	char          currentExtension[MAX_ZPATH];
	char          pattern[MAX_ZPATH + 2];
	qboolean      bDirSearch;
	searchpath_t *search;

	if ( !numfiles ) {
		return NULL;
	}
	*numfiles = 0;

	if ( !fs_searchpaths ) {
		*numfiles = -1;
		return NULL;
	}
	if ( !path
		|| !ScriptFS_NormalizePath( path, fs_gamedir, qfalse, qtrue, qtrue, normPath, sizeof( normPath ) )
		|| ScriptFS_IsBlockedDir( normPath ) ) {
		Com_Printf( S_COLOR_YELLOW "WARNING: script flist refused for \"%s\"\n", path ? path : "" );
		*numfiles = -1;
		return NULL;
	}

	pExtension = extension ? extension : "";
	pathLength = strlen( normPath );

	do {
		size_t extLen;

		pExtToken = strchr( pExtension, ';' );
		if ( pExtToken ) {
			extLen = (size_t)( pExtToken - pExtension );
			if ( extLen >= sizeof( currentExtension ) ) {
				extLen = sizeof( currentExtension ) - 1;
			}
			memcpy( currentExtension, pExtension, extLen );
			currentExtension[extLen] = '\0';
			pExtToken++;
		} else {
			Q_strncpyz( currentExtension, pExtension, sizeof( currentExtension ) );
			extLen = strlen( currentExtension );
		}

		bDirSearch = ( currentExtension[0] == '/' && currentExtension[1] == '\0' ) ? qtrue : qfalse;
		Q_snprintf( pattern, sizeof( pattern ), "*%s", currentExtension );

		for ( search = fs_searchpaths; search; search = search->next ) {
			if ( search->pack ) {
				pack_t       *pak = search->pack;
				fileInPack_t *buildBuffer = pak->buildBuffer;

				if ( !FS_PakIsPure( pak ) ) {
					continue;
				}
				for ( i = 0; i < pak->numfiles && nfiles < MAX_FOUND_FILES - 1; i++ ) {
					const char *name = buildBuffer[i].name;
					const char *rel;
					size_t      relLen;
					char        entry[MAX_ZPATH];

					if ( pathLength > 0 ) {
						if ( Q_stricmpn( name, normPath, (int)pathLength ) != 0 || name[pathLength] != '/' ) {
							continue;
						}
						rel = name + pathLength + 1;
					} else {
						rel = name;
					}

					relLen = strlen( rel );
					if ( relLen == 0 || relLen >= sizeof( entry ) ) {
						continue;
					}

					if ( bDirSearch ) {
						const char *slash = strchr( rel, '/' );
						if ( !slash ) {
							continue;
						}
						memcpy( entry, rel, (size_t)( slash - rel ) );
						entry[slash - rel] = '\0';
						if ( FS_ScriptEntryAllowed( normPath, entry, qtrue ) ) {
							nfiles = FS_AddFileToList( entry, list, nfiles );
						}
					} else {
						if ( rel[relLen - 1] == '/' ) {
							continue;
						}
						if ( !wantSubs && strchr( rel, '/' ) != NULL ) {
							continue;
						}
						if ( extLen > 0 && ( relLen < extLen || Q_stricmp( rel + relLen - extLen, currentExtension ) != 0 ) ) {
							continue;
						}
						memcpy( entry, rel, relLen + 1 );
						if ( FS_ScriptEntryAllowed( normPath, entry, qfalse ) ) {
							nfiles = FS_AddFileToList( entry, list, nfiles );
						}
					}
				}
			} else if ( search->dir ) {
				fsScriptStatus_t st;
#ifndef _WIN32
				int dirFd = -1;
				st = FS_ScriptWalkDirPosix(
					search->dir->path, search->dir->gamedir, normPath, qfalse, &dirFd, NULL, 0
				);
				if ( st == FS_SCRIPT_OK ) {
					FS_ScriptListDirPosix( dirFd, normPath, "", pattern, bDirSearch, wantSubs, 0, list, &nfiles );
				}
#else
				char osDir[MAX_OSPATH];
				st = FS_ScriptWinBuildCheckedPath(
					search->dir->path, search->dir->gamedir, normPath, qfalse, qtrue, osDir, sizeof( osDir ), NULL, 0, NULL
				);
				if ( st == FS_SCRIPT_OK ) {
					FS_ScriptListDirWin( osDir, normPath, "", pattern, bDirSearch, wantSubs, 0, list, &nfiles );
				}
#endif
				if ( st == FS_SCRIPT_POLICY ) {
					for ( i = 0; i < nfiles; i++ ) {
						Z_Free( list[i] );
					}
					Com_Printf( S_COLOR_YELLOW "WARNING: script flist refused for \"%s\"\n", path );
					*numfiles = -1;
					return NULL;
				}
			}
		}

		pExtension = pExtToken;
	} while ( pExtToken );

	*numfiles = nfiles;
	if ( !nfiles ) {
		return NULL;
	}

	listCopy = (char **)Z_Malloc( ( nfiles + 1 ) * sizeof( *listCopy ) );
	for ( i = 0; i < nfiles; i++ ) {
		listCopy[i] = list[i];
	}
	listCopy[i] = NULL;
	return listCopy;
}

/*
=================
FS_FreeFileList
=================
*/
void FS_FreeFileList( char **list ) {
	int		i;

	if ( !fs_searchpaths ) {
		Com_Error( ERR_FATAL, "Filesystem call made without initialization\n" );
	}

	if ( !list ) {
		return;
	}

	for ( i = 0 ; list[i] ; i++ ) {
		Z_Free( list[i] );
	}

	Z_Free( list );
}


/*
================
FS_GetFileList
================
*/
int	FS_GetFileList(  const char *path, const char *extension, char *listbuf, int bufsize ) {
	int		nFiles, i;
	size_t	nTotal, nLen;
	char **pFiles = NULL;

	*listbuf = 0;
	nFiles = 0;
	nTotal = 0;

	if (Q_stricmp(path, "$modlist") == 0) {
		return FS_GetModList(listbuf, bufsize);
	}

	pFiles = FS_ListFiles(path, extension, qfalse, &nFiles);

	for (i =0; i < nFiles; i++) {
		nLen = strlen(pFiles[i]) + 1;
		if (nTotal + nLen + 1 < bufsize) {
			strcpy(listbuf, pFiles[i]);
			listbuf += nLen;
			nTotal += nLen;
		}
		else {
			nFiles = i;
			break;
		}
	}

	FS_FreeFileList(pFiles);

	return nFiles;
}

/*
=======================
Sys_ConcatenateFileLists

mkv: Naive implementation. Concatenates three lists into a
     new list, and frees the old lists from the heap.
bk001129 - from cvs1.17 (mkv)

FIXME TTimo those two should move to common.c next to Sys_ListFiles
=======================
 */
static unsigned int Sys_CountFileList(char **list)
{
	int i = 0;

	if (list)
	{
		while (*list)
		{
			list++;
			i++;
		}
	}
	return i;
}

static char** Sys_ConcatenateFileLists( char **list0, char **list1 )
{
	int totalLength = 0;
	char** cat = NULL, **dst, **src;

	totalLength += Sys_CountFileList(list0);
	totalLength += Sys_CountFileList(list1);

	/* Create new list. */
	dst = cat = (char**)Z_Malloc( ( totalLength + 1 ) * sizeof( char* ) );

	/* Copy over lists. */
	if (list0)
	{
		for (src = list0; *src; src++, dst++)
			*dst = *src;
	}
	if (list1)
	{
		for (src = list1; *src; src++, dst++)
			*dst = *src;
	}

	// Terminate the list
	*dst = NULL;

	// Free our old lists.
	// NOTE: not freeing their content, it's been merged in dst and still being used
	if (list0) Z_Free( list0 );
	if (list1) Z_Free( list1 );

	return cat;
}

/*
================
FS_GetModDescription
================
*/
void FS_GetModDescription( const char *modDir, char *description, int descriptionLen ) {
	fileHandle_t	descHandle;
	char			descPath[MAX_QPATH];
	int				nDescLen;
	FILE			*file;

	Com_sprintf( descPath, sizeof ( descPath ), "%s%cdescription.txt", modDir, PATH_SEP );
	nDescLen = FS_BaseDir_FOpenFileRead( descPath, &descHandle );

	if ( nDescLen > 0 ) {
		file = FS_FileForHandle(descHandle);
		Com_Memset( description, 0, descriptionLen );
		nDescLen = fread(description, 1, descriptionLen, file);
		if (nDescLen >= 0) {
			description[nDescLen] = '\0';
		}
	} else {
		Q_strncpyz( description, modDir, descriptionLen );
	}

	if ( descHandle ) {
		FS_FCloseFile( descHandle );
	}
}

/*
================
FS_GetModList

Returns a list of mod directory names
A mod directory is a peer to baseq3 with a pk3 or pk3dir in it
================
*/
int	FS_GetModList( char *listbuf, int bufsize ) {
	int nMods, i, j, k, nTotal, nLen, nPaks = 0, nDirs = 0, nPakDirs = 0, nPotential, nDescLen;
	char **pFiles = NULL;
	char **pPaks = NULL;
	char **pDirs = NULL;
	char *name, *path;
	char description[MAX_OSPATH];

	int dummy;
	char **pFiles0 = NULL;
	qboolean bDrop = qfalse;

	*listbuf = 0;
	nMods = nTotal = 0;

	// iterate through paths and get list of potential mods
	for (i = 0; i < ARRAY_LEN(fs_pathVars); i++) {
		const cvar_t *pathVar = fs_pathVars[i];

		if (!pathVar || !pathVar->string[0]) {
			continue;
		}

		pFiles0 = Sys_ListFiles(pathVar->string, NULL, NULL, &dummy, qtrue);
		// Sys_ConcatenateFileLists frees the lists so Sys_FreeFileList isn't required
		pFiles = Sys_ConcatenateFileLists(pFiles, pFiles0);
	}

	nPotential = Sys_CountFileList(pFiles);

	for (i = 0; i < nPotential; i++) {
		name = pFiles[i];
		// NOTE: cleaner would involve more changes
		// ignore duplicate mod directories
		if (i != 0) {
			bDrop = qfalse;
			for (j = 0; j < i; j++) {
				if (Q_stricmp(pFiles[j], name) == 0) {
					// this one can be dropped
					bDrop = qtrue;
					break;
				}
			}
		}
		// we also drop "baseq3" "." and ".."
		if (bDrop || Q_stricmp(name, com_basegame->string) == 0 || Q_stricmpn(name, ".", 1) == 0) {
			continue;
		}

		// in order to be a valid mod the directory must contain at least one .pk3 or .pk3dir
		// we didn't keep the information when we merged the directory names, as to what OS Path it was found under
		// so we will try each of them here
		for (j = 0; j < ARRAY_LEN(fs_pathVars); j++) {
			const cvar_t *pathVar = fs_pathVars[j];

			if (!pathVar || !pathVar->string[0]) {
				continue;
			}

			path = FS_BaseDir_BuildOSPath(pathVar->string, name);
			nPaks = nDirs = nPakDirs = 0;
			pPaks = Sys_ListFiles(path, ".pk3", NULL, &nPaks, qfalse);
			pDirs = Sys_ListFiles(path, "/", NULL, &nDirs, qfalse);
			for (k = 0; k < nDirs; k++) {
				// we only want to count directories ending with ".pk3dir"
				if (FS_IsExt(pDirs[k], ".pk3dir", strlen(pDirs[k]))) {
					nPakDirs++;
				}
			}
			// we only use Sys_ListFiles to check whether files are present
			Sys_FreeFileList(pPaks);
			Sys_FreeFileList(pDirs);

			if (nPaks > 0 || nPakDirs > 0) {
				break;
			}
		}

		if (nPaks > 0 || nPakDirs > 0) {
			nLen = strlen(name) + 1;
			// nLen is the length of the mod path
			// we need to see if there is a description available
			FS_GetModDescription(name, description, sizeof(description));
			nDescLen = strlen(description) + 1;

			if (nTotal + nLen + 1 + nDescLen + 1 < bufsize) {
				strcpy(listbuf, name);
				listbuf += nLen;
				strcpy(listbuf, description);
				listbuf += nDescLen;
				nTotal += nLen + nDescLen;
				nMods++;
			} else {
				break;
			}
		}
	}
	Sys_FreeFileList( pFiles );

	return nMods;
}


//============================================================================

/*
================
FS_Dir_f
================
*/
void FS_Dir_f( void ) {
	char	*path;
	const char	*extension;
	char	**dirnames;
	int		ndirs;
	int		i;

	if ( Cmd_Argc() < 2 || Cmd_Argc() > 3 ) {
		Com_Printf( "usage: dir <directory> [extension]\n" );
		return;
	}

	if ( Cmd_Argc() == 2 ) {
		path = Cmd_Argv( 1 );
		extension = "";
	} else {
		path = Cmd_Argv( 1 );
		extension = Cmd_Argv( 2 );
	}

	Com_Printf( "Directory of %s %s\n", path, extension );
	Com_Printf( "---------------\n" );

	dirnames = FS_ListFiles( path, extension, qfalse, &ndirs );

	for ( i = 0; i < ndirs; i++ ) {
		Com_Printf( "%s\n", dirnames[i] );
	}
	FS_FreeFileList( dirnames );
}

/*
===========
FS_ConvertPath
===========
*/
void FS_ConvertPath( char *s ) {
	while (*s) {
		if ( *s == '\\' || *s == ':' ) {
			*s = '/';
		}
		s++;
	}
}

/*
===========
FS_PathCmp

Ignore case and seprator char distinctions
===========
*/
int FS_PathCmp( const char *s1, const char *s2 ) {
	int		c1, c2;

	do {
		c1 = *s1++;
		c2 = *s2++;

		if (c1 >= 'A' && c1 <= 'Z') {
			c1 += ('a' - 'A');
		}
		if (c2 >= 'A' && c2 <= 'Z') {
			c2 += ('a' - 'A');
		}

		if ( c1 == '\\' || c1 == ':' ) {
			c1 = '/';
		}
		if ( c2 == '\\' || c2 == ':' ) {
			c2 = '/';
		}

		if (c1 < c2) {
			return -1;		// strings not equal
		}
		if (c1 > c2) {
			return 1;
		}
	} while (c1);

	return 0;		// strings are equal
}

/*
================
FS_SortFileList
================
*/
void FS_SortFileList(char **filelist, int numfiles) {
	int i, j, k, numsortedfiles;
	char **sortedlist;

	sortedlist = (char**)Z_Malloc( ( numfiles + 1 ) * sizeof( *sortedlist ) );
	sortedlist[0] = NULL;
	numsortedfiles = 0;
	for (i = 0; i < numfiles; i++) {
		for (j = 0; j < numsortedfiles; j++) {
			if (FS_PathCmp(filelist[i], sortedlist[j]) < 0) {
				break;
			}
		}
		for (k = numsortedfiles; k > j; k--) {
			sortedlist[k] = sortedlist[k-1];
		}
		sortedlist[j] = filelist[i];
		numsortedfiles++;
	}
	Com_Memcpy(filelist, sortedlist, numfiles * sizeof( *filelist ) );
	Z_Free(sortedlist);
}

/*
================
FS_NewDir_f
================
*/
void FS_NewDir_f( void ) {
	char	*filter;
	char	**dirnames;
	int		ndirs;
	int		i;

	if ( Cmd_Argc() < 2 ) {
		Com_Printf( "usage: fdir <filter>\n" );
		Com_Printf( "example: fdir *q3dm*.bsp\n");
		return;
	}

	filter = Cmd_Argv( 1 );

	Com_Printf( "---------------\n" );

	dirnames = FS_ListFilteredFiles( "", "", filter, qfalse, &ndirs, qfalse );

	FS_SortFileList(dirnames, ndirs);

	for ( i = 0; i < ndirs; i++ ) {
		FS_ConvertPath(dirnames[i]);
		Com_Printf( "%s\n", dirnames[i] );
	}
	Com_Printf( "%d files listed\n", ndirs );
	FS_FreeFileList( dirnames );
}

/*
============
FS_Path_f

============
*/
void FS_Path_f( void ) {
	searchpath_t	*s;
	int				i;

	Com_Printf( "Current search path:\n" );
	for( s = fs_searchpaths; s; s = s->next ) {
		if( s->pack ) {
			Com_Printf( "%s (%i files)\n", s->pack->pakFilename, s->pack->numfiles );
			if( fs_numServerPaks ) {
				if( !FS_PakIsPure( s->pack ) ) {
					Com_Printf( "    not on the pure list\n" );
				}
				else {
					Com_Printf( "    on the pure list\n" );
				}
			}
		}
		else {
			Com_Printf( "%s/%s\n", s->dir->path, s->dir->gamedir );
		}
	}


	Com_Printf( "\n" );
	for( i = 1; i < MAX_FILE_HANDLES; i++ ) {
		if( fsh[ i ].handleFiles.file.o || fsh[ i ].memData ) {
			Com_Printf( "handle %i: %s\n", i, fsh[ i ].name );
		}
	}
}

/*
============
FS_TouchFile_f
============
*/
void FS_TouchFile_f( void ) {
	fileHandle_t	f;

	if ( Cmd_Argc() != 2 ) {
		Com_Printf( "Usage: touchFile <file>\n" );
		return;
	}

	FS_FOpenFileRead( Cmd_Argv( 1 ), &f, qfalse, qfalse );
	if ( f ) {
		FS_FCloseFile( f );
	}
}

/*
============
FS_FileInGamePak

Added: whether the file a read opens is in one of the games' own pk3s:
pak and a digit (Pak0 to Pak6EnUk and pak7, pak1 to pak5), in main,
mainta or maintt. Not a mod's or a map's pk3, nor a loose file
============
*/
qboolean FS_FileInGamePak(const char *filename)
{
	searchpath_t	*search;
	const pack_t	*pak;

	for (search = fs_searchpaths; search; search = search->next) {
		// (a pak a pure server doesn't allow isn't read: as FS_FOpenFileRead)
		if (search->pack && !FS_PakIsPure(search->pack)) {
			continue;
		}
		if (FS_FOpenFileReadDir(filename, search, NULL, qfalse, qfalse) > 0) {
			pak = search->pack;
			return pak && !Q_stricmpn(pak->pakBasename, "pak", 3) && isdigit((unsigned char)pak->pakBasename[3])
				&& (!Q_stricmp(pak->pakGamename, BASEGAME) || !Q_stricmp(pak->pakGamename, GAME_EXTENSION_MOHTA)
					|| !Q_stricmp(pak->pakGamename, GAME_EXTENSION_BASE_MOHTT));
		}
	}
	return qfalse;
}

/*
============
FS_Which
============
*/

qboolean FS_Which(const char *filename, void *searchPath)
{
	searchpath_t *search = (searchpath_t*)searchPath;

	if(FS_FOpenFileReadDir(filename, search, NULL, qfalse, qfalse) > 0)
	{
		if(search->pack)
		{
			Com_Printf("File \"%s\" found in \"%s\"\n", filename, search->pack->pakFilename);
			return qtrue;
		}
		else if(search->dir)
		{
			Com_Printf( "File \"%s\" found at \"%s\"\n", filename, search->dir->fullpath);
			return qtrue;
		}
	}

	return qfalse;
}

/*
============
FS_Which_f
============
*/
void FS_Which_f( void ) {
	searchpath_t	*search;
	char		*filename;

	filename = Cmd_Argv(1);

	if ( !filename[0] ) {
		Com_Printf( "Usage: which <file>\n" );
		return;
	}

	// qpaths are not supposed to have a leading slash
	if ( filename[0] == '/' || filename[0] == '\\' ) {
		filename++;
	}

	// just wants to see if file is there
	for(search = fs_searchpaths; search; search = search->next)
	{
		if(FS_Which(filename, search))
			return;
	}

	Com_Printf("File not found: \"%s\"\n", filename);
}


//===========================================================================


static int QDECL paksort(const void *a, const void *b) {
	char	*aa, *bb;

	aa = *(char **)a;
	bb = *(char **)b;

	return FS_PathCmp( aa, bb );
}

static void FS_SortOriginalPaks(char **pakfiles, int numfiles, const char** originalPaks, int numOriginalPaks)
{
	int i, j;
	int numSorted = numfiles;
	char* tmp;

	for (i = numfiles - 1; i >= 0; i--)
	{
		for (j = 0; j < numOriginalPaks; j++)
		{
			if (!stricmp(pakfiles[i], originalPaks[j]))
			{
				tmp = pakfiles[numSorted - 1];
				pakfiles[numSorted - 1] = pakfiles[i];
				pakfiles[i] = tmp;
				numSorted--;
			}
		}
	}
}

/*
================
FS_AddGameDirectory

Sets fs_gamedir, adds the directory to the head of the path,
then loads the zip headers
================
*/
void FS_AddGameDirectory(const char *path, const char *dir) {
	searchpath_t	*sp;
	searchpath_t	*search;
	pack_t			*pak;
	char			curpath[MAX_OSPATH + 1], *pakfile;
	int				numfiles;
	char			**pakfiles;
	int				pakfilesi;
	char			**pakfilestmp;
	int				numdirs;
	char			**pakdirs;
	int				pakdirsi;
	char			**pakdirstmp;

	int				pakwhich;
	int				len;

	// Unique
	for ( sp = fs_searchpaths ; sp ; sp = sp->next ) {
		if ( sp->dir && !Q_stricmp(sp->dir->path, path) && !Q_stricmp(sp->dir->gamedir, dir)) {
			return;			// we've already got this one
		}
	}

	Q_strncpyz( fs_gamedir, dir, sizeof( fs_gamedir ) );

	// find all pak files in this directory
	Q_strncpyz(curpath, FS_BaseDir_BuildOSPath(path, dir), sizeof(curpath));

	// Get .pk3 files
	pakfiles = Sys_ListFiles(curpath, ".pk3", NULL, &numfiles, qfalse);

	if ( pakfiles ) {
		qsort( pakfiles, numfiles, sizeof(char*), paksort );
	}

	if ( fs_numServerPaks ) {
		numdirs = 0;
		pakdirs = NULL;
	} else {
		// Get top level directories (we'll filter them later since the Sys_ListFiles filtering is terrible)
		pakdirs = Sys_ListFiles(curpath, "/", NULL, &numdirs, qfalse);

		qsort( pakdirs, numdirs, sizeof(char *), paksort );
	}

	pakfilesi = 0;
	pakdirsi = 0;

	while((pakfilesi < numfiles) || (pakdirsi < numdirs))
	{
		// Check if a pakfile or pakdir comes next
		if (pakfilesi >= numfiles) {
			// We've used all the pakfiles, it must be a pakdir.
			pakwhich = 0;
		}
		else if (pakdirsi >= numdirs) {
			// We've used all the pakdirs, it must be a pakfile.
			pakwhich = 1;
		}
		else {
			// Could be either, compare to see which name comes first
			// Need tmp variables for appropriate indirection for paksort()
			pakfilestmp = &pakfiles[pakfilesi];
			pakdirstmp = &pakdirs[pakdirsi];
			pakwhich = (paksort(pakfilestmp, pakdirstmp) < 0);
		}

		if (pakwhich) {
			// The next .pk3 file is before the next .pk3dir
			pakfile = FS_BuildOSPath(path, dir, pakfiles[pakfilesi]);
			if ((pak = FS_LoadZipFile(pakfile, pakfiles[pakfilesi])) == 0) {
				// This isn't a .pk3! Next!
				pakfilesi++;
				continue;
			}

			Q_strncpyz(pak->pakPathname, curpath, sizeof(pak->pakPathname));
			// store the game name for downloading
			Q_strncpyz(pak->pakGamename, dir, sizeof(pak->pakGamename));

			fs_packFiles += pak->numfiles;

			search = (searchpath_t*)Z_Malloc(sizeof(searchpath_t));
			search->pack = pak;
			search->next = fs_searchpaths;
			fs_searchpaths = search;

			pakfilesi++;
		}
		else {
			// The next .pk3dir is before the next .pk3 file
			// But wait, this could be any directory, we're filtering to only ending with ".pk3dir" here.
			len = strlen(pakdirs[pakdirsi]);
			if (!FS_IsExt(pakdirs[pakdirsi], ".pk3dir", len)) {
				// This isn't a .pk3dir! Next!
				pakdirsi++;
				continue;
			}

			pakfile = FS_BuildOSPath(path, dir, pakdirs[pakdirsi]);

			// add the directory to the search path
			search = (searchpath_t*)Z_Malloc(sizeof(searchpath_t));
			search->dir = (directory_t*)Z_Malloc(sizeof(*search->dir));

			Q_strncpyz(search->dir->path, curpath, sizeof(search->dir->path));	// c:\quake3\baseq3
			Q_strncpyz(search->dir->fullpath, pakfile, sizeof(search->dir->fullpath));	// c:\quake3\baseq3\mypak.pk3dir
			Q_strncpyz(search->dir->gamedir, pakdirs[pakdirsi], sizeof(search->dir->gamedir)); // mypak.pk3dir
			search->dir->caseSensitive = FS_DirIsCaseSensitive(search->dir->fullpath, search->dir->path);

			search->next = fs_searchpaths;
			fs_searchpaths = search;

			pakdirsi++;
		}
	}

	// done
	Sys_FreeFileList( pakfiles );
	Sys_FreeFileList( pakdirs );

	//
	// add the directory to the search path
	//
	search = (searchpath_t*)Z_Malloc (sizeof(searchpath_t));
	search->dir = (directory_t*)Z_Malloc( sizeof( *search->dir ) );

	Q_strncpyz(search->dir->path, path, sizeof(search->dir->path));
	Q_strncpyz(search->dir->fullpath, curpath, sizeof(search->dir->fullpath));
	Q_strncpyz(search->dir->gamedir, dir, sizeof(search->dir->gamedir));
	search->dir->caseSensitive = FS_DirIsCaseSensitive(search->dir->fullpath, search->dir->path);

	search->next = fs_searchpaths;
	fs_searchpaths = search;
}

/*
================
FS_AddGameDirectories
================
*/
static void FS_AddGameDirectories(const char *dir)
{
	// add search path elements in reverse priority order
	for(int i = ARRAY_LEN(fs_pathVars) - 1; i >= 0; i--) {
		const cvar_t *pathVar = fs_pathVars[i];

		if (!pathVar || !pathVar->string[0]) {
			continue;
		}

		FS_AddGameDirectory(pathVar->string, dir);
	}
}

/*
================
FS_idPak
================
*/
qboolean FS_idPak(const char *pak, const char *base ) {
	int i;

	for (i = 0; i < NUM_ID_PAKS; i++) {
		if ( !FS_FilenameCompare(pak, va("%s/pak%d", base, i)) ) {
			break;
		}
	}
	if (i < NUM_ID_PAKS) {
		return qtrue;
	}
	return qfalse;
}

/*
================
FS_CheckDirTraversal

Check whether the string contains stuff like "../" to prevent directory traversal bugs
and return qtrue if it does.
================
*/

qboolean FS_CheckDirTraversal(const char *checkdir)
{
	if(strstr(checkdir, "../") || strstr(checkdir, "..\\"))
		return qtrue;
	
	return qfalse;
}

/*
================
FS_InvalidGameDir

return true if path is a reference to current directory or directory traversal
or a sub-directory
================
*/
qboolean FS_InvalidGameDir( const char *gamedir ) {
	if ( !strcmp( gamedir, "." ) || !strcmp( gamedir, ".." )
		|| strchr( gamedir, '/' ) || strchr( gamedir, '\\' ) ) {
		return qtrue;
	}

	return qfalse;
}

/*
================
FS_ComparePaks

----------------
dlstring == qtrue

Returns a list of pak files that we should download from the server. They all get stored
in the current gamedir and an FS_Restart will be fired up after we download them all.

The string is the format:

@remotename@localname [repeat]

static int		fs_numServerReferencedPaks;
static int		fs_serverReferencedPaks[MAX_SEARCH_PATHS];
static char		*fs_serverReferencedPakNames[MAX_SEARCH_PATHS];

----------------
dlstring == qfalse

we are not interested in a download string format, we want something human-readable
(this is used for diagnostics while connecting to a pure server)

================
*/
qboolean FS_ComparePaks( char *neededpaks, int len, qboolean dlstring ) {
	searchpath_t	*sp;
	qboolean havepak, badchecksum;
	char *origpos = neededpaks;
	int i;

	if (!fs_numServerReferencedPaks)
		return qfalse; // Server didn't send any pack information along

	*neededpaks = 0;

	for ( i = 0 ; i < fs_numServerReferencedPaks ; i++ )
	{
		// Ok, see if we have this pak file
		badchecksum = qfalse;
		havepak = qfalse;

		// never autodownload any of the id paks
		if ( FS_idPak(fs_serverReferencedPakNames[i], com_basegame->string) || FS_idPak(fs_serverReferencedPakNames[i], "missionpack") ) {
			continue;
		}

		// Make sure the server cannot make us write to non-quake3 directories,
		// or split the download list, whose names are separated by '@'.
		if(FS_CheckDirTraversal(fs_serverReferencedPakNames[i]) || strchr(fs_serverReferencedPakNames[i], '@'))
		{
			Com_Printf("WARNING: Invalid download name %s\n", fs_serverReferencedPakNames[i]);
			continue;
		}

		for ( sp = fs_searchpaths ; sp ; sp = sp->next ) {
			if ( sp->pack && sp->pack->checksum == fs_serverReferencedPaks[i] ) {
				havepak = qtrue; // This is it!
				break;
			}
		}

		if ( !havepak && fs_serverReferencedPakNames[i] && *fs_serverReferencedPakNames[i] ) {
			// Don't got it

			if (dlstring)
			{
				// We need this to make sure we won't hit the end of the buffer or the server could
				// overwrite non-pk3 files on clients by writing so much crap into neededpaks that
				// Q_strcat cuts off the .pk3 extension.

				origpos += strlen(origpos);

				// Remote name
				Q_strcat( neededpaks, len, "@");
				Q_strcat( neededpaks, len, fs_serverReferencedPakNames[i] );
				Q_strcat( neededpaks, len, ".pk3" );

				// Local name
				Q_strcat( neededpaks, len, "@");
				// Do we have one with the same name?
				if ( FS_BaseDir_FileExists_HomeData( va( "%s.pk3", fs_serverReferencedPakNames[i] ) ) )
				{
					char st[MAX_ZPATH];
					// We already have one called this, we need to download it to another name
					// Make something up with the checksum in it
					Com_sprintf( st, sizeof( st ), "%s.%08x.pk3", fs_serverReferencedPakNames[i], fs_serverReferencedPaks[i] );
					Q_strcat( neededpaks, len, st );
				}
				else
				{
					Q_strcat( neededpaks, len, fs_serverReferencedPakNames[i] );
					Q_strcat( neededpaks, len, ".pk3" );
				}

				// Find out whether it might have overflowed the buffer and don't add this file to the
				// list if that is the case.
				if(strlen(origpos) + (origpos - neededpaks) >= len - 1)
				{
					*origpos = '\0';
					break;
				}
			}
			else
			{
				Q_strcat( neededpaks, len, fs_serverReferencedPakNames[i] );
				Q_strcat( neededpaks, len, ".pk3" );
				// Do we have one with the same name?
				if ( FS_BaseDir_FileExists_HomeData( va( "%s.pk3", fs_serverReferencedPakNames[i] ) ) )
				{
					Q_strcat( neededpaks, len, " (local file exists with wrong checksum)");
				}
				Q_strcat( neededpaks, len, "\n");
			}
		}
	}

	if ( *neededpaks ) {
		return qtrue;
	}

	return qfalse; // We have them all
}

/*
================
FS_Shutdown

Frees all resources.
================
*/
void FS_Shutdown( qboolean closemfp ) {
	searchpath_t	*p, *next;
	int	i;

	for(i = 0; i < MAX_FILE_HANDLES; i++) {
		if (fsh[i].fileSize || fsh[i].memData) {
			FS_FCloseFile(i);
		}
	}
	FS_ClearBspCache();

	// free everything
	for ( p = fs_searchpaths ; p ; p = next ) {
		next = p->next;

		if ( p->pack ) {
			unzClose(p->pack->handle);
			Z_Free( p->pack->buildBuffer );
			Z_Free( p->pack );
		}
		if ( p->dir ) {
			Z_Free( p->dir );
		}
		Z_Free( p );
	}

	// any FS_ calls will now be an error until reinitialized
	fs_searchpaths = NULL;

	Cmd_RemoveCommand( "path" );
	Cmd_RemoveCommand( "dir" );
	Cmd_RemoveCommand( "fdir" );
	Cmd_RemoveCommand( "touchFile" );

#ifdef FS_MISSING
	if (closemfp) {
		fclose(missingFiles);
	}
#endif
}

#ifndef STANDALONE
extern "C" void Com_AppendCDKey( const char *filename );
extern "C" void Com_ReadCDKey( const char *filename );
#endif

/*
================
FS_ReorderPurePaks
NOTE TTimo: the reordering that happens here is not reflected in the cvars (\cvarlist *pak*)
  this can lead to misleading situations, see https://zerowing.idsoftware.com/bugzilla/show_bug.cgi?id=540
================
*/
static void FS_ReorderPurePaks( void )
{
	searchpath_t *s;
	int i;
	searchpath_t **p_insert_index, // for linked list reordering
		**p_previous; // when doing the scan

	// only relevant when connected to pure server
	if ( !fs_numServerPaks )
		return;

	fs_reordered = qfalse;

	p_insert_index = &fs_searchpaths; // we insert in order at the beginning of the list
	for ( i = 0 ; i < fs_numServerPaks ; i++ ) {
		p_previous = p_insert_index; // track the pointer-to-current-item
		for (s = *p_insert_index; s; s = s->next) {
			// the part of the list before p_insert_index has been sorted already
			if (s->pack && fs_serverPaks[i] == s->pack->checksum) {
				fs_reordered = qtrue;
				// move this element to the insert list
				*p_previous = s->next;
				s->next = *p_insert_index;
				*p_insert_index = s;
				// increment insert list
				p_insert_index = &s->next;
				break; // iterate to next server pack
			}
			p_previous = &s->next;
		}
	}
}

/*
================
FS_AddPathVar
================
*/
static void FS_AddPathVar( cvar_t *pathVar ) {
	if( !pathVar || !*pathVar->string ) {
		return;
	}

	// Check for duplicates
	for( int i = 0; i < ARRAY_LEN( fs_pathVars ); i++ ) {
		if ( fs_pathVars[i] && !Q_stricmp( fs_pathVars[i]->string, pathVar->string ) ) {
			return;
		}
	}

	// Add to first empty slot
	for( int i = 0; i < ARRAY_LEN( fs_pathVars ); i++ ) {
		if ( !fs_pathVars[i] ) {
			fs_pathVars[i] = pathVar;
			return;
		}
	}

	Com_Error( ERR_FATAL, "FS_AddPathVar: exhausted fs_pathVars array" );
}

/*
================
FS_InitPathVars
================
*/
static void FS_InitPathVars( void ) {
	memset( fs_pathVars, 0, sizeof( fs_pathVars ) );

	FS_AddPathVar( fs_homeconfigpath );
	FS_AddPathVar( fs_homedatapath );
	FS_AddPathVar( fs_homestatepath );
	FS_AddPathVar( fs_basepath );
	FS_AddPathVar( fs_apppath );
	FS_AddPathVar( fs_steampath );
	FS_AddPathVar( fs_gogpath );
	FS_AddPathVar( fs_microsoftstorepath );
}

/*
================
FS_Startup
================
*/
static void FS_Startup(const char* gameName)
{
	cvar_t *fs_homepath = Cvar_Get("fs_homepath", "", CVAR_INIT|CVAR_PROTECTED);
	const char *configPath = Sys_DefaultHomeConfigPath();
	const char *dataPath = Sys_DefaultHomeDataPath();
	const char *statePath = Sys_DefaultHomeStatePath();

	if(*(fs_homepath)->string) {
		// Setting fs_homepath manually overrides everything else
		configPath = dataPath = statePath = fs_homepath->string;
	} else if(!*configPath || !*dataPath || !*statePath) {
		// #shouldneverhappen; just a sensible fallback
		configPath = dataPath = statePath = Sys_DefaultInstallPath();
	}

	Com_Printf( "----- FS_Startup -----\n" );

	fs_debug = Cvar_Get( "fs_debug", "0", 0 );
	fs_basepath = Cvar_Get("fs_basepath", Sys_DefaultInstallPath(), CVAR_INIT | CVAR_PROTECTED);
	fs_basegame = Cvar_Get ("fs_basegame", "", CVAR_INIT );
	fs_homeconfigpath = Cvar_Get ("fs_homeconfigpath", configPath, CVAR_INIT|CVAR_PROTECTED );
	fs_homedatapath = Cvar_Get ("fs_homedatapath", dataPath, CVAR_INIT|CVAR_PROTECTED );
	fs_homestatepath = Cvar_Get ("fs_homestatepath", statePath, CVAR_INIT|CVAR_PROTECTED );
	fs_gamedirvar = Cvar_Get ("fs_game", "", CVAR_INIT|CVAR_SYSTEMINFO );
	fs_restrict = Cvar_Get( "fs_restrict", "", CVAR_INIT );
	fs_steampath = Cvar_Get ("fs_steampath", Sys_SteamPath(), CVAR_INIT|CVAR_PROTECTED );
	fs_gogpath = Cvar_Get ("fs_gogpath", Sys_GogPath(), CVAR_INIT|CVAR_PROTECTED );
	fs_microsoftstorepath = Cvar_Get ("fs_microsoftstorepath", Sys_MicrosoftStorePath(), CVAR_INIT|CVAR_PROTECTED );

	// Changed (Project: Omaha's): the binary's folder searched on every platform, not only macOS, after fs_basepath
	// (skipped when it is the same folder): the client ships loose files in <bin>/main (the hitmarker's sounds) that
	// weren't found when fs_basepath points at the game data installed elsewhere (the launcher's "game elsewhere")
	fs_apppath = Cvar_Get ("fs_apppath", Sys_DefaultAppPath(), CVAR_INIT|CVAR_PROTECTED );

	FS_InitPathVars( );

	if (!gameName[0]) {
		Cvar_ForceReset( "com_basegame" );
	}


	if (!FS_FilenameCompare(fs_gamedirvar->string, gameName)) {
		// This is the standard base game. Servers and clients should
		// use "" and not the standard basegame name because this messes
		// up pak file negotiation and lots of other stuff
		Cvar_ForceReset( "fs_game" );
	}

	if (FS_InvalidGameDir(gameName)) {
		Com_Error( ERR_DROP, "Invalid com_basegame '%s'", gameName );
	}
	if (FS_InvalidGameDir(fs_basegame->string)) {
		Com_Error( ERR_DROP, "Invalid fs_basegame '%s'", fs_basegame->string );
	}
	if (FS_InvalidGameDir(fs_gamedirvar->string)) {
		Com_Error( ERR_DROP, "Invalid fs_game '%s'", fs_gamedirvar->string );
	}

	FS_CreatePath(fs_homeconfigpath->string);
	FS_CreatePath(fs_homedatapath->string);
	FS_CreatePath(fs_homestatepath->string);
	FS_AddGameDirectories(gameName);

	// check for additional base game so mods can be based upon other mods
	if ( fs_basegame->string[0] && Q_stricmp( fs_basegame->string, gameName ) ) {
		FS_AddGameDirectories(fs_basegame->string);
	}

	// check for additional game folder for mods
	if ( fs_gamedirvar->string[0] && Q_stricmp( fs_gamedirvar->string, gameName ) ) {
		FS_AddGameDirectories(fs_gamedirvar->string);
	}

#ifndef STANDALONE
	if (!com_standalone->integer) {
		Com_ReadCDKey(com_basegame->string);
		if (fs_gamedirvar->string[0]) {
			Com_AppendCDKey(fs_gamedirvar->string);
		}
	}
#endif

	fs_mapdir = Cvar_Get( "mapdir", "", 0 );
	fs_filedir = Cvar_Get( "fs_filedir", FS_BuildOSPath( fs_basepath->string, fs_gamedir, "/maps/" ), CVAR_PROTECTED );

	// add our commands
	Cmd_AddCommand ("path", FS_Path_f);
	Cmd_AddCommand ("dir", FS_Dir_f );
	Cmd_AddCommand ("fdir", FS_NewDir_f );
	Cmd_AddCommand ("touchFile", FS_TouchFile_f );
	Cmd_AddCommand ("which", FS_Which_f );

	Sys_Mkdir(fs_homepath->string);

	// https://zerowing.idsoftware.com/bugzilla/show_bug.cgi?id=506
	// reorder the pure pk3 files according to server order
	FS_ReorderPurePaks();

	// print the current search paths
	FS_Path_f();

	fs_gamedirvar->modified = qfalse; // We just loaded, it's not modified

	Com_Printf( "----------------------\n" );

#ifdef FS_MISSING
	if (missingFiles == NULL) {
		missingFiles = Sys_FOpen( "\\missing.txt", "ab" );
	}
#endif
	Com_Printf( "%d files in pk3 files\n", fs_packFiles );

	SaveRegistryInfo( qtrue, "basepath", fs_basepath->string, 128 );
}

#ifndef STANDALONE
/*
===================
FS_CheckPak0

Check whether any of the original id pak files is present,
and start up in standalone mode, if there are none and a
different com_basegame was set.
Note: If you're building a game that doesn't depend on the
Q3 media pak0.pk3, you'll want to remove this by defining
STANDALONE in q_shared.h
===================
*/
static void FS_CheckPak0( void )
{
	// Not implemented anymore.
	// There are so many different version of pak files (depending on MOH:AA language)
	// That it would be time-consuming to track all the different versions
	// So, STUB function from now
}
#endif

/*
=====================
FS_SetRestrictions
=====================
*/
void FS_SetRestrictions( void ) {

}

/*
=====================
FS_GamePureChecksum

Returns the checksum of the pk3 from which the server loaded the qagame.qvm
=====================
*/
const char *FS_GamePureChecksum( void ) {
	static char	info[MAX_STRING_TOKENS];
	searchpath_t *search;

	info[0] = 0;

	for ( search = fs_searchpaths ; search ; search = search->next ) {
		// is the element a pak file?
		if ( search->pack ) {
			if (search->pack->referenced & FS_QAGAME_REF) {
				Com_sprintf(info, sizeof(info), "%d", search->pack->checksum);
			}
		}
	}

	return info;
}

/*
=====================
FS_LoadedPakChecksums

Returns a space separated string containing the checksums of all loaded pk3 files.
Servers with sv_pure set will get this string and pass it to clients.
=====================
*/
const char *FS_LoadedPakChecksums( void ) {
	static char	info[BIG_INFO_STRING];
	searchpath_t	*search;

	info[0] = 0;

	for ( search = fs_searchpaths ; search ; search = search->next ) {
		// is the element a pak file?
		if ( !search->pack ) {
			continue;
		}

		Q_strcat( info, sizeof( info ), va("%i ", search->pack->checksum ) );
	}

	return info;
}

/*
=====================
FS_LoadedPakNames

Returns a space separated string containing the names of all loaded pk3 files.
Servers with sv_pure set will get this string and pass it to clients.
=====================
*/
const char *FS_LoadedPakNames( void ) {
	static char	info[BIG_INFO_STRING];
	searchpath_t	*search;

	info[0] = 0;

	for ( search = fs_searchpaths ; search ; search = search->next ) {
		// is the element a pak file?
		if ( !search->pack ) {
			continue;
		}

		if (*info) {
			Q_strcat(info, sizeof( info ), " " );
		}
		Q_strcat( info, sizeof( info ), search->pack->pakBasename );
	}

	return info;
}

/*
=====================
FS_LoadedPakPureChecksums

Returns a space separated string containing the pure checksums of all loaded pk3 files.
Servers with sv_pure use these checksums to compare with the checksums the clients send
back to the server.
=====================
*/
const char *FS_LoadedPakPureChecksums( void ) {
	static char	info[BIG_INFO_STRING];
	searchpath_t	*search;

	info[0] = 0;

	for ( search = fs_searchpaths ; search ; search = search->next ) {
		// is the element a pak file?
		if ( !search->pack ) {
			continue;
		}

		Q_strcat( info, sizeof( info ), va("%i ", search->pack->pure_checksum ) );
	}

	return info;
}

/*
=====================
FS_ReferencedPakChecksums

Returns a space separated string containing the checksums of all referenced pk3 files.
The server will send this to the clients so they can check which files should be auto-downloaded.
=====================
*/
const char *FS_ReferencedPakChecksums( void ) {
	static char	info[BIG_INFO_STRING];
	searchpath_t *search;

	info[0] = 0;


	for ( search = fs_searchpaths ; search ; search = search->next ) {
		// is the element a pak file?
		if ( search->pack ) {
			if (search->pack->referenced || Q_stricmpn(search->pack->pakGamename, com_basegame->string, strlen(com_basegame->string))) {
				Q_strcat( info, sizeof( info ), va("%i ", search->pack->checksum ) );
			}
		}
	}

	return info;
}

/*
=====================
FS_ReferencedPakPureChecksums

Returns a space separated string containing the pure checksums of all referenced pk3 files.
Servers with sv_pure set will get this string back from clients for pure validation

The string has a specific order, "cgame ui @ ref1 ref2 ref3 ..."
=====================
*/
const char *FS_ReferencedPakPureChecksums( void ) {
	static char	info[BIG_INFO_STRING];
	searchpath_t	*search;
	int nFlags, numPaks, checksum;

	info[0] = 0;

	checksum = fs_checksumFeed;
	numPaks = 0;
	for (nFlags = FS_GENERAL_REF; nFlags; nFlags = nFlags >> 1) {
		/*
		if (nFlags & FS_GENERAL_REF) {
			// add a delimter between must haves and general refs
			//Q_strcat(info, sizeof(info), "@ ");
			info[strlen(info)+1] = '\0';
			info[strlen(info)+2] = '\0';
			info[strlen(info)] = '@';
			info[strlen(info)] = ' ';
		}
		*/
		for ( search = fs_searchpaths ; search ; search = search->next ) {
			// is the element a pak file and has it been referenced based on flag?
			if ( search->pack && (search->pack->referenced & nFlags)) {
				Q_strcat( info, sizeof( info ), va("%i ", search->pack->pure_checksum ) );
				if (nFlags & (FS_CGAME_REF | FS_UI_REF)) {
					break;
				}
				checksum ^= search->pack->pure_checksum;
				numPaks++;
			}
		}
	}
	// last checksum is the encoded number of referenced pk3s
	checksum ^= numPaks;
	Q_strcat( info, sizeof( info ), va("%i ", checksum ) );

	return info;
}

/*
=====================
FS_ReferencedPakNames

Returns a space separated string containing the names of all referenced pk3 files.
The server will send this to the clients so they can check which files should be auto-downloaded.
=====================
*/
const char *FS_ReferencedPakNames( void ) {
	static char	info[BIG_INFO_STRING];
	searchpath_t	*search;

	info[0] = 0;

	// we want to return ALL pk3's from the fs_game path
	// and referenced one's from baseq3
	for ( search = fs_searchpaths ; search ; search = search->next ) {
		// is the element a pak file?
		if ( search->pack ) {
			if (*info) {
				Q_strcat(info, sizeof( info ), " " );
			}
			if (search->pack->referenced || Q_stricmpn(search->pack->pakGamename, com_basegame->string, strlen(com_basegame->string))) {
				Q_strcat( info, sizeof( info ), search->pack->pakGamename );
				Q_strcat( info, sizeof( info ), "/" );
				Q_strcat( info, sizeof( info ), search->pack->pakBasename );
			}
		}
	}

	return info;
}

/*
=====================
FS_ClearPakReferences
=====================
*/
void FS_ClearPakReferences( int flags ) {
	searchpath_t *search;

	if ( !flags ) {
		flags = -1;
	}
	for ( search = fs_searchpaths; search; search = search->next ) {
		// is the element a pak file and has it been referenced?
		if ( search->pack ) {
			search->pack->referenced &= ~flags;
		}
	}
}


/*
=====================
FS_PureServerSetLoadedPaks

If the string is empty, all data sources will be allowed.
If not empty, only pk3 files that match one of the space
separated checksums will be checked for files, with the
exception of .cfg and .dat files.
=====================
*/
void FS_PureServerSetLoadedPaks( const char *pakSums, const char *pakNames ) {
	int		i, c, d;

	Cmd_TokenizeString( pakSums );

	c = Cmd_Argc();
	if ( c > MAX_SEARCH_PATHS ) {
		c = MAX_SEARCH_PATHS;
	}

	fs_numServerPaks = c;

	for ( i = 0 ; i < c ; i++ ) {
		fs_serverPaks[i] = atoi( Cmd_Argv( i ) );
	}

	if (fs_numServerPaks) {
		Com_DPrintf( "Connected to a pure server.\n" );
	}
	else
	{
		if (fs_reordered)
		{
			// https://zerowing.idsoftware.com/bugzilla/show_bug.cgi?id=540
			// force a restart to make sure the search order will be correct
			Com_DPrintf( "FS search reorder is required\n" );
			FS_Restart(fs_checksumFeed);
			return;
		}
	}

	for ( i = 0 ; i < c ; i++ ) {
		if (fs_serverPakNames[i]) {
			Z_Free(fs_serverPakNames[i]);
		}
		fs_serverPakNames[i] = NULL;
	}
	if ( pakNames && *pakNames ) {
		Cmd_TokenizeString( pakNames );

		d = Cmd_Argc();
		if ( d > MAX_SEARCH_PATHS ) {
			d = MAX_SEARCH_PATHS;
		}

		for ( i = 0 ; i < d ; i++ ) {
			fs_serverPakNames[i] = CopyString( Cmd_Argv( i ) );
		}
	}
}

/*
=====================
FS_PureServerSetReferencedPaks

The checksums and names of the pk3 files referenced at the server
are sent to the client and stored here. The client will use these
checksums to see if any pk3 files need to be auto-downloaded.
=====================
*/
void FS_PureServerSetReferencedPaks( const char *pakSums, const char *pakNames ) {
	int		i, c, d = 0;

	Cmd_TokenizeString( pakSums );

	c = Cmd_Argc();
	if ( c > MAX_SEARCH_PATHS ) {
		c = MAX_SEARCH_PATHS;
	}

	for ( i = 0 ; i < c ; i++ ) {
		fs_serverReferencedPaks[i] = atoi( Cmd_Argv( i ) );
	}

	for (i = 0 ; i < sizeof(fs_serverReferencedPakNames) / sizeof(*fs_serverReferencedPakNames); i++)
	{
		if(fs_serverReferencedPakNames[i])
			Z_Free(fs_serverReferencedPakNames[i]);

		fs_serverReferencedPakNames[i] = NULL;
	}

	if ( pakNames && *pakNames ) {
		Cmd_TokenizeString( pakNames );

		d = Cmd_Argc();

		if(d > c)
			d = c;

		for ( i = 0 ; i < d ; i++ ) {
			fs_serverReferencedPakNames[i] = CopyString( Cmd_Argv( i ) );
		}
	}

	// ensure that there are as many checksums as there are pak names.
	if(d < c)
		c = d;

	fs_numServerReferencedPaks = c;
}

/*
================
FS_InitFilesystem

Called only at initial startup, not when the filesystem
is resetting due to a game change
================
*/
void FS_InitFilesystem( void ) {
	// allow command line parms to override our defaults
	// we have to specially handle this, because normal command
	// line variable sets don't happen until after the filesystem
	// has already been initialized
	Com_StartupVariable("fs_basepath");
	Com_StartupVariable("fs_homepath");
	Com_StartupVariable("fs_homeconfigpath");
	Com_StartupVariable("fs_homedatapath");
	Com_StartupVariable("fs_homestatepath");
	Com_StartupVariable("fs_game");
    Com_StartupVariable("fs_restrict");

	if(!FS_FilenameCompare(Cvar_VariableString("fs_game"), com_basegame->string))
		Cvar_Set("fs_game", "");

	// try to start up normally
	FS_Startup(com_basegame->string);
	FS_SetRestrictions();

#ifndef STANDALONE
	FS_CheckPak0( );
#endif

	// if we can't find default.cfg, assume that the paths are
	// busted and error out now, rather than getting an unreadable
	// graphics screen when the font fails to load
	if ( FS_ReadFile( "default.cfg", NULL ) <= 0 ) {
		Com_Error( ERR_FATAL, "Couldn't load default.cfg" );
	}

	Q_strncpyz(lastValidBase, fs_basepath->string, sizeof(lastValidBase));
	Q_strncpyz(lastValidComBaseGame, com_basegame->string, sizeof(lastValidComBaseGame));
	Q_strncpyz(lastValidFsBaseGame, fs_basegame->string, sizeof(lastValidFsBaseGame));
	Q_strncpyz(lastValidGame, fs_gamedirvar->string, sizeof(lastValidGame));
}

/*
================
FS_Restart
================
*/
void FS_Restart( int checksumFeed ) {

	// free anything we currently have loaded
	FS_Shutdown(qfalse);

	// set the checksum feed
	fs_checksumFeed = checksumFeed;

	// clear pak references
	FS_ClearPakReferences(0);

	// try to start up normally
	FS_Startup(com_basegame->string);

#ifndef STANDALONE
	FS_CheckPak0( );
#endif

	// if we can't find default.cfg, assume that the paths are
	// busted and error out now, rather than getting an unreadable
	// graphics screen when the font fails to load
	if( FS_ReadFile( "default.cfg", NULL ) <= 0 ) {
		// this might happen when connecting to a pure server not using BASEGAME/pak0.pk3
		// (for instance a TA demo server)
		if (lastValidBase[0]) {
			FS_PureServerSetLoadedPaks("", "");
			Cvar_Set("fs_basepath", lastValidBase);
			Cvar_Set("fs_gamedirvar", lastValidGame);
			lastValidBase[0] = '\0';
			lastValidGame[0] = '\0';
			FS_Restart(checksumFeed);
			Com_Error( ERR_DROP, "Invalid game folder\n" );
			return;
		}
		Com_Error( ERR_FATAL, "Couldn't load default.cfg" );
	}

	// Com_GameRestart executes it itself, after Cvar_Restart and default.cfg
	if ( Q_stricmp(fs_gamedirvar->string, lastValidGame) && !com_gameRestarting ) {
		// skip the q3config.cfg if "safe" is on the command line
		if ( !Com_SafeMode() ) {
			Com_ExecuteConfigFile( EXEC_APPEND );
		}
	}

	Q_strncpyz(lastValidBase, fs_basepath->string, sizeof(lastValidBase));
	Q_strncpyz(lastValidGame, fs_gamedirvar->string, sizeof(lastValidGame));

}


/*
=================
FS_ConditionalRestart

Restart if necessary
Return qtrue if restarting due to game directory changed, qfalse otherwise
=================
*/
qboolean FS_ConditionalRestart(int checksumFeed, qboolean disconnect)
{
	if(fs_gamedirvar->modified)
	{
		if(FS_FilenameCompare(lastValidGame, fs_gamedirvar->string) &&
				(*lastValidGame || FS_FilenameCompare(fs_gamedirvar->string, com_basegame->string)) &&
				(*fs_gamedirvar->string || FS_FilenameCompare(lastValidGame, com_basegame->string)))
		{
			Com_GameRestart(checksumFeed, disconnect);
			return qtrue;
		}
		else
			fs_gamedirvar->modified = qfalse;
	}

	if(checksumFeed != fs_checksumFeed)
		FS_Restart(checksumFeed);
	else if(fs_numServerPaks && !fs_reordered)
		FS_ReorderPurePaks();

	return qfalse;
}

/*
========================================================================================

Handle based file calls for virtual machines

========================================================================================
*/

int		FS_FOpenFileByMode( const char *qpath, fileHandle_t *f, fsMode_t mode ) {
	int		r;
	qboolean	sync;

	sync = qfalse;

	switch( mode ) {
		case FS_READ:
			r = FS_FOpenFileRead( qpath, f, qtrue, qfalse );
			break;
		case FS_WRITE:
			*f = FS_FOpenFileWrite_HomeData( qpath );
			r = 0;
			if (*f == 0) {
				r = -1;
			}
			break;
		case FS_APPEND_SYNC:
			sync = qtrue;
		case FS_APPEND:
			*f = FS_FOpenFileAppend_HomeData( qpath );
			r = 0;
			if (*f == 0) {
				r = -1;
			}
			break;
		default:
			Com_Error( ERR_FATAL, "FS_FOpenFileByMode: bad mode" );
			return -1;
	}

	if (!f) {
		return r;
	}

	if ( *f ) {
		fsh[*f].fileSize = r;
	}
	fsh[*f].handleSync = sync;

	return r;
}

int		FS_FTell( fileHandle_t f ) {
	int pos;
	if (f > 0 && f < MAX_FILE_HANDLES && fsh[f].memData) {
		return (int)fsh[f].memPos;
	}
	if (fsh[f].zipFile == qtrue) {
		pos = unztell(fsh[f].handleFiles.file.z);
	} else {
		pos = ftell(fsh[f].handleFiles.file.o);
	}
	return pos;
}

int	FS_Flush( fileHandle_t f ) {
	if ( f <= 0 || f >= MAX_FILE_HANDLES || fsh[f].memData || !fsh[f].handleFiles.file.o ) {
		return EOF;
	}
	return fflush( fsh[f].handleFiles.file.o );
}

void	FS_FilenameCompletion( const char *dir, const char *ext,
		qboolean stripExt, void(*callback)(const char *s), qboolean allowNonPureFilesOnDisk, qboolean wantSubs ) {
	char	**filenames;
	int		nfiles;
	int		i;
	char	filename[ MAX_STRING_CHARS ];

	// Changed: the files in the folders under dir too, if wantSubs
	filenames = FS_ListFilteredFiles( dir, ext, NULL, wantSubs, &nfiles, allowNonPureFilesOnDisk );

	FS_SortFileList( filenames, nfiles );

	for( i = 0; i < nfiles; i++ ) {
		FS_ConvertPath( filenames[ i ] );
		Q_strncpyz( filename, filenames[ i ], MAX_STRING_CHARS );

		if( stripExt ) {
			COM_StripExtension(filename, filename, sizeof(filename));
		}

		callback( filename );
	}
	FS_FreeFileList( filenames );
}

const char *FS_GetCurrentGameDir(void)
{
	if(fs_gamedir[0])
		return fs_gamedir;

	return com_basegame->string;
}

#define ABSOLUTE_NAME_START 3

void FS_GetRelativeFilename( const char *currentDirectory, const char *absoluteFilename, char *out, size_t destlen )
{
	// declarations - put here so this should work in a C compiler
	int afMarker = 0, rfMarker = 0;
	size_t cdLen = 0, afLen = 0;
	int i = 0;
	int levels = 0;
	cdLen = strlen( currentDirectory );
	afLen = strlen( absoluteFilename );

	// make sure the names are not too long or too short
	if( cdLen > destlen || cdLen < ABSOLUTE_NAME_START + 1 ||
		afLen > destlen || afLen < ABSOLUTE_NAME_START + 1 )
	{
		return;
	}

	// Handle DOS names that are on different drives:
	if( currentDirectory[ 0 ] != absoluteFilename[ 0 ] )
	{
		// not on the same drive, so only absolute filename will do
		strncpy( out, absoluteFilename, destlen );
		return;
	}

	// they are on the same drive, find out how much of the current directory
	// is in the absolute filename
	i = ABSOLUTE_NAME_START;
	while( i < afLen && i < cdLen )
	{
		if( currentDirectory[ i ] == absoluteFilename[ i ]
			|| currentDirectory[ i ] == '\\' && absoluteFilename[ i ] == '/'
			|| currentDirectory[ i ] == '/' && absoluteFilename[ i ] == '\\' )
		{
			i++;
		}
		else
		{
			break;
		}
	}
	if( i == cdLen )
	{
		if( absoluteFilename[ i ] == '\\' || absoluteFilename[ i - 1 ] == '\\'
			|| absoluteFilename[ i ] == '/' || absoluteFilename[ i - 1 ] == '/' )
		{
			// the whole current directory name is in the file name,
			// so we just trim off the current directory name to get the
			// current file name.
			if( absoluteFilename[ i ] == '\\' || absoluteFilename[ i ] == '/' )
			{
				// a directory name might have a trailing slash but a relative
				// file name should not have a leading one...
				i++;
			}

			strncpy( out, &absoluteFilename[ i ], destlen );
			return;
		}
	}
	// The file is not in a child directory of the current directory, so we
	// need to step back the appropriate number of parent directories by
	// using "..\"s.  First find out how many levels deeper we are than the
	// common directory
	afMarker = i;
	levels = 1;
	// count the number of directory levels we have to go up to get to the
	// common directory
	while( i < cdLen )
	{
		i++;
		if( currentDirectory[ i ] == '\\' || currentDirectory[ i ] == '/' )
		{
			// make sure it's not a trailing slash
			i++;
			if( currentDirectory[ i ] != '\0' )
			{
				levels++;
			}
		}
	}
	// move the absolute filename marker back to the start of the directory name
	// that it has stopped in.
	while( afMarker > 0 && absoluteFilename[ afMarker - 1 ] != '\\' && absoluteFilename[ afMarker - 1 ] != '/' )
	{
		afMarker--;
	}
	// check that the result will not be too long
	if( levels * 3 + afLen - afMarker > destlen )
	{
		return;
	}

	// add the appropriate number of "..\"s.
	rfMarker = 0;
	for( i = 0; i < levels; i++ )
	{
		out[ rfMarker++ ] = '.';
		out[ rfMarker++ ] = '.';
		out[ rfMarker++ ] = PATH_SEP;
	}

	// copy the rest of the filename into the result string
	strcpy( &out[ rfMarker ], &absoluteFilename[ afMarker ] );
}

/*
===========
FS_FileNewer

Check if source is newer than destination
===========
*/
qboolean FS_FileNewer(const char* source, const char* destination)
{
    return qfalse;
}


/*
===========
FS_CanonicalFilename

===========
*/
void FS_CanonicalFilename(char* filename)
{
	char* source;
	char* dest;

	dest = filename;

    for(source = filename; *source; source++)
    {
		switch (*source) {
		case '\t':
		case ' ':
			break;
		case '\n':
		case '\r':
			*filename = 0;
			break;
		case '/':
		case '\\':
			if (dest == filename) {
				*filename = 0;
				return;
			}

			if (*(dest - 1) != '/') {
				*dest = '/';
				dest++;
			}
			break;
		default:
			*dest = tolower(*source);
			dest++;
			break;
		}
    }

	*dest = 0;
}
