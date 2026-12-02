/*

ZPAQ Total Commander plug-in
ZPAQ-ng 2.11 - 2026-12-02

*/










// zpaq.cpp - Journaling incremental deduplicating archiver

#include "versions.h"
#include <memory>
/*
  This software is provided as-is, with no warranty.
  I, Matt Mahoney, release this software into
  the public domain.   This applies worldwide.
  In some countries this may not be legally possible; if so:
  I grant anyone the right to use this software for any purpose,
  without any conditions, unless such conditions are required by law.

zpaq is a journaling (append-only) archiver for incremental backups.
Files are added only when the last-modified date has changed. Both the old
and new versions are saved. You can extract from old versions of the
archive by specifying a date or version number. zpaq supports 5
compression levels, deduplication, AES-256 encryption, and multi-threading
using an open, self-describing format for backward and forward
compatibility in Windows and Linux. See zpaq.pod for usage.
Undocumented options:

  -method x...  Advanced compression modes, see libzpaq.h
  -method s...  same as x but in streaming mode.
  -detailed     show fragment IDs in list.

TO COMPILE:

This program needs libzpaq from http://mattmahoney.net/zpaq/
Recommended compile for Windows with MinGW:

  g++ -O3 zpaq.cpp libzpaq.cpp -o zpaq

With Visual C++:

  cl /O2 /EHsc zpaq.cpp libzpaq.cpp advapi32.lib

For Linux:

  g++ -O3 -Dunix zpaq.cpp libzpaq.cpp -pthread -o zpaq

For BSD or OS/X

  g++ -O3 -Dunix -DBSD zpaq.cpp libzpaq.cpp -pthread -o zpaq

Possible options:

  -o         Name of output executable.
  -O3 or /O2 Optimize (faster).
  /EHsc      Enable exception handing in VC++ (required).
  -s         Strip debugging symbols. Smaller executable.
  /arch:SSE2 Assume x86 processor with SSE2. Otherwise use -DNOJIT.
  -msse2     Same. Implied by -m64 for a x86-64 target.
  -DNOJIT    Don't assume x86 with SSE2 for libzpaq. Slower (disables JIT).
  -static    Don't assume C++ runtime on target. Bigger executable but safer.
  -Dunix     Not Windows. Sometimes automatic in Linux. Needed for Mac OS/X.
  -fopenmp   Parallel divsufsort (faster, implies -pthread, broken in MinGW).
  -pthread   Required in Linux, implied by -fopenmp.
  -DDEBUG    Enable run time checks and help screen for undocumented options.
  -DPTHREAD  Use Pthreads instead of Windows threads. Requires pthreadGC2.dll
             or pthreadVC2.dll from http://sourceware.org/pthreads-win32/
  -Dunixtest To make -Dunix work in Windows with MinGW.
  -Wl,--large-address-aware  To make 3 GB available in 32 bit Windows.
  -DXP       Support Windows XP (disables alternate data stream handling).

*/
#define _FILE_OFFSET_BITS 64  // In Linux make sizeof(off_t) == 8
//#define UNICODE  // For Windows
#include "libzpaq.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <string>
#include <sstream>
#include <vector>
#include <map>
#include <set>
#include <deque>
#include <list>
#include <utility>
#include <algorithm>
#include <stack>
#include <stdexcept>
#include <fcntl.h>

#ifndef DEBUG
#define NDEBUG 1
#endif
#include <assert.h>

#ifndef _WIN32_WINNT
	#define _WIN32_WINNT 0x0500
#endif
//#define WINVER 0x0400
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include "build_info.h"
#include <io.h>

#ifdef _MSC_VER  // use local file, due to missing C99 data types in older MSVC versions
	#include "stdint.h"
#else
	#include <stdint.h>
#endif
#include "commctrl.h" // for config dialog tooltips
#include "SimpleIni.h"
#define wcx_export __declspec(dllexport)
#include "wcxhead.h"
#include "Resource.h"

using std::string;
using std::vector;
using std::map;
using std::min;
using std::max;
using libzpaq::StringBuffer;

// Handle errors in libzpaq and elsewhere
void libzpaq::error(const char* msg) {
	if (strstr(msg, "ut of memory"))
		throw std::bad_alloc();
	throw std::runtime_error(msg);
}
using libzpaq::error;

// Portable thread types and functions for Windows and Linux. Use like this:
//
// // Create mutex for locking thread-unsafe code
// Mutex mutex;            // shared by all threads
// init_mutex(mutex);      // initialize in unlocked state
// Semaphore sem(n);       // n >= 0 is initial state
//
// // Declare a thread function
// ThreadReturn thread(void *arg) {  // arg points to in/out parameters
//   lock(mutex);          // wait if another thread has it first
//   release(mutex);       // allow another waiting thread to continue
//   sem.wait();           // wait until n>0, then --n
//   sem.signal();         // ++n to allow waiting threads to continue
//   return 0;             // must return 0 to exit thread
// }
//
// // Start a thread
// ThreadID tid;
// run(tid, thread, &arg); // runs in parallel
// join(tid);              // wait for thread to return
// destroy_mutex(mutex);   // deallocate resources used by mutex
// sem.destroy();          // deallocate resources used by semaphore

typedef DWORD ThreadReturn;
#ifndef ZPAQ_START_THREAD
#define ZPAQ_START_THREAD(role, fn, job) CreateThread(nullptr, 0, fn, job, 0, nullptr)
#endif
typedef HANDLE ThreadID;
void run(ThreadID& tid, LPTHREAD_START_ROUTINE f, void* arg) {
	tid=CreateThread(NULL, 0, f, arg, 0, NULL);
	if (tid==NULL)
		error("CreateThread failed");
}
void join(ThreadID& tid) {WaitForSingleObject(tid, INFINITE);}
struct Mutex {
    HANDLE value = nullptr;
    operator HANDLE() const { return value; }
    ~Mutex() { if (value) CloseHandle(value); }
};
void init_mutex(Mutex& m) {m.value=CreateMutex(NULL, FALSE, NULL); if (!m.value) throw std::bad_alloc();}
void lock(Mutex& m) {WaitForSingleObject(m, INFINITE);}
void release(Mutex& m) {ReleaseMutex(m);}


class Semaphore {
public:
	enum {MAXCOUNT=2000000000};
	Semaphore(): h(NULL) {}
	void init(int n) {assert(!h); h=CreateSemaphore(NULL, n, MAXCOUNT, NULL); if (!h) throw std::bad_alloc();}
	~Semaphore() { if (h) CloseHandle(h); }
	int wait() {assert(h); return WaitForSingleObject(h, INFINITE);}
	void signal() {assert(h); ReleaseSemaphore(h, 1, NULL);}
private:
	HANDLE h;  // Windows semaphore
};


#ifdef _MSC_VER  // Microsoft C++
	#define fseeko(a,b,c) _fseeki64(a,b,c)
	#define ftello(a) _ftelli64(a)
#else
	#ifndef unix
		#ifndef fseeko
			#define fseeko(a,b,c) fseeko64(a,b,c)
		#endif
		#ifndef ftello
			#define ftello(a) ftello64(a)
		#endif
	#endif
#endif

// signed size of a string or vector
template <typename T> int size(const T& x) {
	return x.size();
}















/////////////////////////////
// WCX plug-in specific
/////////////////////////////
#define FONT_MIN 8
#define FONT_MAX 11
#define DIRSTRING_LIMIT 255
#define MPART_DIGITS_MIN 2
#define MPART_DIGITS_MAX 9
#define VERSION_DIGITS 8
#define COMPRESSION_LEVELS 6
#define BLOCK_SIZE_DEFAULT 0xFF
#define BLOCK_SIZE_DEFAULT_STR "255"
#define BLOCK_SIZE_MAX 6
#define BLOCK_SIZE_MAX_HIDDEN 11

typedef std::pair<std::wstring,string> lang_pair;
#define str_pair(X) std::make_pair(std::wstring(X), string());

typedef enum __STREAM_INFO_LEVELS {
	_FindStreamInfoStandard,
	_FindStreamInfoMaxInfoLevel
} ___STREAM_INFO_LEVELS;
typedef struct __WIN32_FIND_STREAM_DATA {
	LARGE_INTEGER StreamSize;
	WCHAR cStreamName[MAX_PATH + 36];
} ___WIN32_FIND_STREAM_DATA;
typedef HANDLE (WINAPI *FFSW)(LPCWSTR, ___STREAM_INFO_LEVELS, LPVOID, DWORD);
typedef BOOL (WINAPI *FNSW)(HANDLE, LPVOID);

/////////////////////////////
// global variables
/////////////////////////////
FFSW ffsw = NULL;
FNSW fnsw = NULL;

// use CompareStringEx on Vista or higher
typedef int (WINAPI *CSEX)(LPCWSTR, DWORD, LPCWSTR, int, LPCWSTR, int, LPVOID, LPVOID, LPARAM);
CSEX csex = NULL;

// Shared settings and translations stay stable through each WCX call, including
// its worker threads. Full-state extraction can re-enter WCX on the same thread.
static SRWLOCK settings_lock = SRWLOCK_INIT;
static thread_local unsigned settings_read_depth = 0;
struct SettingsRead {
    SettingsRead() { if (settings_read_depth++ == 0) AcquireSRWLockShared(&settings_lock); }
    ~SettingsRead() { if (--settings_read_depth == 0) ReleaseSRWLockShared(&settings_lock); }
};

// Hold the reservation from before reading the journal to completion of the
// operation. Opening the file exclusively only for the final write is too late.
struct ArchiveAccess {
    static SRWLOCK lock;
    static ArchiveAccess* active;
    ArchiveAccess* next = nullptr;
    std::wstring name;
    BY_HANDLE_FILE_INFORMATION id = {};
    bool has_id = false, writer = false, registered = false;

    bool acquire(const wchar_t* path, bool write) {
        DWORD length = GetFullPathNameW(path, 0, nullptr, nullptr);
        if (!length) return false;
        name.resize(length);
        DWORD used = GetFullPathNameW(path, length, &name[0], nullptr);
        if (!used || used >= length) return false;
        name.resize(used);
        HANDLE file = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            has_id = GetFileInformationByHandle(file, &id) != 0;
            CloseHandle(file);
        }
        writer = write;
        AcquireSRWLockExclusive(&lock);
        for (auto* p = active; p; p = p->next) {
            bool same_id = has_id && p->has_id && id.dwVolumeSerialNumber == p->id.dwVolumeSerialNumber &&
                id.nFileIndexHigh == p->id.nFileIndexHigh && id.nFileIndexLow == p->id.nFileIndexLow;
            if ((writer || p->writer) && (same_id || CompareStringOrdinal(name.c_str(), -1, p->name.c_str(), -1, TRUE) == CSTR_EQUAL)) {
                ReleaseSRWLockExclusive(&lock);
                return false;
            }
        }
        next = active;
        active = this;
        registered = true;
        ReleaseSRWLockExclusive(&lock);
        return true;
    }
    ~ArchiveAccess() {
        if (!registered) return;
        AcquireSRWLockExclusive(&lock);
        auto** link = &active;
        while (*link != this) link = &(*link)->next;
        *link = next;
        ReleaseSRWLockExclusive(&lock);
    }
};
SRWLOCK ArchiveAccess::lock = SRWLOCK_INIT;
ArchiveAccess* ArchiveAccess::active = nullptr;
// global function pointer used for TC packer process update
// -> only needed for PackFiles() (ProcessFile can get it by the "handle")
thread_local tProcessDataProcW pending_pack_progress = nullptr;

HINSTANCE g_hInstance = NULL;

// global handles for Tooltips
HINSTANCE g_hinst;
HWND g_hwndTt; // tooltip control
HWND g_hwndDlg;
HHOOK g_hHook; // hook

std::wstring* dllpath;

// global string maps for messages
std::map<short,lang_pair>* languagemap;
std::vector<std::map<short,lang_pair> >* languages;

// caching of archive attributes, currently: password and -until option
template <typename Tcache>
struct CACHEdat {
	std::map<string,Tcache> cachemap;
	std::deque<string> cacheindex;
	CRITICAL_SECTION _csCache;
	unsigned int* cache_size;
	// allow override existing values - makes no sense for pw due to new hash when manipulating an archive in any way,
	// but needs to be enabled for -until option caching
	bool ovr;
	CACHEdat(unsigned int* cs, bool ov = false) : cache_size(cs), ovr(ov) {
		InitializeCriticalSection(&_csCache);
	}
	~CACHEdat() {
		EnterCriticalSection(&_csCache);
		cachemap.clear();
		cacheindex.clear();
		LeaveCriticalSection(&_csCache);
		DeleteCriticalSection(&_csCache);
	}
};
unsigned int REMEMBER_PW = 0; // max. pw cache entries, 0 disables caching
CACHEdat<string>* pwcache; // global object for pw caching
unsigned int CUSTOM_UNTIL_LISTING = 0; // max. -until option cache entries, 0 disables caching
CACHEdat<string>* untilcache; // global object for -until option caching

// bg parallel operations warning
CRITICAL_SECTION _csBgwarning;
enum bg_op {bg_read, bg_set, bg_unset};
// track bg threads/mem usage
int bg_threads = 0;
int bg_mem = 0;
// remember globally which version to use for optional full version extraction,
// since there's no other decent/non-global way to pass it when opening an archive
thread_local size_t g_full_version_last = 0;

// global options
bool ALL_VERSIONS = false;
bool ALL_VERSIONS_DATES = true;
bool ALL_VERSIONS_CDIR = false;
bool ALL_VERSIONS_CDIR_DELETED = false;
bool FORCE_ADD_IDENT = false;
bool STORE_LETTERS = false;
bool MASK_LETTERS = true;
bool MEMORY_WARNING = true;
bool BACKGROUND_WARNING = true;
bool SET_DIR_DATES = true;
bool TEXT_SEARCH = true;
bool SAVE_ADS = false;
bool RESTORE_ADS = false;
bool MASK_EMPTY = false;
// A WCX add list is a selection, not a complete filesystem snapshot.
bool KEEP_DELETED = true;
bool USE_ROLLBACK = false;
bool PACK_DISCARD = true;
bool COMP_BLOCK_STATS = false;
bool BLOCK_SIZE_OVR = false;
bool FULL_STATE_EXTRACT = false;
bool ALWAYS_FULL_PATHS = false;
int U_THREADS = 1;
int U_FRANZ = 0;
int U_CLEVEL = 1;
int U_BLOCKSIZE = BLOCK_SIZE_DEFAULT; // default value or >= 0 means 2^blocksize MiB
size_t MPART_DIGITS = 0;
unsigned int COLOR1 = 0x0000FF;
unsigned int COLOR2 = 0xFF0000;
std::wstring* CUSTOM_VNAME;
std::wstring* CUSTOM_CNAME;
std::wstring* CUSTOM_UNAME;

std::wstring ini_path;
/////////////////////////////
// end global variables
/////////////////////////////

enum cancel_state {c_state_not, c_state_file_pre, c_state_file_end};

// rough mem requirements for all five compression levels
const int clevel_mem[] = { 64, 128, 450, 450, 550, 850, 554 };

const short LANG_ID_MARK = -1;

const wchar_t PREFERREDSECNAME[] = L"ZPAQ";
const wchar_t PREFERREDKEYNAME_CLEVEL[] = L"CompressionLevel";
const wchar_t PREFERREDKEYNAME_BLOCKSIZE[] = L"BlockSize";
const wchar_t PREFERREDKEYNAME_BLOCK_SIZE_OVR[] = L"BlockSizeOvr";
const wchar_t PREFERREDKEYNAME_THREADS[] = L"Threads";
const wchar_t PREFERREDKEYNAME_ALLVERSIONS[] = L"ShowAllVersions";
const wchar_t PREFERREDKEYNAME_ALLVERSIONSDATES[] = L"ShowVersionsAsDate";
const wchar_t PREFERREDKEYNAME_DEFAULTVIEW[] = L"ShowArchiveDefaultView";
const wchar_t PREFERREDKEYNAME_DEFAULTVIEW_DELETED[] = L"DefaultViewIncludeDeleted";
const wchar_t PREFERREDKEYNAME_FORCEADDIDENTICAL[] = L"ForceAddIdenticalFiles";
const wchar_t PREFERREDKEYNAME_STORELETTERS[] = L"StoreDriveLetters";
const wchar_t PREFERREDKEYNAME_MEMORYWARNING[] = L"MemoryWarning";
const wchar_t PREFERREDKEYNAME_BACKGROUNDWARNING[] = L"BackgroundOpWarning";
const wchar_t PREFERREDKEYNAME_MASKEMPTY[] = L"MaskEmptyVersions";
const wchar_t PREFERREDKEYNAME_MASKLETTERS[] = L"MaskDriveLetters";
const wchar_t PREFERREDKEYNAME_SETDIRDATES[] = L"SetDirDates";
const wchar_t PREFERREDKEYNAME_SAVEADS[] = L"StoreAds";
const wchar_t PREFERREDKEYNAME_RESTOREADS[] = L"ExtractAds";
const wchar_t PREFERREDKEYNAME_REMEMBER_PW[] = L"RememberPassword";
const wchar_t PREFERREDKEYNAME_MPART_DIGITS[] = L"MultiPartDigits";
const wchar_t PREFERREDKEYNAME_KEEP_DELETED[] = L"KeepDeletedFiles";
const wchar_t PREFERREDKEYNAME_USE_ROLLBACK[] = L"RollbackSupport";
const wchar_t PREFERREDKEYNAME_PACK_DISCARD[] = L"DiscardPackAbort";
const wchar_t PREFERREDKEYNAME_COMP_BLOCK_STATS[] = L"CompressionBlockStats";
const wchar_t PREFERREDKEYNAME_COLOR1[] = L"Color1";
const wchar_t PREFERREDKEYNAME_COLOR2[] = L"Color2";
const wchar_t PREFERREDKEYNAME_LANGUAGE[] = L"Language";
const wchar_t PREFERREDKEYNAME_DATESTRING[] = L"VersionsDateString";
const wchar_t PREFERREDKEYNAME_DEFAULTVIEWSTRING[] = L"DefaultViewDirName";
const wchar_t PREFERREDKEYNAME_UNTILSTRING[] = L"CustomUntilDirName";
const wchar_t PREFERREDKEYNAME_CUSTOM_UNTIL_LISTING[] = L"CustomUntilListing";
const wchar_t PREFERREDKEYNAME_FULL_STATE_EXTRACT[] = L"FullStateExtraction";
const wchar_t PREFERREDKEYNAME_ALWAYS_FULL_PATHS[] = L"AlwaysStoreFullPaths";
const wchar_t PREFERREDKEYNAME_TEXT_SEARCH[] = L"SupportTextSearch";

const char DEFAULT_LANGUAGE[] = "(default)";
const wchar_t DEFAULT_LANGUAGEW[] = L"(default)";
const wchar_t LANGUAGE_FILENAME[] = L"zpaq.lng";
const char SECNAME_FONT[] = "FontSize";
// alternate ini location: dir where the plug-in/DLL resides;
// only used if user creates such file on his own, otherwise TC's default location applies
const wchar_t INI_FILENAME[] = L"zpaq.ini";


const char PW_ERROR[] = "archive contains no data";

const char U8BOM[3] = { '\xef', '\xbb', '\xbf' };
const wchar_t ADS_DEFAULT[] = L"::$DATA";
const wchar_t CUSTOMV_DEFAULT[] = L"$Y-$M-$D-$h-$m-$s";
const wchar_t CUSTOMC_DEFAULT[] = L"00000000";
const wchar_t CUSTOMU_DEFAULT[] = L"_Until";
const char ENCODING_PROTECTION[] = "\xe4\xf6.do.not.remove";
const wchar_t PREFERREDKEYNAME_ENCODING_PROTECTION[] = L"SetEncoding";
/////////////////////////////
// end WCX plug-in specific
/////////////////////////////


















///////////////////////////////////////////////////////////////////////
/////////////////////////////// Misc //////////////////////////////////
///////////////////////////////////////////////////////////////////////

bool write_ini_ascii(const wchar_t* key, const char* text) {
	std::wstring value(text, text + strlen(text));
	return !ini_path.empty() && WritePrivateProfileStringW(PREFERREDSECNAME, key, value.c_str(), ini_path.c_str());
}

// Shared TC profiles may be ANSI. An ASCII representation keeps non-ASCII
// values portable without rewriting unrelated sections in a different encoding.
bool write_ini_text(const wchar_t* key, const std::wstring& text) {
	static const wchar_t digits[] = L"0123456789ABCDEF";
	std::wstring value = text;
	if (text.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 _$-%.") != std::wstring::npos ||
			text.compare(0, 9, L"zpaq-u16:") == 0) {
		value = L"zpaq-u16:";
		for (wchar_t c : text)
			for (int shift = 12; shift >= 0; shift -= 4)
				value += digits[(c >> shift) & 15];
	}
	return !ini_path.empty() && WritePrivateProfileStringW(PREFERREDSECNAME, key, value.c_str(), ini_path.c_str());
}

std::wstring read_ini_text(const wchar_t* key, const CSimpleIniA& legacy) {
	wchar_t buf[4096] = {};
	GetPrivateProfileStringW(PREFERREDSECNAME, key, L"", buf, 4096, ini_path.c_str());
	std::wstring value(buf);
	if (value.compare(0, 9, L"zpaq-u16:") == 0 && (value.size()-9)%4 == 0) {
		std::wstring decoded;
		for (size_t i = 9; i < value.size(); i += 4) {
			unsigned unit = 0;
			for (size_t j = i; j < i+4; ++j) {
				static const wchar_t digits[] = L"0123456789ABCDEF";
				const wchar_t* digit = wcschr(digits, value[j]);
				size_t n = digit ? static_cast<size_t>(digit-digits) : 16;
				if (n > 15) return value;
				unit = unit*16 + static_cast<unsigned>(n);
			}
			decoded += static_cast<wchar_t>(unit);
		}
		return decoded;
	}
	// 1.5.5 stored UTF-8 BOMs inside individual values of ANSI files.
	std::string narrow_key(key, key + wcslen(key));
	const char* raw = legacy.GetValue("ZPAQ", narrow_key.c_str(), "");
	if (strlen(raw) >= 3 && memcmp(raw, U8BOM, 3) == 0) {
		int length = static_cast<int>(strlen(raw+3));
		int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw+3, length, nullptr, 0);
		if (size) {
			value.resize(size);
			MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw+3, length, &value[0], size);
		}
	}
	return value;
}
void load_ini_key_bool(const wchar_t* section, bool& option, bool default_enabled = false) {
	const int DEFAULT_INI_INT = 0x0FFFFFFF;
	char buf[256];
	UINT option_int = GetPrivateProfileIntW(PREFERREDSECNAME, section, DEFAULT_INI_INT, ini_path.c_str());
	option = (option_int == 1) || (default_enabled ? (option_int == DEFAULT_INI_INT) : (0));
	// key n/a -> create default key
	if(option_int == DEFAULT_INI_INT) {
		sprintf(buf, "%u", default_enabled ? 1 : 0);
		write_ini_ascii(section, buf);
	}
}

void load_ini_key_int(const wchar_t* section, int* option, int limit_low, int limit_high, int default_int) {
	const int DEFAULT_INI_INT = 0x0FFFFFFF;
	char buf[256];
	int option_int = static_cast<int>(GetPrivateProfileIntW(PREFERREDSECNAME, section, DEFAULT_INI_INT, ini_path.c_str()));
	// key n/a -> create default key
	if(option_int == DEFAULT_INI_INT) {
		sprintf(buf, "%d", default_int);
		write_ini_ascii(section, buf);
	}
	else if(option_int >= limit_low && option_int <= limit_high)
		*option = option_int;
}

void bg_op_check(int& t, int& m, const bg_op o) {
	EnterCriticalSection(&_csBgwarning);
	if(o == bg_read) {
		t = bg_threads;
		m = bg_mem;
	}
	else {
		bg_threads += ((o == bg_set) ? (t) : (-t));
		bg_mem += ((o == bg_set) ? (m) : (-m));
	}
	LeaveCriticalSection(&_csBgwarning);
}

bool multipart_check(std::wstring& in, bool pack, bool extract) {
	const size_t delim_pos = in.find_last_of(L'\\');
	if(!MPART_DIGITS || delim_pos == string::npos || !delim_pos || (delim_pos + 1) == in.length())
		return false;
	
	std::wstring ws(in, delim_pos + 1, string::npos);
	// user entered wildcards for archive name himself -> skip further treatment
	if(ws.find_last_of(L'?') != string::npos || ws.find_last_of(L'*') != string::npos)
		return false;
	
	size_t dig_pos = ws.length();
	while(dig_pos && !(ws[dig_pos - 1] >= 0x30 && ws[dig_pos - 1] <= 0x39))
		dig_pos--;
	if(!dig_pos)
		return false;
	
	size_t dig_length = 1;
	for(size_t dig_pos_tmp = dig_pos - 1; dig_pos_tmp && ws[dig_pos_tmp - 1] >= 0x30 && ws[dig_pos_tmp - 1] <= 0x39; dig_pos_tmp--)
		dig_length++;
	
	// minimum digit group length not reached -> treat as single file
	if(dig_length < MPART_DIGITS)
		return false;
	
	std::wstring searchpath(in, 0, delim_pos + 1);
	searchpath += L"*.zpaq";
	HANDLE hFind = INVALID_HANDLE_VALUE;
	WIN32_FIND_DATA ffd;
	if((hFind = FindFirstFile(searchpath.c_str(), &ffd)) == INVALID_HANDLE_VALUE)
		return false;
	std::set<std::wstring> archives;
	bool self_existing = false;
	do {
		if(wcscmp(ffd.cFileName, L".") && wcscmp(ffd.cFileName, L"..")
				&& !(ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
				&& !(ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
				&& (ffd.nFileSizeHigh || ffd.nFileSizeLow)
				&& wcslen(ffd.cFileName) == ws.length()) {
			if(!memcmp(ws.data(), ffd.cFileName, (dig_pos - dig_length) * sizeof(wchar_t))
					&& !memcmp(ws.data() + dig_pos, ffd.cFileName + dig_pos, (ws.length() - dig_pos) * sizeof(wchar_t))) {
				if(!self_existing && !memcmp(ws.data() + dig_pos - dig_length, ffd.cFileName + dig_pos - dig_length, dig_length * sizeof(wchar_t)))
					self_existing = true;
				else
					archives.insert(ffd.cFileName);
			}
		}
	} while(FindNextFile(hFind, &ffd) != 0);
	FindClose(hFind);
	
	bool archive_is_index = true;
	bool archive_is_one = true;
	for(size_t t = 0; t < dig_length && archive_is_index; t++) {
		if(ws[dig_pos - dig_length + t] != L'0')
			archive_is_index = false;
	}
	for(size_t t = 0; t < dig_length && archive_is_one; t++) {
		if(ws[dig_pos - dig_length + t] != (t + 1 == dig_length ? L'1' : L'0'))
			archive_is_one = false;
	}
	
	// input file is index file (...x000x...) with minimum digit group length
	// -> treat as multi-part for packing, but keep name for listing/extracting
	if(archive_is_index) {
		// self not existing and no other parts -> treat as single file
		if(extract || (pack && (self_existing || (!self_existing && !archives.empty()))))
			in.replace(delim_pos + dig_pos - dig_length + 1, dig_length, dig_length, L'?');
		return false;
	}
	ws.replace(dig_pos - dig_length, dig_length, dig_length, L'0');
	// found a non-index file and a fitting index file in the same dir -> treat as multi-part
	if(archives.find(ws) != archives.end()) {
		in.replace(delim_pos + dig_pos - dig_length + 1, dig_length, dig_length, L'?');
		return false;
	}
	// only one single file in dir -> treat as single file
	if(archives.empty())
		return false;
	// at least two non-index parts found in same dir
	// and either archive is part one itself, or found that part in dir
	ws[dig_pos - 1] = L'1';
	if(archive_is_one || archives.find(ws) != archives.end()) {
		// ask user about missing index when packing (not for list/extract)
		if(pack) {
			ws[dig_pos - 1] = L'0';
			if(MessageBox(NULL, ((*languagemap)[1030].first+L"\n("+ws+L")\n"+(*languagemap)[1031].first+L"\n"+(*languagemap)[1032].first).c_str(), L"ZPAQ", MB_YESNOCANCEL|MB_ICONWARNING|MB_DEFBUTTON2) == IDYES) {
				in.replace(delim_pos + dig_pos - dig_length + 1, dig_length, dig_length, L'?');
				return false;
			}
			else
				return true;
		}
		else {
			in.replace(delim_pos + dig_pos - dig_length + 1, dig_length, dig_length, L'?');
			return false;
		}
	}
	return false;
}

COLORREF get_rgb(unsigned int i) {
	return RGB((i&0xFF0000)>>16, (i&0xFF00)>>8, i&0xFF);
}

bool is_ads(const int64_t& attr, const string& name) {
	// UNIX path (may have a colon at any place)
	if((attr & 255) != 'w')
		return false;
	size_t delim_pos = name.find_last_of(':');
	// we can only have a valid colon at 2nd pos. (after drive letter) or when having an ADS path
	return (delim_pos != string::npos && !(delim_pos == 1 && name.length() > 2 && name[2] == '/'));
}

bool lang_id_compare(const map<short,lang_pair>& first, const map<short,lang_pair>& second) {
	map<short,lang_pair>::const_iterator l = first.find(LANG_ID_MARK);
	map<short,lang_pair>::const_iterator r = second.find(LANG_ID_MARK);
	if(l == first.end() || r == second.end())
		return false;
	if(l->second.first == DEFAULT_LANGUAGEW)
		return true;
	if(r->second.first == DEFAULT_LANGUAGEW)
		return false;
	
	// use CompareStringEx on Vista or higher
	/*#define LOCALE_NAME_USER_DEFAULT            NULL
	#define LOCALE_NAME_SYSTEM_DEFAULT          L"!x-sys-default-locale"*/
	if(csex)
		return (csex(NULL, 0, l->second.first.c_str(), -1, r->second.first.c_str(), -1, NULL, NULL, 0) == CSTR_LESS_THAN);
	return (CompareStringW(LOCALE_USER_DEFAULT, 0, l->second.first.c_str(), -1, r->second.first.c_str(), -1) == CSTR_LESS_THAN);
}

// "un-escape" translation strings (currently mainly used for tooltip newlines);
// limited to newline characters and tabulator for now;
// will work on either string type (ANSI, UTF-8, UTF-16), as it does access ASCII (< 128) codepoints only
template <typename Tescape>
void unescape(Tescape& s) {
	if(!s.length())
		return;
	Tescape r;
	size_t l = 0;
	while(l < s.length()) {
		if(s[l] == 92 /* L'\\' */ && l < (s.length() - 1)) {
			switch(s[l + 1]) {
				case 92:
					r += 92; break;
				case 110 /* L'n' */:
					// true Windows CRLF
					r += 13/* L"\r\n" */; r += 10; break;
				case 9 /* L'\a' */:
					r += 9; break;
				default:
					r.append(s, l, 2);
			}
			l++;
		}
		else
			r += s[l];
		l++;
	}
	s = r;
}

void lmap_unescape(std::map<short,lang_pair>& lmap, short start, short end) {
	for(std::map<short,lang_pair>::iterator it = lmap.begin(); it != lmap.end(); ++it) {
		if(it->first >= start && it->first < end) {
			unescape(it->second.first);
			unescape(it->second.second);
		}
	}
}

// delete possible drive letter or UNC prefix for internal names
// -> not sure what the zpaq author intended for such case,
//    since the standalone zpaq.exe stores absolute paths as they are,
//    but basically all other archivers won't, at least not unless forced
void clear_drive_unc(std::wstring& ws) {
	if((ws.length() > 3) && (ws[1] == L':') && (ws[2] == L'\\')
			&& ((ws[0] >= 0x61 && ws[0] <= 0x7a) || (ws[0] >= 0x41 && ws[0] <= 0x5a)))
		ws.erase(0, 3);
	else if((ws.length() > 1) && (ws[0] == L'\\') && (ws[1] == L'\\')) {
		size_t t = ws.find(L'\\', 2);
		if(t != string::npos)
			ws.erase(0, t + ((ws.length() > t) ? (1) : (-(int)t)));
	}
}

// Windows zpaq encodes UTF-16 surrogate halves separately. Also accept
// standard four-byte UTF-8 from archives written on other platforms.
void str2wstr__(const char* input, size_t length, std::wstring& result) {
    if (!input) return;
    const unsigned char* bytes = reinterpret_cast<const unsigned char*>(input);
    for (size_t i = 0; i < length;) {
        const unsigned int first = bytes[i++];
        if (first < 0x80) {
            result.push_back(static_cast<wchar_t>(first));
            continue;
        }
        unsigned int count, value, minimum;
        if (first >= 0xC2 && first <= 0xDF) {
            count = 1; value = first & 0x1F; minimum = 0x80;
        } else if (first >= 0xE0 && first <= 0xEF) {
            count = 2; value = first & 0x0F; minimum = 0x800;
        } else if (first >= 0xF0 && first <= 0xF4) {
            count = 3; value = first & 0x07; minimum = 0x10000;
        } else {
            continue;
        }
        if (length - i < count) continue;
        unsigned int n = 0;
        while (n < count && (bytes[i+n] & 0xC0) == 0x80) {
            value = (value << 6) | (bytes[i+n] & 0x3F);
            ++n;
        }
        if (n != count || value < minimum || value > 0x10FFFF) continue;
        i += count;
        if (value <= 0xFFFF) {
            result.push_back(static_cast<wchar_t>(value));
        } else {
            value -= 0x10000;
            result.push_back(static_cast<wchar_t>(0xD800 + (value >> 10)));
            result.push_back(static_cast<wchar_t>(0xDC00 + (value & 0x3FF)));
        }
    }
}

std::wstring utow(const char* ss, bool doslash=false) {
    std::wstring result;
    if (ss) str2wstr__(ss, strlen(ss), result);
    if (doslash) std::replace(result.begin(), result.end(), L'/', L'\\');
    return result;
}
// direct U16->U16 copy to buffer
// -> also remove Windows forbidden chars, drive letter colon and double backslash for UNC path
void wtow_buf(const wchar_t* ss, wchar_t* buf) {
	if (!ss || !buf)
		return;
	const wchar_t* s = ss;
	const wchar_t* start = s;
	while(*s) {
		if((start + 1) == s && *s == L':') {} // skip drive letter colon
		else if(*s == L'/' && s[1] == L'/') {
			if(s != start)
				// when showing archive versions remove a possible UNC double b.s.
				// (e.g. 0001//computer/Shared/..
				*(buf++) = L'\\';
			s++;
		}
		else if(*s == L'/')
			*(buf++) = L'\\';
		else if(*s < 32 || *s == L':' || *s == L'*' || *s == L'?' || *s == L'"' || *s == L'<' || *s == L'>' || *s == L'|')
			*(buf++) = L'_';
		else
			*(buf++) = s[0];
		s++;
	}
	*buf = 0;
}

bool utow_buf(const char* source, wchar_t* target, size_t capacity) {
    if (!source || !target) return false;
    const std::wstring name = utow(source);
    if (name.size() >= capacity) return false;
    wtow_buf(name.c_str(), target);
    return true;
}
// remove Windows forbidden characters from custom dir name and limit size
void custom_name_sweep(std::wstring& str) {
	if(str.length() > DIRSTRING_LIMIT)
		str.erase(DIRSTRING_LIMIT, string::npos);
	for(size_t i = 0; i < str.length(); i++) {
		wchar_t& c = str[i];
		if(c < 32 || c == L':' || c == L'*' || c == L'?' || c == L'"' || c == L'<'
				|| c == L'>' || c == L'|' || c == L'/' || c == L'\\')
			c = L'_';
	}
}

// (Win-API) ANSI/UTF-8 string to UTF-16/wide string
void str2wstr(const char* u8str, const size_t len, std::wstring& wst, bool ansi, bool oem = false) {
	if(!len || !u8str)
		return;
	unsigned int len_wchart = 0;
	if(!ansi)
		len_wchart = MultiByteToWideChar(CP_UTF8, 0, u8str, static_cast<int>(len), NULL, 0);
	else // i.e. not converting from UTF-8
		len_wchart = MultiByteToWideChar(oem?CP_OEMCP:CP_ACP, 0, u8str, static_cast<int>(len), NULL, 0);
	wchar_t* unicode_str = NULL;
	wchar_t unicode_str_s[2048];
	// on stack if not exceeding 4k (2k UTF-16)
	if(len_wchart < (sizeof(unicode_str_s) / sizeof(wchar_t)))
		unicode_str = unicode_str_s;
	else
		unicode_str = new wchar_t[len_wchart + 1];
	unicode_str[len_wchart] = 0;
	if(!ansi)
		MultiByteToWideChar(CP_UTF8, 0, u8str, static_cast<int>(len), unicode_str, len_wchart);
	else
		MultiByteToWideChar(oem?CP_OEMCP:CP_ACP, 0, u8str, static_cast<int>(len), unicode_str, len_wchart);
	wst.append(unicode_str, len_wchart);
	if(!(len_wchart < (sizeof(unicode_str_s) / sizeof(wchar_t))) && unicode_str)
		delete[] unicode_str;
}


// (Win-API) UTF-16/wide string to ANSI/UTF-8 string
void wstr2str(const wchar_t* u16str, const size_t len, std::string& str, bool ansi, bool oem = false) {
	const static char a_char = -1; // custom default replacement char if > 0
	if(!len || !u16str)
		return;
	unsigned int len_8 = 0;
	if(!ansi)
		len_8 = WideCharToMultiByte(CP_UTF8, 0, u16str, static_cast<int>(len), NULL, 0, NULL, NULL);
	else // i.e. not converting to UTF-8
		len_8 = WideCharToMultiByte(oem?CP_OEMCP:CP_ACP, 0, u16str, static_cast<int>(len), NULL, 0, (a_char>0)?&a_char:NULL, NULL);
	char* str_arr = NULL;
	char str_arr_s[4096];
	// on stack if not exceeding 4k
	if(len_8 < sizeof(str_arr_s))
		str_arr = str_arr_s;
	else
		str_arr = new char[len_8 + 1];
	str_arr[len_8] = 0;
	if(!ansi)
		WideCharToMultiByte(CP_UTF8, 0, u16str, static_cast<int>(len), str_arr, len_8, NULL, NULL);
	else
		WideCharToMultiByte(oem?CP_OEMCP:CP_ACP, 0, u16str, static_cast<int>(len), str_arr, len_8, (a_char>0)?&a_char:NULL, NULL);
	str.append(str_arr, len_8);
	if(!(len_8 < sizeof(str_arr_s)) && str_arr)
		delete[] str_arr;
}

// simple UTF-16 to UTF-8 std::string recode
// uses "non-standard" UTF-8 algorithm from original ZPAQ source (wtou()) for characters > U+FFFF,
// which doesn't honor UTF-16 surrogates and merely recodes every wchar to 3 bytes at the most
// (not sure if this was intended, as the format documentation simply speaks of "filename in UTF-8")
// -> important for standalone ZPAQ compatibility!
void wstr2str__(const wchar_t* s, const size_t len, std::string& r) {
	if(!len || !s)
		return;
	char b[4096];
	char* b_tmp = b;
	for(size_t l = 0; l < len; s++, l++) {
		if(*s < 128)
			*(b_tmp++) = static_cast<char>(*s);
		else if(*s < 2048) {
			*(b_tmp++) = 192+*s/64;
			*(b_tmp++) = 128+*s%64;
		}
		else {
			*(b_tmp++) = 224+*s/4096;
			*(b_tmp++) = 128+*s/64%64;
			*(b_tmp++) = 128+*s%64;
		}
		if(static_cast<size_t>(b_tmp - b) >= (sizeof(b) - 3)) {
			r.append(b, (b_tmp - b));
			b_tmp = b;
		}
	}
	r.append(b, (b_tmp - b));
}

void make_long_path(std::wstring& ws) {
	if(ws.length() >= MAX_PATH && ws.length() >= 2) {
		// ws already has long path prefix
		if(ws.length() > 2 && ws[0] == L'\\' && ws[1] == L'\\' && ws[2] == L'?')
			return;
		if(ws[0] == L'\\' && ws[1] == L'\\') // UNC
			ws.insert(1, L"\\?\\UNC");
		else
			ws.insert(0, L"\\\\?\\");
	}
}

void make_long_path_int(string& s) {
	if(s.length() >= MAX_PATH && s.length() >= 2) {
		// s already has long path prefix
		if(s.length() > 2 && s[0] == '/' && s[1] == '/' && s[2] == '?')
			return;
		if(s[0] == '\\' && s[1] == '\\') // UNC
			s.insert(1, "/?/UNC");
		else
			s.insert(0, "//?/");
	}
}

int get_dos_time(const int64_t date) {
	if(date <= 0)
		return 0;
	SYSTEMTIME st = { static_cast<WORD>(date/10000000000LL%10000), static_cast<WORD>(date/100000000%100), 0, static_cast<WORD>(date/1000000%100),
		static_cast<WORD>(date/10000%100), static_cast<WORD>(date/100%100), static_cast<WORD>(date%100), 0 };
	SYSTEMTIME local = {};
	if (!SystemTimeToTzSpecificLocalTime(nullptr, &st, &local)) return 0;
	FILETIME local_filetime;
	WORD w_date = 0, w_time = 0;
	if (!SystemTimeToFileTime(&local, &local_filetime) ||
		!FileTimeToDosDateTime(&local_filetime, &w_date, &w_time)) return 0;
	unsigned int ft_shift = w_date;
	ft_shift <<= 16;
	return static_cast<int>(ft_shift | w_time);
}

void vdigit2dstring(const string& in, const int64_t date, std::wstring& out) {
	wchar_t buf[2048];
	SYSTEMTIME st = { static_cast<WORD>(date/10000000000LL%10000), static_cast<WORD>(date/100000000%100), 0, static_cast<WORD>(date/1000000%100),
		static_cast<WORD>(date/10000%100), static_cast<WORD>(date/100%100), static_cast<WORD>(date%100), 0 };
	SYSTEMTIME st_loc = {};
	SystemTimeToTzSpecificLocalTime(NULL, &st, &st_loc);
	int r = swprintf(buf, sizeof(buf) / sizeof(wchar_t),
		L"%d-%02d-%02d-%02d-%02d-%02d",
		st_loc.wYear,
		st_loc.wMonth,
		st_loc.wDay,
		st_loc.wHour,
		st_loc.wMinute,
		st_loc.wSecond);
	if(r > 0) {
		out = buf;
		// important to use ZPAQ "non-standard" UTF-8 encoding from internal file paths
		str2wstr__(in.data() + VERSION_DIGITS, in.length() - VERSION_DIGITS, out);
	}
	else {
		out.clear();
		str2wstr__(in.data(), in.length(), out);
	}
}

// hash file attributes for pw caching
bool hash_file_attrib(const std::wstring& fileName, string& hash) {
	// the (pseudo-)hashed string represents:
	// - raw filename (Unicode name interpreted as bytes)
	// - FileAttributes (DWORD)
	// - creation time low (DWORD)
	// - creation time high (DWORD)
	// - last write time low (DWORD)
	// - last write time high (DWORD)
	// - file size high (DWORD)
	// - file size low (DWORD)
	WIN32_FILE_ATTRIBUTE_DATA fileInfo;
	if(!fileName.length() || !GetFileAttributesEx(fileName.c_str(), GetFileExInfoStandard, &fileInfo))
		return false;
	hash.append(reinterpret_cast<const char*>(fileName.data()), fileName.length()*sizeof(wchar_t));
	hash.append(reinterpret_cast<const char*>(&fileInfo.dwFileAttributes), sizeof(DWORD));
	hash.append(reinterpret_cast<const char*>(&fileInfo.ftCreationTime.dwLowDateTime), sizeof(DWORD));
	hash.append(reinterpret_cast<const char*>(&fileInfo.ftCreationTime.dwHighDateTime), sizeof(DWORD));
	hash.append(reinterpret_cast<const char*>(&fileInfo.ftLastWriteTime.dwLowDateTime), sizeof(DWORD));
	hash.append(reinterpret_cast<const char*>(&fileInfo.ftLastWriteTime.dwHighDateTime), sizeof(DWORD));
	hash.append(reinterpret_cast<const char*>(&fileInfo.nFileSizeHigh), sizeof(DWORD));
	hash.append(reinterpret_cast<const char*>(&fileInfo.nFileSizeLow), sizeof(DWORD));
	return true;
}

// cache access - thread safe
// (CriticalSection doesn't guarantee chronological access, but it doesn't matter due to FCFS principle)
template <typename Tcache>
bool cache_access(const string& hash, CACHEdat<Tcache>& cdat, Tcache& o, bool ask, bool clear = false) {
	// new entries will still supersede the old entries,
	// dismissing all invalidated entries after some time (FIFO / ring buffer)
	EnterCriticalSection(&cdat._csCache);
	typename std::map<string,Tcache>::iterator it;
	// asking for cached value
	if(ask && !clear) {
		it = cdat.cachemap.find(hash);
		if(it == cdat.cachemap.end()) {
			LeaveCriticalSection(&cdat._csCache);
			return false;
		}
		else {
			o = it->second;
		}
	}
	// otherwise: paste to map
	else if(!clear) {
		// check for existing element
		// reason: another (bg) thread might have inserted it in the meantime
		it = cdat.cachemap.find(hash);
		if(it == cdat.cachemap.end()) {
			cdat.cachemap[hash] = o;
			cdat.cacheindex.push_back(hash);
			// max. caching capacity reached -> remove first (oldest) element - FIFO
			if(cdat.cacheindex.size() > *(cdat.cache_size)) {
				// cache_size must be > 0, or undefined behavior due to front()
				// (first) element is guaranteed to be in map
				it = cdat.cachemap.find(cdat.cacheindex.front());
				cdat.cachemap.erase(it);
				cdat.cacheindex.pop_front();
			}
		}
		else if(cdat.ovr)
			it->second = o;
	}
	else { // clear
		for(it = cdat.cachemap.begin(); it != cdat.cachemap.end(); ++it) {
			for(size_t i = 0; i < it->second.length(); i++)
				it->second[i] = 0;
		}
		cdat.cachemap.clear();
		cdat.cacheindex.clear();
	}
	LeaveCriticalSection(&cdat._csCache);
	return true;
}

// Convert seconds since 0000 1/1/1970 to 64 bit decimal YYYYMMDDHHMMSS
// Valid from 1970 to 2099.
int64_t decimal_time(time_t tt) {
	if (tt==-1)
		tt=0;
	int64_t t=(sizeof(tt)==4) ? unsigned(tt) : tt;
	const int second=t%60;
	const int minute=t/60%60;
	const int hour=t/3600%24;
	t/=86400;  // days since Jan 1 1970
	const int term=t/1461;  // 4 year terms since 1970
	t%=1461;
	t+=(t>=59);  // insert Feb 29 on non leap years
	t+=(t>=425);
	t+=(t>=1157);
	const int year=term*4+t/366+1970;  // actual year
	t%=366;
	t+=(t>=60)*2;  // make Feb. 31 days
	t+=(t>=123);   // insert Apr 31
	t+=(t>=185);   // insert June 31
	t+=(t>=278);   // insert Sept 31
	t+=(t>=340);   // insert Nov 31
	const int month=t/31+1;
	const int day=t%31+1;
	return year*10000000000LL+month*100000000+day*1000000+hour*10000+minute*100+second;
}

// Convert decimal date to time_t - inverse of decimal_time()
time_t unix_time(int64_t date) {
	if (date<=0)
		return -1;
	static const int days[12]={0,31,59,90,120,151,181,212,243,273,304,334};
	const int year=date/10000000000LL%10000;
	const int month=(date/100000000%100-1)%12;
	const int day=date/1000000%100;
	const int hour=date/10000%100;
	const int min=date/100%100;
	const int sec=date%100;
	return (day-1+days[month]+(year%4==0 && month>1)+((year-1970)*1461+1)/4)*86400+hour*3600+min*60+sec;
}






///////////////////////////////////////////////////////////////////////
/////////////////////////////// File //////////////////////////////////
///////////////////////////////////////////////////////////////////////

// Convert non-negative decimal number x to string of at least n digits
string itos(int64_t x, int n=1) {
	assert(x>=0);
	assert(n>=0);
	string r;
	for (; x || n>0; x/=10, --n)
		r=string(1, '0'+x%10)+r;
	return r;
}

// Replace * and ? in fn with part or digits of part
string subpart(string fn, int part) {
	int l = 4;
	l = (fn.length() >= static_cast<int>(l) && (!memcmp(fn.data(), "\\\\?\\", l) || !memcmp(fn.data(), "//?/", l))) ? l : 0;
	for(int j = fn.size()-1; j >= l; --j) {
		if (fn[j]=='?')
			fn[j]='0'+part%10, part/=10;
		else if (fn[j]=='*')
			fn=fn.substr(0, j)+itos(part)+fn.substr(j+1), part=0;
	}
	return fn;
}

// Return true if a file or directory (UTF-8 without trailing /) exists.
// If part>0 then replace * and ? in filename with part or its digits.
bool exists(string filename, int part=0) {
	if (part>0)
		filename=subpart(filename, part);
	int len=filename.size();
	if (len<1)
		return false;
	if (filename[len-1]=='/')
		filename=filename.substr(0, len-1);
	return GetFileAttributes(utow(filename.c_str(), true).c_str())!=INVALID_FILE_ATTRIBUTES;
}

// Delete a file, return true if successful
bool delete_file(const char* filename) {
	return DeleteFile(utow(filename, true).c_str()) != 0;
}

// Set the last-modified date of an open file handle
void setDate(HANDLE out, int64_t date) {
	if (date>0) {
		SYSTEMTIME st;
		FILETIME ft;
		st.wYear=date/10000000000LL%10000;
		st.wMonth=date/100000000%100;
		st.wDayOfWeek=0;  // ignored
		st.wDay=date/1000000%100;
		st.wHour=date/10000%100;
		st.wMinute=date/100%100;
		st.wSecond=date%100;
		st.wMilliseconds=0;
		SystemTimeToFileTime(&st, &ft);
		if (!SetFileTime(out, NULL, NULL, &ft)) {
			//fflush(stdout);
			//fprintf(stderr, "SetFileTime error %d\n", int(GetLastError()));
		}
	}
}

// Create directories as needed. For example if path="/tmp/foo/bar"
// then create directories /, /tmp, and /tmp/foo unless they exist.
// Set date and attributes if not 0.
void makepath(string& path, int64_t date=0, int64_t attr=0) {
	for (int i=0; i<size(path); ++i) {
		if (path[i]=='\\' || path[i]=='/') {
			path[i]=0;
			CreateDirectory(utow(path.c_str(), true).c_str(), 0);
			path[i]='/';
		}
	}
	// Set date and attributes
	string filename=path;
	if (filename!="" && filename[filename.size()-1]=='/')
		filename=filename.substr(0, filename.size()-1);  // remove trailing slash
	for (int i=0; i<size(filename); ++i) { // change to backslashes
		if (filename[i]=='/')
			filename[i]='\\';
	}
	if (date>0) {
		HANDLE out=CreateFile(utow(filename.c_str(), true).c_str(),
			FILE_WRITE_ATTRIBUTES, 0, NULL, OPEN_EXISTING,
			FILE_FLAG_BACKUP_SEMANTICS, NULL);
		if (out!=INVALID_HANDLE_VALUE) {
			setDate(out, date);
			CloseHandle(out);
		}
		/*else
			printerr(filename.c_str());*/
	}
	if ((attr&255)=='w') {
		SetFileAttributes(utow(filename.c_str(), true).c_str(), attr>>8);
	}
}

// Base class of InputFile and OutputFile (OS independent)
class File {
protected:
	enum {BUFSIZE=1<<16};  // buffer size
	int ptr;  // next byte to read or write in buf
	libzpaq::Array<char> buf;  // I/O buffer
	libzpaq::AES_CTR *aes;  // if not NULL then encrypt
	int64_t eoff;  // extra offset for multi-file encryption
	File(): ptr(0), buf(BUFSIZE), aes(0), eoff(0) {}
};











// File types accepting UTF-8 filenames
struct ArchiveWriteError : std::runtime_error {
    DWORD system;
    ArchiveWriteError(const char* stage, DWORD win32): std::runtime_error(stage), system(win32) {}
};
struct ArchiveIOError : std::runtime_error { using std::runtime_error::runtime_error; };
class InputFile: public File, public libzpaq::Reader {
	HANDLE in;  // input file handle
	DWORD n;    // buffer size
public:
	DWORD read_error = ERROR_SUCCESS;
	InputFile(): in(INVALID_HANDLE_VALUE), n(0) {}
	
	// Open for reading. Return true if successful.
	// Encrypt with aes+e if aes.
	bool open(const char* filename, libzpaq::AES_CTR* a=0, int64_t e=0) {
		assert(in==INVALID_HANDLE_VALUE);
		n=ptr=0;
		std::wstring w=utow(filename, true);
		read_error = ERROR_SUCCESS;
	in=CreateFile(w.c_str(), GENERIC_READ,
			FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE, NULL,
			OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
		aes=a;
		eoff=e;
		return in!=INVALID_HANDLE_VALUE;
	}
	
	bool isopen() const {return in!=INVALID_HANDLE_VALUE;}
	
	// Read 1 byte
	int get() {
		if (ptr>=int(n)) {
			assert(ptr==int(n));
			ptr=0;
			if (!ReadFile(in, &buf[0], BUFSIZE, &n, NULL)) { read_error = GetLastError(); n = 0; }
			if (n==0)
				return EOF;
			if (aes) {
				int64_t off=tell()+eoff;
				if (off<32)
					error("attempt to read salt");
				aes->encrypt(&buf[0], n, off);
			}
		}
		assert(ptr<int(n));
		return buf[ptr++]&255;
	}
	
	// Read into bufp[0..sz-1]
	int read(char* bufp, int sz);
	
	// set file pointer
	void seek(int64_t pos, int whence) {
		if (whence==SEEK_SET)
			whence=FILE_BEGIN;
		else if (whence==SEEK_END)
			whence=FILE_END;
		else if (whence==SEEK_CUR) {
			whence=FILE_BEGIN;
			pos+=tell();
		}
		LARGE_INTEGER distance; distance.QuadPart = pos;
		if (!SetFilePointerEx(in, distance, nullptr, whence)) throw ArchiveIOError("input seek failed");
		n=ptr=0;
	}
	
	// get file pointer
	int64_t tell() const {
		LARGE_INTEGER zero = {}, position;
		if (!SetFilePointerEx(in, zero, &position, FILE_CURRENT)) throw ArchiveIOError("file position unavailable");
		return position.QuadPart+ptr-n;
	}
	
	// Close handle if open
	void close() {
		if (in!=INVALID_HANDLE_VALUE) {
			CloseHandle(in);
			in=INVALID_HANDLE_VALUE;
		}
	}
	~InputFile() {close();}
};

class OutputFile: public File, public libzpaq::Writer {
	HANDLE out;               // output file handle
	std::wstring filename;
public:
	OutputFile(): out(INVALID_HANDLE_VALUE) {}
	
	// Return true if file is open
	bool isopen() const {
		return out!=INVALID_HANDLE_VALUE;
	}
	
	// Open file ready to update or append, create if needed.
	// If aes then encrypt with aes+e.
	bool open(const char* filename_, libzpaq::AES_CTR* a=0, int64_t e=0) {
		assert(!isopen());
		ptr=0;
		filename=utow(filename_, true);  // replace slashes with backslashes
		out=CreateFile(filename.c_str(), GENERIC_READ | GENERIC_WRITE,
			0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
		if (!isopen() && GetLastError()==ERROR_INVALID_NAME) {
			for (int i=0; i<size(filename); ++i) { // replace invalid chars in name
				wchar_t& c=filename[i];
				if (c<32 || c=='<' || c=='>' || c=='*' || c=='"')
					c='_';
				if (c=='?' && (i!=2 || filename[0]!='\\' || filename[1]!='\\'))
					c='_';
				if (c==':' && i!=1 && (i!=5 || filename.substr(0, 4)!=L"\\\\?\\"))
					c='_';
			}
			out=CreateFile(filename.c_str(), GENERIC_READ | GENERIC_WRITE,
				0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
		}
		LARGE_INTEGER zero = {};
		aes=a;
		eoff=e;
		if (isopen() && !SetFilePointerEx(out, zero, nullptr, FILE_END)) { CloseHandle(out); out=INVALID_HANDLE_VALUE; }
		return isopen();
	}
	
	// Write pending output
	void flush() {
		assert(isopen());
		if (ptr) {
			DWORD n=0;
			if (aes) {
				int64_t off=tell()-ptr+eoff;
				if (off<32)
					error("attempt to overwrite salt");
				aes->encrypt(&buf[0], ptr, off);
			}
			const DWORD pending = ptr;
			ptr = 0; // A failed or partial write must not be replayed by close().
			if (!WriteFile(out, &buf[0], pending, &n, NULL))
                throw ArchiveWriteError("Writing archive or output data", GetLastError());
            if (n != pending) throw ArchiveWriteError("Incomplete write", ERROR_WRITE_FAULT);
		}
	}
	
	// Write 1 byte
	void put(int c) {
		assert(isopen());
		if (ptr>=BUFSIZE) {
			assert(ptr==BUFSIZE);
			flush();
		}
		buf[ptr++]=c;
	}
	
	// Write bufp[0..size-1]
	void write(const char* bufp, int size);
	
	// Write size bytes at offset
	void write(const char* bufp, int64_t pos, int size) {
		assert(isopen());
		flush();
		if (pos!=tell())
			seek(pos, SEEK_SET);
		write(bufp, size);
	}
	
	// set file pointer
	void seek(int64_t pos, int whence) {
		if (whence==SEEK_SET)
			whence=FILE_BEGIN;
		else if (whence==SEEK_CUR)
			whence=FILE_CURRENT;
		else if (whence==SEEK_END)
			whence=FILE_END;
		flush();
		LARGE_INTEGER distance;
		distance.QuadPart = pos;
		if (!SetFilePointerEx(out, distance, NULL, whence)) error("output seek failed");
	}
	
	// get file pointer
	int64_t tell() const {
		LARGE_INTEGER zero = {}, position;
		if (!SetFilePointerEx(out, zero, &position, FILE_CURRENT)) throw ArchiveIOError("file position unavailable");
		return position.QuadPart+ptr;
	}
	
	// Truncate file and move file pointer to end
	void truncate(int64_t newsize=0) {
		seek(newsize, SEEK_SET);
		if (!SetEndOfFile(out)) error("output truncate failed");
	}
	
	void sync() {
		flush();
		if (!FlushFileBuffers(out)) throw ArchiveWriteError("Flushing archive", GetLastError());
	}

	// Close file and set date if not 0. Set attr if low byte is 'w'.
	void close(int64_t date=0, int64_t attr=0) {
		if (isopen()) {
			// we need to close the file after a previous write failure
			// -> catch possible flush() error
			bool werror = false;
			try {
				flush();
			} catch (std::exception& e) {
				werror = true;
			}
			if(!werror) // keep current date so that erroneous write can be recognized
				setDate(out, date);
			CloseHandle(out);
			out=INVALID_HANDLE_VALUE;
			if ((attr&255)=='w')
				SetFileAttributes(filename.c_str(), attr>>8);
			filename=L"";
		}
	}
	void finish(int64_t date=0, int64_t attr=0) {
        if (isopen()) flush();
        close(date, attr);
    }
    ~OutputFile() {close();}
};



// Read bufp[0..sz-1] and return number of bytes read
int InputFile::read(char* bufp, int sz) {
	int r=0;  // bytes read
	while (sz>0) {
		if (ptr<int(n)) {  // copy buf[ptr..n-1]
			int n1=n-ptr;
			if (n1>sz)
				n1=sz;
			memcpy(bufp+r, &buf[ptr], n1);
			ptr+=n1;
			sz-=n1;
			r+=n1;
		}
		else {  // refill buf
			assert(ptr==int(n));
			int c=get();
			if (c<0)
				return r;
			bufp[r++]=c;
			--sz;
		}
	}
	return r;
}

// Write bufp[0..sz-1]
void OutputFile::write(const char* bufp, int sz) {
	if (ptr==BUFSIZE) flush();
	while (sz>0) {
		assert(ptr>=0 && ptr<BUFSIZE);
		int n=BUFSIZE-ptr;  // number of bytes to copy to buf
		if (n>sz)
			n=sz;
		memcpy(&buf[ptr], bufp, n);
		sz-=n;
		bufp+=n;
		ptr+=n;
		if (ptr==BUFSIZE)
			flush();
	}
}







///////////////////////////////////////////////////////////////////////
/////////////////////////////// Archive ///////////////////////////////
///////////////////////////////////////////////////////////////////////

// An Archive is a multi-part file that supports encrypted input
class Archive: public libzpaq::Reader, public libzpaq::Writer {
	libzpaq::AES_CTR* aes;  // NULL if not encrypted
	struct FE {  // File element for multi-part archives
		string fn;    // file name
		int64_t end;  // size of previous and current files
		FE(): end(0) {}
		FE(const string& s, int64_t e): fn(s), end(e) {}
	};
	vector<FE> files;  // list of parts. only last part is writable.
	int fi;  // current file in files
	int64_t off;  // total offset over all files
	int mode;     // 'r', 'w', 't' for reading, writing, test, or 0 if closed
	InputFile in; // currently open input file
	OutputFile out;  // currently open output file
public:
	// Constructor
	Archive(): aes(0), fi(0), off(0), mode(0) {}
	
	// Destructor
	~Archive() {
        try { close(); }
        catch (...) { delete aes; } // Member destructors still close both file handles.
    }
	
	// Open filename for read and write. If filename contains wildards * or ?
	// then replace * with part number 1, 2, 3... or ? with single digits
	// up to the last existing file. Return true if at least one file is found.
	// If password is not NULL then assume the concatenation of the files
	// is in encrypted format. mode_ is 'r' for reading or 'w' for writing.
	// If the filename contains wildcards then output is to the first
	// non-existing file, else to filename. If newsize>=0 then truncate
	// the output to newsize bytes. If password and offset>0 then encrypt
	// output as if previous parts had size offset and salt salt.
	// Test mode 't' is like 'w' but without writing to disk.
	bool open(const char* filename, const char* password=0, int mode_='r',
		int64_t newsize=-1, int64_t offset=0, const char* salt=0);
	
	// True if archive is open
	bool isopen() const {return files.size()>0;}
	
	// Position the next read or write offset to p.
	void seek(int64_t p, int whence);
	
	// Return current file offset.
	int64_t tell() const {return off;}
	
	// Read up to n bytes into buf at current offset. Return 0..n bytes
	// actually read. 0 indicates EOF.
	int read(char* buf, int n) {
		assert(mode=='r');
		if (fi>=size(files))
			return 0;
		if (!in.isopen())
			return 0;
		n=in.read(buf, n);
		if (in.read_error) throw ArchiveIOError("archive read failed");
		seek(n, SEEK_CUR);
		return n;
	}
	
	// Read and return 1 byte or -1 (EOF)
	int get() {
		assert(mode=='r');
		if (fi>=size(files))
			return -1;
		while (off==files[fi].end) {
			in.close();
			if (++fi>=size(files))
				return -1;
			if (!in.open(files[fi].fn.c_str(), aes, fi>0 ? files[fi-1].end : 0))
				error("cannot read next archive part");
		}
		++off;
		const int byte = in.get();
		if (in.read_error) throw ArchiveIOError("archive read failed");
		return byte;
	}
	
	// Write one byte
	void put(int c) {
		assert(fi==size(files)-1);
		if (mode=='w') {
			assert(fi>0 || out.tell()==off);
			assert(fi==0 || out.tell()+files[fi-1].end==off);
			assert(mode=='w');
			out.put(c);
		}
		++off;
	}
	
	// Write buf[0..n-1]
	void write(const char* buf, int n) {
		assert(fi==size(files)-1);
		if (mode=='w') {
			assert(fi>0 || out.tell()==off);
			assert(fi==0 || out.tell()+files[fi-1].end==off);
			out.write(buf, n);
		}
		off+=n;
	}
	
	void sync() { if (out.isopen()) out.sync(); }

	// Close any open part
	void close() {
		if (out.isopen()) {
			int64_t sz=out.tell();
			out.close();
			if (sz==0 && fi+1u==files.size())
				delete_file(files[fi].fn.c_str());
		}
		if (in.isopen())
			in.close();
		if (aes) {
			delete aes;
			aes=0;
		}
		files.clear();
		fi=0;
		off=0;
		mode=0;
	}
	
	// Seek to newsize and truncate. Must be in the last part open for writing.
	void truncate(int64_t newsize) {
		seek(newsize, SEEK_SET);
		if (mode=='w' && out.isopen())
			out.truncate(out.tell());
	}
};

bool Archive::open(const char* filename, const char* password, int mode_, int64_t newsize, int64_t offset, const char* salt) {
	assert(filename);
	assert(mode_=='r' || mode_=='w' || mode_=='t');
	mode=mode_;
	
	// Read part files and get sizes. Get salt from the first part.
	string next;
	for (int i=1; !offset; ++i) {
		next=subpart(filename, i);
		if (!exists(next))
			break;
		if (files.size()>0 && files[0].fn==next)
			break; // part overflow
		
		// set up key from salt in first file
		if (!in.open(next.c_str()))
			//ioerr(next.c_str());
			error(next.c_str());
		if (i==1 && password && newsize!=0) {
			char slt[32], key[32];
			if (in.read(slt, 32)!=32)
				error("no salt");
			libzpaq::stretchKey(key, password, slt);
			aes=new libzpaq::AES_CTR(key, 32, slt);
		}
		
		// Get file size
		in.seek(0, SEEK_END);
		files.push_back(FE(next,in.tell()+(files.size() ? files[files.size()-1].end : 0)));
		in.close();
		if (next==filename)
			break;  // no wildcards
	}
	
	// If offset is not 0 then use it for the part sizes and use
	// salt as the salt of the first part.
	if (offset>0) {
		files.push_back(FE("", offset));
		files.push_back(FE(filename, offset));
		if (password) {
			assert(salt);
			char key[32]={0};
			libzpaq::stretchKey(key, password, salt);
			aes=new libzpaq::AES_CTR(key, 32, salt);
		}
	}
	
	// Open file for reading
	fi=files.size();
	if (mode=='r') {
		seek(32*(password!=0), SEEK_SET);  // open first input file
		return files.size()>0;
	}
	
	// Truncate, deleting extra parts
	if (newsize>=0) {
		while (files.size()>0 && files.back().end>newsize) {
			if (newsize==0 || (files.size()>1 && files[files.size()-2].end>=newsize)) {
				if (mode=='w') {
					//printUTF8(files.back().fn.c_str());
					//printf(" deleted.\n");
					next=files.back().fn.c_str();
					if (!delete_file(files.back().fn.c_str())) error("could not remove obsolete archive volume");
				}
				files.pop_back();
			}
			else if (files.size()>0) {
				if (!out.open(files.back().fn.c_str()))
					//ioerr("cannot open archive part to truncate");
					error("cannot open archive part to truncate");
				int64_t newlen=newsize;
				if (files.size()>=2)
					newlen-=files[files.size()-2].end;
				assert(newlen>=0);
				if (mode=='w') {
					//printUTF8(files.back().fn.c_str());
					//printf(" truncated from %1.0f to %1.0f bytes.\n",out.tell()+0.0, newlen+0.0);
					out.truncate(newlen);
					out.close();
				}
				files.back().end=newsize;
			}
		}
	}
	
	// Get name of part to write. If filename has wildcards then use
	// the next part number, else just filename.
	if (files.size()==0 || (next!=filename && next!=files[0].fn))
		files.push_back(FE(next, files.size() ? files.back().end : 0));
	
	// Write salt for a new encrypted archive
	fi=files.size()-1;
	assert(fi>=0);
	if (password && !aes) {
		assert(fi==0);
		assert(files.size()==1);
		if (mode=='w') {
			if (!out.open(files[fi].fn.c_str()))
				error("cannot write salt to archive");
			out.seek(0, SEEK_SET);
		}
		char key[32]={0};
		char slt[32]={0};
		if (salt)
			memcpy(slt, salt, 32);
		else
			libzpaq::random(slt, 32);
		libzpaq::stretchKey(key, password, slt);
		aes=new libzpaq::AES_CTR(key, 32, slt);
		if (mode=='w') {
			out.write(slt, 32);
			files[fi].end=out.tell();  // 32
			out.finish();
		}
		else
			files[fi].end=32;
	}
	
	// Open for output
	assert(fi+1==size(files));
	assert(fi>=0);
	if (mode=='w') {
		makepath(files[fi].fn);
		if (!out.open(files[fi].fn.c_str(), aes, fi>0 ? files[fi-1].end : 0))
			error("cannot open archive for output");
	}
	off=files.back().end;
	assert(mode=='t' || fi>0 || files[fi].end==out.tell());
	assert(mode=='t' || fi==0 || files[fi].end==out.tell()+files[fi-1].end);
	return true;
}

void Archive::seek(int64_t p, int whence) {
	if (whence==SEEK_SET)
		off=p;
	else if (whence==SEEK_CUR)
		off+=p;
	else if (whence==SEEK_END)
		off=(files.size() ? files.back().end : 0)+p;
	else
		assert(false);
	if (mode=='r') {
		int oldfi=fi;
		for (fi=0; fi<size(files) && off>=files[fi].end; ++fi);
		if (fi!=oldfi) {
			in.close();
			if (fi<size(files) && !in.open(files[fi].fn.c_str(), aes, fi>0 ? files[fi-1].end : 0))
				error("cannot reopen archive after seek");
		}
		if (fi<size(files))
			in.seek(off-files[fi].end, SEEK_END);
	}
	else if (mode=='w') {
		assert(files.size()>0);
		assert(out.isopen());
		assert(fi+1==size(files));
		p=off;
		if (files.size()>=2)
			p-=files[files.size()-2].end;
		if (p<0)
			error("seek before start of output");
		if (mode=='w')
			out.seek(p, SEEK_SET);
	}
}








///////////////////////////////////////////////////////////////////////
///////////////////////// System info /////////////////////////////////
///////////////////////////////////////////////////////////////////////

// return number of sytem CPUs (not necessarily = number of CPU cores, due to Intel HT), limit to two for x86
int numberOfProcessors() {
	SYSTEM_INFO si;
	GetSystemInfo(&si);
	int i = static_cast<int>(si.dwNumberOfProcessors);
	i = (i < 1) ? 1 : i;
	#if !defined _M_X64 && !defined __amd64__
		i = (i > 2) ? 2 : i;
	#endif
	return i;
}

// return real number of CPU cores (physical CPUs) - works on Win XP and newer
// (although MSDN states that it won't work until Server 2003 or XP x64)
int numberOfCores() {
	typedef BOOL (WINAPI *GLPI)(PSYSTEM_LOGICAL_PROCESSOR_INFORMATION, PDWORD);
	PSYSTEM_LOGICAL_PROCESSOR_INFORMATION buffer = NULL;
	char* buffer_p = NULL;
	GLPI glpi = NULL;
	glpi = (GLPI)GetProcAddress(GetModuleHandle(L"kernel32"), "GetLogicalProcessorInformation");
	if(!glpi)
		return 0;
	int done = 0;
	DWORD buffer_bytes = 0;
	while(!done) {
		if(glpi(buffer, &buffer_bytes) == FALSE) {
			if(GetLastError() == ERROR_INSUFFICIENT_BUFFER) {
				size_t target_size = static_cast<size_t>(buffer_bytes);
				size_t struct_size = sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION);
				if(target_size < struct_size || (target_size % struct_size))
					done = 2;
				else {
					// can we have this very same error two times, even when reserving enough space after the first run ?
					if(buffer_p) {
						delete[] buffer_p;
						buffer_p = NULL;
					}
					buffer_p = new (std::nothrow) char[buffer_bytes];
					buffer = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION>(buffer_p);
					if(!buffer_p)
						done = 2;
				}
			}
			else
				done = 2;
		}
		else
			done = 1;
	}
	if(done == 2) {
		if(buffer_p)
			delete[] buffer_p;
		return 0;
	}
	int corecount = 0;
	for(size_t i = 0; i < (buffer_bytes / sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION)); i++) {
		switch(buffer[i].Relationship) {
			case RelationProcessorCore:
				corecount++;
				break;
			default:
				break;
		}
	}
	delete[] buffer_p;
	return corecount;
}

///////////////////////////////////////////////////////////////////////
////////////////////////////// misc ///////////////////////////////////
///////////////////////////////////////////////////////////////////////

// For libzpaq output to a string less than 64K chars
struct StringWriter: public libzpaq::Writer {
	string s;
	void put(int c) {
		if (s.size()>=65535)
			error("string too long");
		s+=char(c);
	}
};

// In Windows convert upper case to lower case.
inline int tolowerW(int c) {
	if (c>='A' && c<='Z')
		return c-'A'+'a';
	return c;
}

// Return true if strings a == b or a+"/" is a prefix of b
// or a ends in "/" and is a prefix of b.
// Match ? in a to any char in b.
// Match * in a to any string in b.
// In Windows, not case sensitive.
bool ispath(const char* a, const char* b) {
	for (; *a; ++a, ++b) {
		const int ca=tolowerW(*a);
		const int cb=tolowerW(*b);
		if (ca=='*') {
			while (true) {
				if (ispath(a+1, b))
					return true;
				if (!*b)
					return false;
				++b;
			}
		}
		else if (ca=='?') {
			if (*b==0)
				return false;
		}
		else if (ca==cb && ca=='/' && a[1]==0)
			return true;
		else if (ca!=cb)
			return false;
	}
	return *b==0 || *b=='/';
}

// Read 4 byte little-endian int and advance s
unsigned btoi(const char* &s) {
	s+=4;
	return (s[-4]&255)|((s[-3]&255)<<8)|((s[-2]&255)<<16)|((s[-1]&255)<<24);
}

// Read 8 byte little-endian int and advance s
int64_t btol(const char* &s) {
	uint64_t r=btoi(s);
	return r+(uint64_t(btoi(s))<<32);
}

// get and copy sha256 hash from pw string and clear sensitive data afterwards
int _read_password(char* hash, char* pw) {
	libzpaq::SHA256 sha256;
	int result = 0;
	for(; pw && *pw; ++pw)
		sha256.put(*pw);
	result = sha256.usize();
	memcpy(hash, sha256.result(), 32);
	srand(static_cast<unsigned int>(time(NULL)));
	for(int i = 0; i < 4; i++)
		sha256.put(rand());
	sha256.put(*sha256.result());
	return result;
}
























///////////////////////////////////////////////////////////////////////
/////////////////////////////// Jidac /////////////////////////////////
///////////////////////////////////////////////////////////////////////

// A Jidac object represents an archive contents: a list of file
// fragments with hash, size, and archive offset, and a list of
// files with date, attributes, and list of fragment pointers.
// Methods add to, extract from, compare, and list the archive.

// enum for version
static const int64_t DEFAULT_VERSION=99999999999999LL; // unless -until

// fragment hash table entry
struct HT {
	unsigned char sha1[20];  // fragment hash
	int usize;      // uncompressed size, -1 if unknown, -2 if not init
	HT(const char* s=0, int u=-2) {
		if (s)
			memcpy(sha1, s, 20);
		else
			memset(sha1, 0, 20);
		usize=u;
	}
};

// filename entry
struct DT {
	int64_t date;          // decimal YYYYMMDDHHMMSS (UT) or 0 if deleted
	int64_t size;          // size or -1 if unknown
	int64_t attr;          // first 8 attribute bytes
	int64_t data;          // sort key or frags written. -1 = do not write
	// pointer to string to prevent nested string copy and to lower mem requirements
	string* fullpath;          // 
	std::wstring* display;          // 
	vector<unsigned> ptr;  // fragment list
	DT(): date(0), size(0), attr(0), data(0), fullpath(NULL), display(NULL) {}
};
typedef map<string, DT> DTMap;

// list of blocks to extract
struct Block {
	int64_t offset;       // location in archive
	int64_t usize;        // uncompressed size, -1 if unknown (streaming)
	vector<DTMap::iterator> files;  // list of files pointing here
	unsigned start;       // index in ht of first fragment
	unsigned size;        // number of fragments to decompress
	unsigned extracted;   // number of fragments decompressed OK
	enum {READY, WORKING, GOOD, BAD} state;
	Block(unsigned s, int64_t o): offset(o), usize(-1), start(s),
		size(0), extracted(0), state(READY) {}
	
	Block(): offset(0), usize(0), start(0),
		size(0), extracted(0), state(READY) {}
};

// Version info
struct VER {
	int64_t date;          // 0 if not JIDAC
	int64_t offset;        // start of transaction
	int64_t csize;         // size of compressed data, -1 = no index
	int updates;           // file updates
	int deletes;           // file deletions
	unsigned firstFragment;// first fragment ID
	VER() {memset(this, 0, sizeof(*this));}
};










///////////////////////////////////////////////////////////////////////
////////////////////////////// wrapper ////////////////////////////////
///////////////////////////////////////////////////////////////////////

class Jidac;

typedef map<string,map<unsigned long,std::pair<unsigned long,DTMap::iterator> > > dirstamp_map;
typedef map<unsigned long,std::pair<unsigned long,DTMap::iterator> > dirstamp_map_intern;

typedef struct _CUSTOMVerName {
	// custom string reference types
	int TTYPE_STRING, TTYPE_YEAR, TTYPE_MONTH, TTYPE_DAY, TTYPE_HOUR, TTYPE_MINUTE, TTYPE_SECOND,
		TTYPE_VERSION, TTYPE_ADDED, TTYPE_DELETED, TTYPE_CSIZE_B, TTYPE_CSIZE_K, TTYPE_CSIZE_M,
		TTYPE_CSIZE_G, TTYPE_ADSCOUNT, TTYPE_ANAME;
	map<std::wstring, std::wstring> custommap_cache;
	vector<std::wstring> custommap_string; // keeps trivial strings
	vector<int> custommap_type;
	_CUSTOMVerName(const std::wstring customstr, const wchar_t* arcname, bool force_date = true) {
		TTYPE_STRING = 0x1FFFF, TTYPE_YEAR = 0x2FFFF, TTYPE_MONTH = 0x3FFFF, TTYPE_DAY = 0x4FFFF,
			TTYPE_HOUR = 0x5FFFF, TTYPE_MINUTE = 0x6FFFF, TTYPE_SECOND = 0x7FFFF, TTYPE_VERSION = 0x8FFFF,
			TTYPE_ADDED = 0x9FFFF, TTYPE_DELETED = 0xAFFFF, TTYPE_CSIZE_B = 0xBFFFF, TTYPE_CSIZE_K = 0xCFFFF,
			TTYPE_CSIZE_M = 0xDFFFF, TTYPE_CSIZE_G = 0xEFFFF, TTYPE_ADSCOUNT = 0xFFFFF, TTYPE_ANAME = 0x10FFFF;
		std::wstring token;
		std::wstring arcstring;
		if(arcname && *arcname) {
			arcstring = arcname;
			size_t t = arcstring.find_last_of(L'\\');
			if(t != string::npos && t < (arcstring.length() - 1)) {
				arcstring = arcname + t + 1;
				t = arcstring.find_last_of(L'.');
				if(t != string::npos && t)
					arcstring.erase(t);
			}
		}
		size_t trivial_length = 0;
		std::set<int> mand_fields;
		for(size_t i = 0; i < customstr.length(); i++) {
			if(customstr[i] != L'$' && customstr[i] != L'%') { // no $ at that position -> save
				token += customstr[i];
				continue;
			}
			if((i+1 < customstr.length() && customstr[i] == L'$'
					&& (customstr[i+1] == L'Y' || customstr[i+1] == L'M' || customstr[i+1] == L'D'
					|| customstr[i+1] == L'h' || customstr[i+1] == L'm'|| customstr[i+1] == L's'))
					|| (i+2 < customstr.length() && customstr[i] == L'%' && (customstr[i+1] == L'v'
					|| customstr[i+1] == L'a' || customstr[i+1] == L'd' || customstr[i+1] == L'b'
					|| customstr[i+1] == L'k' || customstr[i+1] == L'm' || customstr[i+1] == L'g'
					|| customstr[i+1] == L's' || customstr[i+1] == L'n')
					&& ((customstr[i+2] >= 48 && customstr[i+2] <= 57)
					|| (customstr[i+2] >= 97 && customstr[i+2] <= 102)))) {
				if(i > 0 && token.length() && token[token.length()-1] == 94) { // ASCII for ^
					token.erase(token.length()-1, 1); // delete (one) ^ - could be a chain like: ^^^^$Y
					token += customstr[i];
					continue;
				}
				if(token.length()) {
					custommap_string.push_back(token);
					custommap_type.push_back(TTYPE_STRING);
					trivial_length += token.length();
				}
				token.clear();
				bool is_mand = customstr[i] == L'$';
				bool is_name = customstr[i+1] == L'n';
				int o_type = 0;
				if(is_mand) {
					if(customstr[i+1] == L'Y')
						o_type = TTYPE_YEAR;
					else if(customstr[i+1] == L'M')
						o_type = TTYPE_MONTH;
					else if(customstr[i+1] == L'D')
						o_type = TTYPE_DAY;
					else if(customstr[i+1] == L'h')
						o_type = TTYPE_HOUR;
					else if(customstr[i+1] == L'm')
						o_type = TTYPE_MINUTE;
					else if(customstr[i+1] == L's')
						o_type = TTYPE_SECOND;
					if(!force_date)
						trivial_length += ((customstr[i+1] == L'Y') ? 4 : 2);
				}
				else {
					int c_len = 0;
					if(customstr[i+2] <= 57)
						c_len = customstr[i+2] - 48;
					else
						c_len = customstr[i+2] - 87;
					if(!is_name)
						trivial_length += 15;
					if(customstr[i+1] == L'v')
						o_type = TTYPE_VERSION;
					else if(customstr[i+1] == L'a')
						o_type = TTYPE_ADDED;
					else if(customstr[i+1] == L'd')
						o_type = TTYPE_DELETED;
					else if(customstr[i+1] == L'b')
						o_type = TTYPE_CSIZE_B ;
					else if(customstr[i+1] == L'k')
						o_type = TTYPE_CSIZE_K;
					else if(customstr[i+1] == L'm')
						o_type = TTYPE_CSIZE_M;
					else if(customstr[i+1] == L'g')
						o_type = TTYPE_CSIZE_G;
					else if(customstr[i+1] == L's')
						o_type = TTYPE_ADSCOUNT;
					else if(is_name) {
						size_t t = static_cast<size_t>(c_len);
						if(t && t < arcstring.length()) {
							custommap_string.push_back(arcstring.substr(0, t));
							trivial_length += t;
						}
						else {
							custommap_string.push_back(arcstring);
							trivial_length += arcstring.length();
						}
						custommap_type.push_back(TTYPE_STRING);
					}
					if(!is_name)
						o_type += c_len;
				}
				if(!is_name && (!is_mand || (is_mand && mand_fields.find(o_type) == mand_fields.end()))) {
					custommap_type.push_back(o_type);
					if(is_mand)
						mand_fields.insert(o_type);
				}
				i += (is_mand) ? 1 : 2;
			}
			else
				token += customstr[i];
		}
		if(token.length()) { // save the possible remainder
			custommap_string.push_back(token);
			custommap_type.push_back(TTYPE_STRING);
			trivial_length += token.length();
		}
		
		// to keep dir entries for each version individual
		// we need all six date fields in the string once;
		// everything else (remaining fields, separator strings) can be opt-in
		if(force_date && mand_fields.find(TTYPE_YEAR) == mand_fields.end())
			custommap_type.push_back(TTYPE_YEAR);
		if(force_date && mand_fields.find(TTYPE_MONTH) == mand_fields.end())
			custommap_type.push_back(TTYPE_MONTH);
		if(force_date && mand_fields.find(TTYPE_DAY) == mand_fields.end())
			custommap_type.push_back(TTYPE_DAY);
		if(force_date && mand_fields.find(TTYPE_HOUR) == mand_fields.end())
			custommap_type.push_back(TTYPE_HOUR);
		if(force_date && mand_fields.find(TTYPE_MINUTE) == mand_fields.end())
			custommap_type.push_back(TTYPE_MINUTE);
		if(force_date && mand_fields.find(TTYPE_SECOND) == mand_fields.end())
			custommap_type.push_back(TTYPE_SECOND);
		
		// maximum name length exceeded
		if((trivial_length + (force_date ? (14) : (0))) > DIRSTRING_LIMIT) {
			custommap_string.clear();
			if(!force_date) {
				custommap_type.clear();
				// use the custom string literal (can't be > DIRSTRING_LIMIT due to custom_name_sweep())
				custommap_string.push_back(customstr);
				custommap_type.push_back(TTYPE_STRING);
			}
			else {
				// worst case: trivial strings plus mandatory fields exceed maximum name length
				// -> delete all trivial strings
				vector<int> vtmp;
				for(size_t t = 0; t < custommap_type.size(); t++) {
					if(mand_fields.find(custommap_type[t]) != mand_fields.end())
						vtmp.push_back(custommap_type[t]);
				}
				custommap_type = vtmp;
			}
		}
	}
	void vdigit2dstring(const string& in, std::wstring& out, const int64_t date, size_t v, int updates = 0, int deletes = 0, int64_t size = 0, int adses = 0) {
		out.clear();
		str2wstr__(in.data(), VERSION_DIGITS, out);
		map<std::wstring, std::wstring>::iterator it = custommap_cache.find(out);
		if(it != custommap_cache.end()) {
			out = it->second;
			// important to use ZPAQ "non-standard" UTF-8 to UTF-16 recoding for the remaining path string
			str2wstr__(in.data() + VERSION_DIGITS, in.length() - VERSION_DIGITS, out);
			return;
		}
		std::wstring& cache_tmp = custommap_cache[out] = L"";
		
		out.clear();
		// we can never exceed 255 with any string part after parsing the pattern
		wchar_t buf[256];
		const size_t buf_size = sizeof(buf) / sizeof(wchar_t);
		SYSTEMTIME st = { static_cast<WORD>(date/10000000000LL%10000), static_cast<WORD>(date/100000000%100), 0, static_cast<WORD>(date/1000000%100),
			static_cast<WORD>(date/10000%100), static_cast<WORD>(date/100%100), static_cast<WORD>(date%100), 0 };
		// we might want to initialize st_loc to zero, in case date is zero and conversion therefore fails
		SYSTEMTIME st_loc = {};
		SystemTimeToTzSpecificLocalTime(NULL, &st, &st_loc);
		
		const wchar_t spec1[] = L"%0*u";
		const wchar_t spec2[] = L"%0*.0f";
		bool error = false;
		unsigned int rplstring_nr = 0;
		std::vector<int>::const_iterator t_type = custommap_type.begin();
		for(; t_type != custommap_type.end(); ++t_type) {
			if(!error && *t_type == TTYPE_STRING)
				out += custommap_string[rplstring_nr++];
			else if(!error && *t_type >= TTYPE_YEAR && *t_type < TTYPE_MONTH) {
				if(!(error = swprintf(buf, buf_size, L"%u", st_loc.wYear) <= 0))
					out += buf;
			}
			else if(!error && *t_type >= TTYPE_MONTH && *t_type < TTYPE_DAY) {
				if(!(error = swprintf(buf, buf_size, L"%02u", st_loc.wMonth) <= 0))
					out += buf;
			}
			else if(!error && *t_type >= TTYPE_DAY && *t_type < TTYPE_HOUR) {
				if(!(error = swprintf(buf, buf_size, L"%02u", st_loc.wDay) <= 0))
					out += buf;
			}
			else if(!error && *t_type >= TTYPE_HOUR && *t_type < TTYPE_MINUTE) {
				if(!(error = swprintf(buf, buf_size, L"%02u", st_loc.wHour) <= 0))
					out += buf;
			}
			else if(!error && *t_type >= TTYPE_MINUTE && *t_type < TTYPE_SECOND) {
				if(!(error = swprintf(buf, buf_size, L"%02u", st_loc.wMinute) <= 0))
					out += buf;
			}
			else if(!error && *t_type >= TTYPE_SECOND && *t_type < TTYPE_VERSION) {
				if(!(error = swprintf(buf, buf_size, L"%02u", st_loc.wSecond) <= 0))
					out += buf;
			}
			else if(!error && *t_type >= TTYPE_VERSION && *t_type < TTYPE_ADDED) {
				if(!(error = swprintf(buf, buf_size, spec1, *t_type - TTYPE_VERSION, v) <= 0))
					out += buf;
			}
			else if(!error && *t_type >= TTYPE_ADDED && *t_type < TTYPE_DELETED) {
				if(!(error = swprintf(buf, buf_size, spec1, *t_type - TTYPE_ADDED, static_cast<unsigned int>(updates)) <= 0))
					out += buf;
			}
			else if(!error && *t_type >= TTYPE_DELETED && *t_type < TTYPE_CSIZE_B) {
				if(!(error = swprintf(buf, buf_size, spec1, *t_type - TTYPE_DELETED, static_cast<unsigned int>(deletes)) <= 0))
					out += buf;
			}
			else if(!error && *t_type >= TTYPE_CSIZE_B && *t_type < TTYPE_CSIZE_K) {
				if(!(error = swprintf(buf, buf_size, spec2, *t_type - TTYPE_CSIZE_B, static_cast<double>(size)) <= 0))
					out += buf;
			}
			else if(!error && *t_type >= TTYPE_CSIZE_K && *t_type < TTYPE_CSIZE_M) {
				if(!(error = swprintf(buf, buf_size, spec2, *t_type - TTYPE_CSIZE_K, static_cast<double>(size) / 1024) <= 0))
					out += buf;
			}
			else if(!error && *t_type >= TTYPE_CSIZE_M && *t_type < TTYPE_CSIZE_G) {
				if(!(error = swprintf(buf, buf_size, spec2, *t_type - TTYPE_CSIZE_M, static_cast<double>(size) / 1024 / 1024) <= 0))
					out += buf;
			}
			else if(!error && *t_type >= TTYPE_CSIZE_G && *t_type < TTYPE_ADSCOUNT) {
				if(!(error = swprintf(buf, buf_size, spec2, *t_type - TTYPE_CSIZE_G, static_cast<double>(size) / 1024 / 1024 / 1024) <= 0))
					out += buf;
			}
			else if(!error && *t_type >= TTYPE_ADSCOUNT) {
				if(!(error = swprintf(buf, buf_size, spec1, *t_type - TTYPE_ADSCOUNT, static_cast<unsigned int>(adses)) <= 0))
					out += buf;
			}
		}
		// error? -> use original digit scheme
		if(error) {
			out.clear();
			str2wstr__(in.data(), VERSION_DIGITS, out);
		}
		cache_tmp = out;
		// important to use ZPAQ "non-standard" UTF-8 to UTF-16 recoding for the remaining path string
		str2wstr__(in.data() + VERSION_DIGITS, in.length() - VERSION_DIGITS, out);
	}
	
} CUSTOMVerName;

typedef struct _EXTRACTdat {
	DTMap::iterator entry;
	string outpath;
	std::wstring displayname;
	_EXTRACTdat() {}
} EXTRACTdat;

typedef struct _PACKdat {
	string entry;
	string inpath;
	std::wstring displayname;
	_PACKdat() {}
	void clear() {
		entry.clear();
		inpath.clear();
		displayname.clear();
	}
	static bool s_comp(const _PACKdat& l, const _PACKdat& r) {
		return (l.entry < r.entry);
	}
	static bool a_comp(const _PACKdat& l, const _PACKdat& r) {
		return (l.entry == r.entry);
	}
} PACKdat;


typedef struct _PROGRESSdat {
	std::wstring* ws;
	int64_t ts;
	int64_t td;
	string method_str;
	_PROGRESSdat(std::wstring* _ws, int64_t _ts, int64_t _td, const char* _method_str)
			: ws(_ws), ts(_ts), td(_td) {
		if(_method_str)
			method_str = _method_str;
	 }
} PROGRESSdat;


typedef struct _WRAPPERdata {
	volatile LONG extraction_error = 0;
    bool source_read_error = false;
    int packing_error = 0;
    bool finalizing = false;
	const int thread_count = U_THREADS;
	const bool franz_encoder = U_FRANZ != 0;
    const int compression_level = U_CLEVEL;
	const int block_size = U_BLOCKSIZE;
	const bool force_compare = FORCE_ADD_IDENT;
	const bool keep_unselected = KEEP_DELETED;
	const bool all_versions = ALL_VERSIONS;
	const bool full_state = FULL_STATE_EXTRACT;
	HANDLE commit_requested = nullptr;
	HANDLE commit_allowed = nullptr;
	std::list<EXTRACTdat> extractlist;
	std::deque<PACKdat> packlist;
	std::deque<PROGRESSdat> v_pdat;
	CUSTOMVerName cv_name;
	CUSTOMVerName nview_dirname;
	DTMap::iterator last_entry;
	DTMap::iterator index;
	size_t until_dummy_count;
	size_t until_dummy_count_max; // actual version amount of the archive for the optional "-until" dummy files option
	map<std::wstring,int64_t> until_dummy_map; // contains all version dir names for the optional "-until" dummy files
	map<std::wstring,size_t> full_version_map; // for optional full version extraction
	std::set<std::wstring> full_version_set; // for optional full version extraction
	size_t full_version_last; // to get the actual version for optional full version extraction
	size_t self_call_until; // do we call "ourself" through the wcx interface for optional full version extraction
	map<string,DTMap::iterator> ads_map;
	dirstamp_map dirstamp_range;
	map<size_t,int> ads_count;
	std::set<string> emptydir;
	std::wstring last_wstring;
	char supports_ads;
	bool extract;
	bool test;
	char is_tmp_extract;
	bool RESTORE_ADS;
	bool SET_DIR_DATES;
	bool MASK_LETTERS;
	bool TEXT_SEARCH;
	bool ALL_VERSIONS_DATES;
	bool ALL_VERSIONS_CDIR;
	bool ALL_VERSIONS_CDIR_DELETED;
	bool MASK_EMPTY;
	bool PACK_DISCARD;
	bool COMP_BLOCK_STATS;
	// variables for for progress dialog (either direcly from queue, or from "cache" if refresh)
	int canceled;
	int percentage;
	int64_t reported_bytes = 0;
	std::wstring last_display;
	std::wstring last_method;
	// 
	int64_t csize;
	HANDLE rollback_lock;
	CRITICAL_SECTION _csErrcollect;
	tProcessDataProcW progress_proc;
	CRITICAL_SECTION _csCancel;
	_WRAPPERdata(const wchar_t* arcname) :
			cv_name(*CUSTOM_VNAME, arcname),
			nview_dirname(*CUSTOM_CNAME, arcname, false),
			until_dummy_count(0), until_dummy_count_max(0), full_version_last(0),
			self_call_until(0),
			supports_ads(0), extract(false), test(false), is_tmp_extract(0), RESTORE_ADS(false),
			SET_DIR_DATES(true), MASK_LETTERS(true), TEXT_SEARCH(true), ALL_VERSIONS_DATES(false), ALL_VERSIONS_CDIR(false),
			ALL_VERSIONS_CDIR_DELETED(false), MASK_EMPTY(false), PACK_DISCARD(false), COMP_BLOCK_STATS(false),
			canceled(0), percentage(0), csize(0), rollback_lock(INVALID_HANDLE_VALUE), progress_proc(NULL) {
		InitializeCriticalSection(&_csCancel);
		InitializeCriticalSection(&_csErrcollect);
	}
	~_WRAPPERdata() {
		if (commit_requested) CloseHandle(commit_requested);
		if (commit_allowed) CloseHandle(commit_allowed);
		EnterCriticalSection(&_csCancel);
		LeaveCriticalSection(&_csCancel);
		DeleteCriticalSection(&_csCancel);
		if(rollback_lock != INVALID_HANDLE_VALUE)
			CloseHandle(rollback_lock);
		EnterCriticalSection(&_csErrcollect);
		LeaveCriticalSection(&_csErrcollect);
		DeleteCriticalSection(&_csErrcollect);
	}
	bool check_ads_support(const std::wstring& ws) {
		if(!supports_ads) {
			wchar_t buf[MAX_PATH];
			if(GetVolumePathName(ws.c_str(), buf, MAX_PATH)) {
				DWORD out[2];
				if(GetVolumeInformation(buf, NULL, 0, NULL, out + 1, out, NULL, 0))
					supports_ads = (out[0] & FILE_NAMED_STREAMS) ? 1 : -1;
				else
					supports_ads = -1;
			}
			else
				supports_ads = -1;
		}
		return (supports_ads > 0);
	}
	// 
	void show_progress() {
		if(!progress_proc)
			return;
		
		// note about pausing and synchronization:
		// if user pressed "pause" in pg dialog, the next call to progress_proc() will not(!) return
		// until user "unpauses" it
		// -> since we're in the critical section, this will make synchronization possible,
		//    because check_cancel() from background pack/extract threads would not return either,
		//    due to waiting for critical section (gs_cancel() call) which is now still blocked by
		//    show_progress() -> no more files or blocks are queued for processing (but bg threads
		//    still need to finish first; see description in plug-in readme)
		// -> will also not fill v_pdat with elements until being "unpaused"
		
		EnterCriticalSection(&_csCancel);
		
		bool cancel = gs_cancel(0, false) != 0;
		
		// nothing in queue -> just refresh dialog with the last string/state
		if(!v_pdat.size()) {
			// first refresh has still an empty queue -> show default message in 2nd line and set percentage accordingly
			if(!last_display.length() && extract && !cancel)
				last_display = L"\r\n" + (*languagemap)[1000].first;
			if(!percentage && extract && !cancel)
				percentage = -1000;
			
			// unclear if TC is able to return 0 (=canceled) again, after it returned it in the past
			// -> we track it with a separate var
			// -> show abort message in 2nd line in either case
			if(cancel)
				show_abort();
			else {
				cancel = progress_proc(const_cast<wchar_t*>(last_display.c_str()), percentage) == 0;
				if(cancel)
					gs_cancel(1, false); // increment counter
			}
			LeaveCriticalSection(&_csCancel);
			return;
		}
		while(v_pdat.size()) {
			const PROGRESSdat& pd = v_pdat.front(); // FIFO queue
			
			// a block statistics string for packing comes only once for each new block start
			// -> cache it in last_method and use it until a new value arrives (or end of pack operation);
			//    to make it better/longer visible in progress dialog and to reduce the false file count stats
			//    in the progress dialog (a bit)
			if(!extract && pd.method_str.length()) {
				last_method.clear();
				// possibly faster than Win-API str2wstr, but does not support > U+FFFF
				// (not used for method string anyway)
				str2wstr__(pd.method_str.data(), pd.method_str.length(), last_method);
			}
			
			int64_t ts = pd.ts;
			int64_t td = pd.td;
			// always reassign last_display
			last_display = (pd.ws && pd.ws->length()) ? *(pd.ws) : last_display;
			// never show empty string when extracting
			// -> use last available string or show default message in 2nd line
			// -> happens only if queue already has an entry on first refresh call
			if(!last_display.length() && extract && !cancel)
				last_display = L"\r\n" + (*languagemap)[1000].first;
			
			if (!extract) {
                size_t suffix = last_display.find(L'\r');
                if (suffix != std::wstring::npos) last_display.erase(suffix);
                last_display += L"\r\n" + (*languagemap)[1005].first;
            }
			if(td > ts)
				td = ts;
			float f = ((td*100.0f) / (ts+0.5f)) + 0.5f + 1000;
			percentage = static_cast<int>(-f);
			// (-1000..-1100) for second progress bar when extracting
			percentage = (percentage > -1000) ? -1000 : percentage;
			percentage = (percentage < -1100) ? -1100 : percentage;
			// (0..-100) for first (only) progress bar when packing
			if(!extract) percentage = std::max(-99, percentage + 1000);
			// temp. extraction seems to show only one p. bar
			if(is_tmp_extract > 0)
				percentage += 1000;
			
			// use the last available block statistics string if not empty
			// (empty when option for block statistics is off, or no string received yet)
			if(!extract && last_method.length())
				last_display += L"\r\n(" + last_method + L")";
			
			if(cancel)
				show_abort();
			else {
				while (reported_bytes < td && !cancel) {
                    const int bytes = static_cast<int>(std::min<int64_t>(td - reported_bytes, INT_MAX));
                    reported_bytes += bytes;
                    cancel = progress_proc(nullptr, bytes) == 0;
                }
                if (!cancel)
                    cancel = progress_proc(const_cast<wchar_t*>(last_display.c_str()), percentage) == 0;
				if(cancel)
					gs_cancel(1, false); // increment counter
			}
			// remove current/front element (loop ends if this was the last element)
			v_pdat.pop_front();
		}
		LeaveCriticalSection(&_csCancel);
	}
	void show_abort() {
		std::wstring to_display(last_display);
		size_t line2 = to_display.find_first_of(L"\r\n");
		if(line2 != string::npos)
			to_display.erase(line2);
		to_display += L"\r\n" + (*languagemap)[1002].first;
		progress_proc(const_cast<wchar_t*>(to_display.c_str()), percentage);
	}
	int gs_cancel(int in = 0, bool _extern = true, PROGRESSdat* queue = NULL) {
		if(_extern)
			EnterCriticalSection(&_csCancel);
		if(in)
			canceled += in;
		int tmp = canceled;
		if(_extern) {
			if(queue && progress_proc) {
                if (!extract && !v_pdat.empty()) {
                    if (queue->method_str.empty()) queue->method_str = v_pdat.back().method_str;
                    v_pdat.back() = *queue;
                } else v_pdat.push_back(*queue);
            }
			LeaveCriticalSection(&_csCancel);
		}
		return tmp;
	}
} WRAPPERdata;


void check_cancel(bool& canceled, std::wstring* ws, int64_t ts, int64_t td, WRAPPERdata* wdat, const char* method_str = NULL) {
	//if(!canceled) {
		PROGRESSdat queue(ws, ts, td, method_str);
		canceled = wdat->gs_cancel(0, true, &queue) != 0;
	//}
}


///////////////////////////////////////////////////////////////////////
//////////////////////////// wrapper end //////////////////////////////
///////////////////////////////////////////////////////////////////////





class CompressJob;

// Do everything
class Jidac {
private:
	WRAPPERdata* wdat;
	CRITICAL_SECTION _csErrcollect;
	string error_string;
	// progresd dialog refresher bg thread
	HANDLE h_pd;
	string add_bg_exception_msg;
	
	
public:
	int doCommand(int argc, const char** argv);
	
	void __pw(string*, bool, string*, bool);
	int __add(const char*, const char*, const string&);
	int __list(const char*, tHeaderDataExW*);
	bool __list_vcompare(const char*, const std::wstring&, std::string&);
	int __extract(bool);
	
	Jidac(WRAPPERdata* _wdat) : wdat(_wdat), h_pd(NULL) {
		// we shouldn't manage these handles in the Jidac class,
		// due to copy contructor in add()
		// (the "Rule of Three" doesn't really apply, as handles are a more or less
		// global and immutable resources, and we shouldn't recreate them all the time
		// and close the old ones in the Jidac destructor)
		// -> make simple copies from the wrapperdata struct
		_csErrcollect = wdat->_csErrcollect;
		
		// Initialize options to default values
		command = "";
		force = false;
		fragment = 6;
		all = 0;
		last = false;
		password = NULL;  // no password
		method = "";  // 0..5
		noattributes = false;
		nodelete = false;
		summary = 0; // detailed: -1
		dotest = false;  // -test
		threads = 0; // 0 = auto-detect
		version = DEFAULT_VERSION;
		date = 0;
		
		// Init archive state
		ht.resize(1);  // element 0 not used
		ver.resize(1); // version 0
		dhsize = dcsize=0;
	};
	~Jidac() {
		for(size_t i = 0; i < sizeof(password_string); i++)
			password_string[i] = 0;
	};
	
	void get_customstring(const string& in, const DTMap::iterator& p, std::wstring& out, bool for_merge_dir = false) {
		size_t v = static_cast<size_t>(strtoul(in.c_str(), NULL, 10));
		if(v < ver.size()) {
			if(for_merge_dir && all) {
				// we're only here if dt has at least one entry -> safe to iterate backwards from end
				// (assuming binary ASCII sort due to map, i.e. last version comes last)
				DTMap::iterator it = dt.end();
				--it;
				DTMap::iterator q = dt.find(it->first.substr(0, VERSION_DIGITS + 1));
				wdat->nview_dirname.vdigit2dstring(in, out, (q != dt.end()) ? q->second.date : 0, ver.size() - 1);
				return;
			}
			int64_t s = ((v+1 < ver.size()) ? ver[v+1].offset : wdat->csize) - ver[v].offset;
			map<size_t,int>::const_iterator ads_it = wdat->ads_count.find(v);
			int adses = (ads_it != wdat->ads_count.end()) ? ads_it->second : 0;
			wdat->cv_name.vdigit2dstring(in, out, p->second.date, v, ver[v].updates, ver[v].deletes, s, adses);
		}
		else
			vdigit2dstring(in, p->second.date, out);
	}
	void __printf(bool show_error, const char* format, ...) {
		EnterCriticalSection(&_csErrcollect);
		const size_t msg_b_size = 4096;
		char msg_b[msg_b_size];
		va_list argptr;
		va_start(argptr, format);
		int i = 0;
		if(show_error) {
			string s;
			int err = GetLastError();
			s = "%s: ";
			switch(err) {
				case ERROR_FILE_NOT_FOUND:
					s += (*languagemap)[1300].second; break;
				case ERROR_PATH_NOT_FOUND:
					s += (*languagemap)[1301].second; break;
				case ERROR_ACCESS_DENIED:
					s += (*languagemap)[1302].second; break;
				case ERROR_SHARING_VIOLATION:
					s += (*languagemap)[1303].second; break;
				case ERROR_BAD_PATHNAME:
					s += (*languagemap)[1304].second; break;
				case ERROR_INVALID_NAME:
					s += (*languagemap)[1305].second; break;
				case ERROR_NETNAME_DELETED:
					s += (*languagemap)[1306].second; break;
				default: {
					s += (*languagemap)[1307].second;
					s += " %d";
					break;
				}
			}
			s += "\n";
			i = _snprintf(msg_b, msg_b_size - 1, s.c_str(), format, err);
			error_string.append(msg_b, ((i == -1) ? (msg_b_size - 1) : i));
		}
		else {
			i = _vsnprintf(msg_b, msg_b_size - 1, format, argptr);
			error_string.append(msg_b, ((i == -1) ? (msg_b_size - 1) : i));
		}
		va_end(argptr);
		LeaveCriticalSection(&_csErrcollect);
	}
	
	const string& get_error() {
		return error_string;
	}
	
	const string& get_arcpath() {
		return archive;
	}
	
	int list_until_dummy(tHeaderDataExW* thw) {
		// standard archive view  or when having only one version anyway -> return normal
		if(!(all && CUSTOM_UNTIL_LISTING) || wdat->until_dummy_count_max == 1)
			return 1;
		
		// until_dummy_count_max shows version number count of archive
		// -> also stop if we don't have enough name strings in the map (should never happen)
		if(wdat->until_dummy_count == wdat->until_dummy_count_max || wdat->until_dummy_map.empty())
			return 1;
		
		// get front/first element (sorting doesn't matter, as we report all entries anyway)
		map<std::wstring,int64_t>::iterator it = wdat->until_dummy_map.begin();
		
		thw->PackSize = 0;
		thw->PackSizeHigh = 0;
		thw->UnpSize = 0;
		thw->UnpSizeHigh = 0;
		thw->FileAttr = 0;
		memset(thw->Reserved, 0, sizeof(thw->Reserved));
		
		// set date
		thw->FileTime = get_dos_time(it->second);
		
		const size_t capacity = sizeof(thw->FileName) / sizeof(thw->FileName[0]);
        if (CUSTOM_UNAME->size() >= capacity - 1 ||
            it->first.size() >= capacity - CUSTOM_UNAME->size() - 1)
            return -1;
        memcpy(thw->FileName, CUSTOM_UNAME->data(), CUSTOM_UNAME->length() * sizeof(wchar_t));
		thw->FileName[CUSTOM_UNAME->length()] = L'\\';
		memcpy(thw->FileName + CUSTOM_UNAME->length() + 1, it->first.c_str(), (it->first.length() + 1) * sizeof(wchar_t));
		
		wdat->until_dummy_count++;
		// remove from map
		wdat->until_dummy_map.erase(it);
		return 0;
	}
	
	// in opposite to official ZPAQ code:
	// we extract streaming files NOT(!) on the foreground thread,
	// to be able to update the progress dialog
	friend ThreadReturn WINAPI decompress_stream(void* arg);
	
	
	friend ThreadReturn WINAPI decompressThread(void* arg);
	friend ThreadReturn WINAPI testThread(void* arg);
	friend struct ExtractJob;
private:
	// Command line arguments
	string command;           // "-add", "-extract", "-list"
	string archive;           // archive name
	//vector<string> files;     // file names for PackFiles()
	int all;                  // -all option
	bool force;               // -force option
	int fragment;             // -fragment option
	char password_string[32]; // hash of -key argument
	const char* password;     // points to password_string or NULL
	bool last;                // -last option
	string method;            // default "1"
	bool noattributes;        // -noattributes option
	bool nodelete;            // -nodelete option
	vector<string> notfiles;  // list of prefixes to exclude
	string nottype;           // -not =...
	vector<string> onlyfiles; // list of prefixes to include
	int summary;              // summary option if > 0, detailed if -1
	bool dotest;              // -test option
	int threads;              // default is number of cores
	vector<string> tofiles;   // -to option
	int64_t date;             // now as decimal YYYYMMDDHHMMSS (UT)
	int64_t version;          // version number or 14 digit date
	
	// Archive state
	int64_t dhsize;           // total size of D blocks according to H blocks
	int64_t dcsize;           // total size of D blocks according to C blocks
	vector<HT> ht;            // list of fragments
	DTMap dt;                 // set of files in archive
	DTMap edt;                // set of external files to add or compare
	vector<Block> block;      // list of data blocks to extract
	vector<VER> ver;          // version info
	
	// Commands
	int add_bg();
	int add_bg_wrapper(); // to catch exceptions
	int add();                // add, return 1 if error else 0
	int extract();            // extract, return 1 if error else 0
	int list(tHeaderDataExW*);               // list, return 1 if compare = finds a mismatch
	int test();               // test, return 1 if error else 0
	void usage();             // help
	
	// Support functions
	//string rename(string name);           // rename from -to
	int64_t read_archive(int *errors=0, const char* arc=0);  // read arc
	//bool isselected(const char* filename, bool rn=false);// files, -only, -not
	void scandir(PACKdat&);        // scan dirs to dt
	//void scandir(string filename);        // scan dirs to dt
	void addfile(PACKdat& filename, int64_t edate, int64_t esize,int64_t eattr); // add external file to dt
	//void addfile(string filename, int64_t edate, int64_t esize,int64_t eattr); // add external file to dt
	void list_versions(int64_t csize);    // print ver. csize=archive size
	bool equal(DTMap::const_iterator p, const char* filename); // compare file contents with p
	
	// call compress function add() in background thread
	// (like the decompress routine, to get better control over the progress dialog in the foreground/UI thread)
	static DWORD WINAPI add_bg_procedure(LPVOID lpParam) {
		if(!lpParam)
			return 1;
		return static_cast<DWORD>(static_cast<Jidac*>(lpParam)->add_bg_wrapper());
	}
};







///////////////////////////////////////////////////////////////////////
////////////////////////////// wrapper ////////////////////////////////
///////////////////////////////////////////////////////////////////////

typedef struct _WRAPPER {
    ArchiveAccess access;
	WRAPPERdata* wrapperdata;
	Jidac* jidac;
	_WRAPPER(const wchar_t* arcname) {
		wrapperdata = new WRAPPERdata(arcname);
		jidac = new Jidac(wrapperdata);
	}
	~_WRAPPER() {
		delete wrapperdata;
		delete jidac;
	}
} WRAPPER;

///////////////////////////////////////////////////////////////////////
//////////////////////////// wrapper end //////////////////////////////
///////////////////////////////////////////////////////////////////////








// return a/b such that there is exactly one "/" in between, and
// in Windows, any drive letter in b the : is removed and there
// is a "/" after.
string append_path(string a, string b) {
	int na=a.size();
	int nb=b.size();
	if (nb>1 && b[1]==':') {  // remove : from drive letter
		if (nb>2 && b[2]!='/')
			b[1]='/';
		else
			b=b[0]+b.substr(2), --nb;
	}
	if (nb>0 && b[0]=='/')
		b=b.substr(1);
	if (na>0 && a[na-1]=='/')
		a=a.substr(0, na-1);
	return a+"/"+b;
}








///////////////////////////////////////////////////////////////////////
/////////////////////////// read_archive //////////////////////////////
///////////////////////////////////////////////////////////////////////

// Read arc (default: archive) up to -date into ht, dt, ver. Return place to
// append. If errors is not NULL then set it to number of errors found.
int64_t Jidac::read_archive(int *errors, const char* arc) {
	if (errors)
		*errors=0;
	dcsize=dhsize=0;
	assert(size(ver)==1);
	
	// Open arc or archive
	// a multi-part archive.
	if (!arc)
		arc=archive.c_str();
	if (!arc || !*arc)
		return 0;
	Archive in;
	if (!in.open(arc, password)) {
		if (command!="-add") {
			__printf(false, "%s not found.\n", arc);
			if (errors)
				++*errors;
		}
		return 0;
	}
	/*printUTF8(arc);
	if (version==DEFAULT_VERSION)
		printf(": ");
	else
		printf(" -until %1.0f: ", version+0.0);
	fflush(stdout);*/
	
	// Test password
	if (password) {
		char s[4]={0};
		const int nr=in.read(s, 4);
		if (nr>0 && memcmp(s, "7kSt", 4) && (memcmp(s, "zPQ", 3) || s[3]<1))
			error((*languagemap)[1051].second.c_str());
		in.seek(-nr, SEEK_CUR);
	}
	
	// Scan archive contents
	string lastfile=arc; // last named file in streaming format
	if (size(lastfile)>5 && lastfile.substr(size(lastfile)-5)==".zpaq")
		lastfile=lastfile.substr(0, size(lastfile)-5); // drop .zpaq
	int64_t block_offset=32*(password!=0);  // start of last block of any type
	int64_t data_offset=block_offset;    // start of last block of d fragments
	bool found_data=false;   // exit if nothing found
	bool first=true;         // first segment in archive?
	StringBuffer os(32832);  // decompressed block
	//const bool renamed=command=="-list" || command=="-add";
	
	// Detect archive format and read the filenames, fragment sizes,
	// and hashes. In JIDAC format, these are in the index blocks, allowing
	// data to be skipped. Otherwise the whole archive is scanned to get
	// this information from the segment headers and trailers.
	bool done=false;
	while (!done) {
		libzpaq::Decompresser d;
		try {
			d.setInput(&in);
			double mem=0;
			while (d.findBlock(&mem)) {
				found_data=true;
				
				// Read the segments in the current block
				StringWriter filename, comment;
				int segs=0;  // segments in block
				bool skip=false;  // skip decompression?
				while (d.findFilename(&filename)) {
					if (filename.s.size()) {
						for (unsigned i=0; i<filename.s.size(); ++i) {
							if (filename.s[i]=='\\') filename.s[i]='/';
								lastfile=filename.s.c_str();
						}
					}
					comment.s="";
					d.readComment(&comment);
					
					// Test for JIDAC format. Filename is jDC<fdate>[cdhi]<num>
					// and comment ends with " jDC\x01". Skip d (data) blocks.
					if (comment.s.size()>=4 && comment.s.substr(comment.s.size()-4)=="jDC\x01") {
						if (filename.s.size()!=28 || filename.s.substr(0, 3)!="jDC")
							error("bad journaling block name");
						if (skip)
							error("mixed journaling and streaming block");
						
						// Read uncompressed size from comment
						int64_t usize=0;
						unsigned i;
						for (i=0; i<comment.s.size() && isdigit(comment.s[i]); ++i) {
							usize=usize*10+comment.s[i]-'0';
							if (usize>0xffffffff)
								error("journaling block too big");
						}
						
						// Read the date and number in the filename
						int64_t fdate=0, num=0;
						for (i=3; i<17 && isdigit(filename.s[i]); ++i)
							fdate=fdate*10+filename.s[i]-'0';
						if (i!=17 || fdate<19000000000000LL || fdate>=30000000000000LL)
							error("bad date");
						for (i=18; i<28 && isdigit(filename.s[i]); ++i)
							num=num*10+filename.s[i]-'0';
						if (i!=28 || num>0xffffffff)
							error("bad fragment");
						
						// Decompress the block.
						os.resize(0);
						os.setLimit(usize);
						d.setOutput(&os);
						libzpaq::SHA1 sha1;
						d.setSHA1(&sha1);
						if (strchr("chi", filename.s[17])) {
							if (mem>1.5e9)
								error("index block requires too much memory");
							d.decompress();
							char sha1result[21]={0};
							d.readSegmentEnd(sha1result);
							if ((int64_t)os.size()!=usize)
								error("bad block size");
							if (usize!=int64_t(sha1.usize()))
								error("bad checksum size");
							if (sha1result[0] && memcmp(sha1result+1, sha1.result(), 20))
								error("bad checksum");
						}
						else
							d.readSegmentEnd();
						
						// Transaction header (type c).
						// If in the future then stop here, else read 8 byte data size
						// from input and jump over it.
						if (filename.s[17]=='c') {
							if (os.size()<8)
								error("c block too small");
							data_offset=in.tell()+1-d.buffered();
							const char* s=os.c_str();
							int64_t jmp=btol(s);
							/*if (jmp<0)
								__printf(false, "Incomplete transaction ignored\n");*/
							if (jmp<0
									|| (version<19000000000000LL && size(ver)>version)
									|| (version>=19000000000000LL && version<fdate)) {
								done=true;  // roll back to here
								goto endblock;
							}
							else {
								dcsize+=jmp;
								if (jmp)
									in.seek(data_offset+jmp, SEEK_SET);
								ver.push_back(VER());
								ver.back().firstFragment=size(ht);
								ver.back().offset=block_offset;
								ver.back().date=fdate;
								ver.back().csize=jmp;
								if (all) {
									string fn=itos(ver.size()-1, all)+"/";
									//if (renamed)
										//fn=rename(fn);
									//if (isselected(fn.c_str(), false))
										dt[fn].date=fdate;
								}
								if (jmp)
									goto endblock;
							}
						}
						
						// Fragment table (type h).
						// Contents is bsize[4] (sha1[20] usize[4])... for fragment N...
						// where bsize is the compressed block size.
						// Store in ht[].{sha1,usize}. Set ht[].csize to block offset
						// assuming N in ascending order.
						else if (filename.s[17]=='h') {
							if (os.size()%24!=4)
								error("bad h block size");
							const unsigned n=(os.size()-4)/24;
							if (num<1 || num+n>0xffffffff)
								error("bad h fragment");
							const char* s=os.c_str();
							const unsigned bsize=btoi(s);
							dhsize+=bsize;
							assert(size(ver)>0);
							if (size(ht)>num) {
								/*fflush(stdout);
								fprintf(stderr,
									"Unordered fragment tables: expected >= %d found %1.0f\n",
									size(ht), double(num));*/
							}
							for (unsigned i=0; i<n; ++i) {
								if (i==0) {
									block.push_back(Block(num, data_offset));
									block.back().usize=8;
								}
								while (size(ht)<=num+i)
									ht.push_back(HT());
								memcpy(ht[num+i].sha1, s, 20);
								s+=20;
								assert(block.size()>0);
								
								unsigned f=btoi(s);
								if (f>0x7fffffff)
									error("fragment too big");
								block.back().usize+=(ht[num+i].usize=f)+4u;
							}
							data_offset+=bsize;
						}
						
						// Index (type i)
						// Contents is: 0[8] filename 0 (deletion)
						// or:       date[8] filename 0 na[4] attr[na] ni[4] ptr[ni][4]
						// Read into DT
						else if (filename.s[17]=='i') {
							assert(size(ver)>0);
							const char* s=os.c_str();
							const char* const end=s+os.size();
							while (s+9<=end) {
								DT dtr;
								dtr.date=btol(s);  // date
								if (dtr.date)
									++ver.back().updates;
								else
									++ver.back().deletes;
								const int64_t len=strlen(s);
								if (len>65535)
									error("filename too long");
								string fn=s;  // filename renamed
								if (all)
									fn=append_path(itos(ver.size()-1, all), fn);
								const bool issel=true;
								//const bool issel=isselected(fn.c_str(), renamed);
								s+=len+1;  // skip filename
								if (s>end)
									error("filename too long");
								if (dtr.date) {
									if (s+4>end)
										error("missing attr");
									unsigned na=btoi(s);  // attr bytes
									if (s+na>end || na>65535)
										error("attr too long");
									for (unsigned i=0; i<na; ++i, ++s) { // read attr
										if (i<8)
											dtr.attr+=int64_t(*s&255)<<(i*8);
									}
									if (noattributes)
										dtr.attr=0;
									if (s+4>end)
										error("missing ptr");
									unsigned ni=btoi(s);  // ptr list size
									if (ni>(end-s)/4u)
										error("ptr list too long");
									if (issel)
										dtr.ptr.resize(ni);
									for (unsigned i=0; i<ni; ++i) {  // read ptr
										const unsigned j=btoi(s);
										if (issel)
											dtr.ptr[i]=j;
									}
								}
								if (issel)
									dt[fn]=dtr;
							}  // end while more files
						}  // end if 'i'
						else {
							//printf("Skipping %s %s\n", filename.s.c_str(), comment.s.c_str());
							error("Unexpected journaling block");
						}
					}  // end if journaling
					
					// Streaming format
					else {
						
						// If previous version does not exist, start a new one
						if (size(ver)==1) {
							if (size(ver)>version) {
								done=true;
								goto endblock;
							}
							ver.push_back(VER());
							ver.back().firstFragment=size(ht);
							ver.back().offset=block_offset;
							ver.back().csize=-1;
						}
						
						char sha1result[21]={0};
						d.readSegmentEnd(sha1result);
						skip=true;
						string fn=lastfile;
						if (all)
							fn=append_path(itos(ver.size()-1, all), fn);
						if (true) {
						//if (isselected(fn.c_str(), renamed)) {
							DT& dtr=dt[fn];
							if (filename.s.size()>0 || first) {
								
								
								/////////////////////////////
								// WCX plug-in specific
								/////////////////////////////
								
								// unlike original zpaq 7.07, we use the minimum date for
								// a DOS/FAT time (1/1/1980 (12:00 due to possible timezone offset))
								// to re-enable extracting of (old/outdated) streaming archives
								// -> otherwise they would appear empty due to Jidac::list()
								//    filtering all files with date set to zero
								
								//dtr.date=date;
								dtr.date=19800101120000LL;
								/////////////////////////////
								// end WCX plug-in specific
								/////////////////////////////
								
								
								dtr.attr=0;
								dtr.ptr.resize(0);
								++ver.back().updates;
							}
							dtr.ptr.push_back(size(ht));
						}
						assert(size(ver)>0);
						if (segs==0 || block.size()==0)
							block.push_back(Block(ht.size(), block_offset));
						assert(block.size()>0);
						ht.push_back(HT(sha1result+1, -1));
					}  // end else streaming
					++segs;
					filename.s="";
					first=false;
				}  // end while findFilename
				if (!done)
					block_offset=in.tell()-d.buffered();
				}  // end while findBlock
			done=true;
		}  // end try
		catch (const ArchiveIOError&) { throw; }
	catch (std::exception& e) {
			in.seek(-d.buffered(), SEEK_CUR);
			__printf(false, "Skipping block at %1.0f: %s\n", double(block_offset), e.what());
			if (errors)
				++*errors;
		}
		endblock:;
	}  // end while !done
	if (in.tell()>32*(password!=0) && !found_data)
		error("archive contains no data");
	in.close();
	/*printf("%d versions, %d files, %d fragments, %1.6f MB\n", 
		size(ver)-1, size(dt), size(ht)-1, block_offset*0.000001);*/
	
	// Calculate file sizes
	for (DTMap::iterator p=dt.begin(); p!=dt.end(); ++p) {
		for (unsigned i=0; i<p->second.ptr.size(); ++i) {
			unsigned j=p->second.ptr[i];
			if (j>0 && j<ht.size() && p->second.size>=0) {
				if (ht[j].usize>=0)
					p->second.size+=ht[j].usize;
				else
					p->second.size=-1;  // unknown size
			}
		}
	}
	return block_offset;
}

// Insert external filename (UTF-8 with "/") into dt if selected
// by files, onlyfiles, and notfiles. If filename
// is a directory then also insert its contents.
// In Windows, filename might have wildcards like "file.*" or "dir/*"
void Jidac::scandir(PACKdat& filename) {
	WIN32_FILE_ATTRIBUTE_DATA fileInfo;
	if(GetFileAttributesEx(utow(filename.inpath.c_str()).c_str(), GetFileExInfoStandard, &fileInfo)) {
		SYSTEMTIME st;
		int64_t edate=0;
		if (FileTimeToSystemTime(&fileInfo.ftLastWriteTime, &st))
			edate=st.wYear*10000000000LL+st.wMonth*100000000LL+st.wDay*1000000
				+st.wHour*10000+st.wMinute*100+st.wSecond;
		const int64_t esize=fileInfo.nFileSizeLow+(int64_t(fileInfo.nFileSizeHigh)<<32);
		const int64_t eattr='w'+(int64_t(fileInfo.dwFileAttributes)<<8);
		if(fileInfo.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
			edate=0;  // don't add
		if(edate) {
			// dirs in zpaq are always represented by additional slash
			// (backslash for now, converted to slash in addfile() anyway
			if(fileInfo.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
				filename.entry += "\\";
			addfile(filename, edate, esize, eattr);
		}
	}
}

// Add external file and its date, size, and attributes to dt
void Jidac::addfile(PACKdat& filename, int64_t edate, int64_t esize, int64_t eattr) {
	std::replace(filename.entry.begin(), filename.entry.end(), '\\', '/');
	DT& d = edt[filename.entry];
	d.fullpath = &filename.inpath;
	d.display = &filename.displayname;
	d.date=edate;
	d.size=esize;
	d.attr=noattributes?0:eattr;
	d.data=0;
}






///////////////////////////////////////////////////////////////////////
//////////////////////////////// add //////////////////////////////////
///////////////////////////////////////////////////////////////////////

// Append n bytes of x to sb in LSB order
inline void puti(libzpaq::StringBuffer& sb, uint64_t x, int n) {
	for (; n>0; --n)
		sb.put(x&255), x>>=8;
}

// A CompressJob is a queue of blocks to compress and write to the archive.
// Each block cycles through states EMPTY, FILLING, FULL, COMPRESSING,
// COMPRESSED, WRITING. The main thread waits for EMPTY buffers and
// fills them. A set of compressThreads waits for FULL threads and compresses
// them. A writeThread waits for COMPRESSED buffers at the front
// of the queue and writes and removes them.

// Buffer queue element
struct CJ {
	enum {EMPTY, FULL, COMPRESSING, COMPRESSED, WRITING} state;
	StringBuffer in;       // uncompressed input
	StringBuffer out;      // compressed output
	string filename;       // to write in filename field
	string comment;        // if "" use default
	string method;         // compression level or "" to mark end of data
	Semaphore full;        // 1 if in is FULL of data ready to compress
	Semaphore compressed;  // 1 if out contains COMPRESSED data
	CJ(): state(EMPTY) {}
};

// Instructions to a compression job
class CompressJob {
public:
	Mutex mutex;           // protects state changes
	SRWLOCK failure_lock = SRWLOCK_INIT;
    char failure_stage[96] = {};
    int failure_code = 0;
    DWORD failure_system = 0;
private:
	int job;               // number of jobs
	std::unique_ptr<CJ[]> q;                 // buffer queue
	unsigned qsize;        // number of elements in q
	int front;             // next to remove from queue
	libzpaq::Writer* out;  // archive
	Semaphore empty;       // number of empty buffers ready to fill
	Semaphore compressors; // number of compressors available to run
public:
	friend ThreadReturn WINAPI compressThread(void* arg);
	friend ThreadReturn WINAPI writeThread(void* arg);
	WRAPPERdata* operation;
    CompressJob(int threads, int buffers, libzpaq::Writer* f, WRAPPERdata* owner):
			job(0), q(nullptr), qsize(buffers), front(0), out(f), operation(owner) {
        q.reset(new CJ[buffers]);
		if (!q)
			throw std::bad_alloc();
		init_mutex(mutex);
		empty.init(buffers);
		compressors.init(threads);
		for (int i=0; i<buffers; ++i) {
			q[i].full.init(0);
			q[i].compressed.init(0);
		}
	}
    void fail(int code, DWORD system, const char* stage) {
        AcquireSRWLockExclusive(&failure_lock);
        if (!failure_code) {
            failure_code = code;
            failure_system = system;
            snprintf(failure_stage, sizeof(failure_stage), "%s", stage);
        }
        ReleaseSRWLockExclusive(&failure_lock);
        for (unsigned i=0; i<qsize; ++i) {
            q[i].full.signal();
            q[i].compressed.signal();
            compressors.signal();
        }
        empty.signal();
    }
	void write(StringBuffer& s, const char* filename, string method,
		const char* comment=0);
	vector<int> csize;  // compressed block sizes
	
	
    int tfail() {
        AcquireSRWLockShared(&failure_lock);
        int code = failure_code;
        ReleaseSRWLockShared(&failure_lock);
        return code;
    }
};

// Write s at the back of the queue. Signal end of input with method=""
void CompressJob::write(StringBuffer& s, const char* fn, string method, const char* comment) {
	if(tfail())
		return;
	for (unsigned k=(method=="")?qsize:1; k>0; --k) {
		empty.wait();
		if(tfail())
			return;
		lock(mutex);
        struct ReleaseQueue { Mutex& m; ~ReleaseQueue() { release(m); } } queueGuard{mutex};
		unsigned i, j;
		for (i=0; i<qsize; ++i) {
			if (q[j=(i+front)%qsize].state==CJ::EMPTY) {
				q[j].filename=fn?fn:"";
				q[j].comment=comment?comment:"jDC\x01";
				q[j].method=method;
				q[j].in.resize(0);
				q[j].in.swap(s);
				q[j].state=CJ::FULL;
				q[j].full.signal();
				break;
			}
		}
		assert(i<qsize);  // queue should not be full
	}
}

// Compress data in the background, one per buffer
ThreadReturn WINAPI compressThread(void* arg) {
	CompressJob& job=*(CompressJob*)arg;
	int jobNumber=0;
	try {
		// Get job number = assigned position in queue
		lock(job.mutex);
		jobNumber=job.job++;
		assert(jobNumber>=0 && jobNumber<int(job.qsize));
		CJ& cj=job.q[jobNumber];
		release(job.mutex);
		
		// Work until done
		while (true) {
			cj.full.wait();
			lock(job.mutex);
			
			
			if(job.tfail()) {
				release(job.mutex);
				break;
			}
			
			
			// Check for end of input
			if (cj.method=="") {
				cj.compressed.signal();
				release(job.mutex);
				return 0;
			}
			
			// Compress
			assert(cj.state==CJ::FULL);
			cj.state=CJ::COMPRESSING;
			release(job.mutex);
			job.compressors.wait();
			struct DiscardBlock {};
            auto checkpoint = [](void* owner) {
                if (static_cast<WRAPPERdata*>(owner)->gs_cancel()) throw DiscardBlock();
            };
            try {
                if (job.operation->PACK_DISCARD) checkpoint(job.operation);
                auto encodeBlock = job.operation->franz_encoder ? libzpaq::compressFranzBlock : libzpaq::compressBlock;
                encodeBlock(&cj.in, &cj.out, cj.method.c_str(), cj.filename.c_str(),
                    cj.comment.empty() ? nullptr : cj.comment.c_str(), true,
                    job.operation->PACK_DISCARD ? +checkpoint : nullptr, job.operation);
            } catch (const DiscardBlock&) {
                cj.out.resize(0); // Nothing from an unfinished block reaches the writer.
            }
			cj.in.resize(0);
			lock(job.mutex);
			cj.state=CJ::COMPRESSED;
			cj.compressed.signal();
			job.compressors.signal();
			release(job.mutex);
			
			if(job.tfail()) {
				break;
			}
		}
	}
	catch (std::exception& e) {
        job.fail(dynamic_cast<const std::bad_alloc*>(&e) ? E_NO_MEMORY : E_BAD_DATA, 0, e.what());
		return 1;
	}
	return 0;
}

// Write compressed data to the archive in the background
ThreadReturn WINAPI writeThread(void* arg) {
	CompressJob& job=*(CompressJob*)arg;
	try {
		// work until done
		while (true) {
			
			// wait for something to write
			CJ& cj=job.q[job.front];  // no other threads move front
			cj.compressed.wait();
			
			// Quit if end of input
			lock(job.mutex);
			
			
			if(job.tfail()) {
				release(job.mutex);
				break;
			}
			
			
			if (cj.method=="") {
				release(job.mutex);
				return 0;
			}
			
			// Write to archive
			assert(cj.state==CJ::COMPRESSED);
			cj.state=CJ::WRITING;
			job.csize.push_back(cj.out.size());
			if (job.out && cj.out.size()>0) {
				release(job.mutex);
				assert(cj.out.c_str());
				const char* p=cj.out.c_str();
				int64_t n=cj.out.size();
				const int64_t N=1<<30;
				while (n>N) {
					job.out->write(p, N);
					p+=N;
					n-=N;
				}
				job.out->write(p, n);
				lock(job.mutex);
			}
			cj.out.resize(0);
			cj.state=CJ::EMPTY;
			job.front=(job.front+1)%job.qsize;
			job.empty.signal();
			release(job.mutex);
			
			if(job.tfail()) {
				break;
			}
		}
	}
	catch (std::exception& e) {
        const auto* io = dynamic_cast<const ArchiveWriteError*>(&e);
        DWORD system = io ? io->system : 0;
        job.fail(dynamic_cast<const std::bad_alloc*>(&e) ? E_NO_MEMORY : E_EWRITE, system, e.what());
		return 1;
	}
	return 0;
}

// Write a ZPAQ compressed JIDAC block header. Output size should not
// depend on input data.
void writeJidacHeader(libzpaq::Writer *out, int64_t date, int64_t cdata, unsigned htsize) {
	if (!out)
		return;
	assert(date>=19000000000000LL && date<30000000000000LL);
	StringBuffer is;
	puti(is, cdata, 8);
	libzpaq::compressBlock(&is, out, "0",
		("jDC"+itos(date, 14)+"c"+itos(htsize, 10)).c_str(), "jDC\x01");
}

// Maps sha1 -> fragment ID in ht with known size
class HTIndex {
	vector<HT>& htr;  // reference to ht
	libzpaq::Array<unsigned> t;  // sha1 prefix -> index into ht
	unsigned htsize;  // number of IDs in t
	
	// Compuate a hash index for sha1[20]
	unsigned hash(const char* sha1) {
		return (*(const unsigned*)sha1)&(t.size()-1);
	}
	
public:
	// r = ht, sz = estimated number of fragments needed
	HTIndex(vector<HT>& r, size_t sz): htr(r), t(0), htsize(1) {
		int b;
		for (b=1; sz*3>>b; ++b) {}
		t.resize(1, b-1);
		update();
	}
	
	// Find sha1 in ht. Return its index or 0 if not found.
	unsigned find(const char* sha1) {
		unsigned h=hash(sha1);
		for (unsigned i=0; i<t.size(); ++i) {
			if (t[h^i]==0)
				return 0;
			if (memcmp(sha1, htr[t[h^i]].sha1, 20)==0)
				return t[h^i];
		}
		return 0;
	}
	
	// Update index of ht. Do not index if fragment size is unknown.
	void update() {
		char zero[20]={0};
		while (htsize<htr.size()) {
			if (htsize>=t.size()/4*3) {
				t.resize(t.size(), 1);
				htsize=1;
			}
			if (htr[htsize].usize>=0 && memcmp(htr[htsize].sha1, zero, 20)!=0) {
				unsigned h=hash((const char*)htr[htsize].sha1);
				for (unsigned i=0; i<t.size(); ++i) {
					if (t[h^i]==0) {
						t[h^i]=htsize;
						break;
					}
				}
			}
			++htsize;
		}
	}
};

// Sort by sortkey, then by full path
bool compareFilename(DTMap::iterator ap, DTMap::iterator bp) {
	if (ap->second.data!=bp->second.data)
		return ap->second.data<bp->second.data;
	return ap->first<bp->first;
}

// For writing to two archives at once
struct WriterPair: public libzpaq::Writer {
	Archive *a, *b;
	void put(int c) {
		if (a)
			a->put(c);
		if (b)
			b->put(c);
	}
	void write(const char* buf, int n) {
		if (a)
			a->write(buf, n);
		if (b)
			b->write(buf, n);
	}
	WriterPair(): a(0), b(0) {}
};

int Jidac::add_bg() {
	wdat->reported_bytes = 0;
	if (wdat->commit_requested) CloseHandle(wdat->commit_requested);
	if (wdat->commit_allowed) CloseHandle(wdat->commit_allowed);
	wdat->commit_requested = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	wdat->commit_allowed = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	if (!wdat->commit_requested || !wdat->commit_allowed)
		error("Cannot create archive commit events");
	HANDLE h_add = CreateThread(NULL, 0, add_bg_procedure, this, 0, NULL);
	if (!h_add) return 1;
	HANDLE events[] = {h_add, wdat->commit_requested};
	for (;;) {
		DWORD state = WaitForMultipleObjects(2, events, FALSE, 50);
		if (state == WAIT_OBJECT_0) break;
        if (state == WAIT_FAILED) {
            wdat->packing_error = E_EWRITE;
            wdat->gs_cancel(1);
            SetEvent(wdat->commit_allowed);
            WaitForSingleObject(h_add, INFINITE);
            break;
        }
		wdat->show_progress();
		if (state == WAIT_OBJECT_0 + 1) {
			if (wdat->progress_proc && !wdat->gs_cancel() &&
				!wdat->progress_proc(&(*languagemap)[1004].first[0], -100))
				wdat->gs_cancel(1);
			SetEvent(wdat->commit_allowed);
			WaitForSingleObject(h_add, INFINITE);
			break;
		}
	}
	DWORD ret = 0;
	bool ok = GetExitCodeThread(h_add, &ret) != 0;
	CloseHandle(h_add);
	// we use -1 for signaling exception in bg thread
	int ret_s = 0;
	// avoid compiler warnings about signed/unsigned or aliasing violation
	// (a DWORD is defined as 32-bit unsigned integer)
	memcpy(&ret_s, &ret, sizeof(DWORD));
	if(ret_s == -1) {
		throw std::runtime_error(add_bg_exception_msg);
	}
	return (ok ? static_cast<int>(ret) : 1);
}

int Jidac::add_bg_wrapper() {
	try {
		return add();
    } catch (const ArchiveWriteError& e) {
        wdat->packing_error = E_EWRITE;
        add_bg_exception_msg = std::string(e.what()) + " (Win32 " + std::to_string(e.system) + ")";
        return -1;
    } catch (const std::bad_alloc&) {
        wdat->packing_error = E_NO_MEMORY;
        add_bg_exception_msg = "Insufficient memory";
        return -1;
	} catch (std::exception& e) {
		add_bg_exception_msg = e.what();
		return -1;
	}
}

// Add or delete files from archive. Return 1 if error else 0.
int Jidac::add() {
	// Read archive (preferred) or index into ht, dt, ver.
	
	//int canceled = 0;
	cancel_state canceled = c_state_not;
	
	int errors=0;
	int64_t header_pos=0;  // end of archive
	int64_t index_pos=0;   // end of index
	const string part1=subpart(archive, 1);
	const string part0=subpart(archive, 0);
	const bool part0exists=exists(part0);
	const bool part1exists=exists(part1);
	if (part1exists) {
		if (part0!=part1 && part0exists) {  // compare archive with index
			Jidac jidac(*this);
			header_pos=read_archive(&errors);
			index_pos=jidac.read_archive(&errors, part0.c_str());
			if (index_pos+dhsize!=header_pos || ver.size()!=jidac.ver.size()) {
				__printf(false, "Index %s", part0.c_str());
				__printf(false, " shows %1.0f bytes in %d versions\n"
					" but archive has %1.0f bytes in %d versions.\n",
					index_pos+dhsize+0.0, size(jidac.ver)-1,
					header_pos+0.0, size(ver)-1);
				error("index does not match multi-part archive");
			}
		}
		else {  // archive with no index
			header_pos=read_archive(&errors);
			index_pos=header_pos-dhsize;
		}
	}
	else if (part0exists) {  // read index of remote archive
		index_pos=read_archive(&errors, part0.c_str());
		if (dcsize!=0)
			error("index contains data");
		dcsize=dhsize;  // assumed
		header_pos=index_pos+dhsize;
		/*printUTF8(part0.c_str());
		printf(": assuming %1.0f bytes in %d versions\n",
			dhsize+index_pos+0.0, size(ver)-1);*/
	}
	
	// Set method
	if (method=="")
		method="1";
	if (size(method)==1) {  // set default blocksize
		if (method[0]>='2' && method[0]<='9')
			method+="6";
		else
			method+="4";
	}
	if (strchr("0123456789xsi", method[0])==0)
		error("-method must begin with 0..5, x, s, or i");
	assert(size(method)>=2);
	
	// Set block and fragment sizes
	if (fragment<0)
		fragment=0;
	const int log_blocksize=20+atoi(method.c_str()+1);
	if (log_blocksize<20 || log_blocksize>31)
		error("blocksize must be 0..11");
	const unsigned blocksize=(1u<<log_blocksize)-4096;
	const unsigned MAX_FRAGMENT=fragment>19 || (8128u<<fragment)>blocksize-12
		? blocksize-12 : 8128u<<fragment;
	const unsigned MIN_FRAGMENT=fragment>25 || (64u<<fragment)>MAX_FRAGMENT
		? MAX_FRAGMENT : 64u<<fragment;
	
	// Don't mix archives and indexes
	if (method[0]=='i' && dcsize>0) 
		error("archive is not an index");
	if (method[0]!='i' && dcsize!=dhsize)
		error("archive is an index");
	
	// Don't mix streaming and journaling
	for (unsigned i=0; i<block.size(); ++i) {
		if (method[0]=='s') {
			if (block[i].usize>=0)
				error("cannot update journaling archive in streaming format");
		}
		else if (block[i].usize<0)
			error("cannot update streaming archive in journaling format");
	}
	
	// Make list of files to add or delete
	for(std::deque<PACKdat>::iterator i = wdat->packlist.begin(); i != wdat->packlist.end(); ++i)
		scandir(*i);
		//scandir(files[i].c_str());
	
	// Sort the files to be added by filename extension and decreasing size
	vector<DTMap::iterator> vf;
	int64_t total_size=0;  // size of all input
	int64_t total_done=0;  // input deduped so far
	for (DTMap::iterator p=edt.begin(); p!=edt.end(); ++p) {
		//DTMap::iterator a=dt.find(rename(p->first));
		DTMap::iterator a=dt.find(p->first);
		if (a!=dt.end())
			a->second.data=1;  // keep
		if (p->second.date && p->first!="" && p->first[p->first.size()-1]!='/'
				&& (force || a==dt.end()
				|| p->second.date!=a->second.date
				|| p->second.size!=a->second.size)) {
			total_size+=p->second.size;
			
			// Key by first 5 bytes of filename extension, case insensitive
			int sp=0;  // sortkey byte position
			for (string::const_iterator q=p->first.begin(); q!=p->first.end(); ++q){
				uint64_t c=*q&255;
				if (c>='A' && c<='Z')
					c+='a'-'A';
				if (c=='/')
					sp=0, p->second.data=0;
				else if (c=='.')
					sp=8, p->second.data=0;
				else if (sp>3)
					p->second.data+=c<<(--sp*8);
			}
			
			// Key by descending size rounded to 16K
			int64_t s=p->second.size>>14;
			if (s>=(1<<24))
				s=(1<<24)-1;
			p->second.data+=(1<<24)-s-1;
			vf.push_back(p);
		}
	}
	std::sort(vf.begin(), vf.end(), compareFilename);
	
	// Test if archive appeared or disappeared while scanning files
	if (exists(part0)!=part0exists || exists(part1)!=part1exists)
		error("Access to archive is intermittent");
	
	// Open index to append
	WriterPair wp;  // wp.a points to output, wp.b to index
	Archive index;
	if (part0!=part1 && (part0exists || !part1exists)) {
		if (method[0]=='s')
			error("Cannot update indexed archive in streaming mode");
		if (!index.open(part0.c_str(), password, 'w', index_pos))
			error("Index open failed");
		index_pos=index.tell();
		wp.b=&index;
	}
	
	// Open archive to append
	Archive out;
	char mode=(archive=="" || dotest) ? 't' : 'w';
	if (part0!=part1 && exists(part0) && !part1exists) {  // remote
		char salt[32]={0};
		if (password) {  // get salt from index
			index.close();
			if (index.open(part0.c_str()) && index.read(salt, 32)==32) {
				salt[0]^=0x4d;
				index.close();
			}
			else
				error("cannot read salt from index");
			if (!index.open(part0.c_str(), password, 'w')) {
				__printf(true, "index reopen failed");
				error("index reopen failed");
			}
		}
		string part=subpart(archive, ver.size());
		/*printf("Creating ");
		printUTF8(part.c_str());
		printf(" dated %s assuming %1.0f prior bytes\n", dateToString(date).c_str(), header_pos+0.0);*/
		if (exists(part))
			error("output archive part exists");
		if (!out.open(part.c_str(), password, mode, header_pos, header_pos, salt)) {
			__printf(true, "Archive open failed");
			error("Archive open failed");
		}
		header_pos=out.tell();
		wp.a=&out;  
	}
	else {
		if (!out.open(archive.c_str(), password, mode, header_pos)) {
			__printf(true, "Archive open failed");
			error("Archive open failed");
		}
		header_pos=out.tell();
		wp.a=&out;
	}
	if (method[0]=='i') {  // create index
		wp.b=wp.a;
		wp.a=0;
	}
	
	// Start compress and write jobs
	vector<ThreadID> tid(threads*2-1);
	ThreadID wid = nullptr;
	CompressJob job(threads, tid.size(), wp.a, wdat);
	/*printf("Adding %1.6f MB in %d files -method %s -threads %d at %s.\n",
		total_size/1000000.0, size(vf), method.c_str(), threads,
		dateToString(date).c_str());*/
    struct Workers {
        CompressJob& job;
        vector<ThreadID>& handles;
        ThreadID& writer;
        bool joined = false;
        void finish() {
            for (auto h : handles) if (h) { WaitForSingleObject(h, INFINITE); CloseHandle(h); }
            if (writer) { WaitForSingleObject(writer, INFINITE); CloseHandle(writer); }
            joined = true;
        }
        ~Workers() {
            if (!joined) { job.fail(E_ECREATE, 0, "Stopping archive workers"); finish(); }
        }
    } workers{job, tid, wid};
    for (auto& h : tid) {
        h = ZPAQ_START_THREAD(&h == &tid.front() ? L"compressor-first" : L"compressor-next", compressThread, &job);
        if (!h) { job.fail(E_NO_MEMORY, GetLastError(), "Starting compressor"); break; }
    }
    if (!job.tfail()) {
        wid = ZPAQ_START_THREAD(L"writer", writeThread, &job);
        if (!wid) job.fail(E_NO_MEMORY, GetLastError(), "Starting archive writer");
    }
    if (job.tfail()) {
        workers.finish();
        wdat->packing_error = job.failure_code;
        __printf(false, "%s (Win32 %lu)\n", job.failure_stage, job.failure_system);
        return 1;
    }

	// Append in streaming mode. Each file is a separate block. Large files
	// are split into blocks of size blocksize.
	int64_t dedupesize=0;  // input size after dedupe
	if (method[0]=='s') {
		
		
		
		
		
		// streaming n/a for wcx plug-in
		
		
		
		
		
		
	}  // end if streaming
	
	// Adjust date to maintain sequential order
	if (ver.size() && ver.back().date>=date) {
		const int64_t newdate=decimal_time(unix_time(ver.back().date)+1);
		/*__printf(false, "Warning: adjusting date from %s to %s\n",
			dateToString(date).c_str(), dateToString(newdate).c_str());*/
		assert(newdate>date);
		date=newdate;
	}
	
	// Build htinv for fast lookups of sha1 in ht
	HTIndex htinv(ht, ht.size()+(total_size>>(10+fragment))+vf.size());
	
	// reserve space for the header block
	const unsigned htsize=ht.size();  // fragments at start of update
	writeJidacHeader(&wp, date, -1, htsize);
	const int64_t header_end=out.tell();
	
	// Compress until end of last file
	assert(method!="");
	StringBuffer sb(blocksize+4096-128);  // block to compress
	unsigned frags=0;    // number of fragments in sb
	unsigned redundancy=0;  // estimated bytes that can be compressed out of sb
	unsigned text=0;     // number of fragents containing text
	unsigned exe=0;      // number of fragments containing x86 (exe, dll)
	const int ON=4;      // number of order-1 tables to save
	unsigned char o1prev[ON*256]={0};  // last ON order 1 predictions
	libzpaq::Array<char> fragbuf(MAX_FRAGMENT);
	vector<unsigned> blocklist;  // list of starting fragments
	
	// For each file to be added
	ULONGLONG next_progress = GetTickCount64();
	unsigned fi=0;
	for (; fi<=vf.size() && canceled != c_state_file_end && !job.tfail() && !wdat->source_read_error; ++fi) {
		InputFile in;
		if (fi<vf.size() && canceled != c_state_file_pre) {
			assert(vf[fi]->second.ptr.size()==0);
			DTMap::iterator p=vf[fi];
			
			// do an initial progress dialog update for first file
			// reasons: show first file immediately (instead of empty dialog),
			// plus possibility to send dialog to background after
			// a few seconds, in case of packing one large single file only
			if(!fi) {
				//wdat->show_progress(p->second.display, total_size, total_done, false);
				bool c = false;
				check_cancel(c, p->second.display, total_size, total_done, wdat);
			}
			
			// Open input file
			if (!in.open(p->second.fullpath->c_str())) {
                    wdat->source_read_error = true;
				p->second.date=0;
				total_size-=p->second.size;
				//printerr(p->first.c_str());
				__printf(true, p->first.c_str());
				++errors;
				continue;
			}
			p->second.data=1;  // add
		}
		
		// Read fragments
		int64_t fsize=0;  // file size after dedupe
		//for (unsigned fj=0; true; ++fj) {
		for (unsigned fj=0; !(wdat->PACK_DISCARD && canceled == c_state_file_pre); ++fj) {
			int64_t sz=0;  // fragment size;
			unsigned hits=0;  // correct prediction count
			int c=EOF;  // current byte
			unsigned htptr=0;  // fragment index
			char sha1result[20]={0};  // fragment hash
			unsigned char o1[256]={0};  // order 1 context -> predicted byte
			if (fi<vf.size() && canceled != c_state_file_pre) {
				int c1=0;  // previous byte
				unsigned h=0;  // rolling hash for finding fragment boundaries
				libzpaq::SHA1 sha1;
				assert(in.isopen());
				while (true) {
					c=in.get();
					if (c!=EOF) {
						if (c==o1[c1])
							h=(h+c+1)*314159265u, ++hits;
						else
							h=(h+c+1)*271828182u;
						o1[c1]=c;
						c1=c;
						sha1.put(c);
						fragbuf[sz++]=c;
					}
					if (c==EOF
							|| sz>=MAX_FRAGMENT
							|| (fragment<=22 && h<(1u<<(22-fragment)) && sz>=MIN_FRAGMENT))
						break;
				}
				if (in.read_error != ERROR_SUCCESS) {
                    SetLastError(in.read_error);
                    __printf(true, vf[fi]->second.fullpath->c_str());
                    wdat->source_read_error = true;
                    break;
                }
                assert(sz<=MAX_FRAGMENT);
				total_done+=sz;
                if (wdat->progress_proc) {
                    const ULONGLONG now = GetTickCount64();
                    if (now >= next_progress) {
                        next_progress = now + 50;
                        bool stop = false;
                        check_cancel(stop, vf[fi]->second.display, total_size, total_done, wdat);
                        if (stop && wdat->PACK_DISCARD) {
                            canceled = c_state_file_pre;
                            break;
                        }
                    }
                }
				
				// Look for matching fragment
				assert(uint64_t(sz)==sha1.usize());
				memcpy(sha1result, sha1.result(), 20);
				htptr=htinv.find(sha1result);
			}  // end if fi<vf.size()
			
			if (htptr==0) {  // not matched or last block
				
				// Analyze fragment for redundancy, x86, text.
				// Test for text: letters, digits, '.' and ',' followed by spaces
				//   and no invalid UTF-8.
				// Test for exe: 139 (mov reg, r/m) in lots of contexts.
				// 4 tests for redundancy, measured as hits/sz. Take the highest of:
				//   1. Successful prediction count in o1.
				//   2. Non-uniform distribution in o1 (counted in o2).
				//   3. Fraction of zeros in o1 (bytes never seen).
				//   4. Fraction of matches between o1 and previous o1 (o1prev).
				int text1=0, exe1=0;
				int64_t h1=sz;
				unsigned char o1ct[256]={0};  // counts of bytes in o1
				static const unsigned char dt[256]={  // 32768/((i+1)*204)
					160,80,53,40,32,26,22,20,17,16,14,13,12,11,10,10,
					9, 8, 8, 8, 7, 7, 6, 6, 6, 6, 5, 5, 5, 5, 5, 5,
					4, 4, 4, 4, 4, 4, 4, 4, 3, 3, 3, 3, 3, 3, 3, 3,
					3, 3, 3, 3, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
					2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
					1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
					1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
					1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
					1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
					1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
				for (int i=0; i<256; ++i) {
					if (o1ct[o1[i]]<255)
						h1-=(sz*dt[o1ct[o1[i]]++])>>15;
					if (o1[i]==' ' && (isalnum(i) || i=='.' || i==','))
						++text1;
					if (o1[i] && (i<9 || i==11 || i==12 || (i>=14 && i<=31) || i>=240))
						--text1;
					if (i>=192 && i<240 && o1[i] && (o1[i]<128 || o1[i]>=192))
						--text1;
					if (o1[i]==139)
						++exe1;
				}
				text1=(text1>=3);
				exe1=(exe1>=5);
				if (sz>0)
					h1=h1*h1/sz; // Test 2: near 0 if random.
				unsigned h2=h1;
				if (h2>hits)
					hits=h2;
				h2=o1ct[0]*sz/256;  // Test 3: bytes never seen or that predict 0.
				if (h2>hits)
					hits=h2;
				h2=0;
				for (int i=0; i<256*ON; ++i)  // Test 4: compare to previous o1.
					h2+=o1prev[i]==o1[i&255];
				h2=h2*sz/(256*ON);
				if (h2>hits)
					hits=h2;
				if (hits>sz)
					hits=sz;
				
				// Start a new block if the current block is almost full, or at
				// the start of a file that won't fit or doesn't share mutual
				// information with the current block, or last file.
				bool newblock=false;
				if (frags>0 && fj==0 && fi<vf.size() && canceled != c_state_file_pre) {
					const int64_t esize=vf[fi]->second.size;
					const int64_t newsize=sb.size()+esize+(esize>>14)+4096+frags*4;
					if (newsize>blocksize/4 && redundancy<sb.size()/128)
						newblock=true;
					if (newblock) {  // test for mutual information
						unsigned ct=0;
						for (unsigned i=0; i<256*ON; ++i) {
							if (o1prev[i] && o1prev[i]==o1[i&255])
								++ct;
						}
						if (ct>ON*2)
							newblock=false;
					}
					if (newsize>=blocksize)
						newblock=true;  // won't fit?
				}
				if (sb.size()+sz+80+frags*4>=blocksize)
					newblock=true; // full?
				if (fi==vf.size() || canceled == c_state_file_pre)
					newblock=true;  // last file?
				if (frags<1)
					newblock=false;  // block is empty?
				
				// Pad sb with fragment size list, then compress
				if (newblock) {
					assert(frags>0);
					assert(frags<ht.size());
					for (unsigned i=ht.size()-frags; i<ht.size(); ++i)
						puti(sb, ht[i].usize, 4);  // list of frag sizes
					puti(sb, 0, 4); // omit first frag ID to make block movable
					puti(sb, frags, 4);  // number of frags
					string m=method;
					if (isdigit(method[0])) {
						m+=","+itos(redundancy/(sb.size()/256+1))
							+","+itos((exe>frags)*2+(text>frags));
					}
					string fn="jDC"+itos(date, 14)+"d"+itos(ht.size()-frags, 10);
					//print_progress(total_size, total_done, summary);
					if (summary<=0) {
						/*printf("[%u..%u] %u -method %s\n",
							size(ht)-frags, size(ht)-1, size(sb), m.c_str());*/
						
						if(fi<vf.size()) {
							DTMap::iterator p=vf[fi];
							bool c = false;
							check_cancel(c, p->second.display, total_size, total_done, wdat, wdat->COMP_BLOCK_STATS ? m.c_str() : NULL);
							// do we allow a quick/discard cancel of the pack progress ?
							if(wdat->PACK_DISCARD && c) {
								canceled = c_state_file_pre;
							}
						}
					}
					if (wp.a)
						job.write(sb, fn.c_str(), m.c_str());
					else {  // index: don't compress data
						job.csize.push_back(sb.size());
						sb.resize(0);
					}
					assert(sb.size()==0);
					blocklist.push_back(ht.size()-frags);  // mark block start
					frags=redundancy=text=exe=0;
					memset(o1prev, 0, sizeof(o1prev));
				}
				
				// Append fragbuf to sb and update block statistics
				assert(sz==0 || fi<vf.size());
				sb.write(&fragbuf[0], sz);
				++frags;
				redundancy+=hits;
				exe+=exe1*4;
				text+=text1*2;
				if (sz>=MIN_FRAGMENT) {
					memmove(o1prev, o1prev+256, 256*(ON-1));
					memcpy(o1prev+256*(ON-1), o1, 256);
				}
			}  // end if frag not matched or last block
			
			// Update HT and ptr list
			if (fi<vf.size() && canceled != c_state_file_pre) {
				if (htptr==0) {
					htptr=ht.size();
					ht.push_back(HT(sha1result, sz));
					htinv.update();
					fsize+=sz;
				}
				vf[fi]->second.ptr.push_back(htptr);
			}
			if (c==EOF) break;
		}  // end for each fragment fj
		if (fi<vf.size() && canceled != c_state_file_pre) {
			dedupesize+=fsize;
			/*DTMap::iterator p=vf[fi];
			//print_progress(total_size, total_done, summary);
			if (summary<=0) {
				string newname=p->first;
				//string newname=rename(p->first.c_str());
				DTMap::iterator a=dt.find(newname);
				if (a==dt.end() || a->second.date==0)
					printf("+ ");
				else
					printf("# ");
				printUTF8(p->first.c_str());
				if (newname!=p->first) {
					printf(" -> ");
					printUTF8(newname.c_str());
				}
				printf(" %1.0f", p->second.size+0.0);
				if (fsize!=p->second.size)
					printf(" -> %1.0f", fsize+0.0);
				printf("\n");
			}*/
			in.close();
		}
		
		
		if(canceled == c_state_not && fi < vf.size()) {
			//canceled = wdat->show_progress(vf[fi]->second.display, total_size, total_done, false) ? 1 : 0;
			bool c = false;
			check_cancel(c, vf[fi]->second.display, total_size, total_done, wdat);
			canceled = (c) ? c_state_file_pre : c_state_not;
		}
		else if(canceled == c_state_file_pre)
			canceled = c_state_file_end;
		
	}  // end for each file fi
	if (wdat->source_read_error || (wdat->PACK_DISCARD && canceled != c_state_not)) sb.resize(0);
	assert(sb.size()==0);
	
	// Wait for jobs to finish
	job.write(sb, 0, "");  // signal end of input
    workers.finish();
    if (job.tfail()) {
        wdat->packing_error = job.failure_code;
        __printf(false, "%s (Win32 %lu)\n", job.failure_stage, job.failure_system);
		// no need for close() in job's in/output files
		// (destructor call when leaving the function)
		return 1;
	}
	// an error in a thread precedes a quick cancel
	else if(wdat->source_read_error || (wdat->PACK_DISCARD && (canceled == c_state_file_end || wdat->gs_cancel()))) {
		out.truncate(header_pos);
		if (wp.b) index.truncate(index_pos);
		return wdat->source_read_error || errors>0;
	}
	
	
	// Append compressed fragment tables to archive
	int64_t cdatasize=out.tell()-header_end;
	StringBuffer is;
	assert(blocklist.size()==job.csize.size());
	blocklist.push_back(ht.size());
	for (unsigned i=0; i<job.csize.size(); ++i) {
		if (blocklist[i]<blocklist[i+1]) {
			puti(is, job.csize[i], 4);  // compressed size of block
			for (unsigned j=blocklist[i]; j<blocklist[i+1]; ++j) {
				is.write((const char*)ht[j].sha1, 20);
				puti(is, ht[j].usize, 4);
			}
			libzpaq::compressBlock(&is, &wp, "0",
				("jDC"+itos(date, 14)+"h"+itos(blocklist[i], 10)).c_str(),
				"jDC\x01");
			is.resize(0);
		}
	}
	
	// Delete from archive
	int dtcount=0;  // index block header name
	int removed=0;  // count
	for (DTMap::iterator p=dt.begin(); !nodelete && p!=dt.end(); ++p) {
		if (p->second.date && !p->second.data) {
			puti(is, 0, 8);
			is.write(p->first.c_str(), strlen(p->first.c_str()));
			is.put(0);
			/*if (summary<=0) {
				printf("- ");
				printUTF8(p->first.c_str());
				printf("\n");
			}*/
			++removed;
			if (is.size()>16000) {
				libzpaq::compressBlock(&is, &wp, "1",
					("jDC"+itos(date)+"i"+itos(++dtcount, 10)).c_str(), "jDC\x01");
				is.resize(0);
			}
		}
	}
	
	// for a canceled (not quick/discarded cancel) pack process:
	// canceled == c_state_file_end above, due to writing the last "newblock"
	// -> subtract 2 from fi to get the index of the last file in vf that was written successfully
	if(fi > 1)
		fi -= 2;
	
	// Append compressed index to archive
	int added=0;  // count
	for (DTMap::iterator p=edt.begin();; ++p) {
		bool not_processed = false;
		// could probably get optimized, but ZPAQ wants to store file names in header
		// in the order of input (edt), while the actual file data was added sorted through vf
		if(p != edt.end() && canceled != c_state_not) {
			for(vector<DTMap::iterator>::iterator i = vf.begin(); i != vf.end(); ++i) {
				// file found in vf
				if(*i == p) {
					// file after last processed vf entry -> skip
					if(static_cast<unsigned int>(i - vf.begin()) > fi)
						not_processed = true;
				}
			}
		}
		if(!not_processed) {
			if (p!=edt.end()) {
				string filename=p->first;
				//string filename=rename(p->first);
				DTMap::iterator a=dt.find(filename);
				if (p->second.date && (a==dt.end() // new file
						|| a->second.date!=p->second.date  // date change
						|| (a->second.attr && a->second.attr!=p->second.attr)  // attr ch.
						|| a->second.size!=p->second.size  // size change
						|| (p->second.data && a->second.ptr!=p->second.ptr))) { // content
					/*if (summary<=0 && p->second.data==0) {  // not compressed?
						if (a==dt.end() || a->second.date==0)
							printf("+ ");
						else
							printf("# ");
						printUTF8(p->first.c_str());
						if (filename!=p->first) {
							printf(" -> ");
							printUTF8(filename.c_str());
						}
						printf("\n");
					}*/
					++added;
					puti(is, p->second.date, 8);
					is.write(filename.c_str(), strlen(filename.c_str()));
					is.put(0);
					if ((p->second.attr&255)=='u') {  // unix attributes
						puti(is, 3, 4);
						puti(is, p->second.attr, 3);
					}
					else if ((p->second.attr&255)=='w') {  // windows attributes
						puti(is, 5, 4);
						puti(is, p->second.attr, 5);
					}
					else
						puti(is, 0, 4);  // no attributes
					if (a==dt.end() || p->second.data)
						a=p;  // use new frag pointers
					puti(is, size(a->second.ptr), 4);  // list of frag pointers
					for (int i=0; i<size(a->second.ptr); ++i)
						puti(is, a->second.ptr[i], 4);
				}
			}
			if (is.size()>16000 || (is.size()>0 && p==edt.end())) {
				libzpaq::compressBlock(&is, &wp, "1",
					("jDC"+itos(date)+"i"+itos(++dtcount, 10)).c_str(), "jDC\x01");
				is.resize(0);
			}
		}
		if (p==edt.end())
			break;
	}
	//printf("%d +added, %d -removed.\n", added, removed);
	assert(is.size()==0);
	
	// The WCX caller drains queued progress and may cancel before publication.
	SetEvent(wdat->commit_requested);
	WaitForSingleObject(wdat->commit_allowed, INFINITE);
	if (wdat->PACK_DISCARD && wdat->gs_cancel()) {
		out.truncate(header_pos);
		if (wp.b) index.truncate(index_pos);
		return errors > 0;
	}
	wdat->finalizing = true;
	// Back up and write the header
	int64_t archive_end=0;
	archive_end=out.tell();
	if (added+removed==0 && archive_end-header_pos==104) {  // no update
		out.truncate(header_pos);
		if (wp.b)
			index.truncate(index_pos);
		archive_end=out.tell();
	}
	else {
		out.sync();  // Persist the new blocks before marking the snapshot complete.
		if (wp.b) index.sync();
		out.seek(header_pos, SEEK_SET);
		if (wp.b)
			index.seek(index_pos, SEEK_SET);
		writeJidacHeader(wp.a, date, cdatasize, htsize);
		if (wp.b)
			writeJidacHeader(wp.b, date, 0, htsize);
	}
	out.sync();
	if (wp.b) index.sync();
	/*fflush(stdout);
	fprintf(stderr, "\n%1.6f + (%1.6f -> %1.6f -> %1.6f) = %1.6f MB\n",
		header_pos/1000000.0, total_size/1000000.0, dedupesize/1000000.0,
		(archive_end-header_pos)/1000000.0, archive_end/1000000.0);*/
	
	
	return errors>0;
}







///////////////////////////////////////////////////////////////////////
/////////////////////////////// extract ///////////////////////////////
///////////////////////////////////////////////////////////////////////

// Return true if the internal file p
// and external file contents are equal or neither exists.
// If filename is 0 then return true if it is possible to compare.
bool Jidac::equal(DTMap::const_iterator p, const char* filename) {
	// test if all fragment sizes and hashes exist
	if (filename==0) {
		static const char zero[20]={0};
		for (unsigned i=0; i<p->second.ptr.size(); ++i) {
			unsigned j=p->second.ptr[i];
			if (j<1 || j>=ht.size()
					|| ht[j].usize<0 || !memcmp(ht[j].sha1, zero, 20))
				return false;
		}
		return true;
	}
	
	// internal or neither file exists
	if (p->second.date==0)
		return !exists(filename);
	
	// directories always match
	if (p->first!="" && p->first[p->first.size()-1]=='/')
		return exists(filename);
	
	// compare sizes
	InputFile in;
	in.open(filename);
	if (!in.isopen())
		return false;
	in.seek(0, SEEK_END);
	if (in.tell()!=p->second.size)
		return false;
	
	// compare hashes
	in.seek(0, SEEK_SET);
	libzpaq::SHA1 sha1;
	for (unsigned i=0; i<p->second.ptr.size(); ++i) {
		unsigned f=p->second.ptr[i];
		if (f<1 || f>=ht.size() || ht[f].usize<0)
			return false;
		for (int j=ht[f].usize; j>0; --j) {
			int c=in.get();
			if (c==EOF)
				return false;
			sha1.put(c);
		}
		if (memcmp(sha1.result(), ht[f].sha1, 20)!=0)
			return false;
	}
	return in.get()==EOF;  // should be true
}

// An extract job is a set of blocks with at least one file pointing to them.
// Blocks are extracted in separate threads, set READY -> WORKING.
// A block is extracted to memory up to the last fragment that has a file
// pointing to it. Then the checksums are verified. Then for each file
// pointing to the block, each of the fragments that it points to within
// the block are written in order.

struct ExtractJob {         // list of jobs
	Mutex mutex;              // protects state
	Mutex write_mutex;        // protects writing to disk
	int job;                  // number of jobs started
	Jidac& jd;                // what to extract
	OutputFile outf;          // currently open output file
	DTMap::iterator lastdt;   // currently open output file name
	double maxMemory;         // largest memory used by any block (test mode)
	int64_t total_size;       // bytes to extract
	int64_t total_done;       // bytes extracted so far
	ExtractJob(Jidac& j): job(0), jd(j), lastdt(j.dt.end()), maxMemory(0), total_size(0), total_done(0) {
		init_mutex(mutex);
		init_mutex(write_mutex);
	}

};

// Decompress blocks in a job until none are READY
ThreadReturn WINAPI decompressThread(void* arg) {
	ExtractJob& job=*(ExtractJob*)arg;
    try {
	int jobNumber=0;
	Archive in;
	
	WRAPPERdata* wdat = job.jd.wdat;
	bool canceled = false;
	
	// Get job number
	lock(job.mutex);
	jobNumber=++job.job;
	release(job.mutex);
	
	// Open archive for reading
	if (!in.open(job.jd.archive.c_str(), job.jd.password))
		return 0;
	StringBuffer out;
	
	// Look for next READY job.
	int next=0;  // current job
	while (!canceled) {
		lock(job.mutex);
		for (int i=0; i<=size(job.jd.block); ++i) {
			int k=i+next;
			if (k>=size(job.jd.block))
				k-=size(job.jd.block);
			if (i==size(job.jd.block)) {  // no more jobs?
				release(job.mutex);
				in.close();
				return 0;
			}
			Block& b=job.jd.block[k];
			if (b.state==Block::READY && b.size>0 && b.usize>=0) {
				b.state=Block::WORKING;
				release(job.mutex);
				next=k;
				break;
			}
		}
		Block& b=job.jd.block[next];
		
		// Get uncompressed size of block
		unsigned output_size=0;  // minimum size to decompress
		assert(b.start>0);
		for (unsigned j=0; j<b.size; ++j) {
			assert(b.start+j<job.jd.ht.size());
			assert(job.jd.ht[b.start+j].usize>=0);
			output_size+=job.jd.ht[b.start+j].usize;
		}
		
		// Decompress
		double mem=0;  // how much memory used to decompress
		try {
			assert(b.start>0);
			assert(b.start<job.jd.ht.size());
			assert(b.size>0);
			assert(b.start+b.size<=job.jd.ht.size());
			in.seek(b.offset, SEEK_SET);
			libzpaq::Decompresser d;
			d.setInput(&in);
			out.resize(0);
			assert(b.usize>=0);
			assert(b.usize<=0xffffffffu);
			out.setLimit(b.usize);
			d.setOutput(&out);
			if (!d.findBlock(&mem))
				error("archive block not found");
			if (mem>job.maxMemory)
				job.maxMemory=mem;
			while (d.findFilename()) {
				d.readComment();
				while (out.size()<output_size && d.decompress(1<<14));
				lock(job.mutex);
				/*
				print_progress(job.total_size, job.total_done, job.jd.summary);
				*/
				
				check_cancel(canceled, NULL, job.total_size, job.total_done, wdat);
				
				release(job.mutex);
				if (out.size()>=output_size)
					break;
				d.readSegmentEnd();
			}
			if (out.size()<output_size) {
				job.jd.__printf(false, "output [%d..%d] %d of %d bytes\n",
					b.start, b.start+b.size-1, size(out), output_size);
				error("unexpected end of compressed data");
			}
			
			// Verify fragment checksums if present
			uint64_t q=0;  // fragment start
			libzpaq::SHA1 sha1;
			assert(b.extracted==0);
			for (unsigned j=b.start; j<b.start+b.size; ++j) {
				assert(j>0 && j<job.jd.ht.size());
				assert(job.jd.ht[j].usize>=0);
				assert(job.jd.ht[j].usize<=0x7fffffff);
				if (q+job.jd.ht[j].usize>out.size())
					error("Incomplete decompression");
				char sha1result[20];
				sha1.write(out.c_str()+q, job.jd.ht[j].usize);
				memcpy(sha1result, sha1.result(), 20);
				q+=job.jd.ht[j].usize;
				if (memcmp(sha1result, job.jd.ht[j].sha1, 20)) {
					lock(job.mutex);
					job.jd.__printf(false, "Job %d: fragment %u size %d checksum failed\n",
						jobNumber, j, job.jd.ht[j].usize);
					release(job.mutex);
					error("bad checksum");
				}
				++b.extracted;
			}
		}
		// If out of memory, let another thread try
		catch (std::bad_alloc& e) {
			lock(job.mutex);
			job.jd.__printf(false, "Job %d killed: %s\n", jobNumber, e.what());
			b.state=Block::READY;
			b.extracted=0;
			out.resize(0);
			release(job.mutex);
			in.close();
			return 0;
		}
		catch (const ArchiveIOError& e) {
            InterlockedExchange(&wdat->extraction_error, E_EREAD);
            job.jd.__printf(false, "%s\n", e.what());
            return 1;
        }
        // Other errors: assume bad input
		catch (std::exception& e) {
			lock(job.mutex);
			job.jd.__printf(false, "Job %d: skipping [%u..%u] at %1.0f: %s\n",
				jobNumber, b.start+b.extracted, b.start+b.size-1,
				b.offset+0.0, e.what());
			release(job.mutex);
			continue;
		}
		
		// Write the files in dt that point to this block
		lock(job.write_mutex);
        try {
		for (unsigned ip=0; ip<b.files.size() && !canceled; ++ip) {
			DTMap::iterator p=b.files[ip];
			if (p->second.date==0 || p->second.data<0
					|| p->second.data>=size(p->second.ptr))
				continue;  // don't write
			
			// Look for pointers to this block
			const vector<unsigned>& ptr=p->second.ptr;
			//string filename="";
			int64_t offset=0;  // write offset
			for (unsigned j=0; j<ptr.size() && !canceled; ++j) {
				if (ptr[j]<b.start || ptr[j]>=b.start+b.extracted) {
					offset+=job.jd.ht[ptr[j]].usize;
					continue;
				}
				
				// Close last opened file if different
				if (p!=job.lastdt) {
					if (job.outf.isopen()) {
						assert(job.lastdt!=job.jd.dt.end());
						assert(job.lastdt->second.date);
						assert(job.lastdt->second.data<size(job.lastdt->second.ptr));
						job.outf.finish();
					}
					job.lastdt=job.jd.dt.end();
				}
				
				// Open file for output
				if (job.lastdt==job.jd.dt.end()) {
					//filename=p->first;
					//filename=job.jd.rename(p->first);
					assert(!job.outf.isopen());
					if (p->second.data==0) {
						if (!job.jd.dotest)
							makepath(*p->second.fullpath);
						if (job.jd.summary<=0) {
							lock(job.mutex);
							/*
							print_progress(job.total_size, job.total_done, job.jd.summary);
							*/
							
							check_cancel(canceled, p->second.display, job.total_size, job.total_done, wdat);
							
							release(job.mutex);
						}
						if (!job.jd.dotest) {
							if (job.outf.open(p->second.fullpath->c_str())) { // new file
								job.outf.truncate();
							}
							else {
								lock(job.mutex);
								job.jd.__printf(true, p->second.fullpath->c_str());
								//printerr(p->second.fullpath->c_str());
								release(job.mutex);
							}
						}
					}
					else if (!job.jd.dotest)
						job.outf.open(p->second.fullpath->c_str());  // update existing file
					if (!job.jd.dotest && !job.outf.isopen())
						break;  // skip errors
					job.lastdt=p;
					assert(job.jd.dotest || job.outf.isopen());
				}
				assert(job.lastdt==p);
				
				// Find block offset of fragment
				uint64_t q=0;  // fragment offset from start of block
				for (unsigned k=b.start; k<ptr[j]; ++k) {
					assert(k>0);
					assert(k<job.jd.ht.size());
					if (job.jd.ht[k].usize<0) error("streaming fragment in file");
						assert(job.jd.ht[k].usize>=0);
					q+=job.jd.ht[k].usize;
				}
				assert(q+job.jd.ht[ptr[j]].usize<=out.size());
				
				// Write the fragment and any consecutive fragments that follow
				assert(offset>=0);
				++p->second.data;
				uint64_t usize=job.jd.ht[ptr[j]].usize;
				assert(usize<=0x7fffffff);
				assert(b.start+b.size<=job.jd.ht.size());
				while (j+1<ptr.size() && ptr[j+1]==ptr[j]+1
						&& ptr[j+1]<b.start+b.size
						&& job.jd.ht[ptr[j+1]].usize>=0
						&& usize+job.jd.ht[ptr[j+1]].usize<=0x7fffffff) {
					++p->second.data;
					assert(p->second.data<=size(ptr));
					assert(job.jd.ht[ptr[j+1]].usize>=0);
					usize+=job.jd.ht[ptr[++j]].usize;
				}
				assert(usize<=0x7fffffff);
				assert(q+usize<=out.size());
				uint64_t nz=q;  // first nonzero byte in fragments to be written
				while (nz<q+usize && out.c_str()[nz]==0)
					++nz;
				if (!job.jd.dotest && nz<q+usize && !canceled) {  // not all zero bytes?
					job.outf.seek(offset, SEEK_SET);
					try {
						job.outf.write(out.c_str()+q, usize);
					} catch (std::exception& e) {
						if(dynamic_cast<const ArchiveWriteError*>(&e))
							job.jd.__printf(false, "%s: %s\n", p->second.fullpath->c_str(), (*languagemap)[1200].second.c_str());
						else
							job.jd.__printf(false, "%s: %s\n%s\n", p->second.fullpath->c_str(), (*languagemap)[1201].second.c_str(), e.what());
						// no need for in.close() and job.outf.close()
						// (destructor call when leaving the function)
						throw;
					}
					
				}
				offset+=usize;
				lock(job.mutex);
				job.total_done+=usize;
				
				check_cancel(canceled, p->second.display, job.total_size, job.total_done, wdat);
				
				release(job.mutex);
				if (p->second.data==size(ptr) || canceled) {  // close file
					int64_t sz=p->second.size;
					if(!canceled) {
						assert(p->second.date);
						assert(job.lastdt!=job.jd.dt.end());
						assert(job.jd.dotest || job.outf.isopen());
						lock(job.mutex);
						if (sz<0) {
							sz=0;
							for (unsigned j=0; j<ptr.size(); ++j) {
								unsigned k=ptr[j];
								if (k<1 || k>=job.jd.ht.size() || job.jd.ht[k].usize<0)
									error("unknown fragment size");
								sz+=job.jd.ht[k].usize;
							}
						}
						release(job.mutex);
					}
					if (!job.jd.dotest) {
						if(!canceled)
							job.outf.truncate(sz);
						job.outf.finish(p->second.date, p->second.attr);
					}
					job.lastdt=job.jd.dt.end();
				}
			} // end for j
		} // end for ip
		
		// Last file
		} catch (const std::exception& e) {
            InterlockedExchange(&job.jd.wdat->extraction_error, E_EWRITE); job.jd.__printf(false, "Extraction write failed: %s\n", e.what());
            release(job.write_mutex);
            return 1;
        }
        release(job.write_mutex);
	} // end while true
	
	// Last block
	in.close();
	return 0;
    } catch (const std::exception& e) {
        job.jd.__printf(false, "Extraction failed: %s\n", e.what());
        return 1;
    }
}

ThreadReturn WINAPI decompress_stream(void* arg) {
	ExtractJob& job=*(ExtractJob*)arg;
    try {
	
	WRAPPERdata* wdat = job.jd.wdat;
	bool canceled = false;
	
	// Extract streaming files
	Archive in;
	if (in.open(job.jd.archive.c_str(), job.jd.password)) {
		string* curr_file;
		
		OutputFile outf;
		DTMap::iterator dtptr=job.jd.dt.end();
		for (int i=0; i<size(job.jd.block) && !canceled; ++i) {
			if (job.jd.block[i].usize<0 && job.jd.block[i].size>0) {
				Block& b=job.jd.block[i];
				try {
					curr_file = NULL;
					
					in.seek(b.offset, SEEK_SET);
					libzpaq::Decompresser d;
					d.setInput(&in);
					if (!d.findBlock())
						error("block not found");
					StringWriter filename;
					for (unsigned j=0; j<b.size && !canceled; ++j) {
						curr_file = NULL;
						
						if (!d.findFilename(&filename))
							error("segment not found");
						d.readComment();
						// Start of new output file
						if (filename.s!="") {
							unsigned k;
							for (k=0; k<b.files.size(); ++k) {  // find in dt
								if (b.files[k]->second.ptr.size()>0
										&& b.files[k]->second.ptr[0]==b.start+j
										&& b.files[k]->second.date>0
										&& b.files[k]->second.data==0)
									break;
							}
							if (k<b.files.size()) {  // found new file
								outf.finish();
								//string outname=rename(b.files[k]->first);
								dtptr=b.files[k];
								lock(job.mutex);
								if (job.jd.summary<=0) {
									//printf("> ");
									//printUTF8(outname.c_str());
									//printf("\n");
									check_cancel(canceled, b.files[k]->second.display, 0, 0, wdat);
									curr_file = b.files[k]->second.fullpath;
								}
                                release(job.mutex);
                                if (!job.jd.dotest) {
									//makepath(outname);
									makepath(*b.files[k]->second.fullpath);
									//outf.open(outname.c_str());
									outf.open(b.files[k]->second.fullpath->c_str());
									if (!outf.isopen())
										//printerr(outname.c_str());
										job.jd.__printf(true, b.files[k]->second.fullpath->c_str());
									else
										outf.truncate();
								}
							}
							else {  // end of file
								outf.finish();
								dtptr=job.jd.dt.end();
							}
						}
						// Decompress segment
						libzpaq::SHA1 sha1;
						d.setSHA1(&sha1);
						d.setOutput(outf.isopen() ? &outf : 0);
						d.decompress();
						// Verify checksum
						char sha1result[21];
						d.readSegmentEnd(sha1result);
						if (sha1result[0]==1) {
							if (memcmp(sha1result+1, sha1.result(), 20)!=0)
								error("checksum failed");
						}
						else if (sha1result[0]!=0)
							error("unknown checksum type");
						++b.extracted;
						if (dtptr!=job.jd.dt.end())
							++dtptr->second.data;
						filename.s="";
					}
				}
				catch(std::exception& e) {
					lock(job.mutex);
					//printf("Skipping block: %s\n", e.what());
					if(!curr_file)
						job.jd.__printf(false, "Skipping block: %s\n", e.what());
					else
						job.jd.__printf(false, "%s: Skipping block: %s\n", curr_file->c_str(), e.what());
					release(job.mutex);
				}
			}
		}
		try { outf.finish(); } catch (const std::exception& e) { InterlockedExchange(&job.jd.wdat->extraction_error, E_EWRITE); job.jd.__printf(false, "Extraction write failed: %s\n", e.what()); return 1; }
	}
	return 0;
    } catch (const std::exception& e) {
        job.jd.__printf(false, "Extraction failed: %s\n", e.what());
        return 1;
    }
}

// Extract files from archive. If force is true then overwrite
// existing files and set the dates and attributes of exising directories.
// Otherwise create only new files and directories. Return 1 if error else 0.
int Jidac::extract() {
	wdat->reported_bytes = 0;
	//if (!read_archive())
		//error("archive not found");
	
	// test blocks
	for (unsigned i=1; i<block.size(); ++i) {
		if (block[i].start<block[i-1].start)
			error("unordered blocks");
		if (block[i].start==block[i-1].start)
			error("empty block");
		if (block[i].start<1)
			error("block starts at fragment 0");
		if (block[i].start>=ht.size())
			error("block start too high");
	}
	
	// Skip existing output files. If force then skip only if equal
	// and set date and attributes.
	ExtractJob job(*this);
	int total_files=0, skipped=0;
	
	
	map<string, EXTRACTdat> extradir;
	EXTRACTdat extractdat;
	
	
	
	
	
	// make temp copy of block entries when extracting files as requested (TC temp extraction)
	vector<Block> block_bak;
	if(!dotest && wdat->is_tmp_extract > 0)
		block_bak = block;
	
	
	
	string str_tmp;
	string str_tmp2;
	string str_tmp3;
	std::wstring wstr_tmp;
	const size_t l = VERSION_DIGITS;
	for(std::list<EXTRACTdat>::iterator i = wdat->extractlist.begin(); i != wdat->extractlist.end() && block.size()>0; ++i) {
		DTMap::iterator p = i->entry;
		if(p->first[size(p->first) - 1] != '/') {
			// TC doesn't request to create dirs individually
			// -> but is needed for restoring dir timestamps (if dirs entries are stored)
			// -> check if we have an individual dir entry with a valid date
			//    and mark it for makepath() below
			size_t delim_pos = 0;
			size_t delim_pos_old = string::npos;
			size_t level_count = 0;
			const unsigned long cur_ver = (all && p->first.length() >= (l + 1) && p->first[l] == '/') ? strtoul(p->first.c_str(), NULL, 10) : 0;
			while(delim_pos_old) {
				delim_pos = (delim_pos_old != string::npos) ? delim_pos_old : p->first.length();
				for(; delim_pos > 0 && p->first[delim_pos-1] != '/'; delim_pos--) {}
				delim_pos_old = (delim_pos > 0) ? (delim_pos - 1) : 0;
				if(delim_pos) {
					level_count++;
					str_tmp.assign(p->first, 0, delim_pos);
					
					if(extradir.find(str_tmp) == extradir.end()) {
						DTMap::iterator k = dt.find(str_tmp);
						
						// when showing all versions, try to look for dir entry in a "past" version
						// (the dirstamp_range map)
						if(k == dt.end() && all && str_tmp.length() > (l + 1) && str_tmp[l] == '/') {
							str_tmp3.assign(str_tmp, l + 1, string::npos);
							dirstamp_map::iterator it = wdat->dirstamp_range.find(str_tmp3);
							if(it != wdat->dirstamp_range.end()) {
								
								dirstamp_map_intern::iterator it2;
								it2 = it->second.lower_bound(cur_ver);
								if(it2 != it->second.end() && it2->second.first <= cur_ver)
									k = it2->second.second;
							}
						}
						
						
						if(k != dt.end()) {
							bool for_merge_dir = k->second.data == -2;
							k->second.data = (dotest || !wdat->SET_DIR_DATES) ? k->second.data : 0;
							extractdat.entry = k;
							extractdat.outpath = i->outpath;
							// full path with slashes for now
							size_t level_count_tmp = level_count;
							while(level_count_tmp) {
								delim_pos = (level_count_tmp == level_count) ? i->outpath.length() : (delim_pos - 1);
								for(; delim_pos > 0 && i->outpath[delim_pos-1] != '/'; delim_pos--) {}
								level_count_tmp--;
							}
							
							size_t p_end_int = (str_tmp.length() > 1) ? (str_tmp.length() - 2) : 0;
							size_t p_end_ext = (delim_pos > 1) ? (delim_pos - 2) : 0;
							size_t p_start_int = str_tmp.find_last_of('/', p_end_int);
							size_t p_start_ext = i->outpath.find_last_of('/', p_end_ext);
							
							// we will always have a base output dir, even when extracting all paths from the archive
							// -> error otherwise
							if(p_start_ext == string::npos)
								break;
							
							bool is_vname = false;
							// we need to compare the lowest level dir as the custom string
							// -> conversion is mandatory
							if(all && (wdat->ALL_VERSIONS_DATES || (wdat->ALL_VERSIONS_CDIR && for_merge_dir))
									&& p_start_int == string::npos && str_tmp.length() == (l + 1)) {
								is_vname = true;
								get_customstring(str_tmp, k, wstr_tmp, for_merge_dir);
								str_tmp2.clear();
								// compare w/o appended slash
								wstr2str__(wstr_tmp.data(), wstr_tmp.length() - 1, str_tmp2);
								if(str_tmp2.length() != (p_end_ext - p_start_ext)
										|| str_tmp2.compare(0, str_tmp2.length(), i->outpath, p_start_ext + 1, p_end_ext - p_start_ext))
									break;
							}
							
							if(!is_vname) {
								// an early dropout due to a failed comparison means we don't output a full path
								// -> stop further dir search
								if(p_start_int == string::npos) {
									if(((p_end_int + 1) != (p_end_ext - p_start_ext))
											|| str_tmp.compare(0, p_end_int + 1, i->outpath, p_start_ext + 1, p_end_ext - p_start_ext))
										break;
								}
								else if(((p_end_int - p_start_int) != (p_end_ext - p_start_ext))
										|| str_tmp.compare(p_start_int + 1, p_end_int - p_start_int, i->outpath, p_start_ext + 1, p_end_ext - p_start_ext))
									break;
							}
							
							extractdat.outpath.erase(delim_pos, string::npos);
							extractdat.displayname = i->displayname;
							level_count_tmp = level_count;
							while(level_count_tmp) {
								delim_pos = (level_count_tmp == level_count) ? i->displayname.length() : (delim_pos - 1);
								if(!dotest)
									for(; delim_pos > 0 && i->displayname[delim_pos-1] != L'\\'; delim_pos--) {}
								else
									for(; delim_pos > 0 && i->displayname[delim_pos-1] != L'/'; delim_pos--) {}
								level_count_tmp--;
							}
							extractdat.displayname.erase(delim_pos, string::npos);
							extradir[str_tmp] = extractdat;
							
							
							// check and add all ADS for dirs
							// -> no need for check_ads_support(), since we're only here
							//    if at least one normal file was checked already (before ADS loop in ProcessFile)
							if((dotest || wdat->RESTORE_ADS) && !wdat->ads_map.empty()) {
								// ADS for dirs can't have trailing (back)slash before colon
								if(extractdat.outpath.length() && extractdat.outpath[extractdat.outpath.length() - 1] == '/') {
									extractdat.outpath.erase(extractdat.outpath.length() - 1, string::npos);
									str_tmp.erase(str_tmp.length() - 1, string::npos);
								}
								map<string,DTMap::iterator>::iterator it;
								bool end = false;
								while(!end) {
									it = wdat->ads_map.lower_bound(str_tmp);
									if(it != wdat->ads_map.end() && it->first.length() > str_tmp.length()
											&& !it->first.compare(0, str_tmp.length(), str_tmp)) {
										
										// we can safely add to a std list w/o invalidating the current iterator (p)
										wdat->extractlist.push_back(extractdat);
										wdat->extractlist.back().entry = it->second;
										
										wdat->extractlist.back().outpath.append(it->first, str_tmp.length(), string::npos);
										make_long_path_int(wdat->extractlist.back().outpath);
										
										wdat->ads_map.erase(it);
									}
									else
										end = true;
								}
							}
						}
					}
				}
			}
			
			// all files's data was already set to -1 in list()
			p->second.data = 0;
			p->second.fullpath = &i->outpath;
			p->second.display = &i->displayname;
			
			unsigned lo=0, hi=block.size()-1;  // block indexes for binary search
			for (unsigned i=0; p->second.data>=0 && i<p->second.ptr.size(); ++i) {
				unsigned j=p->second.ptr[i];  // fragment index
				if (j==0 || j>=ht.size() || ht[j].usize<-1) {
					__printf(false, p->first.c_str());
					__printf(false, ": bad frag IDs, skipping...\n");
					p->second.data=-1;  // skip
					continue;
				}
				assert(j>0 && j<ht.size());
				if (lo!=hi || lo>=block.size() || j<block[lo].start
						|| (lo+1<block.size() && j>=block[lo+1].start)) {
					lo=0;  // find block with fragment j by binary search
					hi=block.size()-1;
					while (lo<hi) {
						unsigned mid=(lo+hi+1)/2;
						assert(mid>lo);
						assert(mid<=hi);
						if (j<block[mid].start)
							hi=mid-1;
						else
							(lo=mid);
					}
				}
				assert(lo==hi);
				assert(lo>=0 && lo<block.size());
				assert(j>=block[lo].start);
				assert(lo+1==block.size() || j<block[lo+1].start);
				unsigned c=j-block[lo].start+1;
				if (block[lo].size<c)
					block[lo].size=c;
				if (block[lo].files.size()==0 || block[lo].files.back()!=p)
					block[lo].files.push_back(p);
			}
			++total_files;
			job.total_size+=p->second.size;
		}
	}
	// Decompress archive in parallel
	vector<ThreadID> tid(threads);
    for (auto& handle : tid) {
        handle = ZPAQ_START_THREAD(L"extract", decompressThread, &job);
        if (!handle) {
            InterlockedExchange(&wdat->extraction_error, E_NO_MEMORY);
            break;
        }
    }
    for (auto handle : tid) if (handle) {
        DWORD state;
        do {
            state = WaitForSingleObject(handle, 100);
            if (state == WAIT_TIMEOUT) wdat->show_progress();
        } while (state == WAIT_TIMEOUT);
        if (state == WAIT_FAILED) InterlockedCompareExchange(&wdat->extraction_error, E_BAD_DATA, 0);
        CloseHandle(handle);
    }
    if (wdat->extraction_error) return 1;
    bool finished = false;

	// decompress streaming files
	// *** currently probably never does anything ***
	// as date = 0 will prevent accessing streaming files from the the plug-in,
	// but dedupe against streaming updates in mixed archives might still trigger decompression,
	// see http://encode.ru/threads/456-zpaq-updates?p=47034&viewfull=1#post47034
	//
	// in opposite to official ZPAQ code:
	// we extract streaming files in bg thread, to be able to update the progress dialog
	// additionally: wait until all normal threads finished
	run(tid[0], decompress_stream, &job);
	finished = false;
	while(!finished) {
		DWORD state = WaitForSingleObject(tid[0], 100);
        if (state == WAIT_FAILED) { CloseHandle(tid[0]); return 1; }
        finished = state == WAIT_OBJECT_0;
		// refresh dialog every ~0.1 seconds
		wdat->show_progress();
	}
	CloseHandle(tid[0]);
	
	
	
	// Create empty directories and set directory dates and attributes
	// -> not if user canceled extraction or test mode!
	if(!wdat->gs_cancel() && !dotest && wdat->SET_DIR_DATES) {
		for(map<string, EXTRACTdat>::reverse_iterator i = extradir.rbegin(); i != extradir.rend(); ++i) {
			DTMap::iterator p = i->second.entry;
			p->second.fullpath = &i->second.outpath;
			p->second.display = &i->second.displayname;
			
			if(p->first[p->first.size()-1] == '/') {
				makepath(*p->second.fullpath, p->second.date, p->second.attr);
			}
		}
	}
	
	// Report failed extractions
	unsigned extracted=0, errors=0;
	if(!wdat->gs_cancel()) {
		for (DTMap::iterator q=dt.begin(); q!=dt.end(); ++q) {
			string fn=q->first;
			if (q->second.data>=0 && q->second.date && fn!="" && fn[fn.size()-1]!='/') {
				++extracted;
				if (q->second.ptr.size()!=unsigned(q->second.data)) {
					if (++errors==1)
						__printf(false, "\nFailed (extracted/total fragments, file):\n");
					__printf(false, "%u/%u ", int(q->second.data), int(q->second.ptr.size()));
					__printf(false, "%s\n", fn.c_str());
				}
			}
		}
	}
	
	
	
	// reverse the temp copy of block entries when extracting files as requested (TC temp extraction)
	// and also reset all files's data to -1
	if(!dotest && wdat->is_tmp_extract > 0) {
		block = block_bak;
		// reset all entries to "do not extract"
		for(std::list<EXTRACTdat>::iterator i = wdat->extractlist.begin(); i != wdat->extractlist.end() && block.size()>0; ++i) {
			DTMap::iterator p = i->entry;
			p->second.data = -1;
		}
		wdat->extractlist.clear();
	}
	
	
	
	
	return errors>0;
}





///////////////////////////////////////////////////////////////////////
/////////////////////////////// list //////////////////////////////////
///////////////////////////////////////////////////////////////////////

// Return p<q for sorting files by decreasing size, then fragment ID list
bool compareFragmentList(DTMap::const_iterator p, DTMap::const_iterator q) {
	if (p->second.size!=q->second.size)
		return p->second.size>q->second.size;
	if (p->second.ptr<q->second.ptr)
		return true;
	if (q->second.ptr<p->second.ptr)
		return false;
	if (p->second.data!=q->second.data)
		return p->second.data<q->second.data;
	return p->first<q->first;
}

// Return p<q for sort by name and comparison result
bool compareName(DTMap::const_iterator p, DTMap::const_iterator q) {
	if (p->first!=q->first)
		return p->first<q->first;
	return p->second.data<q->second.data;
}

// List contents
int Jidac::list(tHeaderDataExW* thw) {
	
	const size_t l = VERSION_DIGITS;
	
	if(!thw) {
		// Read archive into dt, which may be "" for empty.
		if (archive!="")
			wdat->csize=read_archive();
		
		if(!wdat->csize)
			return -1;
		
		
		
		string s;
		std::set<string> dirset_all;
		std::set<string> dirset_nonempty;
		map<string,DTMap::iterator> versioning_map;
		map<string,DTMap::iterator> dirstamp_range_tmp;
		
		// collect all entries to show in the "merged versioning dir"
		if(all && wdat->ALL_VERSIONS_CDIR) {
			// assuming binary ASCII sort due to map, i.e. first version comes first
			// (00000001/..., 00000002/..., ...)
			DTMap::iterator p = dt.begin();
			for(; p != dt.end(); ++p) {
				// search only part after slash
				// (00000001/[part])
				if(p->first.length() > (l + 1) && p->first[l] == '/') {
					s.assign(p->first, l + 1, string::npos);
					map<string,DTMap::iterator>::iterator it = versioning_map.find(s);
					if(it == versioning_map.end() && p->second.date)
						versioning_map[s] = p;
					else {
						if(!p->second.date) {
							if(!wdat->ALL_VERSIONS_CDIR_DELETED)
								versioning_map.erase(it);
						}
						else
							versioning_map[s] = p;
					}
				}
			}
			// include latest version dir to later show as dir timestamp for the "merged versioning dir"
			if(p != dt.begin() && --p != dt.begin() && p != dt.end()) {
				s.assign(p->first, 0, l + 1);
				DTMap::iterator q = dt.find(s);
				if(q != dt.end()) {
					q->second.data = -2; 
					versioning_map[s] = q;
				}
			}
		}
		
		
		
		// Compute directory sizes as the sum of their contents
		DTMap* dp[1]={&dt};
		for (int i=0; i<1; ++i) {
			for (DTMap::iterator p=dp[i]->begin(); p!=dp[i]->end(); ++p) {
				// collect ADS entries
				if(is_ads(p->second.attr, p->first)) {
					wdat->ads_map[p->first] = p;
					
					if(all) {
						size_t vst = static_cast<size_t>(strtoul(p->first.c_str(), NULL, 10));
						wdat->ads_count[vst]++;
					}
				}
				
				
				
				// check dir entries and build the dirstamp_range map, to know which versions are
				// covered by a specific dir entry (to set the dir timestamps when extracting)
				if(all && p->first.length() > (l + 1) && p->first[l] == '/' && p->first[p->first.length() - 1] == '/') {
					s.assign(p->first, l + 1, string::npos);
					// assuming binary ASCII sort due to map, i.e. first version comes first
					map<string,DTMap::iterator>::iterator it = dirstamp_range_tmp.find(s);
					// new entry
					if(it == dirstamp_range_tmp.end()) {
						if(p->second.date)
							dirstamp_range_tmp[s] = p;
					}
					else {
						// existing but new date entry (either new timestamp or deleted)
						// -> save older entry to final map
						unsigned long vl = strtoul(p->first.c_str(), NULL, 10);
						dirstamp_map::iterator it2 = wdat->dirstamp_range.find(s);
						if(it2 == wdat->dirstamp_range.end()) {
							dirstamp_map_intern& mt = wdat->dirstamp_range[s] = dirstamp_map_intern();
							// cannot happen with a valid former entry (no double dir entry in a version can exist)
							// unsigned long vl_end = vl - ((vl > 1) ? 1 : 0);
							mt[vl - 1] = std::make_pair(strtoul(it->second->first.c_str(), NULL, 10), it->second);
						}
						else
							it2->second[vl - 1] = std::make_pair(strtoul(it->second->first.c_str(), NULL, 10), it->second);
						if(p->second.date)
							dirstamp_range_tmp[s] = p;
						else
							dirstamp_range_tmp.erase(it);
					}
				}
				
				
				// check current entry for meaning to be in the merged versioning dir
				if(all && wdat->ALL_VERSIONS_CDIR && p->first.length() > (l + 1) && p->first[l] == '/') {
					s.assign(p->first, l + 1, string::npos);
					map<string,DTMap::iterator>::iterator it = versioning_map.find(s);
					if(it != versioning_map.end() && it->second == p)
						// special mark to recognize files for the later merged versioning dir
						p->second.data = -2; 
					else 
						p->second.data = -1;
				}
				// include the latest version dir, which might added above due to ALL_VERSIONS_CDIR
				else if(p->second.data != -2)
					p->second.data = -1; // mark all files as skipped for extraction
				
				
				// original "Compute directory sizes as the sum of their contents" code
				// -> not sure why it actually works, as it accesses behind the last string position
				// (it should probably use "p->first[len - 1]" instead)
				int len=p->first.size();
				if (len>0 && p->first[len]!='/') {
					for (int j=0; j<len; ++j) {
						if (p->first[j]=='/') {
							DTMap::iterator q=dp[i]->find(p->first.substr(0, j+1));
							if (q!=dp[i]->end())
								q->second.size+=p->second.size;
						}
					}
				}
				
				// check and assign all "version dirs" to a set;
				// to the first set if they contain files
				if(all && p->first.length() >= (l + 1) && p->first[l] == '/' && p->second.date) {
					s.assign(p->first, 0, l + 1);
					if(dt.find(s) != dt.end()) {
						// don't consider files for the later merged versioning dir
						// (the ALL_VERSIONS_CDIR option)
						if(p->first[p->first.length() - 1] != '/' && p->second.data != -2)
							dirset_nonempty.insert(s);
						else
							dirset_all.insert(s);
					}
				}
			}
		}
		
		
		if(all) {
			// "negate" the non-empty dir set to get empty "version dirs" only
			for(std::set<string>::iterator it_a = dirset_all.begin(); it_a != dirset_all.end(); ++it_a) {
				if(dirset_nonempty.find(*it_a) == dirset_nonempty.end())
					wdat->emptydir.insert(*it_a);
			}
			
			// treat remaining (open) dir entries to complete the dirstamp_range map
			for(map<string,DTMap::iterator>::iterator it = dirstamp_range_tmp.begin(); it != dirstamp_range_tmp.end(); ++it) {
				unsigned long vl = static_cast<unsigned long>(ver.size() - 1);
				dirstamp_map::iterator it2 = wdat->dirstamp_range.find(it->first);
				if(it2 == wdat->dirstamp_range.end()) {
					dirstamp_map_intern& mt = wdat->dirstamp_range[it->first] = dirstamp_map_intern();
					mt[vl] = std::make_pair(strtoul(it->second->first.c_str(), NULL, 10), it->second);
				}
				else
					it2->second[vl] = std::make_pair(strtoul(it->second->first.c_str(), NULL, 10), it->second);
			}
			
		}
		
		
		wdat->last_entry = dt.begin();
		wdat->index = wdat->last_entry;
		
		return 0;
	}
	
	DTMap::iterator p = wdat->index;
	
	
	
	// no more files to list
	if(p == dt.end())
		return list_until_dummy(thw);
	
	
	
	// files without dt.date are not in the current archive state
	// -> only accessible through -all option
	// also skip possible ads streams
	// also skip empty version dirs, if skipping is enabled
	while(p != dt.end() && (!p->second.date || is_ads(p->second.attr, p->first)
			|| (all && wdat->MASK_EMPTY && p->first.length() >= (l + 1) && p->first[l] == '/'
			&& wdat->emptydir.find(p->first.substr(0, l + 1)) != wdat->emptydir.end()
			&& p->second.data != -2)))
		++p;
	
	
	
	if(p == dt.end())
		return list_until_dummy(thw);
	
	// set date
	thw->FileTime = get_dos_time(p->second.date);
	
	size_t offset = 0;
	
	if(!all && wdat->MASK_LETTERS) {
		// treat possible drive letters or unc path
		char f_c = p->first[0];
		if(p->first.length() > 3 && p->first[1] == ':' && p->first[2] == '/'
				&& ((f_c >= 0x61 && f_c <= 0x7a) || (f_c >= 0x41 && f_c <= 0x5a)))
			offset = 3;
		else if((p->first.length() > 1) && (f_c == '/') && (p->first[1] == '/')) {
			size_t t = p->first.find('/', 2);
			if(t != string::npos)
				offset = t + ((p->first.length() > t) ? (1) : (-(int)t));
		}
	}
	
	// workaround for archive entries containing relative paths and starting with a current directory period, e.g.
	// "./dir1/file..."
	// -> TC doesn't seem to have a problem with c.d. periods when being "mid path", that's why
	//    listing all archive versions will mask the problem (prefixed dir)
	if(!all && p->first.length() > offset + 2 && p->first[offset] == '.' && p->first[offset + 1] == '/')
		offset += 2;
	
	
	bool date_str_failed = false;
	bool do_dir_rename = all && (wdat->ALL_VERSIONS_DATES || (wdat->ALL_VERSIONS_CDIR && p->second.data == -2));
	if(do_dir_rename) {
		// no need to create new wstring
		std::wstring& ws = wdat->last_wstring;
		DTMap::iterator it;
		if(p->first.length() <= l
				|| p->first[l] != '/'
				|| (it = dt.find(p->first.substr(0, l + 1))) == dt.end()
				|| it->second.date <= 0)
			date_str_failed = true;
		else {
			// report date-string instead of version digit, if possible
			// Note: ZPAQ always increments the date to the "next second",
			// in case of doing more than one add operation per second,
			// like per batch file etc., meaning it might create "future timestamps"
			// in such case (as one second is the base time resolution)
			// -> no need to worry about multiple versions merged in the same date folder
			get_customstring(p->first, it, ws, p->second.data == -2);
			// name buffer not long enough (incl. term null)
			if(ws.length() >= (sizeof(thw->FileName) / sizeof(wchar_t)))
				return -1;
			wtow_buf(ws.c_str(), thw->FileName);
		}
	}
	if(!do_dir_rename || date_str_failed) {
		// worst case U8 -> U16: 1 byte -> 2 bytes (1 wchar),
		// 2 bytes -> 2 bytes (1 wchar), 3 bytes -> 2 bytes (1 wchar), 4 bytes -> 4 bytes (2 wchars)
		if(!utow_buf(p->first.c_str() + offset, thw->FileName, (sizeof(thw->FileName) / sizeof(wchar_t))))
			return -1;
	}
	
	/*size_t sb = wcslen(thw->FileName);
	// maybe remove dir's trailing backslash for TC (dirs are identified by attributes)
	if(sb && thw->FileName[sb - 1] == L'\\')
		thw->FileName[sb - 1] = 0;*/
	
	
	// fill a map to check later for optional single version extraction (ask user)
	// -> cancel if already more than one version was requested for extraction
	// -> don't use dirs, as TC doesn't request them from an archive anyway
	// -> not for archives with only one version (the normal archive view would show such state anyway)
	if(all && FULL_STATE_EXTRACT && ver.size() > 2 && !dotest && wdat->full_version_set.size() < 2
			&& p->first[p->first.length() - 1] != '/') {
		wchar_t* wp = wcschr(thw->FileName, L'\\');
		std::wstring& ws = wdat->last_wstring;
		if(wp) {
			ws.assign(thw->FileName, wp - thw->FileName);
			// stl containers always value-initialize their elements
			// (zero-initialization when no explicit default constructor)
			wdat->full_version_map[ws] += 1;
			wdat->full_version_last = strtoul(p->first.c_str(), NULL, 10);
		}
	}
	
	
	
	
	
	
	// remember last (wide) name reported to TC for later display in tProcessDataProc(),
	// since in ProcessFile() we have no distinction between target path and internal name
	// and would othwerwise need to create that wide string again, with all above checks
	wdat->last_wstring = thw->FileName;
	
	
	
	
	
	
	
	
	thw->PackSize = 0;
	thw->PackSizeHigh = 0;
	thw->UnpSize = 0;
	thw->UnpSizeHigh = 0;
	// size is signed for identifying unknown size by -1
	// -> explicit check, since bit shift or cast might give wrong results otherwise
	if(p->second.size > 0) {
		thw->UnpSize = static_cast<unsigned int>(static_cast<uint64_t>(p->second.size) & 0xFFFFFFFF);
		thw->UnpSizeHigh = static_cast<unsigned int>(static_cast<uint64_t>(p->second.size) >> 32);
	}
	
	
	
	thw->FileAttr = 0;
	if((p->second.attr & 255) == 'w') {
		int64_t attr = p->second.attr >> 8;
		thw->FileAttr = ((attr & FILE_ATTRIBUTE_ARCHIVE) ? 0x20 : 0)
			| ((attr & FILE_ATTRIBUTE_HIDDEN) ? 0x2 : 0)
			| ((attr & FILE_ATTRIBUTE_READONLY) ? 0x1 : 0)
			| ((attr & FILE_ATTRIBUTE_SYSTEM) ? 0x4 : 0)
			| ((p->first.length() && p->first[p->first.length() - 1] == '/') ? 0x10 : 0);
	}
	// none or unix attributes -> set at least the dir attribute
	else if(p->first.length() && p->first[p->first.length() - 1] == '/')
		thw->FileAttr = 0x10;
	
	memset(thw->Reserved, 0, sizeof(thw->Reserved));
	
	// remember last iterator
	wdat->last_entry = p;
	
	wdat->index = p;
	++wdat->index;
	
	return 0;
}





















void Jidac::__pw(string* pw, bool cached = false, string* hash = NULL, bool after_write = false) {
	if(!pw)
		return;
	// ***************caching***************
	if(after_write) {
		if(REMEMBER_PW && hash && password) {
			pw->assign(password_string, sizeof(password_string));
			cache_access(*hash, *pwcache, *pw, false);
		}
	}
	// ***************caching end***********
	else {
		if(cached) {
			memcpy(password_string, pw->data(), sizeof(password_string));
			password = password_string;
		}
		else {
			if(_read_password(password_string, const_cast<char*>(pw->c_str())))
				password = password_string;
			else
				password = NULL;
			// ***************caching***************
			if(REMEMBER_PW && hash && password) {
				for(size_t i = 0; i < pw->length(); i++)
					(*pw)[i] = 0;
				pw->assign(password_string, sizeof(password_string));
				cache_access(*hash, *pwcache, *pw, false);
			}
			// ***************caching end***********
		}
	}
	for(size_t i = 0; i < pw->length(); i++)
		(*pw)[i] = 0;
}


int Jidac::__add(const char* _archive, const char* _method, const string& until) {
	command = "-add";
	force = wdat->force_compare;
	nodelete = wdat->keep_unselected;
	all = 0; // important!
	method = _method;
	threads = wdat->thread_count;
	archive = _archive;
	error_string.clear();
	
	// append ".zpaq" to archive if no extension
	const char* slash=strrchr(_archive, '/');
	const char* dot=strrchr(slash ? slash : _archive, '.');
	if (!dot && archive!="")
		archive+=".zpaq";
	
	// Set threads
	if (threads<1)
		threads=numberOfProcessors();
	
	// Get date
	time_t now=time(NULL);
	tm* t=gmtime(&now);
	date=(t->tm_year+1900)*10000000000LL+(t->tm_mon+1)*100000000LL
		+t->tm_mday*1000000+t->tm_hour*10000+t->tm_min*100+t->tm_sec;
	
	
	if(until.length())
		version = strtol(until.data(), NULL, 10);
	
	if(wdat->packlist.size()) {
		//return add();
		return add_bg();
	}
	return 0;
}


int Jidac::__list(const char* _archive, tHeaderDataExW* thw) {
	if(!thw) {
		command = "-list";
		// prevent listing all versions when extracting a full single version file tree (asked user)
		// -> is already an recursive/own wcx interface call
		all = (!wdat->self_call_until && wdat->all_versions) ? VERSION_DIGITS : 0;
		threads = wdat->thread_count;
		archive = _archive;
		error_string.clear();
		
		// append ".zpaq" to archive if no extension
		const char* slash=strrchr(_archive, '/');
		const char* dot=strrchr(slash ? slash : _archive, '.');
		if (!dot && archive!="")
			archive+=".zpaq";
		
		// Set threads
		if (threads<1)
			threads=numberOfProcessors();
		
		// we want to show "dummy" entries for the -until option
		// -> collect the real amount of versions/updates in the archive first
		if(all && CUSTOM_UNTIL_LISTING) {
			// temp object copy for reading/parsing the archive
			Jidac jidac(*this);
			int tmp = 0;
			jidac.read_archive(&tmp, _archive);
			wdat->until_dummy_count_max = jidac.ver.size() - 1;
			
			const size_t l = VERSION_DIGITS;
			std::wstring ws;
			DTMap::iterator p = jidac.dt.begin();
			for(;p != jidac.dt.end(); ++p) {
				if(p->second.date && p->first.length() == (l + 1) && p->first[l] == '/') {
					if(wdat->ALL_VERSIONS_DATES)
						jidac.get_customstring(p->first, p, ws);
					else
						str2wstr__(p->first.data(), p->first.length(), ws);
					// remove backslash, as we want to deal with the pure name in a custom named subdir later on
					ws.erase(ws.end() - 1);
					wdat->until_dummy_map[ws] = p->second.date;
					ws.clear();
				}
			}
			
			// ***************caching***************
			// retrieve state of -until option for this archive
			string hash;
			//std::wstring ws;
			string v;
			// honor ZPAQ "non-standard" UTF-8 encoding for internal file paths
			str2wstr__(archive.data(), archive.length(), ws);
			if(hash_file_attrib(ws, hash)) {
				if(cache_access(hash, *untilcache, v, true) && v.length() == sizeof(size_t))
					version = *reinterpret_cast<const size_t*>(v.data());
			}
			// ***************caching end***********
		}
		if(wdat->self_call_until)
			version = wdat->self_call_until;
	}
	return list(thw);
}


bool Jidac::__list_vcompare(const char* _archive, const std::wstring& SubPath, std::string& v_found) {
	command = "-list";
	all = VERSION_DIGITS; // always open archive with it !!
	threads = wdat->thread_count;
	archive = _archive;
	error_string.clear();
	
	// append ".zpaq" to archive if no extension
	const char* slash=strrchr(_archive, '/');
	const char* dot=strrchr(slash ? slash : _archive, '.');
	if (!dot && archive!="")
		archive+=".zpaq";
	
	// Set threads
	if (threads<1)
		threads=numberOfProcessors();
	
	const size_t l = VERSION_DIGITS;
	
	if (archive!="")
		wdat->csize=read_archive();
	
	if(!wdat->csize)
		return false;
	
	std::wstring ws;
	string str;
	string SubPath8;
	wstr2str__(SubPath.data(), SubPath.length(), SubPath8);
	DTMap::iterator p = dt.begin();
	for(;p != dt.end(); ++p) {
		if(p->second.date && p->first.length() == (l + 1) && p->first[l] == '/') {
			get_customstring(p->first, p, ws);
			unsigned long vl = strtoul(p->first.c_str(), NULL, 10);
			str = p->first.substr(0, l);
			ws.erase(ws.end() - 1);
			if(!ws.compare(SubPath) || !str.compare(SubPath8)) {
				// don't use a rollback if it would be the latest version anyway
				if(vl+1 < ver.size()) {
					v_found = str;
					return true;
				}
			}
		}
	}
	return false;
}


int Jidac::__extract(bool _dotest) {
	// Get date
	time_t now=time(NULL);
	tm* t=gmtime(&now);
	date=(t->tm_year+1900)*10000000000LL+(t->tm_mon+1)*100000000LL
		+t->tm_mday*1000000+t->tm_hour*10000+t->tm_min*100+t->tm_sec;
	
	// not sure if caller threads are always the same
	dotest = _dotest;
	command = "-extract";
	error_string.clear();
	return extract();
}

































// set translation text for Dialog elements
void translate_dialog(HWND hDlg, bool pwdialog) {
	SendDlgItemMessage(hDlg, IDOK, WM_SETTEXT, 0, (LPARAM)(*languagemap)[10].first.c_str());
	SendDlgItemMessage(hDlg, IDCANCEL, WM_SETTEXT, 0, (LPARAM)(*languagemap)[20].first.c_str());
	if(pwdialog) {
		SetDlgItemText(hDlg, STATIC_pw1, (*languagemap)[115].first.c_str());
		SetDlgItemText(hDlg, STATIC_pw2, (*languagemap)[116].first.c_str());
		SetDlgItemText(hDlg, STATIC_pwencoding, (*languagemap)[120].first.c_str());
		SendDlgItemMessage(hDlg, RADIO_pwu8, WM_SETTEXT, 0, (LPARAM)(*languagemap)[121].first.c_str());
		SendDlgItemMessage(hDlg, RADIO_pwansi, WM_SETTEXT, 0, (LPARAM)(*languagemap)[122].first.c_str());
		SendDlgItemMessage(hDlg, RADIO_pwoem, WM_SETTEXT, 0, (LPARAM)(*languagemap)[123].first.c_str());
		return;
	}
	SendDlgItemMessage(hDlg, CHECK_blockdefault, WM_SETTEXT, 0, (LPARAM)(*languagemap)[207].first.c_str());
	SendDlgItemMessage(hDlg, CHECK_forceadd, WM_SETTEXT, 0, (LPARAM)(*languagemap)[202].first.c_str());
	SendDlgItemMessage(hDlg, CHECK_keepdeleted, WM_SETTEXT, 0, (LPARAM)(*languagemap)[205].first.c_str());
	SendDlgItemMessage(hDlg, CHECK_storefullpath, WM_SETTEXT, 0, (LPARAM)(*languagemap)[208].first.c_str());
	SendDlgItemMessage(hDlg, CHECK_storeletters, WM_SETTEXT, 0, (LPARAM)(*languagemap)[203].first.c_str());
	SendDlgItemMessage(hDlg, CHECK_storeads, WM_SETTEXT, 0, (LPARAM)(*languagemap)[204].first.c_str());
	SendDlgItemMessage(hDlg, CHECK_allversions, WM_SETTEXT, 0, (LPARAM)(*languagemap)[211].first.c_str());
	SendDlgItemMessage(hDlg, CHECK_versionsasdate, WM_SETTEXT, 0, (LPARAM)(*languagemap)[212].first.c_str());
	SendDlgItemMessage(hDlg, CHECK_defaultviewdir, WM_SETTEXT, 0, (LPARAM)(*languagemap)[217].first.c_str());
	SendDlgItemMessage(hDlg, CHECK_defaultviewdeleted, WM_SETTEXT, 0, (LPARAM)(*languagemap)[218].first.c_str());
	SendDlgItemMessage(hDlg, CHECK_skipempty, WM_SETTEXT, 0, (LPARAM)(*languagemap)[216].first.c_str());
	SendDlgItemMessage(hDlg, CHECK_skipletters, WM_SETTEXT, 0, (LPARAM)(*languagemap)[213].first.c_str());
	SendDlgItemMessage(hDlg, CHECK_customuntil, WM_SETTEXT, 0, (LPARAM)(*languagemap)[219].first.c_str());
	SendDlgItemMessage(hDlg, CHECK_fullstateextract, WM_SETTEXT, 0, (LPARAM)(*languagemap)[270].first.c_str());
	SendDlgItemMessage(hDlg, CHECK_dirdates, WM_SETTEXT, 0, (LPARAM)(*languagemap)[214].first.c_str());
	SendDlgItemMessage(hDlg, CHECK_extractads, WM_SETTEXT, 0, (LPARAM)(*languagemap)[215].first.c_str());
	SendDlgItemMessage(hDlg, CHECK_textsearch, WM_SETTEXT, 0, (LPARAM)(*languagemap)[271].first.c_str());
	SendDlgItemMessage(hDlg, CHECK_warnmemory, WM_SETTEXT, 0, (LPARAM)(*languagemap)[231].first.c_str());
	SendDlgItemMessage(hDlg, CHECK_warnbgops, WM_SETTEXT, 0, (LPARAM)(*languagemap)[234].first.c_str());
	SendDlgItemMessage(hDlg, CHECK_rememberpw, WM_SETTEXT, 0, (LPARAM)(*languagemap)[232].first.c_str());
	SendDlgItemMessage(hDlg, CHECK_rollbacksupport, WM_SETTEXT, 0, (LPARAM)(*languagemap)[233].first.c_str());
	SendDlgItemMessage(hDlg, CHECK_packdiscard, WM_SETTEXT, 0, (LPARAM)(*languagemap)[235].first.c_str());
	SendDlgItemMessage(hDlg, CHECK_blockstats, WM_SETTEXT, 0, (LPARAM)(*languagemap)[236].first.c_str());
	SetDlgItemText(hDlg, STATIC_pack_box, (*languagemap)[200].first.c_str());
	SetDlgItemText(hDlg, STATIC_clevel, (*languagemap)[201].first.c_str());
	SetDlgItemText(hDlg, STATIC_blocksize, (*languagemap)[206].first.c_str());
	SetDlgItemText(hDlg, STATIC_threads_box, (*languagemap)[220].first.c_str());
	SetDlgItemText(hDlg, STATIC_cputext, (*languagemap)[310].first.c_str());
	SetDlgItemText(hDlg, STATIC_listoptions_box, (*languagemap)[260].first.c_str());
	SetDlgItemText(hDlg, STATIC_unpack_box, (*languagemap)[261].first.c_str());
	SetDlgItemText(hDlg, STATIC_misc_box, (*languagemap)[230].first.c_str());
	SetDlgItemText(hDlg, STATIC_mp_box, (*languagemap)[340].first.c_str());
	SetDlgItemText(hDlg, STATIC_mptext, (*languagemap)[341].first.c_str());
	SetDlgItemText(hDlg, STATIC_lang_box, (*languagemap)[320].first.c_str());
	
	SetDlgItemText(hDlg, STATIC_pwinfo, ((*languagemap)[250].first + L"\r\n" + (*languagemap)[251].first).c_str());
}


bool mem_msg(HWND hDlg, char& mem_status1, char& mem_status2) {
	if(mem_status1 == 2 || mem_status2 == 2) {
		std::wstring ws = (*languagemap)[1110].first + L"\n" + (*languagemap)[1111].first;
		return (MessageBox(hDlg ? hDlg : NULL, ws.c_str(), L"ZPAQ", MB_YESNOCANCEL|MB_ICONWARNING|MB_DEFBUTTON2) == IDYES);
	}
	else
		return true;
}


void memcheck(HWND hDlg, char& mem_status1, char& mem_status2) {
	const int max_decompress_per_thread = clevel_mem[COMPRESSION_LEVELS - 1];
	
	MEMORYSTATUSEX mex = {};
	mex.dwLength = sizeof(mex);
	GlobalMemoryStatusEx(&mex);
	const int sys_mem = static_cast<int>(mex.ullTotalPhys / 1024 / 1024);
	
	int rv;
	if(hDlg)
		rv = static_cast<int>(SendDlgItemMessage(hDlg, COMBO_clevel, CB_GETCURSEL , 0, 0));
	int clevel = hDlg ? rv : U_CLEVEL;
	if(hDlg)
		rv = static_cast<int>(SendDlgItemMessage(hDlg, COMBO_threads, CB_GETCURSEL , 0, 0));
	int threads = hDlg ? (rv + 1) : U_THREADS;
	if(hDlg)
		rv = static_cast<int>(SendDlgItemMessage(hDlg, COMBO_block, CB_GETCURSEL , 0, 0));
	int block_additional = hDlg ? rv : U_BLOCKSIZE;
	// for block sizes < default, only calculate a lower mem usage for method 0/1, as for the higher methods
	// the current simple multiplication estimation is just too inaccurate
	// -> just show the same number as for default block size for method > 1
	if(block_additional != BLOCK_SIZE_DEFAULT && (clevel < 2 || (BLOCK_SIZE_OVR && block_additional > BLOCK_SIZE_MAX))/*&& block_additional > 4*/) {
		int j = 1;
		for(int k = 0; k < block_additional; k++)
			j *= 2;
		// 16 MiB is default for level 0/1, 64 for level 2 and above
		// -> use difference to current block size
		j -= (clevel < 2) ? 16 : 64;
		// memory requirement is up to 8 times blocksize per thread for levels up to 4
		// and 16 for level 5
		j *= (clevel < 5) ? 8 : 16;
		block_additional = j;
		if(!clevel) // rough adjustment for level 0 to prevent negative values
			block_additional /= 2;
	}
	else
		block_additional = 0;
	
	int cmem = (clevel_mem[clevel] + block_additional) * threads;
	int dmem = max_decompress_per_thread * threads;
	
	int m[2] = { cmem, dmem };
	char* c[2] = { &mem_status1, &mem_status2 };
	
	for(int i = 0; i < 2; i++) {
		// > 75 percent physical mem ? -> "warning" color w/o further check
		bool phys_exceed = m[i] > ((sys_mem >> 1) + (sys_mem >> 2));
		if(m[i] < 900 && !phys_exceed)
			*(c[i]) = 0; // "no warning"
		#if !defined _M_X64 && !defined __amd64__
			// roughly two third of 2 GiB until "warning" color
			// -> TC will likely crash when working set exceeds ~1200-1400 MiB,
			//    or we'd get/catch alloc exceptions
			//    (depends on process memory fragmentation)
			else if(m[i] >= 900 && m[i] <= 1300 && !phys_exceed)
				*(c[i]) = 1; // "pre warning"
		#else
			else if(m[i] >= 900 && !phys_exceed)
				*(c[i]) = 1;
		#endif
		else
			*(c[i]) = 2; // "warning"
	}
	if(hDlg) {
		std::wstringstream wss;
		wss << cmem << L"+ " << (*languagemap)[300].first;
		SetDlgItemText(hDlg, STATIC_memstatus1, wss.str().c_str());
		wss.str(std::wstring());
		wss << (*languagemap)[301].first << L" " << dmem << L" " << (*languagemap)[302].first;
		SetDlgItemText(hDlg, STATIC_memstatus2, wss.str().c_str());
	}
}


// registers each control with a tooltip control
BOOL CALLBACK EnumChildProc(HWND hwndCtrl, LPARAM lParam) {
	TOOLINFO ti = {};
	wchar_t tmp_w[1024] = {};
	GetClassName(hwndCtrl, tmp_w, sizeof(tmp_w) / sizeof(tmp_w[0]));
	// skipping edit class name will prevent that the editable part (edit control)
	// in combo boxes receive tooltip from upper-most element;
	// possibly skip static controls (texts/labels) if not needed
	if(wcscmp(tmp_w, L"Edit") /*&& lstrcmp(tmp_w, L"Static")*/) {
		ti.cbSize = sizeof(ti);
		ti.uFlags = TTF_IDISHWND;
		ti.hwnd = g_hwndDlg;
		ti.uId = (UINT_PTR)hwndCtrl;
		ti.hinst = 0;
		// TTN_NEEDTEXT in on_ttnotify() will work due to LPSTR_TEXTCALLBACK
		ti.lpszText = LPSTR_TEXTCALLBACK;
		SendMessage(g_hwndTt, TTM_ADDTOOL, 0, (LPARAM)&ti);
	}
	return TRUE;
}


// monitor WM_MOUSEMOVE intended for a control in the dialog
LRESULT CALLBACK tthook_monitor(int nCode, WPARAM wParam, LPARAM lParam) {
	MSG* orgmsg = (MSG*)lParam;
	if(nCode < 0 || !(IsChild(g_hwndDlg, orgmsg->hwnd)))
		return (CallNextHookEx(g_hHook, nCode, wParam, lParam));
	switch(orgmsg->message) {
		case WM_MOUSEMOVE:
			if(g_hwndTt) {
				MSG msg;
				msg.lParam = orgmsg->lParam;
				msg.wParam = orgmsg->wParam;
				msg.message = orgmsg->message;
				msg.hwnd = orgmsg->hwnd;
				SendMessage(g_hwndTt, TTM_RELAYEVENT, 0, (LPARAM)(LPMSG)&msg);
			}
			break;
	}
	return (CallNextHookEx(g_hHook, nCode, wParam, lParam)); 
}


// create tooltip layer and monitor the message stream with a hook (for WM_MOUSEMOVE)
bool create_tt() {
	// no superfluous blend (in & out) for tooltip
	g_hwndTt = CreateWindowEx(0, TOOLTIPS_CLASS, NULL, TTS_NOFADE | TTS_NOANIMATE | TTS_NOPREFIX, CW_USEDEFAULT,
			CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, g_hwndDlg, NULL, g_hinst, NULL);
	if(!g_hwndTt)
		return false;
	// tt appears after 0.75 sec., stays on for 30
	SendMessage(g_hwndTt, TTM_SETDELAYTIME, (WPARAM)TTDT_AUTOPOP, (LPARAM)30000);
	SendMessage(g_hwndTt, TTM_SETDELAYTIME, (WPARAM)TTDT_INITIAL, (LPARAM)750);
	SendMessage(g_hwndTt, TTM_SETDELAYTIME, (WPARAM)TTDT_RESHOW, (LPARAM)60);
	// needs to be sent to allow manual line breaks in strings -> use high value not reached IRL
	SendMessage(g_hwndTt, TTM_SETMAXTIPWIDTH, (WPARAM)0, (LPARAM)4096);
	
	if(!EnumChildWindows(g_hwndDlg, EnumChildProc, 0)) {
		DestroyWindow(g_hwndTt);
		return false;
	}
	g_hHook = SetWindowsHookEx(WH_GETMESSAGE, tthook_monitor, NULL, GetCurrentThreadId());
	if(!g_hHook) {
		DestroyWindow(g_hwndTt);
		return false;
	}
	return true;
}


// sets a text to each tooltip, called by dialog box procedure for WM_NOTIFY
void on_ttnotify(LPARAM lParam) {
	LPTOOLTIPTEXT ttt;
	int cid;
	// text not already given?
	if((((LPNMHDR)lParam)->code) == TTN_NEEDTEXT) {
		cid = GetDlgCtrlID((HWND)((LPNMHDR)lParam)->idFrom);
		ttt = (LPTOOLTIPTEXT)lParam;
		switch(cid) {
			case STATIC_memstatus1:
			case STATIC_memstatus2:
				ttt->lpszText = const_cast<wchar_t*>((*languagemap)[5000].first.data());
				break;
			case COMBO_clevel: {
                static std::wstring methods;
                methods = (*languagemap)[5001].first;
                if (SendDlgItemMessageW(g_hwndDlg, COMBO_engine, CB_GETCURSEL, 0, 0) == 1)
                    methods += L"\r\n" + (*languagemap)[5016].first;
                ttt->lpszText = const_cast<wchar_t*>(methods.c_str());
                break;
            }
			case COMBO_block:
				ttt->lpszText = const_cast<wchar_t*>((*languagemap)[5002].first.data());
				break;
			case CHECK_forceadd:
				ttt->lpszText = const_cast<wchar_t*>((*languagemap)[5003].first.data());
				break;
			case CHECK_keepdeleted:
				ttt->lpszText = const_cast<wchar_t*>((*languagemap)[5004].first.data());
				break;
			case CHECK_allversions:
				ttt->lpszText = const_cast<wchar_t*>((*languagemap)[5005].first.data());
				break;
			case CHECK_versionsasdate:
				ttt->lpszText = const_cast<wchar_t*>((*languagemap)[5006].first.data());
				break;
			case CHECK_defaultviewdir:
				ttt->lpszText = const_cast<wchar_t*>((*languagemap)[5007].first.data());
				break;
			case CHECK_rollbacksupport:
				ttt->lpszText = const_cast<wchar_t*>((*languagemap)[5008].first.data());
				break;
			case CHECK_packdiscard:
				ttt->lpszText = const_cast<wchar_t*>((*languagemap)[5009].first.data());
				break;
			case CHECK_storefullpath:
				ttt->lpszText = const_cast<wchar_t*>((*languagemap)[5010].first.data());
				break;
			case CHECK_customuntil:
				ttt->lpszText = const_cast<wchar_t*>((*languagemap)[5011].first.data());
				break;
			case CHECK_fullstateextract:
				ttt->lpszText = const_cast<wchar_t*>((*languagemap)[5012].first.data());
				break;
			case STATIC_pwinfo:
				ttt->lpszText = const_cast<wchar_t*>((*languagemap)[5013].first.data());
				break;
			case CHECK_defaultviewdeleted:
				ttt->lpszText = const_cast<wchar_t*>((*languagemap)[5014].first.data());
				break;
			case CHECK_textsearch:
				ttt->lpszText = const_cast<wchar_t*>((*languagemap)[5015].first.data());
				break;
			#if !defined _M_X64 && !defined __amd64__
				case COMBO_threads:
					ttt->lpszText = const_cast<wchar_t*>((*languagemap)[5100].first.data());
					break;
			#endif
		}
	}
}


INT_PTR CALLBACK AboutDialogProc(HWND window, UINT message, WPARAM command, LPARAM) {
    if (message == WM_INITDIALOG) {
        LOGFONTW font = {};
        SetDlgItemTextW(window, IDC_CLASSIC_VERSION, L"ZPAQ " VERSION_WIDE(CLASSIC_VERSION));
        SetDlgItemTextW(window, IDC_FRANZ_VERSION, L"zpaqfranz " VERSION_WIDE(FRANZ_VERSION));
        HFONT base = reinterpret_cast<HFONT>(SendMessageW(window, WM_GETFONT, 0, 0));
        if (GetObjectW(base, sizeof(font), &font)) {
            font.lfWeight = FW_SEMIBOLD;
            font.lfHeight = MulDiv(font.lfHeight, 18, 9);
            HFONT heading = CreateFontIndirectW(&font);
            if (heading) {
                SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(heading));
                SendDlgItemMessageW(window, IDC_ABOUT_TITLE, WM_SETFONT, reinterpret_cast<WPARAM>(heading), FALSE);
            }
        }
        SetDlgItemTextW(window, IDC_BUILD_LABEL, (*languagemap)[5401].first.c_str());
        SetDlgItemTextW(window, IDC_WCX_LABEL, (*languagemap)[5402].first.c_str());
        SetWindowTextW(window, (*languagemap)[5403].first.c_str());
        SetDlgItemTextW(window, IDC_BUILD_INFO, L"Clang " ZPAQ_CLANG_VERSION L"   /   " ZPAQ_BUILD_DATE
#ifdef _WIN64
            L"   /   x64"
#else
            L"   /   x86"
#endif
        );
        return TRUE;
    }
    if (message == WM_NCDESTROY) DeleteObject(reinterpret_cast<HFONT>(GetWindowLongPtrW(window, GWLP_USERDATA)));
    if (message == WM_COMMAND) {
        if (LOWORD(command) == IDC_HOMEPAGE) {
            ShellExecuteW(window,L"open",L"https://github.com/nr084/wcx-zpaq-ng",nullptr,nullptr,SW_SHOWNORMAL);
            return TRUE;
        }
        if (LOWORD(command)==IDOK || LOWORD(command)==IDCANCEL) { EndDialog(window,0); return TRUE; }
    }
    return FALSE;
}

INT_PTR CALLBACK OptionsDialogProc(HWND hDlg, UINT message, WPARAM wParam, LPARAM lParam) {
	static HANDLE hBrush;
	static char mem_status1 = 0;
	static char mem_status2 = 0;
	static bool hook_OK = false;
	switch(message) {
		case WM_CTLCOLORSTATIC: // paint memory status in different colors (static text)
			if(GetDlgItem(hDlg, STATIC_memstatus1) == (HWND)lParam) {
				SetBkColor((HDC)wParam, GetSysColor(COLOR_BTNFACE));
				if(mem_status1 == 0)
					SetTextColor((HDC)wParam, GetSysColor(COLOR_BTNTEXT));
				else if(mem_status1 == 1)
					SetTextColor((HDC)wParam, get_rgb(COLOR1));
				else if(mem_status1 == 2)
					SetTextColor((HDC)wParam, get_rgb(COLOR2));
				return (INT_PTR)hBrush; // we only want to change text color
			}
			else if(GetDlgItem(hDlg, STATIC_memstatus2) == (HWND)lParam) {
				SetBkColor((HDC)wParam, GetSysColor(COLOR_BTNFACE));
				if(mem_status2 == 0)
					SetTextColor((HDC)wParam, GetSysColor(COLOR_BTNTEXT));
				else if(mem_status2 == 1)
					SetTextColor((HDC)wParam, get_rgb(COLOR1));
				else if(mem_status2 == 2)
					SetTextColor((HDC)wParam, get_rgb(COLOR2));
				return (INT_PTR)hBrush; // we only want to change text color
			}
			return FALSE; // no mess with other controls
		case WM_INITDIALOG: {
			translate_dialog(hDlg, false);
            SetDlgItemTextW(hDlg, IDC_ENGINE_LABEL, (*languagemap)[5400].first.c_str());
			// Dialog title
			SetWindowText(hDlg, ((*languagemap)[60].first + L" | ZPAQ-ng " VERSION_WIDE(WCX_VERSION) L"  \u00A9 nr084").c_str());
			hBrush = CreateSolidBrush(GetSysColor(COLOR_BTNFACE));
			std::wstringstream wss;
			int ncpu = numberOfProcessors();
			
			const int combo_width = 275;
			
			for(int i = 1; i <= ncpu; i++) {
				wss.str(std::wstring());
				wss << i;
				SendDlgItemMessage(hDlg, COMBO_threads, CB_ADDSTRING, 0, (LPARAM)wss.str().c_str());
			}
			int u_threads_tmp = U_THREADS;
			if(u_threads_tmp > ncpu)
				u_threads_tmp = ncpu;
			SendDlgItemMessage(hDlg, COMBO_threads, CB_SETCURSEL, (WPARAM)(u_threads_tmp - 1), 0);
			wss.str(std::wstring());
			#if !defined _M_X64 && !defined __amd64__
				wss << (*languagemap)[311].first;
			#else
				int tnr = numberOfCores();
				wss << (*languagemap)[310].first << L" " << numberOfProcessors();
				wss << L" (" << (*languagemap)[312].first << L" ";
				if(tnr)
					wss << tnr;
				else
					wss <<  L"?";
				wss << L")";
			#endif
			SetDlgItemText(hDlg, STATIC_cputext, wss.str().c_str());
			
			
			//size_t max_len = 0;
			std::wstring ws;
			SendDlgItemMessage(hDlg, COMBO_engine, CB_ADDSTRING, 0, (LPARAM)L"ZPAQ " VERSION_WIDE(CLASSIC_VERSION));
            SendDlgItemMessage(hDlg, COMBO_engine, CB_ADDSTRING, 0, (LPARAM)L"zpaqfranz " VERSION_WIDE(FRANZ_VERSION));
            SendDlgItemMessage(hDlg, COMBO_engine, CB_SETCURSEL, U_FRANZ, 0);
            for(int i = 0; i < COMPRESSION_LEVELS; i++) {
				wss.str(std::wstring());
				wss << i << L" " << (!i ? (*languagemap)[330].first : (i > 2 ? (i > 4 ? (*languagemap)[332].first : (*languagemap)[331].first) : L""));
				ws = wss.str();
				SendDlgItemMessage(hDlg, COMBO_clevel, CB_ADDSTRING, 0, (LPARAM)ws.c_str());
				//max_len = (ws.length() > max_len) ? ws.length() : max_len;
			}
			if (U_FRANZ) SendDlgItemMessage(hDlg, COMBO_clevel, CB_ADDSTRING, 0, (LPARAM)L"6  zpaqfranz (m4.5)");
            SendDlgItemMessage(hDlg, COMBO_clevel, CB_SETCURSEL, (WPARAM)U_CLEVEL, 0);
			SendDlgItemMessage(hDlg, COMBO_clevel, CB_SETDROPPEDWIDTH, (WPARAM)combo_width, 0);
			
			
			for(int i = 0; i <= (BLOCK_SIZE_OVR ? BLOCK_SIZE_MAX_HIDDEN : BLOCK_SIZE_MAX); i++) {
				wss.str(std::wstring());
				int j = 1;
				for(int k = 0; k < i; k++)
					j *= 2;
				wss << j << L" " << (*languagemap)[1114].first;
				SendDlgItemMessage(hDlg, COMBO_block, CB_ADDSTRING, 0, (LPARAM)wss.str().c_str());
			}
			SendDlgItemMessage(hDlg, COMBO_block, CB_SETDROPPEDWIDTH, (WPARAM)combo_width, 0);
			SendDlgItemMessage(hDlg, COMBO_block, CB_SETCURSEL, (WPARAM)((U_BLOCKSIZE != BLOCK_SIZE_DEFAULT) ? U_BLOCKSIZE : ((U_CLEVEL < 2) ? 4 : 6)), 0);
			
			
			SendDlgItemMessage(hDlg, COMBO_mp, CB_SETDROPPEDWIDTH, (WPARAM)combo_width, 0);
			SendDlgItemMessage(hDlg, COMBO_mp, CB_ADDSTRING, 0, (LPARAM)(*languagemap)[342].first.c_str());
			for(unsigned int i = MPART_DIGITS_MIN; i <= MPART_DIGITS_MAX; i++) {
				wss.str(std::wstring());
				wss << i;
				ws = wss.str();
				SendDlgItemMessage(hDlg, COMBO_mp, CB_ADDSTRING, 0, (LPARAM)ws.c_str());
			}
			SendDlgItemMessage(hDlg, COMBO_mp, CB_SETCURSEL, (WPARAM)(MPART_DIGITS ? (MPART_DIGITS - MPART_DIGITS_MIN + 1) : MPART_DIGITS), 0);
			
			
			SendDlgItemMessage(hDlg, COMBO_lang, CB_SETDROPPEDWIDTH, (WPARAM)combo_width, 0);
			for(size_t i = 0; i < languages->size(); i++)
				SendDlgItemMessage(hDlg, COMBO_lang, CB_ADDSTRING, 0, (LPARAM)(*languages)[i][LANG_ID_MARK].first.c_str());
			size_t t = 0;
			bool found = false;
			while(t < languages->size() && !found) {
				if((*languagemap)[LANG_ID_MARK].first != (*languages)[t][LANG_ID_MARK].first)
					t++;
				else
					found = true;
			}
			if(found)
				SendDlgItemMessage(hDlg, COMBO_lang, CB_SETCURSEL, (WPARAM)t, 0);
			else
				SendDlgItemMessage(hDlg, COMBO_lang, CB_SETCURSEL, (WPARAM)0, 0);
			if(languages->size() <= 1)
				EnableWindow(GetDlgItem(hDlg, COMBO_lang), FALSE);
			
			SendDlgItemMessage(hDlg, IDC_EDIT1, EM_SETLIMITTEXT, (WPARAM)DIRSTRING_LIMIT, (LPARAM)0);
			SendDlgItemMessage(hDlg, IDC_EDIT2, EM_SETLIMITTEXT, (WPARAM)DIRSTRING_LIMIT, (LPARAM)0);
			SendDlgItemMessage(hDlg, IDC_EDIT3, EM_SETLIMITTEXT, (WPARAM)DIRSTRING_LIMIT, (LPARAM)0);
			SendDlgItemMessage(hDlg, IDC_EDIT1, WM_SETTEXT, 0, (LPARAM)CUSTOM_VNAME->c_str());
			SendDlgItemMessage(hDlg, IDC_EDIT2, WM_SETTEXT, 0, (LPARAM)CUSTOM_CNAME->c_str());
			SendDlgItemMessage(hDlg, IDC_EDIT3, WM_SETTEXT, 0, (LPARAM)CUSTOM_UNAME->c_str());
			
			SendDlgItemMessage(hDlg, CHECK_blockdefault, BM_SETCHECK, (U_BLOCKSIZE == BLOCK_SIZE_DEFAULT) ? BST_CHECKED : BST_UNCHECKED, 0);
			
			SendDlgItemMessage(hDlg, CHECK_allversions, BM_SETCHECK, ALL_VERSIONS ? BST_CHECKED : BST_UNCHECKED, 0);
			
			SendDlgItemMessage(hDlg, CHECK_versionsasdate, BM_SETCHECK, ALL_VERSIONS_DATES ? BST_CHECKED : BST_UNCHECKED, 0);
			
			SendDlgItemMessage(hDlg, CHECK_defaultviewdir, BM_SETCHECK, ALL_VERSIONS_CDIR ? BST_CHECKED : BST_UNCHECKED, 0);
			
			SendDlgItemMessage(hDlg, CHECK_defaultviewdeleted, BM_SETCHECK, ALL_VERSIONS_CDIR_DELETED ? BST_CHECKED : BST_UNCHECKED, 0);
			
			SendDlgItemMessage(hDlg, CHECK_skipempty, BM_SETCHECK, MASK_EMPTY ? BST_CHECKED : BST_UNCHECKED, 0);
			
			SendDlgItemMessage(hDlg, CHECK_customuntil, BM_SETCHECK, CUSTOM_UNTIL_LISTING ? BST_CHECKED : BST_UNCHECKED, 0);
			
			SendDlgItemMessage(hDlg, CHECK_forceadd, BM_SETCHECK, FORCE_ADD_IDENT ? BST_CHECKED : BST_UNCHECKED, 0);
			
			SendDlgItemMessage(hDlg, CHECK_keepdeleted, BM_SETCHECK, KEEP_DELETED ? BST_CHECKED : BST_UNCHECKED, 0);
			
			SendDlgItemMessage(hDlg, CHECK_storefullpath, BM_SETCHECK, ALWAYS_FULL_PATHS ? BST_CHECKED : BST_UNCHECKED, 0);
			
			SendDlgItemMessage(hDlg, CHECK_storeletters, BM_SETCHECK, STORE_LETTERS ? BST_CHECKED : BST_UNCHECKED, 0);
			
			SendDlgItemMessage(hDlg, CHECK_storeads, BM_SETCHECK, SAVE_ADS ? BST_CHECKED : BST_UNCHECKED, 0);
			
			SendDlgItemMessage(hDlg, CHECK_warnmemory, BM_SETCHECK, MEMORY_WARNING ? BST_CHECKED : BST_UNCHECKED, 0);
			
			SendDlgItemMessage(hDlg, CHECK_warnbgops, BM_SETCHECK, BACKGROUND_WARNING ? BST_CHECKED : BST_UNCHECKED, 0);
			
			SendDlgItemMessage(hDlg, CHECK_fullstateextract, BM_SETCHECK, FULL_STATE_EXTRACT ? BST_CHECKED : BST_UNCHECKED, 0);
			
			SendDlgItemMessage(hDlg, CHECK_dirdates, BM_SETCHECK, SET_DIR_DATES ? BST_CHECKED : BST_UNCHECKED, 0);
			
			SendDlgItemMessage(hDlg, CHECK_extractads, BM_SETCHECK, RESTORE_ADS ? BST_CHECKED : BST_UNCHECKED, 0);
			
			SendDlgItemMessage(hDlg, CHECK_rememberpw, BM_SETCHECK, REMEMBER_PW ? BST_CHECKED : BST_UNCHECKED, 0);
			
			SendDlgItemMessage(hDlg, CHECK_rollbacksupport, BM_SETCHECK, USE_ROLLBACK ? BST_CHECKED : BST_UNCHECKED, 0);
			
			SendDlgItemMessage(hDlg, CHECK_packdiscard, BM_SETCHECK, PACK_DISCARD ? BST_CHECKED : BST_UNCHECKED, 0);
			
			SendDlgItemMessage(hDlg, CHECK_blockstats, BM_SETCHECK, COMP_BLOCK_STATS ? BST_CHECKED : BST_UNCHECKED, 0);
			
			SendDlgItemMessage(hDlg, CHECK_skipletters, BM_SETCHECK, MASK_LETTERS ? BST_CHECKED : BST_UNCHECKED, 0);
			
			SendDlgItemMessage(hDlg, CHECK_textsearch, BM_SETCHECK, TEXT_SEARCH ? BST_CHECKED : BST_UNCHECKED, 0);
			
			EnableWindow(GetDlgItem(hDlg, CHECK_versionsasdate), !ALL_VERSIONS ? FALSE : TRUE);
			EnableWindow(GetDlgItem(hDlg, CHECK_defaultviewdir), !ALL_VERSIONS ? FALSE : TRUE);
			EnableWindow(GetDlgItem(hDlg, CHECK_defaultviewdeleted), !ALL_VERSIONS ? FALSE : TRUE);
			EnableWindow(GetDlgItem(hDlg, CHECK_skipempty), !ALL_VERSIONS ? FALSE : TRUE);
			EnableWindow(GetDlgItem(hDlg, CHECK_fullstateextract), !ALL_VERSIONS ? FALSE : TRUE);
			EnableWindow(GetDlgItem(hDlg, CHECK_skipletters), ALL_VERSIONS ? FALSE : TRUE);
			EnableWindow(GetDlgItem(hDlg, CHECK_defaultviewdeleted), (!(ALL_VERSIONS && ALL_VERSIONS_CDIR)) ? FALSE : TRUE);
			EnableWindow(GetDlgItem(hDlg, CHECK_customuntil), (!(ALL_VERSIONS && CUSTOM_UNTIL_LISTING)) ? FALSE : TRUE);
			EnableWindow(GetDlgItem(hDlg, IDC_EDIT1), (!(ALL_VERSIONS && ALL_VERSIONS_DATES)) ? FALSE : TRUE);
			EnableWindow(GetDlgItem(hDlg, IDC_EDIT2), (!(ALL_VERSIONS && ALL_VERSIONS_CDIR)) ? FALSE : TRUE);
			EnableWindow(GetDlgItem(hDlg, IDC_EDIT3), (!(ALL_VERSIONS && CUSTOM_UNTIL_LISTING)) ? FALSE : TRUE);
			
			EnableWindow(GetDlgItem(hDlg, CHECK_storeads), !ffsw ? FALSE : TRUE);
			
			EnableWindow(GetDlgItem(hDlg, COMBO_block), (U_BLOCKSIZE == BLOCK_SIZE_DEFAULT) ? FALSE : TRUE);
			
			memcheck(hDlg, mem_status1, mem_status2);
			
			// ****************
			// hook for tooltips
			g_hwndDlg = hDlg;
			hook_OK = create_tt();
			// ****************
			
			return TRUE;
		}
		case WM_NOTIFY:
			if(hook_OK)
				on_ttnotify(lParam);
			break;
		case WM_MOVE:
			SendMessage(hDlg, WM_SETFOCUS, 0, 0);
			break;
		case WM_COMMAND:
            if (LOWORD(wParam) == IDC_ABOUT_ZPAQ) {
                DialogBoxW(g_hInstance, MAKEINTRESOURCEW(IDD_ABOUT), hDlg, AboutDialogProc);
                return TRUE;
            }
			if (LOWORD(wParam) == COMBO_engine && HIWORD(wParam) == CBN_SELCHANGE) {
                bool franz = SendDlgItemMessage(hDlg, COMBO_engine, CB_GETCURSEL, 0, 0) == 1;
                int count = SendDlgItemMessage(hDlg, COMBO_clevel, CB_GETCOUNT, 0, 0);
                if (franz && count == 6)
                    SendDlgItemMessage(hDlg, COMBO_clevel, CB_ADDSTRING, 0, (LPARAM)L"6  zpaqfranz (m4.5)");
                if (!franz && count == 7) {
                    if (SendDlgItemMessage(hDlg, COMBO_clevel, CB_GETCURSEL, 0, 0) == 6)
                        SendDlgItemMessage(hDlg, COMBO_clevel, CB_SETCURSEL, 4, 0);
                    SendDlgItemMessage(hDlg, COMBO_clevel, CB_DELETESTRING, 6, 0);
                }
                memcheck(hDlg, mem_status1, mem_status2);
                return TRUE;
            }
            // do a memcheck whenever the comp.level, block size or thread number changed
			if((LOWORD(wParam) == COMBO_clevel && HIWORD(wParam) == CBN_SELCHANGE)
					|| (LOWORD(wParam) == COMBO_threads && HIWORD(wParam) == CBN_SELCHANGE)
					|| (LOWORD(wParam) == COMBO_block && HIWORD(wParam) == CBN_SELCHANGE))
				memcheck(hDlg, mem_status1, mem_status2);
			if(LOWORD(wParam) == COMBO_clevel && HIWORD(wParam) == CBN_SELCHANGE) {
				int i = static_cast<int>(SendDlgItemMessage(hDlg, COMBO_clevel, CB_GETCURSEL , 0, 0));
				if(SendDlgItemMessage(hDlg, CHECK_blockdefault, BM_GETCHECK, 0, 0) == BST_CHECKED)
					SendDlgItemMessage(hDlg, COMBO_block, CB_SETCURSEL, (WPARAM)((i < 2) ? 4 : 6), 0);
				// another memcheck, since the first might have used the old block size
				// (when switching from level >= 2 to level 0/1)
				memcheck(hDlg, mem_status1, mem_status2);
			}
			switch(wParam) {
				case CHECK_blockdefault: {
					bool b = SendDlgItemMessage(hDlg, CHECK_blockdefault, BM_GETCHECK, 0, 0) == BST_CHECKED;
					EnableWindow(GetDlgItem(hDlg, COMBO_block), b ? FALSE : TRUE);
					int i = static_cast<int>(SendDlgItemMessage(hDlg, COMBO_clevel, CB_GETCURSEL , 0, 0));
					if(b)
						SendDlgItemMessage(hDlg, COMBO_block, CB_SETCURSEL, (WPARAM)((i < 2) ? 4 : 6), 0);
					memcheck(hDlg, mem_status1, mem_status2);
					break;
				}
				case CHECK_allversions: {
					bool b = SendDlgItemMessage(hDlg, CHECK_allversions, BM_GETCHECK, 0, 0) == BST_CHECKED;
					bool b2 = SendDlgItemMessage(hDlg, CHECK_versionsasdate, BM_GETCHECK, 0, 0) == BST_CHECKED;
					bool b3 = SendDlgItemMessage(hDlg, CHECK_defaultviewdir, BM_GETCHECK, 0, 0) == BST_CHECKED;
					bool b4 = SendDlgItemMessage(hDlg, CHECK_customuntil, BM_GETCHECK, 0, 0) == BST_CHECKED;
					EnableWindow(GetDlgItem(hDlg, CHECK_versionsasdate), !b ? FALSE : TRUE);
					EnableWindow(GetDlgItem(hDlg, CHECK_defaultviewdir), !b ? FALSE : TRUE);
					EnableWindow(GetDlgItem(hDlg, CHECK_customuntil), !b ? FALSE : TRUE);
					EnableWindow(GetDlgItem(hDlg, CHECK_fullstateextract), !b ? FALSE : TRUE);
					EnableWindow(GetDlgItem(hDlg, IDC_EDIT1), (!(b && b2)) ? FALSE : TRUE);
					EnableWindow(GetDlgItem(hDlg, IDC_EDIT2), (!(b && b3)) ? FALSE : TRUE);
					EnableWindow(GetDlgItem(hDlg, IDC_EDIT3), (!(b && b4)) ? FALSE : TRUE);
					EnableWindow(GetDlgItem(hDlg, CHECK_defaultviewdeleted), (!(b && b3)) ? FALSE : TRUE);
					EnableWindow(GetDlgItem(hDlg, CHECK_skipempty), !b ? FALSE : TRUE);
					EnableWindow(GetDlgItem(hDlg, CHECK_skipletters), b ? FALSE : TRUE);
					break;
				}
				case CHECK_versionsasdate: {
					bool b = SendDlgItemMessage(hDlg, CHECK_versionsasdate, BM_GETCHECK, 0, 0) == BST_CHECKED;
					EnableWindow(GetDlgItem(hDlg, IDC_EDIT1), !b ? FALSE : TRUE);
					break;
				}
				case CHECK_customuntil: {
					bool b = SendDlgItemMessage(hDlg, CHECK_customuntil, BM_GETCHECK, 0, 0) == BST_CHECKED;
					EnableWindow(GetDlgItem(hDlg, IDC_EDIT3), !b ? FALSE : TRUE);
					break;
				}
				case CHECK_defaultviewdir: {
					bool b = SendDlgItemMessage(hDlg, CHECK_defaultviewdir, BM_GETCHECK, 0, 0) == BST_CHECKED;
					EnableWindow(GetDlgItem(hDlg, IDC_EDIT2), !b ? FALSE : TRUE);
					EnableWindow(GetDlgItem(hDlg, CHECK_defaultviewdeleted), !b ? FALSE : TRUE);
					break;
				}
				case IDOK: {
                    struct SaveFailed {};
                    auto saveAscii = [](const wchar_t* key, const char* text) {
                        if (!write_ini_ascii(key, text)) throw SaveFailed();
                    };
                    auto saveText = [](const wchar_t* key, const std::wstring& text) {
                        if (!write_ini_text(key, text)) throw SaveFailed();
                    };
                    try {
					bool memory_warning_tmp = SendDlgItemMessage(hDlg, CHECK_warnmemory, BM_GETCHECK, 0, 0) == BST_CHECKED;
					if(memory_warning_tmp && !mem_msg(hDlg, mem_status1, mem_status2))
						return FALSE;
					
					std::stringstream ss;
					int i = static_cast<int>(SendDlgItemMessage(hDlg, COMBO_clevel, CB_GETCURSEL , 0, 0));
					const bool franz = SendDlgItemMessage(hDlg, COMBO_engine, CB_GETCURSEL, 0, 0) == 1;
                    if (franz != U_FRANZ || i != U_CLEVEL) {
                        if (i < 0 || i > (franz ? 6 : 5)) return TRUE;
                        const string preset = string(franz ? "franz:" : "classic:") + std::to_string(i);
                        saveAscii(L"EncoderPresetV1", preset.c_str());
                        U_FRANZ = franz;
                        U_CLEVEL = i;
                    }
					i = static_cast<int>(SendDlgItemMessage(hDlg, COMBO_block, CB_GETCURSEL , 0, 0));
					if(SendDlgItemMessage(hDlg, CHECK_blockdefault, BM_GETCHECK, 0, 0) == BST_CHECKED)
						i = BLOCK_SIZE_DEFAULT;
					if(i != U_BLOCKSIZE) {
						ss.str(string());
						ss << (/*(BLOCK_SIZE_OVR && (i > BLOCK_SIZE_MAX)) ? BLOCK_SIZE_MAX :*/ i);
						saveAscii(PREFERREDKEYNAME_BLOCKSIZE, ss.str().c_str());
						U_BLOCKSIZE = i;
					}
					i = static_cast<int>(SendDlgItemMessage(hDlg, COMBO_threads, CB_GETCURSEL , 0, 0));
					if(++i != U_THREADS) {
						ss.str(string());
						ss << i;
						saveAscii(PREFERREDKEYNAME_THREADS, ss.str().c_str());
						U_THREADS = i;
					}
					size_t j = static_cast<size_t>(SendDlgItemMessage(hDlg, COMBO_mp, CB_GETCURSEL , 0, 0));
					if(j)
						--j += MPART_DIGITS_MIN;
					if(j != MPART_DIGITS) {
						ss.str(string());
						ss << j;
						saveAscii(PREFERREDKEYNAME_MPART_DIGITS, ss.str().c_str());
						MPART_DIGITS = j;
					}
					bool b = SendDlgItemMessage(hDlg, CHECK_allversions, BM_GETCHECK, 0, 0) == BST_CHECKED;
					if(b != ALL_VERSIONS) {
						saveAscii(PREFERREDKEYNAME_ALLVERSIONS, (b ? "1" : "0"));
						ALL_VERSIONS = b;
					}
					b = SendDlgItemMessage(hDlg, CHECK_versionsasdate, BM_GETCHECK, 0, 0) == BST_CHECKED;
					if(b != ALL_VERSIONS_DATES) {
						saveAscii(PREFERREDKEYNAME_ALLVERSIONSDATES, (b ? "1" : "0"));
						ALL_VERSIONS_DATES = b;
					}
					b = SendDlgItemMessage(hDlg, CHECK_defaultviewdir, BM_GETCHECK, 0, 0) == BST_CHECKED;
					if(b != ALL_VERSIONS_CDIR) {
						saveAscii(PREFERREDKEYNAME_DEFAULTVIEW, (b ? "1" : "0"));
						ALL_VERSIONS_CDIR = b;
					}
					b = SendDlgItemMessage(hDlg, CHECK_defaultviewdeleted, BM_GETCHECK, 0, 0) == BST_CHECKED;
					if(b != ALL_VERSIONS_CDIR_DELETED) {
						saveAscii(PREFERREDKEYNAME_DEFAULTVIEW_DELETED, (b ? "1" : "0"));
						ALL_VERSIONS_CDIR_DELETED = b;
					}
					b = SendDlgItemMessage(hDlg, CHECK_skipempty, BM_GETCHECK, 0, 0) == BST_CHECKED;
					if(b != MASK_EMPTY) {
						saveAscii(PREFERREDKEYNAME_MASKEMPTY, (b ? "1" : "0"));
						MASK_EMPTY = b;
					}
					b = SendDlgItemMessage(hDlg, CHECK_forceadd, BM_GETCHECK, 0, 0) == BST_CHECKED;
					if(b != FORCE_ADD_IDENT) {
						saveAscii(PREFERREDKEYNAME_FORCEADDIDENTICAL, (b ? "1" : "0"));
						FORCE_ADD_IDENT = b;
					}
					b = SendDlgItemMessage(hDlg, CHECK_storeletters, BM_GETCHECK, 0, 0) == BST_CHECKED;
					if(b != STORE_LETTERS) {
						saveAscii(PREFERREDKEYNAME_STORELETTERS, (b ? "1" : "0"));
						STORE_LETTERS = b;
					}
					//b = SendDlgItemMessage(hDlg, CHECK_warnmemory, BM_GETCHECK, 0, 0) == BST_CHECKED;
					b = memory_warning_tmp;
					if(b != MEMORY_WARNING) {
						saveAscii(PREFERREDKEYNAME_MEMORYWARNING, (b ? "1" : "0"));
						MEMORY_WARNING = b;
					}
					b = SendDlgItemMessage(hDlg, CHECK_warnbgops, BM_GETCHECK, 0, 0) == BST_CHECKED;
					if(b != BACKGROUND_WARNING) {
						saveAscii(PREFERREDKEYNAME_BACKGROUNDWARNING, (b ? "1" : "0"));
						BACKGROUND_WARNING = b;
					}
					b = SendDlgItemMessage(hDlg, CHECK_skipletters, BM_GETCHECK, 0, 0) == BST_CHECKED;
					if(b != MASK_LETTERS) {
						saveAscii(PREFERREDKEYNAME_MASKLETTERS, (b ? "1" : "0"));
						MASK_LETTERS = b;
					}
					b = SendDlgItemMessage(hDlg, CHECK_textsearch, BM_GETCHECK, 0, 0) == BST_CHECKED;
					if(b != TEXT_SEARCH) {
						saveAscii(PREFERREDKEYNAME_TEXT_SEARCH, (b ? "1" : "0"));
						TEXT_SEARCH = b;
					}
					b = SendDlgItemMessage(hDlg, CHECK_dirdates, BM_GETCHECK, 0, 0) == BST_CHECKED;
					if(b != SET_DIR_DATES) {
						saveAscii(PREFERREDKEYNAME_SETDIRDATES, (b ? "1" : "0"));
						SET_DIR_DATES = b;
					}
					b = SendDlgItemMessage(hDlg, CHECK_storeads, BM_GETCHECK, 0, 0) == BST_CHECKED;
					if(b != SAVE_ADS) {
						saveAscii(PREFERREDKEYNAME_SAVEADS, (b ? "1" : "0"));
						SAVE_ADS = b;
					}
					b = SendDlgItemMessage(hDlg, CHECK_extractads, BM_GETCHECK, 0, 0) == BST_CHECKED;
					if(b != RESTORE_ADS) {
						saveAscii(PREFERREDKEYNAME_RESTOREADS, (b ? "1" : "0"));
						RESTORE_ADS = b;
					}
					b = SendDlgItemMessage(hDlg, CHECK_fullstateextract, BM_GETCHECK, 0, 0) == BST_CHECKED;
					if(b != FULL_STATE_EXTRACT) {
						saveAscii(PREFERREDKEYNAME_FULL_STATE_EXTRACT, (b ? "1" : "0"));
						FULL_STATE_EXTRACT = b;
					}
					b = SendDlgItemMessage(hDlg, CHECK_keepdeleted, BM_GETCHECK, 0, 0) == BST_CHECKED;
					if(b != KEEP_DELETED) {
						saveAscii(PREFERREDKEYNAME_KEEP_DELETED, (b ? "1" : "0"));
						KEEP_DELETED = b;
					}
					b = SendDlgItemMessage(hDlg, CHECK_storefullpath, BM_GETCHECK, 0, 0) == BST_CHECKED;
					if(b != ALWAYS_FULL_PATHS) {
						saveAscii(PREFERREDKEYNAME_ALWAYS_FULL_PATHS, (b ? "1" : "0"));
						ALWAYS_FULL_PATHS = b;
					}
					b = SendDlgItemMessage(hDlg, CHECK_rollbacksupport, BM_GETCHECK, 0, 0) == BST_CHECKED;
					if(b != USE_ROLLBACK) {
						saveAscii(PREFERREDKEYNAME_USE_ROLLBACK, (b ? "1" : "0"));
						USE_ROLLBACK = b;
					}
					b = SendDlgItemMessage(hDlg, CHECK_packdiscard, BM_GETCHECK, 0, 0) == BST_CHECKED;
					if(b != PACK_DISCARD) {
						saveAscii(PREFERREDKEYNAME_PACK_DISCARD, (b ? "1" : "0"));
						PACK_DISCARD = b;
					}
					b = SendDlgItemMessage(hDlg, CHECK_blockstats, BM_GETCHECK, 0, 0) == BST_CHECKED;
					if(b != COMP_BLOCK_STATS) {
						saveAscii(PREFERREDKEYNAME_COMP_BLOCK_STATS, (b ? "1" : "0"));
						COMP_BLOCK_STATS = b;
					}
					b = SendDlgItemMessage(hDlg, CHECK_customuntil, BM_GETCHECK, 0, 0) == BST_CHECKED;
					if((b && !CUSTOM_UNTIL_LISTING) || (!b && CUSTOM_UNTIL_LISTING)) {
						saveAscii(PREFERREDKEYNAME_CUSTOM_UNTIL_LISTING, (b ? "1" : "0"));
						CUSTOM_UNTIL_LISTING = b ? 1 : 0;
						// no need to clear cache for -until listing
						// -> last entry may still be valid when option re-enabled
					}
					b = SendDlgItemMessage(hDlg, CHECK_rememberpw, BM_GETCHECK, 0, 0) == BST_CHECKED;
					if((b && !REMEMBER_PW) || (!b && REMEMBER_PW)) {
						saveAscii(PREFERREDKEYNAME_REMEMBER_PW, (b ? "1" : "0"));
						REMEMBER_PW = b ? 1 : 0;
						// clear cache in any case
						string stmp;
						cache_access(std::string(), *pwcache, stmp, true, true);
					}
					i = static_cast<int>(SendDlgItemMessage(hDlg, COMBO_lang, CB_GETCURSEL , 0, 0));
					if((*languages)[i][LANG_ID_MARK].first != (*languagemap)[LANG_ID_MARK].first) {
						saveText(PREFERREDKEYNAME_LANGUAGE, (*languages)[i][LANG_ID_MARK].first == DEFAULT_LANGUAGEW ? L"" : (*languages)[i][LANG_ID_MARK].first);
						*languagemap = (*languages)[i];
					}
					HWND hItem = GetDlgItem(hDlg, IDC_EDIT1);
					LRESULT length = SendMessage(hItem, WM_GETTEXTLENGTH, 0, 0);
					std::unique_ptr<wchar_t[]> buffer(new (std::nothrow) wchar_t[length+1]);
					if(buffer) {
						buffer[length] = 0;
						SendMessage(hItem, WM_GETTEXT, length+1, (LPARAM)buffer.get());
						std::wstring ws(buffer.get());
						if(!ws.length())
							ws = CUSTOMV_DEFAULT;
						custom_name_sweep(ws);
						if(ws.compare(*CUSTOM_VNAME)) {
							saveText(PREFERREDKEYNAME_DATESTRING, ws == CUSTOMV_DEFAULT ? L"" : ws);
							*CUSTOM_VNAME = ws;
						}
					}
					
					hItem = GetDlgItem(hDlg, IDC_EDIT2);
					length = SendMessage(hItem, WM_GETTEXTLENGTH, 0, 0);
					buffer.reset(new (std::nothrow) wchar_t[length+1]);
					if(buffer) {
						buffer[length] = 0;
						SendMessage(hItem, WM_GETTEXT, length+1, (LPARAM)buffer.get());
						std::wstring ws(buffer.get());
						if(!ws.length())
							ws = CUSTOMC_DEFAULT;
						custom_name_sweep(ws);
						if(ws.compare(*CUSTOM_CNAME)) {
							saveText(PREFERREDKEYNAME_DEFAULTVIEWSTRING, ws == CUSTOMC_DEFAULT ? L"" : ws);
							*CUSTOM_CNAME = ws;
						}
					}
					hItem = GetDlgItem(hDlg, IDC_EDIT3);
					length = SendMessage(hItem, WM_GETTEXTLENGTH, 0, 0);
					buffer.reset(new (std::nothrow) wchar_t[length+1]);
					if(buffer) {
						buffer[length] = 0;
						SendMessage(hItem, WM_GETTEXT, length+1, (LPARAM)buffer.get());
						std::wstring ws(buffer.get());
						if(!ws.length())
							ws = CUSTOMU_DEFAULT;
						custom_name_sweep(ws);
						if(ws.compare(*CUSTOM_UNAME)) {
							saveText(PREFERREDKEYNAME_UNTILSTRING, ws == CUSTOMU_DEFAULT ? L"" : ws);
							*CUSTOM_UNAME = ws;
						}
					}
				} catch (const SaveFailed&) {
                        MessageBoxW(hDlg, ini_path.c_str(), (*languagemap)[5404].first.c_str(), MB_ICONERROR);
                        return TRUE;
                    }
                }
				case IDCANCEL:
					DeleteObject(hBrush);
					if(hook_OK) {
						UnhookWindowsHookEx(g_hHook);
						DestroyWindow(g_hwndTt);
					}
					EndDialog(hDlg, wParam);
					return TRUE;
			}
			break;
	}
	return FALSE;
}




INT_PTR CALLBACK PwDialogProc(HWND hDlg, UINT message, WPARAM wParam, LPARAM lParam) {
	switch(message) {
		case WM_INITDIALOG: {
			translate_dialog(hDlg, true);
			// Dialog title
			SetWindowText(hDlg, (*languagemap)[50].first.c_str());
			
			CheckRadioButton(hDlg, RADIO_pwu8, RADIO_pwoem, RADIO_pwu8);
			//EnableWindow(GetDlgItem(hDlg, RADIO_pwoem), FALSE);
			
			string* pw_str = reinterpret_cast<string*>(lParam);
			if(!pw_str || !pw_str->length()) {
				EndDialog(hDlg, 1);
				return TRUE;
			}
			
			SetWindowLongPtr(hDlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(pw_str));
			
			// limit to 250 chars, like in read_password()
			SendDlgItemMessage(hDlg, IDC_PWEDIT1, EM_SETLIMITTEXT, (WPARAM)250, (LPARAM)0);
			SendDlgItemMessage(hDlg, IDC_PWEDIT2, EM_SETLIMITTEXT, (WPARAM)250, (LPARAM)0);
			
			// no need for pw confirmation when only opening/extracting archive
			bool opening = !(*pw_str)[pw_str->length() - 1];
			if(opening) {
				HWND hItem = GetDlgItem(hDlg, IDC_PWEDIT2);
				EnableWindow(hItem, FALSE);
			}
			// no use in WM_INITDIALOG
			// -> set dialog element before(!) default button (OK button) instead
			//SetFocus(GetDlgItem(hDlg, IDC_PWEDIT1));
			
			std::wstring ws = (*languagemap)[110].first + L" ";
			ws += (opening ? (*languagemap)[112].first : (*languagemap)[111].first);
			ws += L" " + (*languagemap)[113].first;
			SetDlgItemText(hDlg, STATIC_pwtext2, reinterpret_cast<const wchar_t*>(pw_str->data()));
			SetDlgItemText(hDlg, STATIC_pwtext1, ws.c_str());
			return TRUE;
		}
		case WM_COMMAND:
			switch(wParam) {
				case IDOK: {
					string* pw_str = reinterpret_cast<string*>(GetWindowLongPtr(hDlg, GWLP_USERDATA));
					bool is_pack = (*pw_str)[pw_str->length() - 1] != 0;
					LRESULT length1 = SendDlgItemMessage(hDlg, IDC_PWEDIT1, WM_GETTEXTLENGTH, (WPARAM)0, (LPARAM)0);
					LRESULT length2 = SendDlgItemMessage(hDlg, IDC_PWEDIT2, WM_GETTEXTLENGTH, (WPARAM)0, (LPARAM)0);
					if(!length1 && !length2) {
						MessageBox(hDlg, (*languagemap)[130].first.c_str(), L"ZPAQ", MB_OK|MB_ICONWARNING);
						return TRUE;
					}
					else if(is_pack && length1 != length2) {
						MessageBox(hDlg, (*languagemap)[131].first.c_str(), L"ZPAQ", MB_OK|MB_ICONWARNING);
						return TRUE;
					}
					wchar_t* buffer;
					buffer = new (std::nothrow) wchar_t[length1 + length2 + 2];
					if(!buffer) {
						EndDialog(hDlg, 1);
						return TRUE;
					}
					wchar_t* buffer2 = buffer + length1 + 1;
					
					buffer[length1] = 0;
					buffer2[length2] = 0;
					SendDlgItemMessage(hDlg, IDC_PWEDIT1, WM_GETTEXT, (WPARAM)length1+1, (LPARAM)buffer);
					SendDlgItemMessage(hDlg, IDC_PWEDIT2, WM_GETTEXT, (WPARAM)length2+1, (LPARAM)buffer2);
					if(is_pack && memcmp(buffer, buffer2, length1 * sizeof(wchar_t))) {
						MessageBox(hDlg, (*languagemap)[131].first.c_str(), L"ZPAQ", MB_OK|MB_ICONWARNING);
						SecureZeroMemory(buffer, (length1 + length2 + 2) * sizeof(wchar_t));
                        delete[] buffer;
						return TRUE;
					}
					
					int radio = RADIO_pwu8;
					LRESULT res = 0;
					while(res != BST_CHECKED && radio <= (RADIO_pwoem))
						res = SendDlgItemMessage(hDlg, radio++, BM_GETCHECK, (WPARAM)0, (LPARAM)0);
					radio -= RADIO_pwu8 + 1;
					pw_str->clear();
					wstr2str(buffer, static_cast<size_t>(length1), *pw_str, (radio != 0), (radio == 2));
					
					// clear sensible data
					wchar_t* buffer_t = buffer;
					while(*buffer_t)
						*(buffer_t++) = 0x20;
					buffer_t = buffer2;
					while(*buffer_t)
						*(buffer_t++) = 0x20;
					SendDlgItemMessage(hDlg, IDC_PWEDIT1, WM_SETTEXT, (WPARAM)0, (LPARAM)buffer);
					SendDlgItemMessage(hDlg, IDC_PWEDIT2, WM_SETTEXT, (WPARAM)0, (LPARAM)buffer2);
					delete[] buffer;
					
					EndDialog(hDlg, 0);
					break;
				}
				case IDCANCEL:
					string* pw_str = reinterpret_cast<string*>(GetWindowLongPtr(hDlg, GWLP_USERDATA));
					// clear it to signal a missing password input when dialog closes
					pw_str->clear();
					EndDialog(hDlg, IDCANCEL);
					return TRUE;
			}
			break;
	}
	return FALSE;
}



void append_arc_w_name(string& pw, const std::wstring& ws, bool for_packing) {
	// append archive name as wide string -> reinterpreted in dialog procedure
	size_t delim_pos = 0;
	for(delim_pos = ws.length(); delim_pos > 0 && ws[delim_pos-1] != L'\\'; delim_pos--) {}
	pw.append(reinterpret_cast<const char*>(ws.data() + delim_pos), (ws.length() - delim_pos) * sizeof(wchar_t));
	// important to use 2 null characters
	pw.append(sizeof(wchar_t), '\0');
	pw.append(1, (for_packing ? '\x01' : '\0'));
}


bool background_msg() {
	int th = 0;
	int mem = 0;
	bg_op_check(th, mem, bg_read);
	if(!th && !mem)
		return true;
	std::wstringstream wss;
	wss << (*languagemap)[1112].first << L"\n";
	wss << L"(" << th << L" " << (*languagemap)[1113].first << L", ~";
	wss << mem << L" " << (*languagemap)[1114].first << L")\n\n";
	wss << (*languagemap)[1111].first;
	return (MessageBox(NULL, wss.str().c_str(), L"ZPAQ", MB_YESNOCANCEL|MB_ICONWARNING|MB_DEFBUTTON2) == IDYES);
}






#ifdef __cplusplus
	extern "C" {
#endif

// all "normal" extract operations start here
// -> we want to avoid extracting individual files in ProcessFile() as they are requested,
//    since this would be extremely slow for larger block sizes (but is still optionally possible
//    for TC's sync dirs function et.al.)
wcx_export int __stdcall CloseArchive(HANDLE hArcData) {
    SettingsRead settings;
	WRAPPER* wrapper = reinterpret_cast<WRAPPER*>(hArcData);
	if(!wrapper)
		return E_SMALL_BUF;
	
	
	
	// extraction to temporary dir detected (text search in archive, TC's CBC tools, etc.)
	// -> just clean everything up, as all files should be extracted by now (when requested in ProcessFile())
	if(!wrapper->wrapperdata->test && wrapper->wrapperdata->is_tmp_extract > 0) {
		delete wrapper;
		return 0;
	}
	
	
	if(!wrapper->wrapperdata->self_call_until && wrapper->wrapperdata->all_versions && wrapper->wrapperdata->full_state && wrapper->wrapperdata->full_version_set.size() == 1) {
		const std::wstring& dirname = wrapper->wrapperdata->full_version_map.find(*(wrapper->wrapperdata->full_version_set.begin()))->first;
		if(wrapper->wrapperdata->full_version_map[dirname] == 0) {
			const std::wstring& ws = wrapper->wrapperdata->extractlist.begin()->displayname;
			const string& s = wrapper->wrapperdata->extractlist.begin()->entry->first;
			// we can't report a file path longer than 1024 chars to TC in the first place
			// -> entry would never reach extractlist
			wchar_t buf[sizeof(tHeaderDataExW().FileName) / sizeof(wchar_t)];
			if (!utow_buf(s.c_str(), buf, sizeof(buf) / sizeof(wchar_t))) {
                delete wrapper;
                return E_SMALL_BUF;
            }
			std::wstring ws_org(buf);
			size_t l = ws_org.length() - ws_org.find_first_of('\\') - 1;
			size_t pos = 0;
			while((pos = ws.find(dirname, pos)) != string::npos && (pos + dirname.length() + l + 1) != ws.length())
				pos++;
			if(pos != string::npos && pos) {
				std::wstring ws2((*languagemap)[1040].first);
				ws2 += L"\n";
				ws2 += dirname;
				//ws2.assign(ws, 0, pos);
				if(MessageBox(NULL, ws2.c_str(), L"ZPAQ", MB_YESNOCANCEL|MB_ICONWARNING|MB_DEFBUTTON2) == IDYES) {
					tOpenArchiveDataW ArchiveData;
					ArchiveData.OpenMode = PK_OM_EXTRACT;
					const string& arc = wrapper->jidac->get_arcpath();
					ws2.clear();
					str2wstr__(arc.data(), arc.length(), ws2);
					ws2 += L'\0';
					ArchiveData.ArcName = const_cast<wchar_t*>(ws2.data());

					WRAPPER* wrapper_new = NULL;
					HANDLE* wrapper_new_h = reinterpret_cast<HANDLE*>(&wrapper_new);
					// set flag to non-zero to open the archive in normal view (only showing latest version)
					g_full_version_last = wrapper->wrapperdata->full_version_last;
					*wrapper_new_h = OpenArchiveW(&ArchiveData);

					// reset flag immediately to prevent any unwanted wrong future archive listing
					g_full_version_last = 0;
					if (!wrapper_new) { delete wrapper; return ArchiveData.OpenResult; }
					
					// important to copy the function pointer!
					wrapper_new->wrapperdata->progress_proc = wrapper->wrapperdata->progress_proc;
					// copy the main extraction options, though it's unlikely that
					// the global options changed in the meantime
					wrapper_new->wrapperdata->RESTORE_ADS = wrapper->wrapperdata->RESTORE_ADS;
					wrapper_new->wrapperdata->SET_DIR_DATES = wrapper->wrapperdata->SET_DIR_DATES;
					wrapper_new->wrapperdata->MASK_LETTERS = wrapper->wrapperdata->MASK_LETTERS;
					wrapper_new->wrapperdata->TEXT_SEARCH = wrapper->wrapperdata->TEXT_SEARCH;
					wrapper_new->wrapperdata->ALL_VERSIONS_DATES = wrapper->wrapperdata->ALL_VERSIONS_DATES;
					wrapper_new->wrapperdata->ALL_VERSIONS_CDIR = wrapper->wrapperdata->ALL_VERSIONS_CDIR;
					wrapper_new->wrapperdata->ALL_VERSIONS_CDIR_DELETED = wrapper->wrapperdata->ALL_VERSIONS_CDIR_DELETED;
					wrapper_new->wrapperdata->MASK_EMPTY = wrapper->wrapperdata->MASK_EMPTY;
					
					ws2.assign(ws, 0, pos + dirname.length());
					ws2 += L"\\";
					std::wstring ws3;
					// already clear "old" memory to prevent unnecessary bloat
					delete wrapper;
					//wrapper->wrapperdata->extractlist.clear();
					
					tHeaderDataExW thw;
					int r = 0;
					while(r == 0 && (r = ReadHeaderExW(*wrapper_new_h, &thw)) == 0) {
						ws3 = ws2;
						ws3 += thw.FileName;
						r = ProcessFileW(*wrapper_new_h, PK_EXTRACT, NULL, const_cast<wchar_t*>(ws3.c_str()));
					}
					return CloseArchive(*wrapper_new_h);
				}
			}
		}
	}
	
	
	
	if(wrapper->wrapperdata->extract && wrapper->wrapperdata->extractlist.size()) {
		// user canceled the "file collection" (ProcessFile() loop)
		// but not for "test archive" mode (TC wouldn't show it's own abort message)
		if(wrapper->wrapperdata->canceled && !wrapper->wrapperdata->test) {
			delete wrapper;
			return 0;
		}
		if(wrapper->wrapperdata->progress_proc) {
			wrapper->wrapperdata->last_wstring = L"\r\n";
			wrapper->wrapperdata->last_wstring += (*languagemap)[1001].first;
			wrapper->wrapperdata->progress_proc(const_cast<wchar_t*>(wrapper->wrapperdata->last_wstring.c_str()), -1000);
		}
		
		std::wstring wes;
		int errorcode = 0;
		
		int th = wrapper->wrapperdata->thread_count;
		int mem = th * clevel_mem[COMPRESSION_LEVELS - 1];
		bg_op_check(th, mem, bg_set);
		try {
			errorcode = wrapper->jidac->__extract(wrapper->wrapperdata->test);
		} catch (std::exception& e) {
			string s = e.what();
			str2wstr(s.data(), s.length(), wes, false);
			wes += L"\n";
			errorcode = 1;
		}
		bg_op_check(th, mem, bg_unset);
		
		int cancel = wrapper->wrapperdata->gs_cancel();
		
		const string& es = wrapper->jidac->get_error();
		if(es.length() || wes.length()) {
			errorcode = 1;
			str2wstr(es.data(), es.length(), wes, false);
			std::replace(wes.begin(), wes.end(), L'/', L'\\');
			MessageBox(NULL, wes.c_str(), wrapper->wrapperdata->test ? (*languagemap)[1013].first.c_str() : (*languagemap)[1014].first.c_str(), MB_OK|MB_ICONWARNING);
		}
		
		
		// doesn't seem to trigger TC's abort message
		if(cancel) {
			MessageBox(NULL, wrapper->wrapperdata->test ? (*languagemap)[1012].first.c_str() : (*languagemap)[1011].first.c_str(), (*languagemap)[1010].first.c_str(), MB_OK|MB_ICONWARNING);
			delete wrapper;
			return E_EABORTED;
		}
		
		// important
		const int io_error = wrapper->wrapperdata->extraction_error;
        delete wrapper;
        return io_error ? io_error : (errorcode ? E_ECREATE : 0);
	}
	delete wrapper;
	return 0;
}


// configure Packer
wcx_export void __stdcall ConfigurePacker(HWND Parent, HINSTANCE DllInstance) {
	if (settings_read_depth || !TryAcquireSRWLockExclusive(&settings_lock)) {
        MessageBoxW(Parent, (*languagemap)[5405].first.c_str(), L"ZPAQ-ng", MB_OK | MB_ICONINFORMATION);
        return;
    }
    struct Unlock { Unlock() { ++settings_read_depth; } ~Unlock() { --settings_read_depth; ReleaseSRWLockExclusive(&settings_lock); } } unlock;
    g_hinst = DllInstance;
	INT_PTR nResult;
	WORD id = IDD_OPTIONSDLG + (*languagemap)[LANG_ID_MARK].second[0] - FONT_MIN;
	using SetThreadDpi = HANDLE (WINAPI*)(HANDLE);
    auto setDpi = reinterpret_cast<SetThreadDpi>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext"));
    HANDLE previousDpi = setDpi ? setDpi(reinterpret_cast<HANDLE>(-4)) : nullptr;
    nResult = DialogBox(DllInstance, MAKEINTRESOURCE(id), Parent, (DLGPROC)OptionsDialogProc);
    if (previousDpi) setDpi(previousDpi);
	// we'll probably never fail except when there is no Unicode suport for the box -> Win 9x
	if(nResult <= 0)
		MessageBox(NULL, L"No support for Windows 9x or non-Unicode!", L"ZPAQ", MB_OK|MB_ICONWARNING);
}


// Each WCX job owns its callbacks and archive reservation.
wcx_export int __stdcall GetBackgroundFlags() {
	return BACKGROUND_PACK | BACKGROUND_UNPACK;
}


wcx_export BOOL __stdcall CanYouHandleThisFileW(WCHAR* path) {
    if (!path) return FALSE;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    unsigned char bytes[18];
    DWORD count = 0;
    BOOL ok = ReadFile(file, bytes, sizeof(bytes), &count, nullptr);
    CloseHandle(file);
    if (!ok) return FALSE;
    static const unsigned char tag[] = {0x37,0x6b,0x53,0x74,0xa0,0x31,0x83,0xd3,0x8c,0xb2,0x28,0xb0,0xd3};
    size_t off = count >= sizeof(tag) && memcmp(bytes, tag, sizeof(tag)) == 0 ? sizeof(tag) : 0;
    return count >= off + 5 && memcmp(bytes+off, "zPQ", 3) == 0 &&
           (bytes[off+3] == 1 || bytes[off+3] == 2) && bytes[off+4] == 1;
}

wcx_export BOOL __stdcall CanYouHandleThisFile(char* path) {
    if (!path) return FALSE;
    wchar_t wide[MAX_PATH];
    return MultiByteToWideChar(CP_ACP, 0, path, -1, wide, MAX_PATH) && CanYouHandleThisFileW(wide);
}

wcx_export int __stdcall GetPackerCaps() {
    SettingsRead settings;
	// PK_CAPS_MODIFY so that we can overwrite existing files
	return ((int)PK_CAPS_BY_CONTENT | PK_CAPS_NEW | PK_CAPS_MODIFY | PK_CAPS_MULTIPLE | PK_CAPS_OPTIONS
			| (TEXT_SEARCH ? (PK_CAPS_SEARCHTEXT) : (0)) | PK_CAPS_ENCRYPT);
}


// old ANSI version not supported
wcx_export HANDLE __stdcall OpenArchive(tOpenArchiveData* ArchiveData) {
	ArchiveData->OpenResult = E_UNKNOWN_FORMAT;
	return 0;
}


// 
wcx_export HANDLE __stdcall OpenArchiveW(tOpenArchiveDataW* ArchiveData) {
    SettingsRead settings;
	if(!g_full_version_last && BACKGROUND_WARNING && ArchiveData->OpenMode == PK_OM_EXTRACT) {
		if(!background_msg()) {
			ArchiveData->OpenResult = E_EABORTED;
			return NULL;
		}
	}
	if(!g_full_version_last && MEMORY_WARNING && ArchiveData->OpenMode == PK_OM_EXTRACT) {
		char c[2];
		memcheck(NULL, c[0], c[1]);
		c[0] = 0;
		if(!mem_msg(NULL, c[0], c[1])) {
			//MessageBox(NULL, L"Extraction aborted!", L"Aborted", MB_OK|MB_ICONWARNING);
			ArchiveData->OpenResult = E_EABORTED;
			return NULL;
		}
	}
	
	
	WRAPPER* wrapper = NULL;
	try {
		wrapper = new WRAPPER(ArchiveData->ArcName);
        if (!wrapper->access.acquire(ArchiveData->ArcName, false)) {
            delete wrapper;
            ArchiveData->OpenResult = E_EOPEN;
            return nullptr;
        }
	} catch (std::bad_alloc&) {
		ArchiveData->OpenResult = E_NO_MEMORY;
		return NULL;
	}
	
	if(ArchiveData->OpenMode == PK_OM_EXTRACT)
		wrapper->wrapperdata->extract = true;
	
	std::wstring ws(ArchiveData->ArcName);
	make_long_path(ws);
	
	multipart_check(ws, false, wrapper->wrapperdata->extract);
	
	string s;
	// important to use ZPAQ "non-standard" UTF-16 to UTF-8 recoding,
	// as it will be reversed later on (for file access) with the same encoding assumption
	wstr2str__(ws.data(), ws.length(), s);
	
	wrapper->wrapperdata->RESTORE_ADS = RESTORE_ADS;
	wrapper->wrapperdata->SET_DIR_DATES = SET_DIR_DATES;
	wrapper->wrapperdata->MASK_LETTERS = MASK_LETTERS;
	wrapper->wrapperdata->TEXT_SEARCH = TEXT_SEARCH;
	wrapper->wrapperdata->ALL_VERSIONS_DATES = ALL_VERSIONS_DATES;
	wrapper->wrapperdata->ALL_VERSIONS_CDIR = ALL_VERSIONS_CDIR;
	wrapper->wrapperdata->ALL_VERSIONS_CDIR_DELETED = ALL_VERSIONS_CDIR_DELETED;
	wrapper->wrapperdata->MASK_EMPTY = MASK_EMPTY;
	// is zero, unless we make an recursive/own wcx interface call for optional full version extraction
	wrapper->wrapperdata->self_call_until = g_full_version_last;
	
	std::wstring wes;
	int errorcode = 0;
	bool pw_ask = false;
	try {
		// important to set thw to NULL for OpenArchive
		// -> signal to set index to dt's begining
		errorcode = wrapper->jidac->__list(s.c_str(), NULL);
	} catch (const ArchiveIOError&) { delete wrapper; ArchiveData->OpenResult=E_EREAD; return nullptr; } catch (std::exception& e) {
		string estr = e.what();
		str2wstr(estr.data(), estr.length(), wes, false);
		if(strstr(e.what(), PW_ERROR)) {
			wes += L" " + (*languagemap)[1050].first;
			pw_ask = true;
		}
		wes += L"\n";
		errorcode = -1;
	}
	
	
	const string& es = wrapper->jidac->get_error();
	if(es.length() || wes.length()) {
		errorcode = -1;
		str2wstr(es.data(), es.length(), wes, false);
		std::replace(wes.begin(), wes.end(), L'/', L'\\');
		if(!pw_ask)
			MessageBox(NULL, wes.c_str(), (*languagemap)[1013].first.c_str(), MB_OK|MB_ICONWARNING);
		else {
			string pw;
			
			bool cached = false;
			string hash_cached;
			// ***************caching***************
			if(REMEMBER_PW) {
				cached = (hash_file_attrib(ws, hash_cached) && cache_access(hash_cached, *pwcache, pw, true));
			}
			// ***************caching end***********
			
			INT_PTR nResult = 0;
			if(!cached) {
				append_arc_w_name(pw, ws, false);
				WORD id = IDD_PWDIALOG + (*languagemap)[LANG_ID_MARK].second[0] - FONT_MIN;
				nResult = DialogBoxParam(g_hInstance, MAKEINTRESOURCE(id), NULL, (DLGPROC)PwDialogProc, (LPARAM)&pw);
            if (nResult == IDCANCEL) { delete wrapper; ArchiveData->OpenResult=E_EABORTED; return nullptr; }
			}
			if(cached || (!nResult && pw.length())) {
				wrapper->jidac->__pw(&pw, cached, &hash_cached);
				errorcode = 0;
				wes.clear();
				try {
					errorcode = wrapper->jidac->__list(s.c_str(), NULL);
				} catch (const ArchiveIOError&) { delete wrapper; ArchiveData->OpenResult=E_EREAD; return nullptr; } catch (std::exception& e) {
					string estr = e.what();
					str2wstr(estr.data(), estr.length(), wes, false);
					wes += L"\n";
					errorcode = -1;
				}
				if(es.length() || wes.length()) {
					errorcode = -1;
					// ***************caching***************
					// clear cache when there was wrong pw or other errors
					if(REMEMBER_PW) {
						string stmp;
						cache_access(std::string(), *pwcache, stmp, true, true);
					}
					// ***************caching end***********
					str2wstr(es.data(), es.length(), wes, false);
					std::replace(wes.begin(), wes.end(), L'/', L'\\');
					MessageBox(NULL, wes.c_str(), (*languagemap)[1013].first.c_str(), MB_OK|MB_ICONWARNING);
				}
			}
			else if(!cached && !nResult && !pw.length())
				MessageBox(NULL, wes.c_str(), (*languagemap)[1013].first.c_str(), MB_OK|MB_ICONWARNING);
			else if(!cached) {
				delete wrapper;
				ArchiveData->OpenResult = E_NO_MEMORY;
				return NULL;
			}
		}
	}
	
	
	if(errorcode) {
		ArchiveData->OpenResult = ((errorcode == -1) ? E_BAD_ARCHIVE : E_END_ARCHIVE);
		delete wrapper;
		return NULL;
	}
	
	
	// note: it's actually quite idiotic to return a windows handle (i.e. void**),
	// since in basically every plug-in scenario we just want a simple callback
	// to some data structure address (i.e. void*) on heap (c struct or c++ class, ...),
	// that we'd create with OpenArchive() and delete with CloseArchive()
	// -> use explicit cast to void**
	return reinterpret_cast<HANDLE>(wrapper);
}


// plug-in is Unicode only - works only on NT systems by now
wcx_export int __stdcall PackFiles(char* PackedFile, char* SubPath, char* SrcPath, char* AddList, int Flags) {
	//MessageBox(NULL, L"No support for Windows 9x or non-Unicode!", L"ZPAQ", MB_OK|MB_ICONWARNING);
	return 0;
}


// 
wcx_export int __stdcall PackFilesW(wchar_t* PackedFile, wchar_t* SubPath, wchar_t* SrcPath, wchar_t* AddList, int Flags) {
    SettingsRead settings;
	WRAPPER* wrapper = NULL;
	try {
		wrapper = new WRAPPER(PackedFile);
        if (!wrapper->access.acquire(PackedFile, true)) {
            delete wrapper;
            return E_EOPEN;
        }
	} catch (std::bad_alloc&) {
		return E_NO_MEMORY;
	}
	
	wrapper->wrapperdata->PACK_DISCARD = PACK_DISCARD;
	wrapper->wrapperdata->COMP_BLOCK_STATS = COMP_BLOCK_STATS;
	
	wrapper->wrapperdata->progress_proc = pending_pack_progress;
	
	if (wrapper->wrapperdata->progress_proc &&
		!wrapper->wrapperdata->progress_proc(&(*languagemap)[1006].first[0], 0)) {
		delete wrapper;
		return E_EABORTED;
	}
	wrapper->wrapperdata->last_display = (*languagemap)[1005].first;
	std::deque<PACKdat>& v = wrapper->wrapperdata->packlist;
	
	
	const bool no_paths = !(Flags & PK_PACK_SAVE_PATHS);
	const bool encrypt = (Flags & PK_PACK_ENCRYPT) != 0;
	
	bool STORE_LETTERS_tmp = STORE_LETTERS;
	bool SAVE_ADS_tmp = SAVE_ADS;
	bool ALWAYS_FULL_PATHS_tmp = ALWAYS_FULL_PATHS;
	
	std::wstring ws;
	std::wstring ws2;
	string s3;
	string pw;
	std::wstring wes;
	int errorcode = 0;
	bool pw_ask = false;
	
	WIN32_FILE_ATTRIBUTE_DATA fileInfo;
	
	
	ws = PackedFile;
	if(ws.length() > 4 && (!ws.compare(ws.length() - 4, string::npos, L".exe") || !ws.compare(ws.length() - 4, string::npos, L".EXE"))) {
		std::wstring wt = (*languagemap)[1020].first;
		wt += L"\n" + (*languagemap)[1021].first;
		if(MessageBox(NULL, wt.c_str(), L"ZPAQ", MB_YESNOCANCEL|MB_ICONWARNING) != IDYES) {
			delete wrapper;
			return E_EABORTED;
		}
	}
	make_long_path(ws);
	
	bool arc_exists = GetFileAttributesEx(ws.c_str(), GetFileExInfoStandard, &fileInfo) != 0;
	
	multipart_check(ws, false, false);
	
	// full UTF-8 path for __add()
	string fullpath;
	std::wstring fullpath_w = ws;
	// important to use ZPAQ "non-standard" UTF-16 to UTF-8 recoding,
	// as it will be reversed later on (for file access) with the same encoding assumption
	wstr2str__(ws.data(), ws.length(), fullpath);
	
	
	
	
	
	
	
	
	string until;
	std::wstring SubPath_rest;
	if(USE_ROLLBACK && arc_exists && SubPath && *SubPath) {
		WRAPPER* wrapper_tmp = NULL;
		try {
			wrapper_tmp = new WRAPPER(PackedFile);
		} catch (std::bad_alloc&) {
			delete wrapper;
			return E_NO_MEMORY;
		}
		
		SubPath_rest = SubPath;
		size_t sep = SubPath_rest.find_first_of(L"/\\");
		if(sep != string::npos)
			SubPath_rest.erase(sep);
		bool rollback_found = false;
		
		try {
			rollback_found = wrapper_tmp->jidac->__list_vcompare(fullpath.c_str(), SubPath_rest, until);
		} catch (std::exception& e) {
			string s = e.what();
			str2wstr(s.data(), s.length(), wes, false);
			if(strstr(e.what(), PW_ERROR)) {
				wes += L" " + (*languagemap)[1050].first;
				pw_ask = true;
			}
			wes += L"\n";
			errorcode = 1;
		}
		
		const string& es = wrapper_tmp->jidac->get_error();
		if(es.length() || wes.length()) {
			errorcode = 1;
			str2wstr(es.data(), es.length(), wes, false);
			if(!pw_ask) {
            const int message = wrapper->wrapperdata->source_read_error ? 1061 : (wrapper->wrapperdata->finalizing ? 1063 : 1062);
            wes = (*languagemap)[message].first + L"\n" + fullpath_w + L"\n" + wes;
            MessageBox(NULL, wes.c_str(), (*languagemap)[1060].first.c_str(), MB_OK|MB_ICONWARNING);
        }
			else {
				bool cached = false;
				string hash_cached;
				// ***************caching***************
				if(REMEMBER_PW) {
					cached = (hash_file_attrib(fullpath_w, hash_cached) && cache_access(hash_cached, *pwcache, pw, true));
				}
				// ***************caching end***********
				INT_PTR nResult = 0;
				if(!cached) {
					append_arc_w_name(pw, fullpath_w, false);
					WORD id = IDD_PWDIALOG + (*languagemap)[LANG_ID_MARK].second[0] - FONT_MIN;
					nResult = DialogBoxParam(g_hInstance, MAKEINTRESOURCE(id), NULL, (DLGPROC)PwDialogProc, (LPARAM)&pw);
            if (nResult == IDCANCEL) { delete wrapper_tmp; delete wrapper; return E_EABORTED; }
				}
				if(cached || (!nResult && pw.length())) {
					wrapper_tmp->jidac->__pw(&pw, cached, &hash_cached);
					errorcode = 0;
					wes.clear();
					try {
						rollback_found = wrapper_tmp->jidac->__list_vcompare(fullpath.c_str(), SubPath_rest, until);
					} catch (std::exception& e) {
						string estr = e.what();
						str2wstr(estr.data(), estr.length(), wes, false);
						wes += L"\n";
						errorcode = 1;
					}
					if(es.length() || wes.length()) {
						errorcode = 1;
						// ***************caching***************
						// clear cache when there was wrong pw or other errors
						if(REMEMBER_PW) {
							string stmp;
							cache_access(std::string(), *pwcache, stmp, true, true);
						}
						// ***************caching end***********
						str2wstr(es.data(), es.length(), wes, false);
						MessageBox(NULL, wes.c_str(),  (*languagemap)[1060].first.c_str(), MB_OK|MB_ICONWARNING);
					}
				}
				else if(!cached && !nResult && !pw.length())
					MessageBox(NULL, wes.c_str(), (*languagemap)[1060].first.c_str(), MB_OK|MB_ICONWARNING);
				else if(!cached) {
					delete wrapper;
					delete wrapper_tmp;
					for(size_t i = 0; i < pw.length(); i++)
						pw[i] = 0;
					return E_NO_MEMORY;
				}
			}
		}
		// ***************caching***************
		if(REMEMBER_PW) {
			string hash_cached;
			if(hash_file_attrib(fullpath_w, hash_cached))
				wrapper_tmp->jidac->__pw(&pw, false, &hash_cached, true);
		}
		// ***************caching end***********
		if(errorcode) {
			delete wrapper;
			delete wrapper_tmp;
			return E_ECREATE;
		}
		if(rollback_found) {
			if(MessageBox(NULL, ((*languagemap)[1024].first+L" \n\""+SubPath_rest+L"\"").c_str(), (*languagemap)[1025].first.c_str(), MB_YESNOCANCEL|MB_ICONWARNING|MB_DEFBUTTON2) != IDYES)
				until.clear();
			else {
				SubPath_rest = SubPath;
				SubPath_rest.erase(0, sep);
			}
		}
		delete wrapper_tmp;
		// when using rollback:
		// keep archive "locked" until we open it again, to prevent modifications
		// reason: adding a huge amount of files to 'packdat' might take seconds ... >1 minute
		if(until.length())
			wrapper->wrapperdata->rollback_lock =
				CreateFile(fullpath_w.c_str(), GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
		wes.clear();
		errorcode = 0;
		pw_ask = false;
		pw.clear();
	}
	
	ws = PackedFile;
	make_long_path(ws);
	if(multipart_check(ws, true, false)) {
		delete wrapper;
		return E_EABORTED;
	}
	fullpath.clear();
	fullpath_w = ws;
	// important to use ZPAQ "non-standard" UTF-16 to UTF-8 recoding,
	// as it will be reversed later on (for file access) with the same encoding assumption
	wstr2str__(ws.data(), ws.length(), fullpath);
	
	
	
	
	___WIN32_FIND_STREAM_DATA fsd;
	
	PACKdat packdat;
	size_t alength = 0;
	ULONGLONG next_collection_update = GetTickCount64() + 50;
    while(*AddList) {
        const ULONGLONG now = GetTickCount64();
        if (now >= next_collection_update && wrapper->wrapperdata->progress_proc) {
            next_collection_update = now + 50;
            std::wstring display = AddList;
            display += L"\r\n" + (*languagemap)[1006].first;
            if (!wrapper->wrapperdata->progress_proc(&display[0], 0)) { delete wrapper; return E_EABORTED; }
        }
		// *** internal name ***
		if(SubPath && *SubPath && (!until.length() || SubPath_rest.length())) {
			ws.assign(until.length() ? SubPath_rest : SubPath);
			// append backslash after sub path
			if(ws.length() && ws[ws.length() - 1] != L'\\')
				ws += L'\\';
			// honor ZPAQ "non-standard" UTF-8 encoding for internal file paths
			wstr2str__(ws.data(), ws.length(), packdat.entry);
		}
		ws.assign(AddList);
		// remember for pointer addition below
		alength = ws.length() + 1;
		if(!STORE_LETTERS_tmp)
			clear_drive_unc(ws);
		// "also pack path names" was disabled by user
		// -> store all files in archive's root
		if(no_paths) {
			size_t delim_pos = 0;
			for(delim_pos = ws.length(); delim_pos > 0 && ws[delim_pos-1] != L'\\'; delim_pos--) {}
			ws.erase(0, delim_pos);
			// don't store empty dirs (like TC's internal zip and rar (if configured through TC) does)
			// -> a dir entry would delete ws completely anyway
			//  -> skip complete entry
			if(!ws.length()) {
				AddList += alength;
				continue;
			}
		}
		// honor ZPAQ "non-standard" UTF-8 encoding for internal file paths
		wstr2str__(ws.data(), ws.length(), packdat.entry);
		
		// *** full path for input file ***
		ws.clear();
		if(SrcPath && *SrcPath)
			ws += SrcPath;
		// workaround for pre TC 8.52 when packing from branchview with separate archives
		if(ws.length() && ws[ws.length() - 1] != L'\\')
			ws += L'\\';
		
		
		// forced using full paths in archive -> prefix the clean SrcPath string to packdat.entry
		if(ALWAYS_FULL_PATHS_tmp && !no_paths) {
			ws2 = ws;
			if(!STORE_LETTERS_tmp)
				clear_drive_unc(ws2);
			s3.clear();
			wstr2str__(ws2.data(), ws2.length(), s3);
			packdat.entry.insert(0, s3);
		}
		
		
		ws += AddList;
		packdat.displayname = ws;
		make_long_path(ws);
		if(GetFileAttributesEx(ws.c_str(), GetFileExInfoStandard, &fileInfo)) {
			bool is_dir = false;
			// no reparse points added (another check in scandir() might be redundant)
			if(!(fileInfo.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
				// remove backslash for dir names for now
				// -> zpaq doesn't seem to expect them for external names
				//    (they are added for zpaq internal dir names in scandir() anway)
				if((fileInfo.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && ws[ws.length() - 1] == L'\\') {
					//ws.erase(ws.length() - 1, string::npos);
					is_dir = true;
					packdat.entry.erase(packdat.entry.length() - 1, string::npos);
				}
				wstr2str__(ws.data(), ws.length() - (is_dir ? 1 : 0), packdat.inpath);
				
				v.push_back(packdat);
				
				
				if(ffsw && SAVE_ADS_tmp) {
					HANDLE h = ffsw(ws.c_str(), _FindStreamInfoStandard, &fsd, 0);
					if(h != INVALID_HANDLE_VALUE) {
						do {
							size_t l = wcslen(fsd.cStreamName);
							if(!(l == ((sizeof(ADS_DEFAULT) / sizeof(wchar_t)) - 1)
									&& !memcmp(fsd.cStreamName, ADS_DEFAULT, sizeof(ADS_DEFAULT)))) {
								v.push_back(packdat);
								PACKdat& pd = v[v.size() - 1];
								wstr2str__(fsd.cStreamName, l, pd.entry);
								// no need for new wstring
								pd.displayname = ws;
								// no backslash for dirs for internal name (see above)
								// -> use displayname
								if(packdat.displayname.length() && packdat.displayname[packdat.displayname.length() - 1] == '\\')
									pd.displayname.erase(pd.displayname.length() - 1, string::npos);
								pd.displayname += fsd.cStreamName;
								make_long_path(pd.displayname);
								pd.inpath.clear();
								wstr2str__(pd.displayname.data(), pd.displayname.length(), pd.inpath);
								pd.displayname = packdat.displayname;
							}
						} while(fnsw(h, &fsd));
						FindClose(h);
					}
				}
			}
		}
		
		packdat.clear();
		
		AddList += alength;
	}
	
	// no files to pack left
	if(!v.size()) {
		delete wrapper;
		return E_NO_FILES;
	}
	
	if(no_paths) {
		std::sort(v.begin(), v.end(), PACKdat::s_comp);
		std::deque<PACKdat>::iterator it = std::adjacent_find(v.begin(), v.end(), PACKdat::a_comp);
		if(it != v.end()) {
			std::wstring ws_tmp = (*languagemap)[1022].first;
			ws_tmp += L"\n\n\"";
			// honor ZPAQ "non-standard" UTF-8 encoding for internal file paths
			str2wstr__(it->entry.data(), it->entry.length(), ws_tmp);
			ws_tmp += L"\"\n...\n\n\n" + (*languagemap)[1003].first;
			MessageBox(NULL, ws_tmp.c_str(), (*languagemap)[1023].first.c_str(), MB_OK|MB_ICONERROR);
			delete wrapper;
			return 0;
		}
	}
	
	
	
	
	
	if(encrypt && !arc_exists) {
		append_arc_w_name(pw, fullpath_w, true);
		INT_PTR nResult;
		WORD id = IDD_PWDIALOG + (*languagemap)[LANG_ID_MARK].second[0] - FONT_MIN;
		nResult = DialogBoxParam(g_hInstance, MAKEINTRESOURCE(id), NULL, (DLGPROC)PwDialogProc, (LPARAM)&pw);
            if (nResult == IDCANCEL) { delete wrapper; return E_EABORTED; }
		if(!nResult) {
			if(!pw.length()) {
				/*if(MessageBox(NULL, L"Password empty?", L"", MB_YESNO|MB_ICONWARNING) != IDYES) {
					delete wrapper;
					return E_EABORTED;
				}*/
			}
			else
				wrapper->jidac->__pw(&pw);
		}
		else {
			delete wrapper;
			for(size_t i = 0; i < pw.length(); i++)
				pw[i] = 0;
			return E_NO_MEMORY;
		}
	}
	
	
	std::stringstream ss_level;
	const auto& operation = *wrapper->wrapperdata;
    ss_level << (operation.compression_level);
	if(wrapper->wrapperdata->block_size != BLOCK_SIZE_DEFAULT)
		ss_level << wrapper->wrapperdata->block_size;
	
	
	
	if(BACKGROUND_WARNING) {
		if(!background_msg()) {
			delete wrapper;
			return E_EABORTED;
		}
	}
	
	if(MEMORY_WARNING) {
		char c[2];
		memcheck(NULL, c[0], c[1]);
		c[1] = 0;
		if(!mem_msg(NULL, c[0], c[1])) {
			delete wrapper;
			return E_EABORTED;
		}
	}
	
	if(until.length() && wrapper->wrapperdata->rollback_lock != INVALID_HANDLE_VALUE) {
		CloseHandle(wrapper->wrapperdata->rollback_lock);
		wrapper->wrapperdata->rollback_lock = INVALID_HANDLE_VALUE;
	}
	
	
	int th = wrapper->wrapperdata->thread_count;
	int mem = th * clevel_mem[wrapper->wrapperdata->compression_level];
	bg_op_check(th, mem, bg_set);
	
	try {
		errorcode = wrapper->jidac->__add(fullpath.c_str(), ss_level.str().c_str(), until);
	} catch (std::exception& e) {
		string s = e.what();
		str2wstr(s.data(), s.length(), wes, false);
		if(strstr(e.what(), PW_ERROR) && arc_exists) {
			wes += L" " + (*languagemap)[1050].first;
			pw_ask = true;
		}
		wes += L"\n";
		errorcode = 1;
	}
	bg_op_check(th, mem, bg_unset);
	
	
	int cancel = wrapper->wrapperdata->gs_cancel();
	
	const string& es = wrapper->jidac->get_error();
	if(!cancel && (es.length() || wes.length())) {
		errorcode = 1;
		str2wstr(es.data(), es.length(), wes, false);
		// no need, since jidac.archive is already winpath
		//std::replace(wes.begin(), wes.end(), L'/', L'\\');
		if(!pw_ask) {
            const int message = wrapper->wrapperdata->source_read_error ? 1061 : (wrapper->wrapperdata->finalizing ? 1063 : 1062);
            wes = (*languagemap)[message].first + L"\n" + fullpath_w + L"\n" + wes;
            MessageBox(NULL, wes.c_str(), (*languagemap)[1060].first.c_str(), MB_OK|MB_ICONWARNING);
        }
		else {
			pw.clear();
			
			bool cached = false;
			string hash_cached;
			// ***************caching***************
			if(arc_exists && REMEMBER_PW) {
				cached = (hash_file_attrib(fullpath_w, hash_cached) && cache_access(hash_cached, *pwcache, pw, true));
			}
			// ***************caching end***********
			
			
			
			
			
			
			
			
			
			INT_PTR nResult = 0;
			if(!cached) {
				append_arc_w_name(pw, fullpath_w, false);
				WORD id = IDD_PWDIALOG + (*languagemap)[LANG_ID_MARK].second[0] - FONT_MIN;
				nResult = DialogBoxParam(g_hInstance, MAKEINTRESOURCE(id), NULL, (DLGPROC)PwDialogProc, (LPARAM)&pw);
            if (nResult == IDCANCEL) { delete wrapper; return E_EABORTED; }
			}
			if(cached || (!nResult && pw.length())) {
				wrapper->jidac->__pw(&pw, cached, &hash_cached);
				errorcode = 0;
				wes.clear();
				bg_op_check(th, mem, bg_set);
				try {
					errorcode = wrapper->jidac->__add(fullpath.c_str(), ss_level.str().c_str(), until);
				} catch (std::exception& e) {
					string estr = e.what();
					str2wstr(estr.data(), estr.length(), wes, false);
					wes += L"\n";
					errorcode = 1;
				}
				bg_op_check(th, mem, bg_unset);
				if(es.length() || wes.length()) {
					errorcode = 1;
					// ***************caching***************
					// clear cache when there was wrong pw or other errors
					if(REMEMBER_PW) {
						string stmp;
						cache_access(std::string(), *pwcache, stmp, true, true);
					}
					// ***************caching end***********
					str2wstr(es.data(), es.length(), wes, false);
					//std::replace(wes.begin(), wes.end(), L'/', L'\\');
					MessageBox(NULL, wes.c_str(),  (*languagemap)[1060].first.c_str(), MB_OK|MB_ICONWARNING);
				}
			}
			else if(!cached && !nResult && !pw.length())
				MessageBox(NULL, wes.c_str(), (*languagemap)[1060].first.c_str(), MB_OK|MB_ICONWARNING);
			else if(!cached) {
				delete wrapper;
				for(size_t i = 0; i < pw.length(); i++)
					pw[i] = 0;
				return E_NO_MEMORY;
			}
		}
	}
	
	
	
	// ***************caching***************
	// cache pw after any write operation (no matter if successful or not),
	// so that we could open it afterwards w/o asking for it (new file attributes due to write)
	if(REMEMBER_PW) {
		string hash_cached;
		if(hash_file_attrib(fullpath_w, hash_cached))
			wrapper->jidac->__pw(&pw, false, &hash_cached, true);
	}
	// ***************caching end***********
	
	
	// important
	const int packing_error = wrapper->wrapperdata->packing_error;
    const bool read_failed = wrapper->wrapperdata->source_read_error;
	delete wrapper;
	if (packing_error) return packing_error;
    if (read_failed) return E_EREAD;
	
	// 
	if(cancel) {
		return E_EABORTED;
	}
	
	if(!errorcode)
		return 0;
	else
		return (arc_exists ? E_EWRITE : E_ECREATE);
	
}


// old ANSI version not supported
wcx_export int __stdcall ProcessFile(HANDLE hArcData, int Operation, char* DestPath, char* DestName) {
	return E_BAD_ARCHIVE;
}


// 
wcx_export int __stdcall ProcessFileW(HANDLE hArcData, int Operation, wchar_t* DestPath, wchar_t* DestName) {
    SettingsRead settings;
	WRAPPER* wrapper = reinterpret_cast<WRAPPER*>(hArcData);
	if(!wrapper)
		return E_SMALL_BUF;
	
	WRAPPERdata& wdat = *(wrapper->wrapperdata);
	
	bool last_was_dir = wdat.last_wstring[wdat.last_wstring.length() - 1] == L'\\';
	
	if(wdat.extract) {
		wdat.last_wstring += L"\r\n" + (*languagemap)[1000].first;
		if(wdat.progress_proc) {
			bool canceled = wdat.progress_proc(const_cast<wchar_t*>(wdat.last_wstring.c_str()), -1000) == 0;
			if(canceled)
				wdat.canceled++;
		}
	}
	
	if(Operation == PK_SKIP)
		return 0;
	
	bool test = Operation == PK_TEST;
	
	
	// assuming test flag is set for all files for that ReadHeader/ProcessFile loop
	wdat.test = test;
	
	
	
	// until_dummy_count non-zero -> we just reported a dummy file in ReadHeaderEx
	if(!wdat.self_call_until && wdat.all_versions && wdat.until_dummy_count) {
		// ***************caching***************
		// cache state of -until option for this archive
		// (always last extracted dummy file number will be cached)
		string hash;
		std::wstring ws;
		string v(reinterpret_cast<char*>(&wdat.until_dummy_count), sizeof(size_t));
		const string& s = wrapper->jidac->get_arcpath();
		// honor ZPAQ "non-standard" UTF-8 encoding for internal file paths
		str2wstr__(s.data(), s.length(), ws);
		if(hash_file_attrib(ws, hash))
			cache_access(hash, *untilcache, v, false);
		// ***************caching end***********
		return 0;
	}
	
	
	
	
	// we assume TC means the file name returned by previous ReadHeaderEx call,
	// since TC, for unknown reason, doesn't provide the target name separated from
	// archive's internal file path/name
	// -> might be dangerous if TC ever changes this, or compatible wcx-interface
	//    programs don't follow that very rule
	EXTRACTdat extractdat;
	
	
	size_t l_last = wdat.last_entry->first.length();
	// we can safely assume that TC can only extract to one location at once
	// (otherwise a new archive request with a new "handle" is created anyway)
	// -> one check for the first file through check_ads_support() is enough
	//    to check for ADS support, to possibly disable ADS file extraction to e.g. FAT systems
	bool supports_ads = false;
	
	if(!test) {
		
		// map to check later for optional single version extraction (ask user)
		// -> cancel if already more than one version was requested for extraction
		// -> archives with only one version would get negative values (unsigned int wrap around)
		//    due to not being incremented in list()
		//    -> would never trigger anything in CloseArchive()
		if(!wdat.self_call_until && wdat.all_versions && wdat.full_state && wdat.full_version_set.size() < 2 && !last_was_dir) {
			std::wstring ws(wdat.last_wstring, 0, wdat.last_wstring.find_first_of(L'\\'));
			wdat.full_version_map[ws] -= 1;
			wdat.full_version_set.insert(ws);
		}
		
		
		// no need for new string (displayname is overwritten below anyway)
		if(DestPath) {
			extractdat.displayname += DestPath;
			// does this actually happen when having separate path and filename?
			// (never seen TC separate this anyway)
			if(extractdat.displayname.length() && extractdat.displayname[extractdat.displayname.length() - 1] != L'\\')
				extractdat.displayname += L'\\';
		}
		extractdat.displayname += DestName;
		
		
		// we're only here if not testing the archive and for the first file that is not skipped
		// -> one check for the temp dir being the extraction target is enough to know that TC is 
		//    most likely doing either a text search, a content compare (sync dirs tool) or extracting a single file
		//    temporary (viewing in Lister or external editor);
		//    as we can assume that the target base dir is the same for all processed files for the archive
		if(wdat.TEXT_SEARCH && !wdat.is_tmp_extract) {
			DWORD ret = 0;
			//ret = GetEnvironmentVariable();
			wchar_t tmp_buf[2048];
			ret = GetTempPath(sizeof(tmp_buf) / sizeof(wchar_t), tmp_buf);
			if(!ret)
				wdat.is_tmp_extract = -1;
			else {
				
				wdat.is_tmp_extract = (wcsstr(extractdat.displayname.c_str(), tmp_buf)) ? (1) : (-1);
				
				//MessageBox(NULL, extractdat.displayname.c_str(), wdat.is_tmp_extract == 1 ? L"Yes" : L"No", MB_OK|MB_ICONWARNING);
				
				
			}
		}
		
		
		
		
		
		
		
		make_long_path(extractdat.displayname);
		// honor ZPAQ "non-standard" UTF-8 encoding for internal file paths
		wstr2str__(extractdat.displayname.data(), extractdat.displayname.length(), extractdat.outpath);
		supports_ads = wdat.check_ads_support(extractdat.displayname);
		// TC seems to ALWAYS create emty dir on it's own, so it will probably
		// never trigger
		// -> that way there's NO chance to set stored dir timestamp for empty dirs
		if(l_last && wdat.last_entry->first[l_last - 1] == '/'
				&& extractdat.outpath[extractdat.outpath.length() - 1] != '\\')
			extractdat.outpath += '\\';
		// might not be necessary, since it's reversed in OutputFile through utow() anyway
		std::replace(extractdat.outpath.begin(), extractdat.outpath.end(), '\\', '/');
	}
	else
		extractdat.outpath = wdat.last_entry->first;
	
	extractdat.entry = wdat.last_entry;
	//extractdat.displayname = wrapper->wrapperdata.last_wstring;
	if(!test) {
		extractdat.displayname.clear();
		if(DestPath)
			extractdat.displayname += DestPath;
		extractdat.displayname += DestName;
	}
	else {
		const string& s = wdat.last_entry->first;
		extractdat.displayname.clear();
		str2wstr__(s.data(), s.length(), extractdat.displayname);
	}
	
	wdat.extractlist.push_back(extractdat);
	
	
	
	if((test || wdat.RESTORE_ADS) && !wdat.ads_map.empty() && (test || supports_ads)) {
		string str = wdat.last_entry->first;
		// ADS for dirs can't have trailing (back)slash before colon
		if(extractdat.outpath.length() && extractdat.outpath[extractdat.outpath.length() - 1] == '/') {
			extractdat.outpath.erase(extractdat.outpath.length() - 1, string::npos);
			str.erase(str.length() - 1, string::npos);
		}
		map<string,DTMap::iterator>::iterator it;
		bool end = false;
		while(!end) {
			it = wdat.ads_map.lower_bound(str);
			if(it != wdat.ads_map.end() && it->first.length() > str.length()
					&& !it->first.compare(0, str.length(), str)) {
				extractdat.entry = it->second;
				wdat.extractlist.push_back(extractdat);
				
				wdat.extractlist.back().outpath.append(it->first, str.length(), string::npos);
				make_long_path_int(wdat.extractlist.back().outpath);
				
				wdat.ads_map.erase(it);
			}
			else
				end = true;
		}
	}
	
	
	
	// extraction to temporary dir detected (text search in archive, TC's CBC tools, etc.)
	// -> extract all files as requested, even though it is (very) slow for large block sizes
	//    (possibly decompressing a block almost completely again for each file)
	if(!test && wdat.is_tmp_extract > 0) {
		
		// we probably don't need our own abort message in the case of temp. files
		if(wdat.canceled)
			return E_EABORTED;
		
		
		std::wstring wes;
		int errorcode = 0;
		
		int th = wrapper->wrapperdata->thread_count;
		int mem = th * clevel_mem[COMPRESSION_LEVELS - 1];
		bg_op_check(th, mem, bg_set);
		
		// we need to clear the "read only" flag before overwriting an existing file
		// (TC seems to use the same file all over again for text search in archives)
		std::wstring ws = utow(wdat.extractlist.front().outpath.c_str(), true);
		DWORD attrib = GetFileAttributes(ws.c_str());
		if(attrib != INVALID_FILE_ATTRIBUTES && !(attrib & FILE_ATTRIBUTE_DIRECTORY) && (attrib & FILE_ATTRIBUTE_READONLY))
			SetFileAttributes(ws.c_str(), (attrib ^ FILE_ATTRIBUTE_READONLY));
		
		try {
			errorcode = wrapper->jidac->__extract(wrapper->wrapperdata->test);
		} catch (std::exception& e) {
			string s = e.what();
			str2wstr(s.data(), s.length(), wes, false);
			wes += L"\n";
			errorcode = 1;
		}
		bg_op_check(th, mem, bg_unset);
		
		int cancel = wrapper->wrapperdata->gs_cancel();
		
		const string& es = wrapper->jidac->get_error();
		if(es.length() || wes.length()) {
			errorcode = 1;
			str2wstr(es.data(), es.length(), wes, false);
			std::replace(wes.begin(), wes.end(), L'/', L'\\');
			MessageBox(NULL, wes.c_str(), (*languagemap)[1014].first.c_str(), MB_OK|MB_ICONWARNING);
		}
		
		
		if(cancel) {
			// we probably don't need an abort message in the case of temp. files
			//MessageBox(NULL, (*languagemap)[1011].first.c_str(), (*languagemap)[1010].first.c_str(), MB_OK|MB_ICONWARNING);
			return E_EABORTED;
		}
		
		
		if (wdat.extraction_error) return wdat.extraction_error;
		return errorcode ? E_ECREATE : 0;
		
	}
	
	
	return 0;
}


// dummy
wcx_export int __stdcall ReadHeader(HANDLE hArcData, tHeaderData* HeaderData) {
	return E_BAD_ARCHIVE;
}


// dummy
wcx_export int __stdcall ReadHeaderEx(HANDLE hArcData, tHeaderDataEx* HeaderDataEx) {
	return E_BAD_ARCHIVE;
}


// 
wcx_export int __stdcall ReadHeaderExW(HANDLE hArcData, tHeaderDataExW* thw) {
    SettingsRead settings;
	WRAPPER* wrapper = reinterpret_cast<WRAPPER*>(hArcData);
	// no reasonable errorcode for such occasion...
	if(!wrapper)
		return E_SMALL_BUF;
	if (!thw) return E_SMALL_BUF;
	memset(thw->Reserved, 0, sizeof(thw->Reserved));
	int errorcode = wrapper->jidac->__list(NULL, thw);
	if(!errorcode)
		return 0;
	// 1 for end of file list, negative for different errors
	else if(errorcode > 0)
		return E_END_ARCHIVE;
	else
		return E_BAD_ARCHIVE;
}


// dummy
wcx_export void __stdcall SetChangeVolProc(HANDLE hArcData, tChangeVolProc pChangeVolProc1) {
	return;
}


// dummy
wcx_export void __stdcall SetChangeVolProcW(HANDLE hArcData, tChangeVolProcW pChangeVolProc1) {
	return;
}


// we might omit that function and put the stuff in the dllmain function
// but TC guarantees to call it before any other operation;
// if not being called before any other plug-in operation, the default options (incl. default language) will apply
wcx_export void __stdcall PackSetDefaultParams(PackDefaultParamStruct* dps) {
    SettingsRead settings;
	// allow only one call per DLL load lifetime (reason: global option values need to stay at their defaults for
	// possible ini key creation)
	static char call_count = 0;
	if(call_count)
		return;
	call_count++;
	
	ini_path = *dllpath + INI_FILENAME;
	DWORD attributes = GetFileAttributesW(ini_path.c_str());
	if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
		ini_path.clear();
		if (dps && dps->DefaultIniName[0]) {
			size_t length = 0;
			while (length < sizeof(dps->DefaultIniName) && dps->DefaultIniName[length]) ++length;
			str2wstr(dps->DefaultIniName, length, ini_path, true);
		}
	}
	
	CSimpleIniA legacy_profile;
	if (!ini_path.empty()) legacy_profile.LoadFile(ini_path.c_str());
	load_ini_key_bool(PREFERREDKEYNAME_ALLVERSIONS, ALL_VERSIONS, ALL_VERSIONS);
	load_ini_key_bool(PREFERREDKEYNAME_FORCEADDIDENTICAL, FORCE_ADD_IDENT, FORCE_ADD_IDENT);
	load_ini_key_bool(PREFERREDKEYNAME_STORELETTERS, STORE_LETTERS, STORE_LETTERS);
	load_ini_key_bool(PREFERREDKEYNAME_MEMORYWARNING, MEMORY_WARNING, MEMORY_WARNING);
	load_ini_key_bool(PREFERREDKEYNAME_BACKGROUNDWARNING, BACKGROUND_WARNING, BACKGROUND_WARNING);
	load_ini_key_bool(PREFERREDKEYNAME_SETDIRDATES, SET_DIR_DATES, SET_DIR_DATES);
	load_ini_key_bool(PREFERREDKEYNAME_MASKLETTERS, MASK_LETTERS, MASK_LETTERS);
	load_ini_key_bool(PREFERREDKEYNAME_TEXT_SEARCH, TEXT_SEARCH, TEXT_SEARCH);
	load_ini_key_bool(PREFERREDKEYNAME_ALLVERSIONSDATES, ALL_VERSIONS_DATES, ALL_VERSIONS_DATES);
	load_ini_key_bool(PREFERREDKEYNAME_DEFAULTVIEW, ALL_VERSIONS_CDIR, ALL_VERSIONS_CDIR);
	load_ini_key_bool(PREFERREDKEYNAME_DEFAULTVIEW_DELETED, ALL_VERSIONS_CDIR_DELETED, ALL_VERSIONS_CDIR_DELETED);
	load_ini_key_bool(PREFERREDKEYNAME_MASKEMPTY, MASK_EMPTY, MASK_EMPTY);
	load_ini_key_bool(PREFERREDKEYNAME_SAVEADS, SAVE_ADS, SAVE_ADS);
	load_ini_key_bool(PREFERREDKEYNAME_RESTOREADS, RESTORE_ADS, RESTORE_ADS);
	load_ini_key_bool(PREFERREDKEYNAME_KEEP_DELETED, KEEP_DELETED, KEEP_DELETED);
	load_ini_key_bool(PREFERREDKEYNAME_USE_ROLLBACK, USE_ROLLBACK, USE_ROLLBACK);
	load_ini_key_bool(PREFERREDKEYNAME_PACK_DISCARD, PACK_DISCARD, PACK_DISCARD);
	load_ini_key_bool(PREFERREDKEYNAME_COMP_BLOCK_STATS, COMP_BLOCK_STATS, COMP_BLOCK_STATS);
	load_ini_key_bool(PREFERREDKEYNAME_BLOCK_SIZE_OVR, BLOCK_SIZE_OVR, BLOCK_SIZE_OVR);
	load_ini_key_bool(PREFERREDKEYNAME_FULL_STATE_EXTRACT, FULL_STATE_EXTRACT, FULL_STATE_EXTRACT);
	load_ini_key_bool(PREFERREDKEYNAME_ALWAYS_FULL_PATHS, ALWAYS_FULL_PATHS, ALWAYS_FULL_PATHS);
	// **********
	// special case for cache options: only actual value of "1" allowed in ini, otherwise the default "0" stays
	// (boolean-like for now, but possible extension in the future to allow more than one entry in cache)
	load_ini_key_int(PREFERREDKEYNAME_REMEMBER_PW, reinterpret_cast<int*>(&REMEMBER_PW), 1, 1, static_cast<int>(REMEMBER_PW));
	load_ini_key_int(PREFERREDKEYNAME_CUSTOM_UNTIL_LISTING, reinterpret_cast<int*>(&CUSTOM_UNTIL_LISTING), 1, 1, static_cast<int>(CUSTOM_UNTIL_LISTING));
	// **********
	load_ini_key_int(PREFERREDKEYNAME_COLOR1, reinterpret_cast<int*>(&COLOR1), 0, 0xFFFFFF, static_cast<int>(COLOR1));
	load_ini_key_int(PREFERREDKEYNAME_COLOR2, reinterpret_cast<int*>(&COLOR2), 0, 0xFFFFFF, static_cast<int>(COLOR2));
	load_ini_key_int(PREFERREDKEYNAME_THREADS, &U_THREADS, 1, numberOfProcessors(), U_THREADS);
	load_ini_key_int(L"FranzEncoder", &U_FRANZ, 0, 1, 0);
    load_ini_key_int(PREFERREDKEYNAME_CLEVEL, &U_CLEVEL, 0, U_FRANZ ? 6 : 5, 1);
    wchar_t preset[32] = {};
    GetPrivateProfileStringW(PREFERREDSECNAME, L"EncoderPresetV1", L"", preset, 32, ini_path.c_str());
    const std::wstring saved(preset);
    const bool franz = saved.compare(0, 6, L"franz:") == 0;
    const size_t prefix = franz ? 6 : 8;
    if ((franz || saved.compare(0, 8, L"classic:") == 0) && saved.size() == prefix+1 &&
        saved.back() >= L'0' && saved.back() <= (franz ? L'6' : L'5')) {
        U_FRANZ = franz;
        U_CLEVEL = saved.back()-L'0';
    }
	// **********
	const int DEFAULT_INI_INT = 0x0FFFFFFF;
	UINT option_int = GetPrivateProfileIntW(PREFERREDSECNAME, PREFERREDKEYNAME_BLOCKSIZE, DEFAULT_INI_INT, ini_path.c_str());
	if(option_int == DEFAULT_INI_INT)
		write_ini_ascii(PREFERREDKEYNAME_BLOCKSIZE, BLOCK_SIZE_DEFAULT_STR);
	else if(option_int == BLOCK_SIZE_DEFAULT || (option_int >= 0 && option_int <= (BLOCK_SIZE_OVR ? BLOCK_SIZE_MAX_HIDDEN : BLOCK_SIZE_MAX)))
		U_BLOCKSIZE = static_cast<int>(option_int);
	// **********
	option_int = GetPrivateProfileIntW(PREFERREDSECNAME, PREFERREDKEYNAME_MPART_DIGITS, DEFAULT_INI_INT, ini_path.c_str());
	if(option_int == DEFAULT_INI_INT)
		write_ini_ascii(PREFERREDKEYNAME_MPART_DIGITS, "0");
	else if(!option_int || (option_int >= MPART_DIGITS_MIN && option_int <= MPART_DIGITS_MAX))
		MPART_DIGITS = static_cast<size_t>(option_int);
	
	
	
	// load and parse language file, if available and usable
	std::wstring ws;
	bool def_found = false;
	std::map<short,lang_pair> lmap_tmp;
	CSimpleIniA ini1(true, false, false);
	if(ini1.LoadFile((*dllpath + LANGUAGE_FILENAME).c_str()) == SI_OK) {
		string s_tmp;
		std::stringstream ss;
		CSimpleIniA::TNamesDepend sec_list;
		ini1.GetAllSections(sec_list);
		for(CSimpleIniA::TNamesDepend::iterator s_it = sec_list.begin(); s_it != sec_list.end(); ++s_it) {
			lmap_tmp.clear();
			for(std::map<short,lang_pair>::iterator it = languagemap->begin(); it != languagemap->end(); ++it) {
				if(it->first == LANG_ID_MARK) {
					long ll = ini1.GetLongValue(s_it->pItem, SECNAME_FONT, FONT_MIN, NULL);
					ll = ((ll < FONT_MIN) ? FONT_MIN : ((ll > FONT_MAX) ? FONT_MAX : ll));
					s_tmp =  static_cast<char>(ll);
					ws.clear();
					str2wstr(s_it->pItem, strlen(s_it->pItem), ws, false);
					lmap_tmp[it->first] = lang_pair(ws, s_tmp);
				}
				else {
					ss.str(string());
					ss << it->first;
					s_tmp = ini1.GetValue(s_it->pItem, ss.str().c_str(), "", NULL);
					if(s_tmp.length()) {
						ws.clear();
						str2wstr(s_tmp.data(), s_tmp.length(), ws, false);
						lmap_tmp[it->first] = lang_pair(ws, s_tmp);
					}
					else
						lmap_tmp[it->first] = it->second;
				}
			}
			// overwrite default lang entries if section is present in ini
			if(strlen(s_it->pItem) == (sizeof(DEFAULT_LANGUAGE) - 1)
					&& !memcmp(DEFAULT_LANGUAGE, s_it->pItem, sizeof(DEFAULT_LANGUAGE))
					&& languages->size()) {
				(*languages)[0] = lmap_tmp;
				def_found = true;
			}
			else
				languages->push_back(lmap_tmp);
		}
	}
	ini1.Reset();
	std::sort(languages->begin(), languages->end(), lang_id_compare);
	
	// check if language name from ini file is available
	bool lang_found = false;
	ws = read_ini_text(PREFERREDKEYNAME_LANGUAGE, legacy_profile);
	if (!ws.empty()) {
		size_t i = 0;
		while(i < languages->size() && !lang_found) {
			if(ws == (*languages)[i][LANG_ID_MARK].first)
				lang_found = true;
			else
				i++;
		}
		if(lang_found)
			*languagemap = (*languages)[i];
	}
	// default language is always sorted to front position due to lang_id_compare
	if(!lang_found && def_found)
		*languagemap = (*languages)[0];
	
	// un-escape newlines and tabulators (only for tooltip strings for now)
	for(std::vector<std::map<short,lang_pair> >::iterator it2 = languages->begin(); it2 != languages->end(); ++it2)
		lmap_unescape(*it2, 5000, 6000);
	lmap_unescape(*languagemap, 5000, 6000);
	
	
	auto load_directory_name = [&](const wchar_t* key, std::wstring& name) {
		std::wstring saved = read_ini_text(key, legacy_profile);
		if (!saved.empty()) {
			custom_name_sweep(saved);
			name.swap(saved);
		}
	};
	load_directory_name(PREFERREDKEYNAME_DATESTRING, *CUSTOM_VNAME);
	load_directory_name(PREFERREDKEYNAME_DEFAULTVIEWSTRING, *CUSTOM_CNAME);
	load_directory_name(PREFERREDKEYNAME_UNTILSTRING, *CUSTOM_UNAME);
}


// dummy
wcx_export void __stdcall SetProcessDataProc(HANDLE hArcData, tProcessDataProc pProcessDataProc) {

	return;
}


// get the function pointer
wcx_export void __stdcall SetProcessDataProcW(HANDLE hArcData, tProcessDataProcW pProcessDataProc) {
	// TC registers packing callbacks on the calling thread before PackFilesW.
	if(hArcData && hArcData != INVALID_HANDLE_VALUE) {
		WRAPPER* wrapper = reinterpret_cast<WRAPPER*>(hArcData);
		wrapper->wrapperdata->progress_proc = pProcessDataProc;
	}
	else pending_pack_progress = pProcessDataProc;
	return;
}

#ifdef __cplusplus
	}
#endif








// set and activate default language strings;
// it's probably not the best solution to hard-code all strings,
// but using Windows string resources is quite cumbersome as well
void language_prepare() {
	(*languagemap)[1006] = str_pair(L"Collecting files");
	(*languagemap)[1004] = str_pair(L"Finalizing snapshot");
	(*languagemap)[1005] = str_pair(L"Writing archive data");
	(*languagemap)[10] = str_pair(L"OK");
	(*languagemap)[20] = str_pair(L"Cancel");
	(*languagemap)[50] = str_pair(L"ZPAQ Password");
	(*languagemap)[60] = str_pair(L"ZPAQ Settings");
	(*languagemap)[110] = str_pair(L"Enter password for the");
	(*languagemap)[111] = str_pair(L"NEW");
	(*languagemap)[112] = str_pair(L"EXISTING");
	(*languagemap)[113] = str_pair(L"archive:");
	(*languagemap)[115] = str_pair(L"Password:");
	(*languagemap)[116] = str_pair(L"Repeat:");
	(*languagemap)[120] = str_pair(L"Password encoding");
	(*languagemap)[121] = str_pair(L"default UTF-8");
	(*languagemap)[122] = str_pair(L"ANSI");
	(*languagemap)[123] = str_pair(L"OEM");
	(*languagemap)[130] = str_pair(L"Enter a password (or cancel)!");
	(*languagemap)[131] = str_pair(L"Passwords don't match!");
	(*languagemap)[200] = str_pair(L"Archive");
	(*languagemap)[201] = str_pair(L"Compression method/level");
	(*languagemap)[202] = str_pair(L"Force content compare for identical files");
	(*languagemap)[203] = str_pair(L"Store drive letter / UNC name in path, when possible");
	(*languagemap)[204] = str_pair(L"Store NTFS Alternate Data Streams");
	(*languagemap)[205] = str_pair(L"Don't mark files found only in the last update as deleted");
	(*languagemap)[206] = str_pair(L"Block size");
	(*languagemap)[207] = str_pair(L"Use default size");
	(*languagemap)[208] = str_pair(L"Always store full paths");
	(*languagemap)[210] = str_pair(L"List / decompress");
	(*languagemap)[211] = str_pair(L"Show all archive versions");
	(*languagemap)[212] = str_pair(L"Show archive version names as detailed timestamp");
	(*languagemap)[213] = str_pair(L"Mask stored drive letters / UNC names");
	(*languagemap)[214] = str_pair(L"Extract and set directory timestamps, if stored");
	(*languagemap)[215] = str_pair(L"Extract NTFS Alternate Data Streams, when possible");
	(*languagemap)[216] = str_pair(L"Mask empty archive versions");
	(*languagemap)[217] = str_pair(L"Show the default archive view in extra dir");
	(*languagemap)[218] = str_pair(L"Include deleted files");
	(*languagemap)[219] = str_pair(L"Show dir for customizable \"-until\" archive view");
	(*languagemap)[220] = str_pair(L"Threads");
	(*languagemap)[230] = str_pair(L"Advanced");
	(*languagemap)[231] = str_pair(L"Warn about memory requirements");
	(*languagemap)[232] = str_pair(L"Keep last used archive password in memory");
	(*languagemap)[233] = str_pair(L"Support archive rollback when packing");
	(*languagemap)[234] = str_pair(L"Warn about pending parallel / background operations");
	(*languagemap)[235] = str_pair(L"Canceling a pack process discards current archive update");
	(*languagemap)[236] = str_pair(L"Show block stats when packing");
	(*languagemap)[250] = str_pair(L"Check \"Encrypt\" in \"Pack");
	(*languagemap)[251] = str_pair(L"files\" to set password");
	(*languagemap)[260] = str_pair(L"History");
	(*languagemap)[261] = str_pair(L"Unpacking");
	(*languagemap)[270] = str_pair(L"Support full archive state extraction");
	(*languagemap)[271] = str_pair(L"Support content search in archives");
	(*languagemap)[300] = str_pair(L"MB for current compression level");
	(*languagemap)[301] = str_pair(L"up to");
	(*languagemap)[302] = str_pair(L"MB for decompressing any archive");
	(*languagemap)[310] = str_pair(L"System CPUs:");
	(*languagemap)[311] = str_pair(L"(32-bit: limited to 2)");
	(*languagemap)[312] = str_pair(L"Physical:");
	(*languagemap)[320] = str_pair(L"Language");
	(*languagemap)[330] = str_pair(L"(store / dedupe only)");
	(*languagemap)[331] = str_pair(L"(slow)");
	(*languagemap)[332] = str_pair(L"(very slow)");
	(*languagemap)[340] = str_pair(L"Multi-part detection");
	(*languagemap)[341] = str_pair(L"Minimum digits");
	(*languagemap)[342] = str_pair(L"no detection");
	(*languagemap)[1000] = str_pair(L"(collecting file entries...)");
	(*languagemap)[1001] = str_pair(L"(decoding...)");
	(*languagemap)[1002] = str_pair(L"(aborting...)");
	(*languagemap)[1003] = str_pair(L"aborting ...");
	(*languagemap)[1010] = str_pair(L"Aborted");
	(*languagemap)[1011] = str_pair(L"Extraction aborted!");
	(*languagemap)[1012] = str_pair(L"Archive test aborted!");
	(*languagemap)[1013] = str_pair(L"Archive error");
	(*languagemap)[1014] = str_pair(L"Extraction error");
	(*languagemap)[1020] = str_pair(L"Self extracting archives not supported!");
	(*languagemap)[1021] = str_pair(L"Create normal archive?");
	(*languagemap)[1022] = str_pair(L"\"Also pack path names\" not selected, but found at least one duplicate file name:");
	(*languagemap)[1023] = str_pair(L"Duplicate file names");
	(*languagemap)[1024] = str_pair(L"Discard all archive updates after version");
	(*languagemap)[1025] = str_pair(L"Archive rollback");
	(*languagemap)[1030] = str_pair(L"Multi-part archive detected, but no index file found.");
	(*languagemap)[1031] = str_pair(L"Continue pack operation?");
	(*languagemap)[1032] = str_pair(L"(turn off multi-part detection to treat archive as single file)");
	(*languagemap)[1040] = str_pair(L"Extract the complete archive state in the selected version, instead of just the selected unique files belonging to it:");
	(*languagemap)[1050] = str_pair(L"(no password?)");
	(*languagemap)[1051] = str_pair(L"password incorrect");
	(*languagemap)[1060] = str_pair(L"Pack error");
    (*languagemap)[1061] = str_pair(L"Source read failed. The new snapshot was not committed.");
    (*languagemap)[1062] = str_pair(L"Archive update failed before the new snapshot was committed.");
    (*languagemap)[1063] = str_pair(L"Could not confirm the final write. Reopen the archive to check its latest complete snapshot.");
	(*languagemap)[1110] = str_pair(L"Memory requirements might be high.");
	(*languagemap)[1111] = str_pair(L"Proceed anyway?");
	(*languagemap)[1112] = str_pair(L"Background ZPAQ operation(s) still active.");
	(*languagemap)[1113] = str_pair(L"threads");
	(*languagemap)[1114] = str_pair(L"MB");
	(*languagemap)[1200] = str_pair(L"Write error!");
	(*languagemap)[1201] = str_pair(L"Error while extracting:");
	(*languagemap)[1202] = str_pair(L"Error while packing:");
	(*languagemap)[1300] = str_pair(L"file not found");
	(*languagemap)[1301] = str_pair(L"path not found");
	(*languagemap)[1302] = str_pair(L"access denied");
	(*languagemap)[1303] = str_pair(L"sharing violation");
	(*languagemap)[1304] = str_pair(L"bad pathname");
	(*languagemap)[1305] = str_pair(L"invalid name");
	(*languagemap)[1306] = str_pair(L"network name no longer available");
	(*languagemap)[1307] = str_pair(L"Windows error");
	(*languagemap)[5000] = str_pair(L"Estimate for one operation. Concurrent jobs need additional memory.\nDeduplication additionally requires:\\n1 MB per GB of deduplicated but uncompressed archive data for archive updates,\\n0.5 MB per GB to extract");
	(*languagemap)[5400] = str_pair(L"Encoder");
    (*languagemap)[5401] = str_pair(L"Build");
    (*languagemap)[5402] = str_pair(L"Original WCX");
    (*languagemap)[5403] = str_pair(L"About ZPAQ-ng");
    (*languagemap)[5404] = str_pair(L"ZPAQ-ng: cannot save profile");
    (*languagemap)[5405] = str_pair(L"Reopen settings when the current operation finishes.");
    (*languagemap)[5016] = str_pair(L"Method 6 (zpaqfranz m4.5): extends method 4 with extra contexts for structured data; may compress better at the cost of speed.");
    (*languagemap)[5001] = str_pair(L"Method 0: No compression\\nMethod 1: LZ77 - very fast decompression\\nMethod 2: LZ77 (more complex search) - very fast decompression\\nMethod 3: LZ77+context model or BWT - only slightly asymmetric compression\\nMethod 4: LZ77+context model, BWT or context model - symmetric compression\\nMethod 5: Pure context model and tries to compress supposed uncompressible data - symmetric compression");
	(*languagemap)[5002] = str_pair(L"Larger block sizes trade compression efficiency for memory usage and speed (and worse parallelization when using multiple threads),\\nsmaller sizes may greatly improve response time for the progress dialog and may allow reasonably fast text search in archives.");
	(*languagemap)[5003] = str_pair(L"When enabled, force a file content check if an existing file in the archive\\nhas identical attributes; when disabled, always skip the file in such case.");
	(*languagemap)[5004] = str_pair(L"Prevents marking files in the archive as deleted, when files existing in the archive's\\nlast update are not amongst the files intended for the current archive update.\\n\\nBest either enable or disable it for ALL updates you make to an archive.");
	(*languagemap)[5005] = str_pair(L"Enables the journaling feature, to view all of the archive's updates and old file versions.\\n\\nTC caches the content of the last used archive in RAM; open ANY different archive to\\nclear that cache before expecting to see a change through this or any other listing option.");
	(*languagemap)[5006] = str_pair(L"Mandatory:\\n$Y - year\\n$M - month\\n$D - day\\n$h - hour\\n$m - minute\\n$s - seconds\\n\\nSpecial fields (%[letter][minimum field width]):\\n%v - ascending version number\\n%a - number of added files\\n%d - number of deleted files\\n%b - compressed size in Bytes\\n%k - compressed size in Kilobyte\\n%m - compressed size in Megabyte\\n%g - compressed size in Gigabyte\\n%s - number of added NTFS ADS\\n%n - archive name w/o extension");
	(*languagemap)[5007] = str_pair(L"All relevant files will move out of the version sub-dirs into this extra dir\\n(you won't see any individual file listed twice in the archive).");
	(*languagemap)[5008] = str_pair(L"Either putting files in one of the version sub-dirs when listing an archive with the \\n\"Show all archive versions\" option, or directly altering TC's \"Pack files\" dialog target\\nstring to sth. like\\nzpaq:c:\\myfile.zpaq/00000005");
	(*languagemap)[5009] = str_pair(L"When enabled, will cancel the pack process as soon as possible, leaving no visible archive update,\\nbut unfinished data, which will be ignored on archive listing and overwritten on an archive update;\\nwhen disabled, any files being currently processed will be finished first, so that a valid archive update\\nwill be created.");
	(*languagemap)[5010] = str_pair(L"Ignores TC's requested path structure.\\n\\nWhen enabled, there is no need to use the same input base dir for each archive update.");
	(*languagemap)[5011] = str_pair(L"Shows \"dummy\" files with all version sub-dir names.\\nExtracting such file will not create or write anything in the output dir, but will remember\\nand apply the underlying version choice for the next time TC opens the archive.");
	(*languagemap)[5012] = str_pair(L"When nothing but a complete single version sub-dir is selected for and about to start the extraction,\\nwill ask if it should extract the complete archive state in the selected version instead of only the selected\\nfile versions belonging to the archive update in question and missing files and dir structures taken along\\nfrom previous updates.");
	(*languagemap)[5013] = str_pair(L"Uses AES-256 encryption.");
	(*languagemap)[5014] = str_pair(L"The dir will show a combination of all files and paths that have ever been stored in the archive.");
	(*languagemap)[5015] = str_pair(L"Allows text search in TC's \"Find files\" function and to compare archive's file content in the \"Synchronize dirs\" function.\\n\\nCan be VERY slow for archives with a lot of files and created with larger block sizes and/or higher compression modes.");
	(*languagemap)[5100] = str_pair(L"It is recommended to use only ONE thread for 32-bit TC.");
	
	for(std::map<short,lang_pair>::iterator it = languagemap->begin(); it != languagemap->end(); ++it)
		wstr2str(it->second.first.data(), it->second.first.length(), it->second.second, false);
	
	(*languagemap)[LANG_ID_MARK] = std::make_pair(std::wstring(DEFAULT_LANGUAGEW), string());
	(*languagemap)[LANG_ID_MARK].second += FONT_MIN;
	
	languages->push_back(*languagemap);
	
	// already activate the default language strings (might be done again in PackSetDefaultParams() when
	// no or no usable language file was found)
	*languagemap = (*languages)[0];
	// un-escape newlines and tabulators (only for tooltip strings for now)
	lmap_unescape(*languagemap, 5000, 6000);
}


extern "C" BOOL APIENTRY DllMain(HMODULE hModule, DWORD dwReason, LPVOID lpReserved) {
	if(dwReason == DLL_PROCESS_ATTACH) {
		g_hInstance = hModule;
		dllpath = new std::wstring();
		CUSTOM_VNAME = new std::wstring(CUSTOMV_DEFAULT);
		CUSTOM_CNAME = new std::wstring(CUSTOMC_DEFAULT);
		CUSTOM_UNAME = new std::wstring(CUSTOMU_DEFAULT);
		pwcache = new CACHEdat<string>(&REMEMBER_PW);
		untilcache = new CACHEdat<string>(&CUSTOM_UNTIL_LISTING, true);
		languagemap = new std::map<short,lang_pair>();
		languages = new std::vector<std::map<short,lang_pair> >();
		
		wchar_t* dllnamebuf;
		const DWORD buf_size= 2048;
		dllnamebuf = new wchar_t[buf_size];
		DWORD dw = GetModuleFileName(hModule, dllnamebuf, buf_size);
		if(dw) {
			dllnamebuf[((dw < buf_size) ? dw : (dw - 1))] = 0; // might be unnecessary
			*dllpath = dllnamebuf;
		}
		delete[] dllnamebuf;
		size_t delim_pos = dllpath->length();
		while(delim_pos > 0 && (*dllpath)[delim_pos-1] != L'\\')
			delim_pos--;
		dllpath->erase(delim_pos, std::wstring::npos);
		
		// all following functions calls are in the kernel32.dll,
		// which is the only kernel DLL guaranteed to be available on DLL load
		ffsw = (FFSW)GetProcAddress(GetModuleHandle(L"kernel32"), "FindFirstStreamW");
		fnsw = (FNSW)GetProcAddress(GetModuleHandle(L"kernel32"), "FindNextStreamW");
		if(!ffsw || !fnsw) {
			ffsw = NULL;
			fnsw = NULL;
		}
		csex = (CSEX)GetProcAddress(GetModuleHandle(L"kernel32"), "CompareStringEx");
		// important!
		//InitializeCriticalSection(&_csCache);
		InitializeCriticalSection(&_csBgwarning);
		
		// already set and activate default language strings, in case PackSetDefaultParams()
		// is not called at all
		language_prepare();
	}
	else if(dwReason == DLL_PROCESS_DETACH) {
		EnterCriticalSection(&_csBgwarning);
		LeaveCriticalSection(&_csBgwarning);
		DeleteCriticalSection(&_csBgwarning);
		delete pwcache;
		delete untilcache;
		delete languagemap;
		delete languages;
		delete dllpath;
		delete CUSTOM_VNAME;
		delete CUSTOM_CNAME;
		delete CUSTOM_UNAME;
	}
	return TRUE;
	}
