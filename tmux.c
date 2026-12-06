/* $OpenBSD$ */

/*
 * Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF MIND, USE, DATA OR PROFITS, WHETHER
 * IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING
 * OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include <sys/types.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <sys/utsname.h>
#endif

#ifdef _WIN32
#include <crtdbg.h>
#endif
#include <errno.h>
#include <fcntl.h>
#ifndef _WIN32
#include <langinfo.h>
#endif
#include <locale.h>
#ifndef _WIN32
#include <pwd.h>
#include <signal.h>
#endif
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "tmux.h"

struct options	*global_options;	/* server options */
struct options	*global_s_options;	/* session options */
struct options	*global_w_options;	/* window options */
struct environ	*global_environ;

struct timeval	 start_time;
const char	*socket_path;
int		 ptm_fd = -1;
/*
 * A world started in the foreground by name (-D -L, `ordos sessions <world>`)
 * keeps serving with no session, as -D does elsewhere. On Windows a client
 * starts its server as -D -S, which ends with its last session as before.
 */
int		 server_keep_empty;
const char	*shell_command;

static __dead void	 usage(int);
static char		*make_label(const char *, char **);

static int		 areshell(const char *);
static const char	*getshell(void);

static __dead void
usage(int status)
{
	fprintf(status ? stderr : stdout,
	    "usage: %s [-2CDhlNuVv] [-c shell-command] [-f file] [-L socket-name]\n"
	    "            [-S socket-path] [-T features] [command [flags]]\n",
	    getprogname());
	exit(status);
}

#ifdef _WIN32
/*
 * The shell of a server that isn't a world (this crate's own test program),
 * used when whoever started it names none.
 */
#define AT_DEFAULT_SHELL "C:/Program Files/PowerShell/7/pwsh.exe"
#endif

/*
 * The world's own shell (ORD-45): the role of that name in the world's file,
 * which default-shell names by the one word. A pane, respawn or popup given no
 * program starts it as "<world file>" shell (world_shell_words), so it needs no
 * link on disk and is always this build's. A program set as default-shell is
 * started as before.
 */
#define WORLD_SHELL "shell"

int
shell_is_world(const char *shell)
{
	return (shell != NULL && strcmp(shell, WORLD_SHELL) == 0);
}

/*
 * The words that start the world's shell, then -c and line when line isn't
 * NULL (a pane's one command line with shell syntax). Where the world was
 * installed, its name is a link beside the world's file (shell.exe; a symlink
 * on Linux and macOS), and the shell starts as that, so the pane's program is
 * named shell (pane_current_command); where it wasn't (a build folder), it
 * starts as the world's file with the role.
 */
int
world_shell_words(const char *line, int *argc, char ***argv)
{
	char	 self[PATH_MAX], link[PATH_MAX], *slash;
#ifdef _WIN32
	char	*back;
#endif

	if (platform_self_path(self, sizeof self) != 0)
		return (-1);
	*argc = 0;
	*argv = NULL;
	strlcpy(link, self, sizeof link);
	slash = strrchr(link, '/');
#ifdef _WIN32
	back = strrchr(link, '\\');
	if (back != NULL && (slash == NULL || back > slash))
		slash = back;
#endif
	if (slash != NULL) {
		slash[1] = '\0';
#ifdef _WIN32
		strlcat(link, WORLD_SHELL ".exe", sizeof link);
#else
		strlcat(link, WORLD_SHELL, sizeof link);
#endif
	}
	if (slash != NULL && access(link, X_OK) == 0)
		cmd_append_argv(argc, argv, link);
	else {
		cmd_append_argv(argc, argv, self);
		cmd_append_argv(argc, argv, WORLD_SHELL);
	}
	if (line != NULL) {
		cmd_append_argv(argc, argv, "-c");
		cmd_append_argv(argc, argv, line);
	}
	/* Ended by NULL, as cmd_copy_argv's are. */
	*argv = xreallocarray(*argv, *argc + 1, sizeof **argv);
	(*argv)[*argc] = NULL;
	return (0);
}

static const char *
getshell(void)
{
#ifdef _WIN32
	const char	*shell;

	/*
	 * In a world, its own shell: a shell from the PC (the caller's SHELL,
	 * pwsh, cmd) is a guest there (kb ordos-shells-not-trusted).
	 */
	if (platform_world_file() != NULL)
		return (WORLD_SHELL);
	shell = getenv("SHELL");
	if (shell != NULL && *shell != '\0')
		return (shell);
	if (access(AT_DEFAULT_SHELL, X_OK) == 0)
		return (AT_DEFAULT_SHELL);
	shell = getenv("COMSPEC");
	if (shell != NULL && *shell != '\0')
		return (shell);
	return (_PATH_BSHELL);
#else
	struct passwd	*pw;
	const char	*shell;

	if (platform_world_file() != NULL)
		return (WORLD_SHELL);
	shell = getenv("SHELL");
	if (checkshell(shell))
		return (shell);

	pw = getpwuid(getuid());
	if (pw != NULL && checkshell(pw->pw_shell))
		return (pw->pw_shell);

	return (_PATH_BSHELL);
#endif
}

int
checkshell(const char *shell)
{
	if (shell == NULL || *shell == '\0')
		return (0);
	if (shell_is_world(shell))
		return (platform_world_file() != NULL);
#ifdef _WIN32
	if (*shell == '/') {
		log_debug("ignoring Unix shell path \"%s\" on Windows", shell);
		return (0);
	}
#else
	if (*shell != '/')
		return (0);
#endif
	if (areshell(shell))
		return (0);
	if (access(shell, X_OK) != 0)
		return (0);
	return (1);
}

static int
areshell(const char *shell)
{
	const char	*progname, *ptr;

	if ((ptr = strrchr(shell, '/')) != NULL)
		ptr++;
#ifdef _WIN32
	else if ((ptr = strrchr(shell, '\\')) != NULL)
		ptr++;
#endif
	else
		ptr = shell;
	progname = getprogname();
	if (*progname == '-')
		progname++;
	if (strcmp(ptr, progname) == 0)
		return (1);
	return (0);
}

static char *
expand_path(const char *path, const char *home)
{
	char			*expanded, *name;
	const char		*end;
	struct environ_entry	*value;

	if (strncmp(path, "~/", 2) == 0) {
		if (home == NULL)
			return (NULL);
		xasprintf(&expanded, "%s%s", home, path + 1);
		return (expanded);
	}

	if (*path == '$') {
		end = strchr(path, '/');
		if (end == NULL)
			name = xstrdup(path + 1);
		else
			name = xstrndup(path + 1, end - path - 1);
		value = environ_find(global_environ, name);
		free(name);
		if (value == NULL)
			return (NULL);
		if (end == NULL)
			end = "";
		xasprintf(&expanded, "%s%s", value->value, end);
		return (expanded);
	}

	return (xstrdup(path));
}

static void
expand_paths(const char *s, char ***paths, u_int *n, int no_realpath)
{
	const char	*home = find_home();
	char		*copy, *next, *tmp, resolved[PATH_MAX], *expanded;
	char		*path;
	u_int		 i;

	*paths = NULL;
	*n = 0;

	copy = tmp = xstrdup(s);
	while ((next = strsep(&tmp, ":")) != NULL) {
		expanded = expand_path(next, home);
		if (expanded == NULL) {
			log_debug("%s: invalid path: %s", __func__, next);
			continue;
		}
		if (no_realpath)
			path = expanded;
		else {
			if (realpath(expanded, resolved) == NULL) {
				log_debug("%s: realpath(\"%s\") failed: %s", __func__,
			  expanded, strerror(errno));
				free(expanded);
				continue;
			}
			path = xstrdup(resolved);
			free(expanded);
		}
		for (i = 0; i < *n; i++) {
			if (strcmp(path, (*paths)[i]) == 0)
				break;
		}
		if (i != *n) {
			log_debug("%s: duplicate path: %s", __func__, path);
			free(path);
			continue;
		}
		*paths = xreallocarray(*paths, (*n) + 1, sizeof *paths);
		(*paths)[(*n)++] = path;
	}
	free(copy);
}

static char *
make_label(const char *label, char **cause)
{
#ifdef _WIN32
	char		*path, *appdata;
	char		 dir[MAX_PATH];

	*cause = NULL;
	if (label == NULL)
		label = "default";

	/* Reject labels with characters unsafe for pipe names / command lines. */
	{
		const char *p;
		for (p = label; *p != '\0'; p++) {
			if (!(*p >= 'A' && *p <= 'Z') &&
			    !(*p >= 'a' && *p <= 'z') &&
			    !(*p >= '0' && *p <= '9') &&
			    *p != '.' && *p != '_' && *p != '-') {
				xasprintf(cause, "bad label character '%c'"
				    " (allowed: A-Z a-z 0-9 . _ -)", *p);
				return (NULL);
			}
		}
	}

	appdata = getenv("LOCALAPPDATA");
	if (appdata == NULL)
		appdata = getenv("APPDATA");
	if (appdata == NULL) {
		xasprintf(cause, "no suitable socket path");
		return (NULL);
	}

	snprintf(dir, sizeof dir, "%s\\ordos", appdata);
	_mkdir(dir);

	/*
	 * Return "ordos-<username>-<label>" as the label identifier: the
	 * pipe the world's language dials by the world's name (at-language's
	 * transport).
	 */
	{
		char username[256];
		DWORD size = sizeof username;
		if (!GetUserNameA(username, &size))
			strncpy(username, "user", sizeof username);
		xasprintf(&path, "ordos-%s-%s", username, label);
	}
	return (path);
#else
	char		 *path, *base;
	const char	 *dir;
	struct stat	  sb;
	uid_t		  uid;

	*cause = NULL;
	if (label == NULL)
		label = "default";
	uid = getuid();

	/*
	 * The socket is where the world's language dials the world by its name
	 * (at-language's transport): $XDG_RUNTIME_DIR/ordos/<label> on
	 * Linux, $TMPDIR/ordos-<uid>/<label> on macOS.
	 */
#ifdef __APPLE__
	dir = getenv("TMPDIR");
	if (dir == NULL || *dir == '\0')
		dir = "/tmp";
	xasprintf(&base, "%s/ordos-%ld", dir, (long)uid);
#else
	dir = getenv("XDG_RUNTIME_DIR");
	if (dir != NULL && *dir != '\0')
		xasprintf(&base, "%s/ordos", dir);
	else
		xasprintf(&base, "/run/user/%ld/ordos", (long)uid);
#endif
	if (mkdir(base, S_IRWXU) != 0 && errno != EEXIST) {
		xasprintf(cause, "couldn't create directory %s (%s)", base,
		    strerror(errno));
		goto fail;
	}
	if (lstat(base, &sb) != 0) {
		xasprintf(cause, "couldn't read directory %s (%s)", base,
		    strerror(errno));
		goto fail;
	}
	if (!S_ISDIR(sb.st_mode)) {
		xasprintf(cause, "%s is not a directory", base);
		goto fail;
	}
	if (sb.st_uid != uid || (sb.st_mode & TMUX_SOCK_PERM) != 0) {
		xasprintf(cause, "directory %s has unsafe permissions", base);
		goto fail;
	}
	xasprintf(&path, "%s/%s", base, label);
	free(base);
	return (path);

fail:
	free(base);
	return (NULL);
#endif
}

/*
 * The label a socket path was made for: on Windows what follows "-<user>-"
 * in the pipe's label (make_label's form, whatever comes before it), elsewhere
 * the socket's file name.
 */
const char *
socket_label(const char *path)
{
	const char	*p;
#ifdef _WIN32
	char		 username[256], *find;
	DWORD		 size = sizeof username;

	if (!GetUserNameA(username, &size))
		strlcpy(username, "user", sizeof username);
	xasprintf(&find, "-%s-", username);
	p = strstr(path, find);
	if (p != NULL)
		p += strlen(find);
	free(find);
	if (p != NULL && *p != '\0')
		return (p);
	if ((p = strrchr(path, '\\')) != NULL)
		return (p + 1);
#endif
	if ((p = strrchr(path, '/')) != NULL)
		return (p + 1);
	return (path);
}

/* This build's socket path for a label. */
char *
socket_label_path(const char *label, char **cause)
{
	return (make_label(label, cause));
}

char *
shell_argv0(const char *shell, int is_login)
{
	const char	*slash, *name;
	char		*argv0;

	slash = strrchr(shell, '/');
#ifdef _WIN32
	{
		const char *bslash = strrchr(shell, '\\');
		if (bslash != NULL && (slash == NULL || bslash > slash))
			slash = bslash;
	}
#endif
	if (slash != NULL && slash[1] != '\0')
		name = slash + 1;
	else
		name = shell;
	if (is_login)
		xasprintf(&argv0, "-%s", name);
	else
		xasprintf(&argv0, "%s", name);
	return (argv0);
}

const char *
sig2name(int signo)
{
     static char	s[11];

#ifdef HAVE_SYS_SIGNAME
     if (signo > 0 && signo < NSIG)
	     return (sys_signame[signo]);
#endif
     xsnprintf(s, sizeof s, "%d", signo);
     return (s);
}

const char *
find_cwd(void)
{
	char		 resolved1[PATH_MAX], resolved2[PATH_MAX];
	static char	 cwd[PATH_MAX];
	const char	*pwd;

	if (getcwd(cwd, sizeof cwd) == NULL)
		return (NULL);
	if ((pwd = getenv("PWD")) == NULL || *pwd == '\0')
		return (cwd);

	/*
	 * We want to use PWD so that symbolic links are maintained,
	 * but only if it matches the actual working directory.
	 */
	if (realpath(pwd, resolved1) == NULL)
		return (cwd);
	if (realpath(cwd, resolved2) == NULL)
		return (cwd);
	if (strcmp(resolved1, resolved2) != 0)
		return (cwd);
	return (pwd);
}

const char *
find_home(void)
{
	static const char	*home;
#ifndef _WIN32
	struct passwd		*pw;
#endif

	if (home != NULL)
		return (home);

#ifdef _WIN32
	home = getenv("USERPROFILE");
	if (home == NULL || *home == '\0')
		home = getenv("HOME");
	if (home == NULL || *home == '\0')
		home = "C:\\";
#else
	home = getenv("HOME");
	if (home == NULL || *home == '\0') {
		pw = getpwuid(getuid());
		if (pw != NULL)
			home = pw->pw_dir;
		else
			home = NULL;
	}
#endif

	return (home);
}

/*
 * The world's own folder for a user (roles-build-move 1.4), made if missing:
 * %LOCALAPPDATA%\ordos on Windows, the cache folder's ordos elsewhere (logline's
 * rule, so the sessions log sits in it), with sub made inside it when given.
 * The caller frees the path; NULL if there is no such folder.
 */
char *
ordos_dir(const char *sub)
{
	const char	*base;
	char		*dir, *path;

#ifdef _WIN32
	if ((base = getenv("LOCALAPPDATA")) == NULL || *base == '\0')
		return (NULL);
	xasprintf(&dir, "%s/ordos", base);
	_mkdir(dir);
#else
#ifdef __APPLE__
	if ((base = find_home()) == NULL)
		return (NULL);
	xasprintf(&dir, "%s/Library/Caches/ordos", base);
#else
	if ((base = getenv("XDG_CACHE_HOME")) != NULL && *base == '/')
		xasprintf(&dir, "%s/ordos", base);
	else if ((base = find_home()) != NULL) {
		xasprintf(&path, "%s/.cache", base);
		mkdir(path, S_IRWXU);
		free(path);
		xasprintf(&dir, "%s/.cache/ordos", base);
	} else
		return (NULL);
#endif
	mkdir(dir, S_IRWXU);
#endif
	if (sub == NULL)
		return (dir);
	xasprintf(&path, "%s/%s", dir, sub);
	free(dir);
#ifdef _WIN32
	_mkdir(path);
#else
	mkdir(path, S_IRWXU);
#endif
	return (path);
}

const char *
getversion(void)
{
	return (TMUX_VERSION);
}

/*
 * The world this process is in, asked of the worlds by the language's client
 * (the entry registers it, tmux_set_caller_world): 0 with its name in world,
 * else nothing claimed this process. Unset in a build with no language.
 */
static int	(*caller_world_fn)(char *, size_t);

void
tmux_set_caller_world(int (*fn)(char *, size_t))
{
	caller_world_fn = fn;
}

/*
 * The program. A build that makes a Rust binary the program (Cargo.toml, ATT-54)
 * defines TMUX_NO_MAIN and calls this from its own main.
 */
/*
 * What the platform calls upward (ordos/platform.h): sessions answers for it,
 * so the platform names nothing above it.
 */
static void
tmux_platform_fatal(const char *msg, int with_errno)
{
	if (with_errno)
		fatal("%s", msg);
	fatalx("%s", msg);
}

static void
tmux_platform_global_key(key_code key, long foreground, uint64_t at)
{
	/* KEYC_NONE is a key only the trace hears. */
	struct event_facts	ef;

	if (key == KEYC_NONE) {
		event_facts_init(&ef, EVENT_KEY_PRESSED);
		ef.when = (long long)at;
		ef.pid = foreground;
		event_raise(&ef);
	} else
		key_bindings_global(key, (pid_t)foreground);
}

static const char *
tmux_platform_key_name(key_code key)
{
	return (key_string_lookup_key(key, 0));
}

static const struct platform_calls tmux_platform_calls = {
	.debug = log_vdebug,
	.log_level = log_get_level,
	.fatal = tmux_platform_fatal,
	.global_key = tmux_platform_global_key,
	.key_name = tmux_platform_key_name,
	.crashed = server_crashing,
	.state_get = handover_platform_state_get,
	.state_set = handover_platform_state_set,
	.state_remove = handover_platform_state_remove
};

/*
 * The core's calls into the platform, set before anything else runs: by
 * tmux_main, and by a test that parses commands in its own process
 * (defaults_all_read).
 */
void
tmux_platform_init(void)
{
	platform_set_calls(&tmux_platform_calls);
}

/* The global option trees, each option at its default. */
void
tmux_options_init(void)
{
	const struct options_table_entry	*oe;

	global_options = options_create(NULL);
	global_s_options = options_create(NULL);
	global_w_options = options_create(NULL);
	for (oe = options_table; oe->name != NULL; oe++) {
		if (oe->scope & OPTIONS_TABLE_SERVER)
			options_default(global_options, oe);
		if (oe->scope & OPTIONS_TABLE_SESSION)
			options_default(global_s_options, oe);
		if (oe->scope & OPTIONS_TABLE_WINDOW)
			options_default(global_w_options, oe);
	}
}

int
tmux_main(int argc, char **argv)
{
	char					*path = NULL, *label = NULL;
	char					*cause, **var;
	const char				*s, *cwd;
	int					 opt, keys, feat = 0, fflag = 0;
	uint64_t				 flags = 0;
	u_int					 i;

	tmux_platform_init();

#ifdef _WIN32
	/* Redirect CRT assertion dialogs to stderr. */
	_CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
	_CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
	_CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
	_CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
	win32_crash_init();
	win32_full_speed();
	win32_init_environ();
	win32_wsa_init();
	win32_tty_init_utf8();
	setlocale(LC_ALL, "");
	if (setlocale(LC_CTYPE, ".UTF-8") == NULL)
		errx(1, "need UTF-8 locale (LC_CTYPE)");
	tzset();
	flags |= CLIENT_UTF8;
#else
	if (setlocale(LC_CTYPE, "en_US.UTF-8") == NULL &&
	    setlocale(LC_CTYPE, "C.UTF-8") == NULL) {
		if (setlocale(LC_CTYPE, "") == NULL)
			errx(1, "invalid LC_ALL, LC_CTYPE or LANG");
		s = nl_langinfo(CODESET);
		if (strcasecmp(s, "UTF-8") != 0 && strcasecmp(s, "UTF8") != 0)
			errx(1, "need UTF-8 locale (LC_CTYPE) but have %s", s);
	}

	setlocale(LC_TIME, "");
	tzset();
#endif

	if (**argv == '-')
		flags = CLIENT_LOGIN;

	/* A starter's pipe is the sessions role's, never its environment's. */
	event_raise_text(EVENT_STARTING, NULL);
	global_environ = environ_create();
	for (var = environ; *var != NULL; var++)
		environ_put(global_environ, *var, 0);
	if ((cwd = find_cwd()) != NULL)
		environ_set(global_environ, "PWD", 0, "%s", cwd);
#ifndef _WIN32
	expand_paths(TMUX_CONF, &cfg_files, &cfg_nfiles, 1);
#endif

	while ((opt = getopt(argc, argv, "2c:CDdf:hlL:NqS:T:uUvV")) != -1) {
		switch (opt) {
		case '2':
			tty_add_features(&feat, "256", ":,");
			break;
		case 'c':
			shell_command = optarg;
			break;
		case 'D':
			flags |= CLIENT_NOFORK;
			break;
		case 'C':
			if (flags & CLIENT_CONTROL)
				flags |= CLIENT_CONTROLCONTROL;
			else
				flags |= CLIENT_CONTROL;
			break;
		case 'f':
			if (!fflag) {
				fflag = 1;
				for (i = 0; i < cfg_nfiles; i++)
					free(cfg_files[i]);
				cfg_nfiles = 0;
			}
			cfg_files = xreallocarray(cfg_files, cfg_nfiles + 1,
			    sizeof *cfg_files);

#ifdef _WIN32
			if (strcmp(optarg, "/dev/null") == 0)
				cfg_files[cfg_nfiles++] = xstrdup("NUL");
			else
#endif
			cfg_files[cfg_nfiles++] = xstrdup(optarg);
			cfg_quiet = 0;
			break;
		case 'h':
			usage(0);
		case 'V':
			printf("tmux %s\n", getversion());
			exit(0);
		case 'l':
			flags |= CLIENT_LOGIN;
			break;
		case 'L':
			free(label);
			label = xstrdup(optarg);
			break;
		case 'N':
			flags |= CLIENT_NOSTARTSERVER;
			break;
		case 'q':
			break;
		case 'S':
			free(path);
#ifdef _WIN32
			/*
			 * On Windows, -S is an IPC label, not a file path.
			 * Strip any directory prefix (Unix paths are
			 * meaningless here) so -S /tmp/foo becomes "foo".
			 */
			if (strchr(optarg, '/') != NULL) {
				const char *base;
				fprintf(stderr, "warning: -S \"%s\" is a "
				    "Unix-style path; on Windows the "
				    "basename is used as an IPC label\n",
				    optarg);
				base = strrchr(optarg, '/') + 1;
				if (*base == '\0')
					base = "default";
				path = xstrdup(base);
			} else
#endif
			path = xstrdup(optarg);
			break;
		case 'T':
			tty_add_features(&feat, optarg, ":,");
			break;
		case 'u':
			flags |= CLIENT_UTF8;
			break;
		case 'v':
			log_add_level();
			break;
		default:
			usage(1);
		}
	}
	argc -= optind;
	argv += optind;

	if (shell_command != NULL && argc != 0)
		usage(1);
	if ((flags & CLIENT_NOFORK) && argc != 0)
		usage(1);
	if ((flags & CLIENT_NOFORK) && label != NULL && path == NULL)
		server_keep_empty = 1;

#ifndef _WIN32
	if ((ptm_fd = getptmfd()) == -1)
		err(1, "getptmfd");
#endif
	if (pledge("stdio rpath wpath cpath flock fattr unix getpw sendfd "
	    "recvfd proc exec tty ps", NULL) != 0)
		err(1, "pledge");

	/*
	 * A pane is a UTF-8 terminal, so if ORDOS is set, assume UTF-8.
	 * Otherwise, if the user has set LC_ALL, LC_CTYPE or LANG to contain
	 * UTF-8, it is a safe assumption that either they are using a UTF-8
	 * terminal, or if not they know that output from UTF-8-capable
	 * programs may be wrong.
	 */
	if (getenv("ORDOS") != NULL)
		flags |= CLIENT_UTF8;
	else {
		s = getenv("LC_ALL");
		if (s == NULL || *s == '\0')
			s = getenv("LC_CTYPE");
		if (s == NULL || *s == '\0')
			s = getenv("LANG");
		if (s == NULL || *s == '\0')
			s = "";
		if (strcasestr(s, "UTF-8") != NULL ||
		    strcasestr(s, "UTF8") != NULL)
			flags |= CLIENT_UTF8;
	}

	tmux_options_init();

	/*
	 * The default shell comes from SHELL or from the user's passwd entry
	 * if available.
	 */
	options_set_string(global_s_options, "default-shell", 0, "%s",
	    getshell());

	/* Override keys to vi if VISUAL or EDITOR are set. */
	if ((s = getenv("VISUAL")) != NULL || (s = getenv("EDITOR")) != NULL) {
		options_set_string(global_options, "editor", 0, "%s", s);
		if (strrchr(s, '/') != NULL)
			s = strrchr(s, '/') + 1;
		if (strstr(s, "vi") != NULL)
			keys = MODEKEY_VI;
		else
			keys = MODEKEY_EMACS;
		options_set_number(global_s_options, "status-keys", keys);
		options_set_number(global_w_options, "mode-keys", keys);
	}
	/*
	 * If socket is specified on the command-line with -S or -L, it is
	 * used. Otherwise, $ORDOS (the world a pane is in) is checked and if
	 * that fails "default" is used.
	 */
	if (path == NULL && label == NULL) {
		s = getenv("ORDOS");
		if (s != NULL && *s != '\0' && *s != ',') {
			path = xstrdup(s);
			path[strcspn(path, ",")] = '\0';
		}
	}
	/*
	 * Nothing names a world: ask the worlds that are listening which holds
	 * this process, as the language's clients do (a shell that was in a pane
	 * before the world was ordos has no ORDOS, but is in its pane's job).
	 * None claims it: "default", as before.
	 */
	if (path == NULL && label == NULL && caller_world_fn != NULL) {
		char	world[256];

		if (caller_world_fn(world, sizeof world) == 0)
			label = xstrdup(world);
	}
	if (path == NULL) {
		if ((path = make_label(label, &cause)) == NULL) {
			if (cause != NULL) {
				fprintf(stderr, "%s\n", cause);
				free(cause);
			}
			exit(1);
		}
		flags |= CLIENT_DEFAULTSOCKET;
	}
	socket_path = path;
	free(label);

	/* Pass control to the client. */
	exit(client_main(osdep_event_init(), argc, argv, flags, feat));
}

#ifndef TMUX_NO_MAIN
/* roles' (roles/at-programs.c): an entry's call, as src/main.rs makes it. */
void	at_tmux_set_programs(const char *);

/*
 * The world compiles its program table in (at_tmux_set_programs); tmux built
 * on its own, for this repo's tests, takes one from the file
 * ORDOS_PROGRAMS_TABLE names, as src/main.rs does.
 */
static void
main_programs_table(void)
{
	const char	*file = getenv("ORDOS_PROGRAMS_TABLE");
	FILE		*f;
	char		*buf;
	size_t		 size;

	if (file == NULL || *file == '\0' || (f = fopen(file, "rb")) == NULL)
		return;
	buf = xmalloc(1024 * 1024 + 1);
	size = fread(buf, 1, 1024 * 1024, f);
	fclose(f);
	buf[size] = '\0';
	at_tmux_set_programs(buf);
	free(buf);
}

int
main(int argc, char **argv)
{
	main_programs_table();
	return (tmux_main(argc, argv));
}
#endif
