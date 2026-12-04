/*
 * OS-dependent functions for Windows.
 * Implements osdep_get_name(), osdep_get_cwd(), osdep_event_init(), and the
 * pid-based win32_pane_command() that format.c uses here instead.
 */

#ifdef _WIN32

#include <sys/types.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "tmux.h"

#include <windows.h>
#include <tlhelp32.h>
#include "win32/alt-tab.h"
#include "win32/win-tap.h"

/*
 * A pane's fd is a socket bridged from ConPTY and names no process; format.c
 * calls win32_pane_command() with the pane's pid instead.
 */
char *
osdep_get_name(int fd, char *tty)
{
	(void)fd;
	(void)tty;
	return (NULL);
}

static ULONGLONG
win32_process_start(DWORD pid)
{
	HANDLE		h;
	FILETIME	created, exited, kernel, user;
	ULONGLONG	t = 0;

	h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (h == NULL)
		return (0);
	if (GetProcessTimes(h, &created, &exited, &kernel, &user))
		t = ((ULONGLONG)created.dwHighDateTime << 32) | created.dwLowDateTime;
	CloseHandle(h);
	return (t);
}

/*
 * Each pane's program runs in a Windows job of its own, which every process it
 * starts joins, so naming what a pane runs asks the job for its few processes
 * instead of walking every process on the machine. A snapshot of the whole
 * process table took ~8 ms unthrottled and ~40 ms throttled per pane, on the
 * server's one thread, every time a title or a pane listing named a pane's
 * program (TMUX-132). The job is named for the program's pid and start time so
 * a server that upgrade-server hands the pane to finds the same one.
 *
 * The job is also the program's lifetime (kb ordos-container-is-lifetime): every
 * process the sessions role starts has one (a pane's, a popup's or run-shell's
 * program, a role start-program starts), nothing may break away from it, and it
 * ends everything in it when its program ends or its pane closes
 * (win32_pane_job_end), or when the last handle to it closes: the sessions
 * role's, so a world that ends leaves nothing running. upgrade-server's new
 * build opens every job by its name before the old build exits
 * (win32_pane_job_keep). The one way out is a program handed to Windows
 * (hand-outside), which never enters a job of the world's.
 */
struct pane_job {
	DWORD		 pid;
	ULONGLONG	 start;
	HANDLE		 process;
	HANDLE		 job;
	WCHAR		 name[96];	/* its first program's; a successor keeps it */
	ULONG_PTR	 key;		/* its notifications' key, from its name */
};
static struct pane_job	*pane_jobs;
static u_int		 pane_njobs;
/* pane_jobs is the server's and the naming thread's (TMUX-266). */
static SRWLOCK		 pane_jobs_lock = SRWLOCK_INIT;

/*
 * What each pane is running, kept by a thread of its own (TMUX-266): naming a
 * pane walks the processes in its job, about 3 ms each, and #{pane_current_command}
 * across 48 panes held the server's one thread, which reads every key, for 135 ms.
 * A pane is named on the server's thread only the first time it is asked about;
 * after that it is answered from here. Its job tells the thread when a process
 * joins or leaves it (a completion port each job of the world's is associated
 * with), and only then is the pane named again; a name that changed wakes the
 * server (SIGUSR1) to redraw what shows it. Nothing re-reads on a timer (kb
 * ordos-no-polling-between-our-pieces).
 *
 * A job takes a completion port once and never another, so upgrade-server's
 * new build is handed this one (win32_pane_names_export) and keeps hearing the
 * jobs it adopts; each job's key comes from its name, which both builds know.
 */
struct pane_name {
	DWORD		 pid;
	char		*name;
};
static struct pane_name	*pane_names;
static u_int		 pane_nnames;
static SRWLOCK		 pane_names_lock = SRWLOCK_INIT;
static HANDLE		 pane_names_thread;
static HANDLE		 pane_names_port;

static DWORD WINAPI	 win32_pane_names_thread(LPVOID);
static char		*win32_pane_command_job(pid_t);

/* A job's notifications' key: FNV-1a of its name. */
static ULONG_PTR
win32_job_key(const WCHAR *name)
{
	ULONGLONG	h = 14695981039346656037ULL;

	for (; *name != L'\0'; name++) {
		h ^= (ULONGLONG)*name;
		h *= 1099511628211ULL;
	}
	return ((ULONG_PTR)(h == 0 ? 1 : h));
}

/* The completion port every job of the world's tells, and its thread. */
static void
win32_pane_names_start(void)
{
	if (pane_names_port == NULL) {
		pane_names_port = CreateIoCompletionPort(INVALID_HANDLE_VALUE,
		    NULL, 0, 1);
	}
	if (pane_names_port != NULL && pane_names_thread == NULL) {
		pane_names_thread = CreateThread(NULL, 0,
		    win32_pane_names_thread, NULL, 0, NULL);
	}
}

/*
 * Have job tell the port when a process joins or leaves it. A job an older
 * build made already tells the port that build handed over (and refuses
 * another), which is this one.
 */
static void
win32_job_tell(HANDLE job, ULONG_PTR key)
{
	JOBOBJECT_ASSOCIATE_COMPLETION_PORT	acp;

	win32_pane_names_start();
	if (pane_names_port == NULL)
		return;
	acp.CompletionKey = (PVOID)key;
	acp.CompletionPort = pane_names_port;
	SetInformationJobObject(job, JobObjectAssociateCompletionPortInformation,
	    &acp, sizeof acp);
}

/*
 * upgrade-server: the port, duplicated into child, as a server option the new
 * build reads (win32_pane_names_import). The format of the state is unchanged.
 */
void
win32_pane_names_export(HANDLE child)
{
	HANDLE	dst;

	if (pane_names_port == NULL)
		return;
	if (!DuplicateHandle(GetCurrentProcess(), pane_names_port, child, &dst,
	    0, FALSE, DUPLICATE_SAME_ACCESS))
		return;
	options_set_string(global_options, "@ordos-names-port", 0, "%llu",
	    (unsigned long long)(uintptr_t)dst);
}

/* The port the older build handed over, if it did, before any job is held. */
void
win32_pane_names_import(void)
{
	struct options_entry	*o;
	const char		*text;

	o = options_get_only(global_options, "@ordos-names-port");
	if (o == NULL)
		return;
	text = options_get_string(global_options, "@ordos-names-port");
	if (pane_names_port == NULL && text != NULL && *text != '\0')
		pane_names_port = (HANDLE)(uintptr_t)strtoull(text, NULL, 10);
	options_remove_or_default(o, -1, NULL);
}

typedef LONG (NTAPI *nt_query_process_fn)(HANDLE, ULONG, PVOID, ULONG,
    PULONG);
struct process_basic {
	LONG_PTR	 exit_status;
	PVOID		 peb;
	ULONG_PTR	 affinity;
	LONG_PTR	 priority;
	ULONG_PTR	 pid;
	ULONG_PTR	 parent;
};

/* The pid of the process that started h's, or 0. */
static DWORD
win32_process_parent(HANDLE h)
{
	static nt_query_process_fn	 query;
	struct process_basic		 info;

	if (query == NULL) {
		query = (nt_query_process_fn)(void *)GetProcAddress(
		    GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess");
		if (query == NULL)
			return (0);
	}
	if (query(h, 0 /* ProcessBasicInformation */, &info, sizeof info,
	    NULL) != 0)
		return (0);
	return ((DWORD)info.parent);
}

static ULONGLONG
win32_handle_start(HANDLE h)
{
	FILETIME	created, exited, kernel, user;

	if (!GetProcessTimes(h, &created, &exited, &kernel, &user))
		return (0);
	return (((ULONGLONG)created.dwHighDateTime << 32) |
	    created.dwLowDateTime);
}

/* Put pid in job, if it is still the process that started at start. */
static void
win32_job_assign(HANDLE job, DWORD pid, ULONGLONG start)
{
	HANDLE	h;

	h = OpenProcess(PROCESS_SET_QUOTA|PROCESS_TERMINATE|
	    PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (h == NULL)
		return;
	if (start == 0 || win32_handle_start(h) == start)
		AssignProcessToJobObject(job, h);
	CloseHandle(h);
}

/*
 * Put a pane's program that was running before it had a job, and everything
 * under it, in its job: from one look at the process table, the only one the
 * pane ever needs. A child counts only if it started after its parent, or its
 * parent pid was reused.
 */
static void
win32_job_adopt(HANDLE job, DWORD pid, ULONGLONG start)
{
	HANDLE		 snap;
	PROCESSENTRY32W	 pe;
	DWORD		*tree, *all, *parents;
	ULONGLONG	*starts, *tree_starts;
	u_int		 n = 0, size = 256, ntree = 0, i, j;

	snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snap == INVALID_HANDLE_VALUE)
		return;
	all = xcalloc(size, sizeof *all);
	parents = xcalloc(size, sizeof *parents);
	pe.dwSize = sizeof pe;
	for (BOOL ok = Process32FirstW(snap, &pe); ok;
	    ok = Process32NextW(snap, &pe)) {
		if (n == size) {
			size *= 2;
			all = xreallocarray(all, size, sizeof *all);
			parents = xreallocarray(parents, size, sizeof *parents);
		}
		all[n] = pe.th32ProcessID;
		parents[n++] = pe.th32ParentProcessID;
	}
	CloseHandle(snap);

	starts = xcalloc(n, sizeof *starts);
	tree = xcalloc(n + 1, sizeof *tree);
	tree_starts = xcalloc(n + 1, sizeof *tree_starts);
	tree[ntree] = pid;
	tree_starts[ntree++] = start;
	for (i = 0; i < ntree; i++) {
		for (j = 0; j < n; j++) {
			if (parents[j] != tree[i] || all[j] == tree[i])
				continue;
			if (starts[j] == 0)
				starts[j] = win32_process_start(all[j]);
			if (starts[j] == 0 || starts[j] < tree_starts[i])
				continue;
			parents[j] = 0;	/* Not again. */
			tree[ntree] = all[j];
			tree_starts[ntree++] = starts[j];
		}
	}
	for (i = 0; i < ntree; i++)
		win32_job_assign(job, tree[i], tree_starts[i]);
	free(tree_starts);
	free(tree);
	free(starts);
	free(parents);
	free(all);
}

/* Forget the jobs of programs that have ended. */
static void
win32_pane_jobs_prune(void)
{
	u_int	i = 0;

	while (i < pane_njobs) {
		if (WaitForSingleObject(pane_jobs[i].process, 0) !=
		    WAIT_OBJECT_0) {
			i++;
			continue;
		}
		CloseHandle(pane_jobs[i].process);
		CloseHandle(pane_jobs[i].job);
		pane_jobs[i] = pane_jobs[--pane_njobs];
	}
}

/*
 * The job of the pane whose program is pid, made if it has none. A program
 * still suspended has started nothing, so it goes in alone; otherwise what it
 * has already started is adopted.
 */
static struct pane_job *win32_pane_job_named(DWORD, int, const WCHAR *);

static struct pane_job *
win32_pane_job(DWORD pid, int suspended)
{
	return (win32_pane_job_named(pid, suspended, NULL));
}

/* win32_pane_job, the job by name when given (one a successor holds). */
static struct pane_job *
win32_pane_job_named(DWORD pid, int suspended, const WCHAR *given)
{
	struct pane_job				*pj;
	JOBOBJECT_EXTENDED_LIMIT_INFORMATION	 limits;
	HANDLE					 process, job;
	ULONGLONG				 start;
	WCHAR					 name[96];
	u_int					 i;
	int					 existed;

	process = OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,
	    FALSE, pid);
	if (process == NULL)
		return (NULL);
	start = win32_handle_start(process);
	for (i = 0; i < pane_njobs; i++) {
		pj = &pane_jobs[i];
		if (pj->pid == pid && pj->start == start) {
			CloseHandle(process);
			return (pj);
		}
	}
	win32_pane_jobs_prune();

	if (given != NULL)
		wcsncpy_s(name, sizeof name / sizeof name[0], given, _TRUNCATE);
	else {
		swprintf(name, sizeof name / sizeof name[0],
		    L"Local\\tmux-pane-%lu-%llu", (u_long)pid, start);
	}
	job = CreateJobObjectW(NULL, name);
	if (job == NULL) {
		CloseHandle(process);
		return (NULL);
	}
	/*
	 * Set on a job that already exists too: one an older build made, the
	 * cutover's tmux.exe included, allowed breakaway and outlived its handles.
	 */
	existed = (GetLastError() == ERROR_ALREADY_EXISTS);
	memset(&limits, 0, sizeof limits);
	limits.BasicLimitInformation.LimitFlags =
	    JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
	SetInformationJobObject(job, JobObjectExtendedLimitInformation,
	    &limits, sizeof limits);
	win32_job_tell(job, win32_job_key(name));
	if (!existed) {
		if (suspended)
			win32_job_assign(job, pid, start);
		else
			win32_job_adopt(job, pid, start);
	}

	pane_jobs = xreallocarray(pane_jobs, pane_njobs + 1, sizeof *pane_jobs);
	pj = &pane_jobs[pane_njobs++];
	pj->pid = pid;
	pj->start = start;
	pj->process = process;
	pj->job = job;
	wcsncpy_s(pj->name, sizeof pj->name / sizeof pj->name[0], name,
	    _TRUNCATE);
	pj->key = win32_job_key(pj->name);
	return (pj);
}

/*
 * Give a program the sessions role made suspended its job before it starts
 * anything: 0, or -1 when it has none, and then it must not run.
 */
int
win32_pane_job_start(pid_t pid)
{
	struct pane_job	*pj;

	AcquireSRWLockExclusive(&pane_jobs_lock);
	pj = win32_pane_job((DWORD)pid, 1);
	ReleaseSRWLockExclusive(&pane_jobs_lock);
	return (pj == NULL ? -1 : 0);
}

/*
 * Hold the job of a program an older build of the sessions role started, by its
 * name: upgrade-server's new build does this for every one before the old
 * build exits, so no job loses its last handle and ends its programs.
 */
void
win32_pane_job_keep(pid_t pid)
{
	AcquireSRWLockExclusive(&pane_jobs_lock);
	win32_pane_job((DWORD)pid, 0);
	ReleaseSRWLockExclusive(&pane_jobs_lock);
}

/*
 * Put next, made suspended, in owner's job as its successor: the job is
 * next's from now on, so owner's end ends nothing. 0, or -1.
 */
int
win32_pane_job_join(pid_t owner, pid_t next)
{
	HANDLE	 h, process;
	u_int	 i;
	int	 ok = -1;

	h = OpenProcess(PROCESS_SET_QUOTA|PROCESS_TERMINATE|
	    PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE, FALSE, (DWORD)next);
	if (h == NULL)
		return (-1);
	AcquireSRWLockExclusive(&pane_jobs_lock);
	for (i = 0; i < pane_njobs; i++) {
		if (pane_jobs[i].pid != (DWORD)owner)
			continue;
		if (!AssignProcessToJobObject(pane_jobs[i].job, h))
			break;
		if (!DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(),
		    &process, SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
		    0))
			break;
		CloseHandle(pane_jobs[i].process);
		pane_jobs[i].process = process;
		pane_jobs[i].pid = (DWORD)next;
		pane_jobs[i].start = win32_handle_start(h);
		ok = 0;
		break;
	}
	ReleaseSRWLockExclusive(&pane_jobs_lock);
	CloseHandle(h);
	return (ok);
}

/*
 * The job whose program is from is to's again (a successor that died before it
 * was up; its asker, to, is in the same job): 0, or -1.
 */
int
win32_pane_job_rekey(pid_t from, pid_t to)
{
	HANDLE	process;
	u_int	i;
	int	ok = -1;

	process = OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,
	    FALSE, (DWORD)to);
	if (process == NULL)
		return (-1);
	AcquireSRWLockExclusive(&pane_jobs_lock);
	for (i = 0; i < pane_njobs; i++) {
		if (pane_jobs[i].pid != (DWORD)from)
			continue;
		CloseHandle(pane_jobs[i].process);
		pane_jobs[i].process = process;
		pane_jobs[i].pid = (DWORD)to;
		pane_jobs[i].start = win32_handle_start(process);
		process = NULL;
		ok = 0;
		break;
	}
	ReleaseSRWLockExclusive(&pane_jobs_lock);
	if (process != NULL)
		CloseHandle(process);
	return (ok);
}

/* The name of pid's job, as upgrade-server carries it, or "". */
void
win32_pane_job_name(pid_t pid, char *buf, size_t size)
{
	u_int	i;

	*buf = '\0';
	AcquireSRWLockExclusive(&pane_jobs_lock);
	for (i = 0; i < pane_njobs; i++) {
		if (pane_jobs[i].pid == (DWORD)pid) {
			WideCharToMultiByte(CP_UTF8, 0, pane_jobs[i].name, -1, buf,
			    (int)size, NULL, NULL);
			break;
		}
	}
	ReleaseSRWLockExclusive(&pane_jobs_lock);
}

/* win32_pane_job_keep for a job named name, which a successor holds. */
void
win32_pane_job_keep_named(pid_t pid, const char *name)
{
	WCHAR	wname[96];

	if (MultiByteToWideChar(CP_UTF8, 0, name, -1, wname,
	    sizeof wname / sizeof wname[0]) == 0) {
		win32_pane_job_keep(pid);
		return;
	}
	AcquireSRWLockExclusive(&pane_jobs_lock);
	win32_pane_job_named((DWORD)pid, 0, wname);
	ReleaseSRWLockExclusive(&pane_jobs_lock);
}

/*
 * Whether path's program is a Windows program: its image's subsystem (the PE
 * optional header's) is the Windows GUI's, not the console's.
 */
static int
win32_image_is_gui(const WCHAR *path)
{
	HANDLE		 f;
	BYTE		 dos[64], nt[4 + 20 + 70];
	DWORD		 n, offset;
	LARGE_INTEGER	 at;
	WORD		 subsystem;
	int		 gui = 0;

	f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ|FILE_SHARE_WRITE|
	    FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
	if (f == INVALID_HANDLE_VALUE)
		return (0);
	if (ReadFile(f, dos, sizeof dos, &n, NULL) && n == sizeof dos &&
	    dos[0] == 'M' && dos[1] == 'Z') {
		memcpy(&offset, dos + 0x3c, sizeof offset);
		at.QuadPart = offset;
		if (SetFilePointerEx(f, at, NULL, FILE_BEGIN) &&
		    ReadFile(f, nt, sizeof nt, &n, NULL) && n == sizeof nt &&
		    memcmp(nt, "PE\0\0", 4) == 0) {
			/* Subsystem: 68 bytes into the optional header, PE32 or PE32+. */
			memcpy(&subsystem, nt + 4 + 20 + 68, sizeof subsystem);
			gui = (subsystem == IMAGE_SUBSYSTEM_WINDOWS_GUI);
		}
	}
	CloseHandle(f);
	return (gui);
}

/* Whether path is the world's own file: ordos.exe or a hard link to it. */
static int
win32_image_is_world(const WCHAR *path)
{
	static BY_HANDLE_FILE_INFORMATION	 world;
	static int				 known;
	BY_HANDLE_FILE_INFORMATION		 info;
	WCHAR					 self[MAX_PATH];
	const WCHAR				*base;
	HANDLE					 f;
	int					 same = 0;

	base = wcsrchr(path, L'\\');
	base = (base == NULL) ? path : base + 1;
	if (_wcsicmp(base, L"ordos.exe") == 0)
		return (1);
	if (!known) {
		if (GetModuleFileNameW(NULL, self, MAX_PATH) == 0)
			return (0);
		f = CreateFileW(self, 0, FILE_SHARE_READ|FILE_SHARE_WRITE|
		    FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
		if (f == INVALID_HANDLE_VALUE)
			return (0);
		known = GetFileInformationByHandle(f, &world);
		CloseHandle(f);
		if (!known)
			return (0);
	}
	f = CreateFileW(path, 0, FILE_SHARE_READ|FILE_SHARE_WRITE|
	    FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
	if (f == INVALID_HANDLE_VALUE)
		return (0);
	if (GetFileInformationByHandle(f, &info)) {
		same = info.dwVolumeSerialNumber == world.dwVolumeSerialNumber &&
		    info.nFileIndexHigh == world.nFileIndexHigh &&
		    info.nFileIndexLow == world.nFileIndexLow;
	}
	CloseHandle(f);
	return (same);
}

/*
 * End what is in job, except what is handed to Windows (kb
 * ordos-windows-apps-handed-to-windows): a Windows program past the fence (its
 * image a Windows GUI one, not the world's own file) and what it started. A
 * guest shell can't ask the world to hand its notepad over, so the world reads
 * it from the job itself, when the job ends: the facts it reads (an image's
 * subsystem, a process's parent) don't change, so a build that adopted the
 * job after upgrade-server decides as the one that made it would. What is kept
 * stays in a job nobody holds, which no longer ends it.
 */
static void
win32_job_end_keeping_apps(HANDLE job)
{
	JOBOBJECT_BASIC_PROCESS_ID_LIST		*list;
	JOBOBJECT_EXTENDED_LIMIT_INFORMATION	 limits;
	DWORD					 size, *kept, path_size, pid;
	DWORD					 parent;
	ULONGLONG				*kept_start, start;
	HANDLE					 h;
	WCHAR					 path[MAX_PATH];
	u_int					 room = 64, i, j, n, nkept, pass;
	int					 ended, changed, any = 0;

	for (pass = 0; pass < 8; pass++) {
		for (;;) {
			size = sizeof *list + room * sizeof list->ProcessIdList[0];
			list = xmalloc(size);
			if (QueryInformationJobObject(job,
			    JobObjectBasicProcessIdList, list, size, NULL))
				break;
			free(list);
			list = NULL;
			if (GetLastError() != ERROR_MORE_DATA)
				break;
			room *= 4;
		}
		if (list == NULL)
			break;
		n = list->NumberOfProcessIdsInList;
		kept = xcalloc(n + 1, sizeof *kept);
		kept_start = xcalloc(n + 1, sizeof *kept_start);
		nkept = 0;
		/* The Windows programs... */
		for (i = 0; i < n; i++) {
			pid = (DWORD)list->ProcessIdList[i];
			h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
			    pid);
			if (h == NULL)
				continue;
			path_size = MAX_PATH;
			if (QueryFullProcessImageNameW(h, 0, path, &path_size) &&
			    win32_image_is_gui(path) && !win32_image_is_world(path)) {
				kept[nkept] = pid;
				kept_start[nkept++] = win32_handle_start(h);
			}
			CloseHandle(h);
		}
		/* ...then what descends from them, to a fixed point. */
		do {
			changed = 0;
			for (i = 0; i < n; i++) {
				pid = (DWORD)list->ProcessIdList[i];
				for (j = 0; j < nkept && kept[j] != pid; j++)
					;
				if (j < nkept)
					continue;
				h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,
				    FALSE, pid);
				if (h == NULL)
					continue;
				parent = win32_process_parent(h);
				start = win32_handle_start(h);
				CloseHandle(h);
				for (j = 0; j < nkept; j++) {
					if (kept[j] == parent &&
					    kept_start[j] <= start)
						break;
				}
				if (j == nkept)
					continue;
				kept[nkept] = pid;
				kept_start[nkept++] = start;
				changed = 1;
			}
		} while (changed);
		if (nkept != 0)
			any = 1;
		/* Everything else ends; again for anything it started as it went. */
		ended = 0;
		if (!any)
			TerminateJobObject(job, 1);
		else {
			for (i = 0; i < n; i++) {
				pid = (DWORD)list->ProcessIdList[i];
				for (j = 0; j < nkept && kept[j] != pid; j++)
					;
				if (j < nkept)
					continue;
				h = OpenProcess(PROCESS_TERMINATE|SYNCHRONIZE,
				    FALSE, pid);
				if (h == NULL)
					continue;
				if (WaitForSingleObject(h, 0) == WAIT_TIMEOUT) {
					TerminateProcess(h, 1);
					WaitForSingleObject(h, 1000);
					ended = 1;
				}
				CloseHandle(h);
			}
		}
		free(kept_start);
		free(kept);
		free(list);
		if (!any || !ended)
			break;
	}
	if (any) {
		/* Closing the world's handle no longer ends what is kept. */
		memset(&limits, 0, sizeof limits);
		SetInformationJobObject(job, JobObjectExtendedLimitInformation,
		    &limits, sizeof limits);
	}
}

/*
 * The program pid has ended, or its pane has closed: end everything left in its
 * job but what is handed to Windows, and forget it. A program with no job is
 * left alone.
 */
void
win32_pane_job_end(pid_t pid)
{
	u_int	i;

	if (pid <= 0)
		return;
	AcquireSRWLockExclusive(&pane_jobs_lock);
	for (i = 0; i < pane_njobs; i++) {
		if (pane_jobs[i].pid != (DWORD)pid)
			continue;
		win32_job_end_keeping_apps(pane_jobs[i].job);
		CloseHandle(pane_jobs[i].process);
		CloseHandle(pane_jobs[i].job);
		pane_jobs[i] = pane_jobs[--pane_njobs];
		break;
	}
	ReleaseSRWLockExclusive(&pane_jobs_lock);
}

/*
 * The world is ending (the sessions role exits): every job of its ends as one
 * whose program ended, keeping the Windows programs handed to Windows.
 */
void
win32_pane_jobs_end_all(void)
{
	AcquireSRWLockExclusive(&pane_jobs_lock);
	while (pane_njobs != 0) {
		pane_njobs--;
		win32_job_end_keeping_apps(pane_jobs[pane_njobs].job);
		CloseHandle(pane_jobs[pane_njobs].process);
		CloseHandle(pane_jobs[pane_njobs].job);
	}
	ReleaseSRWLockExclusive(&pane_jobs_lock);
}

/*
 * The program whose job of the world's holds pid (a pane's program, a role's,
 * a run-shell's or a popup's), or 0: the world's own record of what it runs,
 * read from its jobs, never from the process table (kb
 * ordos-container-is-lifetime). Every process a job's program starts, on any
 * console, is in that job: nothing may break away.
 */
pid_t
win32_job_holder(pid_t pid)
{
	HANDLE	h;
	BOOL	in;
	u_int	i;
	pid_t	holder = 0;

	if (pid <= 0)
		return (0);
	h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
	if (h == NULL)
		return (0);
	AcquireSRWLockExclusive(&pane_jobs_lock);
	for (i = 0; i < pane_njobs; i++) {
		if (pane_jobs[i].pid == (DWORD)pid) {
			holder = pid;
			break;
		}
	}
	for (i = 0; holder == 0 && i < pane_njobs; i++) {
		if (IsProcessInJob(h, pane_jobs[i].job, &in) && in)
			holder = (pid_t)pane_jobs[i].pid;
	}
	ReleaseSRWLockExclusive(&pane_jobs_lock);
	CloseHandle(h);
	return (holder);
}

/* Whether a and b are one process or in one job of the world's. */
int
win32_pid_same_job(pid_t a, pid_t b)
{
	pid_t	ha;

	if (a <= 0 || b <= 0)
		return (0);
	if (a == b)
		return (1);
	return ((ha = win32_job_holder(a)) != 0 && ha == win32_job_holder(b));
}

/* The base name of h's program without .exe, or NULL. */
static char *
win32_process_name(HANDLE h)
{
	WCHAR	 path[MAX_PATH], *base;
	DWORD	 size = MAX_PATH;
	char	 name[MAX_PATH * 3], *dot;

	if (!QueryFullProcessImageNameW(h, 0, path, &size))
		return (NULL);
	base = wcsrchr(path, L'\\');
	base = (base == NULL) ? path : base + 1;
	if (_wcsicmp(base, L"conhost.exe") == 0)
		return (xstrdup("conhost"));
	WideCharToMultiByte(CP_UTF8, 0, base, -1, name, sizeof name, NULL,
	    NULL);
	if ((dot = strrchr(name, '.')) != NULL && _stricmp(dot, ".exe") == 0)
		*dot = '\0';
	return (xstrdup(name));
}

/* win32_pane_command from the pane's job, or NULL if it has none. */
static char *
win32_pane_command_job(pid_t pid)
{
	struct pane_job				*found, own, *pj = &own;
	JOBOBJECT_BASIC_PROCESS_ID_LIST		*list;
	DWORD					 size;
	HANDLE					 h, best_h = NULL, self;
	ULONGLONG				 start, best_start = 0;
	char					*name;
	u_int					 i, room = 64;

	if (pid <= 0)
		return (NULL);
	/* The table may move once unlocked: work from handles of our own. */
	self = GetCurrentProcess();
	AcquireSRWLockExclusive(&pane_jobs_lock);
	found = win32_pane_job((DWORD)pid, 0);
	if (found != NULL) {
		own = *found;
		if (!DuplicateHandle(self, found->job, self, &own.job, 0, FALSE,
		    DUPLICATE_SAME_ACCESS))
			found = NULL;
		else if (!DuplicateHandle(self, found->process, self,
		    &own.process, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
			CloseHandle(own.job);
			found = NULL;
		}
	}
	ReleaseSRWLockExclusive(&pane_jobs_lock);
	if (found == NULL)
		return (NULL);
	for (;;) {
		size = sizeof *list + room * sizeof list->ProcessIdList[0];
		list = xmalloc(size);
		if (QueryInformationJobObject(pj->job,
		    JobObjectBasicProcessIdList, list, size, NULL) ||
		    GetLastError() != ERROR_MORE_DATA)
			break;
		free(list);
		room *= 4;
	}
	for (i = 0; i < list->NumberOfProcessIdsInList; i++) {
		if ((DWORD)list->ProcessIdList[i] == pj->pid)
			continue;
		h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,
		    FALSE, (DWORD)list->ProcessIdList[i]);
		if (h == NULL)
			continue;
		/* The job tells of an exit while the process is still listed. */
		if (WaitForSingleObject(h, 0) == WAIT_OBJECT_0) {
			CloseHandle(h);
			continue;
		}
		start = win32_handle_start(h);
		if (win32_process_parent(h) != pj->pid || start < pj->start ||
		    start <= best_start) {
			CloseHandle(h);
			continue;
		}
		name = win32_process_name(h);
		if (name == NULL || strcmp(name, "conhost") == 0) {
			free(name);
			CloseHandle(h);
			continue;
		}
		free(name);
		if (best_h != NULL)
			CloseHandle(best_h);
		best_h = h;
		best_start = start;
	}
	free(list);
	name = NULL;
	if (best_h != NULL) {
		name = win32_process_name(best_h);
		CloseHandle(best_h);
	}
	if (name == NULL)
		name = win32_process_name(pj->process);
	CloseHandle(own.job);
	CloseHandle(own.process);
	return (name);
}

/*
 * The name of what a pane is running. On Unix tmux names the terminal's
 * foreground process group; a job the shell starts leads its own group, and
 * that job's children stay in it. The equivalent here is the shell's newest
 * child in the pane's job, else the shell itself: Claude Code stays "claude"
 * while it runs commands of its own. conhost.exe, ConPTY's host, is not a job.
 * A child must have started after the shell, or its parent pid was reused.
 * Every pane has a job, so nothing else is looked at.
 */
char *
win32_pane_command(pid_t pid)
{
	return (win32_pane_command_job(pid));
}

/* The kept entry for pid, or NULL. Called with pane_names_lock held. */
static struct pane_name *
win32_pane_name_find(DWORD pid)
{
	u_int	i;

	for (i = 0; i < pane_nnames; i++) {
		if (pane_names[i].pid == pid)
			return (&pane_names[i]);
	}
	return (NULL);
}

/*
 * Keeps name as what pid runs: 1 if that changed what was kept. With add 0 a
 * pid nobody has asked about is not kept.
 */
static int
win32_pane_name_keep(DWORD pid, const char *name, int add)
{
	struct pane_name	*pn;
	int			 changed;

	AcquireSRWLockExclusive(&pane_names_lock);
	if ((pn = win32_pane_name_find(pid)) == NULL) {
		if (!add) {
			ReleaseSRWLockExclusive(&pane_names_lock);
			return (0);
		}
		pane_names = xreallocarray(pane_names, pane_nnames + 1,
		    sizeof *pane_names);
		pn = &pane_names[pane_nnames++];
		pn->pid = pid;
		pn->name = NULL;
	}
	changed = (pn->name == NULL) != (name == NULL) ||
	    (name != NULL && strcmp(pn->name, name) != 0);
	free(pn->name);
	pn->name = (name == NULL) ? NULL : xstrdup(name);
	ReleaseSRWLockExclusive(&pane_names_lock);
	return (changed);
}

/* Forget what pid ran: its job's program has ended. */
static void
win32_pane_name_forget(DWORD pid)
{
	struct pane_name	*pn;

	AcquireSRWLockExclusive(&pane_names_lock);
	if ((pn = win32_pane_name_find(pid)) != NULL) {
		free(pn->name);
		*pn = pane_names[--pane_nnames];
	}
	ReleaseSRWLockExclusive(&pane_names_lock);
}

/* The program whose job's notifications come with key, or 0. */
static DWORD
win32_job_of_key(ULONG_PTR key)
{
	DWORD	pid = 0;
	u_int	i;

	AcquireSRWLockExclusive(&pane_jobs_lock);
	for (i = 0; i < pane_njobs; i++) {
		if (pane_jobs[i].key == key) {
			pid = pane_jobs[i].pid;
			break;
		}
	}
	ReleaseSRWLockExclusive(&pane_jobs_lock);
	return (pid);
}

/*
 * The naming thread: told by a job when a process joins or leaves it, names
 * that job's pane again if anything has asked about it, and wakes the server
 * when the name changed.
 */
static DWORD WINAPI
win32_pane_names_thread(__unused LPVOID arg)
{
	DWORD		 message, pid;
	ULONG_PTR	 key;
	LPOVERLAPPED	 data;
	char		*name;

	for (;;) {
		if (!GetQueuedCompletionStatus(pane_names_port, &message, &key,
		    &data, INFINITE)) {
			if (data == NULL)
				break;	/* The port is gone. */
			continue;
		}
		if ((pid = win32_job_of_key(key)) == 0)
			continue;
		switch (message) {
		case JOB_OBJECT_MSG_ACTIVE_PROCESS_ZERO:
			win32_pane_name_forget(pid);
			continue;
		case JOB_OBJECT_MSG_NEW_PROCESS:
		case JOB_OBJECT_MSG_EXIT_PROCESS:
		case JOB_OBJECT_MSG_ABNORMAL_EXIT_PROCESS:
			break;
		default:
			continue;
		}
		AcquireSRWLockExclusive(&pane_names_lock);
		if (win32_pane_name_find(pid) == NULL) {
			ReleaseSRWLockExclusive(&pane_names_lock);
			continue;
		}
		ReleaseSRWLockExclusive(&pane_names_lock);
		name = win32_pane_command((pid_t)pid);
		if (win32_pane_name_keep(pid, name, 0))
			win32_signal_notify(SIGUSR1);
		free(name);
	}
	return (0);
}

/*
 * win32_pane_command for #{pane_current_command}: kept by the naming thread,
 * and named on the server's thread only for a pane never asked about.
 */
char *
win32_pane_command_kept(pid_t pid)
{
	struct pane_name	*pn;
	char			*name;

	if (pid <= 0)
		return (NULL);
	AcquireSRWLockExclusive(&pane_names_lock);
	if ((pn = win32_pane_name_find((DWORD)pid)) != NULL) {
		name = (pn->name == NULL) ? NULL : xstrdup(pn->name);
		ReleaseSRWLockExclusive(&pane_names_lock);
		return (name);
	}
	ReleaseSRWLockExclusive(&pane_names_lock);

	name = win32_pane_command(pid);
	win32_pane_name_keep((DWORD)pid, name, 1);
	win32_pane_names_start();
	return (name);
}

/* win32_pane_command for many panes, each from its job; NULL where none. */
void
win32_pane_commands(pid_t *pids, u_int n, char **names)
{
	u_int	i;

	for (i = 0; i < n; i++)
		names[i] = win32_pane_command_job(pids[i]);
}

/*
 * A process's working directory sits in its PEB, and pwsh's Set-Location
 * doesn't change it anyway; format.c falls back to the folder the pane
 * reports itself (OSC 7).
 */
char *
osdep_get_cwd(int fd)
{
	(void)fd;
	return (NULL);
}

/*
 * Initialize the event system.
 */
struct event_base *
osdep_event_init(void)
{
	return (event_init());
}

/*
 * Are all the modifiers in a key still physically held? Terminals report
 * presses, not releases, so this asks Windows for the keyboard of the desktop
 * the server runs on.
 */
int
desktop_modifiers_held(key_code modifiers)
{
	if ((modifiers & KEYC_CTRL) && !(GetAsyncKeyState(VK_CONTROL) & 0x8000))
		return (0);
	if ((modifiers & KEYC_META) && !(GetAsyncKeyState(VK_MENU) & 0x8000))
		return (0);
	if ((modifiers & KEYC_SHIFT) && !(GetAsyncKeyState(VK_SHIFT) & 0x8000))
		return (0);
	return (1);
}

/*
 * Keys pressed anywhere on the desktop with the Windows key held, for the
 * global key table. A low-level keyboard hook sees them before Windows hands
 * out hotkeys and passes Win keys on, so a key another program registered
 * (Windows Terminal's summon) still reaches it. Bound Alt+Tab keys are taken
 * from Windows, and with Win bound a lone Win tap is that key. The hook's
 * thread writes each
 * key to a socket that the event loop reads. Every other key goes the same way
 * with no key_code, for the key trace: only that one went down, and when.
 */
static SOCKET		global_keys[2] = { INVALID_SOCKET, INVALID_SOCKET };
static struct event	global_keys_event;
static DWORD		global_keys_down; /* held key, to skip auto-repeat */
static volatile LONG	global_alt_tab;
static int		global_alt_tab_down;
static volatile LONG	global_win_tap; /* WIN32_WIN_TAP_PLAIN: Win bound, _CTRL: C-Win */
static struct win32_win_tap global_win_tap_gate;

/*
 * What the hook sends for each key: the key, and the process owning the
 * window in the foreground when it was pressed (0 if none). A low-level hook
 * that takes long is skipped by Windows, so the hook only asks for the
 * window's process; key_bindings_global works out whether it is the client's
 * terminal.
 */
struct win32_global_key {
	key_code	key;
	uint64_t	at;
	DWORD		foreground;
};

/* The key a virtual key types, unshifted, with the modifiers held. */
static key_code
win32_global_key(DWORD vk)
{
	UINT		ch;
	key_code	key;

	ch = MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR) & 0x7fffffff;
	if (ch <= ' ' || ch > '~')
		return (KEYC_NONE);
	key = tolower(ch) | KEYC_SUPER;
	if (GetAsyncKeyState(VK_CONTROL) & 0x8000)
		key |= KEYC_CTRL;
	if (GetAsyncKeyState(VK_MENU) & 0x8000)
		key |= KEYC_META;
	if (GetAsyncKeyState(VK_SHIFT) & 0x8000)
		key |= KEYC_SHIFT;
	return (key);
}

/* Does this virtual key only change what other keys mean, typing nothing? */
static int
win32_key_is_modifier(DWORD vk)
{
	switch (vk) {
	case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT:
	case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
	case VK_MENU: case VK_LMENU: case VK_RMENU:
	case VK_LWIN: case VK_RWIN:
	case VK_CAPITAL: case VK_NUMLOCK: case VK_SCROLL:
		return (1);
	}
	return (0);
}

/* Never blocks: a hook that does holds up the keyboard of the whole desktop. */
static int
win32_global_keys_send(key_code key)
{
	struct win32_global_key	 gk;
	HWND			 fg;

	gk.key = key;
	gk.at = get_timer();
	gk.foreground = 0;
	if ((fg = GetForegroundWindow()) != NULL)
		GetWindowThreadProcessId(fg, &gk.foreground);
	return (send(global_keys[1], (char *)&gk, sizeof gk, 0) == sizeof gk);
}

/* One key the tap sends, marked as the tap's. */
static void
win32_global_win_tap_key(INPUT *in, WORD vk, WORD scan, DWORD flags)
{
	memset(in, 0, sizeof *in);
	in->type = INPUT_KEYBOARD;
	in->ki.wVk = vk;
	in->ki.wScan = scan;
	in->ki.dwFlags = flags;
	in->ki.dwExtraInfo = WIN32_WIN_TAP_TAG;
}

/*
 * The Win key tapped on its own is the global key Win: at-terminal's summon,
 * its start when none is running, and the at menu with it in front (TMUX-248,
 * ATT-32). The tap's release is held back and sent again behind a press and
 * release of 0xE8, a virtual key Windows leaves unassigned, so nothing reads
 * it, and Windows, seeing a key between Win's press and release, keeps Start
 * shut. With Ctrl held it is C-Win, at-terminal summoned with no menu over it
 * (TMUX-261). Only a bound one is taken; True if the release was.
 */
static int
win32_global_win_tap(KBDLLHOOKSTRUCT *k, int down)
{
	INPUT	in[3];
	int	modifiers = 0, tap;

	if (GetAsyncKeyState(VK_CONTROL) & 0x8000)
		modifiers |= WIN32_WIN_TAP_CTRL;
	if ((GetAsyncKeyState(VK_MENU) | GetAsyncKeyState(VK_SHIFT)) & 0x8000)
		modifiers |= WIN32_WIN_TAP_OTHER;
	tap = win32_win_tap(&global_win_tap_gate, k->vkCode, down,
	    !!(GetAsyncKeyState(k->vkCode) & 0x8000), modifiers);
	if (!(tap & InterlockedCompareExchange(&global_win_tap, 0, 0)))
		return (0);

	win32_global_keys_send(tap == WIN32_WIN_TAP_CTRL ?
	    KEYC_WIN|KEYC_CTRL : KEYC_WIN);
	win32_global_win_tap_key(&in[0], WIN32_WIN_TAP_MASK, 0, 0);
	win32_global_win_tap_key(&in[1], WIN32_WIN_TAP_MASK, 0, KEYEVENTF_KEYUP);
	win32_global_win_tap_key(&in[2], (WORD)k->vkCode, (WORD)k->scanCode,
	    KEYEVENTF_KEYUP|KEYEVENTF_EXTENDEDKEY);
	if (SendInput(3, in, sizeof in[0]) == 3)
		return (1);

	/* Refused: the release goes on, and Start opens too. */
	return (0);
}

static LRESULT CALLBACK
win32_global_keys_hook(int code, WPARAM wp, LPARAM lp)
{
	KBDLLHOOKSTRUCT	*k = (KBDLLHOOKSTRUCT *)lp;
	key_code	 key;

	if (code != HC_ACTION)
		return (CallNextHookEx(NULL, code, wp, lp));
	if (InterlockedCompareExchange(&global_win_tap, 0, 0) &&
	    k->dwExtraInfo != WIN32_WIN_TAP_TAG &&
	    win32_global_win_tap(k, wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN))
		return (1);
	if (k->vkCode == VK_TAB) {
		int shifted = !!(GetAsyncKeyState(VK_SHIFT) & 0x8000);
		int take = win32_alt_tab_take(&global_alt_tab_down,
		    wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN,
		    !!(k->flags & LLKHF_ALTDOWN),
		    !!(GetAsyncKeyState(VK_CONTROL) & 0x8000),
		    !!((GetAsyncKeyState(VK_LWIN) |
		    GetAsyncKeyState(VK_RWIN)) & 0x8000), shifted,
		    InterlockedCompareExchange(&global_alt_tab, 0, 0));

		if (take == 1)
			return (1);
		if (take == 2) {
			key = (shifted ? KEYC_BTAB : '\t') | KEYC_META;
			if (win32_global_keys_send(key))
				return (1);
			global_alt_tab_down = 0;
		}
	}
	if (wp == WM_KEYUP || wp == WM_SYSKEYUP) {
		if (k->vkCode == global_keys_down)
			global_keys_down = 0;
	} else if ((GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) & 0x8000) {
		if (k->vkCode != global_keys_down) {
			key = win32_global_key(k->vkCode);
			if (key != KEYC_NONE) {
				global_keys_down = k->vkCode;
				win32_global_keys_send(key);
			}
		}
	} else if (!win32_key_is_modifier(k->vkCode))
		win32_global_keys_send(KEYC_NONE);
	return (CallNextHookEx(NULL, code, wp, lp));
}

static DWORD WINAPI
win32_global_keys_thread(LPVOID arg)
{
	MSG	msg;

	(void)arg;
	if (SetWindowsHookExW(WH_KEYBOARD_LL, win32_global_keys_hook,
	    GetModuleHandleW(NULL), 0) == NULL)
		return (0);
	while (GetMessageW(&msg, NULL, 0, 0) > 0)
		/* nothing */;
	return (0);
}

static void
win32_global_keys_read(evutil_socket_t fd, __unused short events,
    __unused void *arg)
{
	struct win32_global_key	gk;

	if (recv((SOCKET)fd, (char *)&gk, sizeof gk, MSG_WAITALL) != sizeof gk)
		return;
	if (gk.key == KEYC_NONE)
		key_trace_pressed(gk.at, (pid_t)gk.foreground);
	else
		key_bindings_global(gk.key, (pid_t)gk.foreground);
}

/*
 * Start the hook, once, when the global table first gets a key. The hook sees
 * every key, so there is nothing to do for each one.
 */
void
desktop_global_key_add(key_code key)
{
	int	sv[2];
	HANDLE	thread;
	u_long	nonblocking = 1;

	if (key == ('\t' | KEYC_META))
		InterlockedOr(&global_alt_tab, 1);
	else if (key == (KEYC_BTAB | KEYC_META))
		InterlockedOr(&global_alt_tab, 2);
	else if (key == KEYC_WIN)
		InterlockedOr(&global_win_tap, WIN32_WIN_TAP_PLAIN);
	else if (key == (KEYC_WIN|KEYC_CTRL))
		InterlockedOr(&global_win_tap, WIN32_WIN_TAP_CTRL);

	if (global_keys[0] != INVALID_SOCKET)
		return;
	if (win32_socketpair(AF_INET, SOCK_STREAM, 0, sv) != 0)
		return;
	global_keys[0] = (SOCKET)sv[0];
	global_keys[1] = (SOCKET)sv[1];
	ioctlsocket(global_keys[1], FIONBIO, &nonblocking);
	event_set(&global_keys_event, sv[0], EV_READ|EV_PERSIST,
	    win32_global_keys_read, NULL);
	event_add(&global_keys_event, NULL);
	thread = CreateThread(NULL, 0, win32_global_keys_thread, NULL, 0, NULL);
	if (thread != NULL)
		CloseHandle(thread);
}

/* Stop taking Alt+Tab or the Win tap as soon as its global binding goes. */
void
desktop_global_key_remove(key_code key)
{
	if (key == ('\t' | KEYC_META))
		InterlockedAnd(&global_alt_tab, ~1L);
	else if (key == (KEYC_BTAB | KEYC_META))
		InterlockedAnd(&global_alt_tab, ~2L);
	else if (key == KEYC_WIN)
		InterlockedAnd(&global_win_tap, ~(LONG)WIN32_WIN_TAP_PLAIN);
	else if (key == (KEYC_WIN|KEYC_CTRL))
		InterlockedAnd(&global_win_tap, ~(LONG)WIN32_WIN_TAP_CTRL);
}

#endif /* _WIN32 */
