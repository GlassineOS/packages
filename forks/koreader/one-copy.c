// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * KOReader runs once per session: a second start hands its book to the running copy and ends.
 *
 * The running copy holds a lock and a datagram socket in $XDG_RUNTIME_DIR. A thread sleeps on
 * the socket and turns each path into SDL's "a file was dropped on the window", which wakes
 * KOReader's own wait for events: nothing polls. The socket is bound before the window is
 * there, so what arrives while KOReader starts waits in it.
 *
 * The lock is fcntl's, not flock's: KOReader forks helpers, and a helper that outlives it
 * must not keep the lock.
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <SDL3/SDL_events.h>

static int sock = -1;
static bool (*push_event)(SDL_Event *);

/* 1: another copy runs and has got PATH ("" for none); 0: this is the one that runs, or
 * there is no telling (then it starts as ever) */
int one_copy_start(const char *path)
{
	const char *dir = getenv("XDG_RUNTIME_DIR");
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	struct flock whole = { .l_type = F_WRLCK, .l_whence = SEEK_SET };
	char lock[sizeof a.sun_path];

	if (!dir || *dir != '/' || strlen(path) >= PATH_MAX ||
	    snprintf(a.sun_path, sizeof a.sun_path, "%s/koreader.sock", dir) >= (int)sizeof a.sun_path ||
	    snprintf(lock, sizeof lock, "%s/koreader.lock", dir) >= (int)sizeof lock)
		return 0;
	int fd = open(lock, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0) return 0;
	/* twenty tries: the other copy may hold the lock and not have its socket yet */
	for (int i = 0; i < 20; i++) {
		if (fcntl(fd, F_SETLK, &whole) == 0) {
			/* (fd stays open: closing it would give the lock back) */
			unlink(a.sun_path);
			sock = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
			if (sock >= 0 && bind(sock, (struct sockaddr *)&a, sizeof a) == 0 && chmod(a.sun_path, 0600) == 0)
				return 0;
			if (sock >= 0) close(sock);
			sock = -1;
			close(fd);      /* not reachable: others start as ever */
			return 0;
		}
		if (errno != EACCES && errno != EAGAIN) break;
		int s = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
		if (s < 0) break;
		ssize_t n = sendto(s, path, strlen(path) + 1, MSG_DONTWAIT | MSG_NOSIGNAL, (struct sockaddr *)&a, sizeof a);
		close(s);
		if (n >= 0) { close(fd); return 1; }
		usleep(50 * 1000);
	}
	close(fd);
	return 0;
}

static void *receive(void *unused)
{
	(void)unused;
	static char path[PATH_MAX];
	for (;;) {
		ssize_t n = recv(sock, path, sizeof path, 0);
		if (n < 0 && errno == EINTR) continue;
		if (n < 0) return NULL;
		if (n < 2 || path[n - 1] || path[0] != '/') continue;
		SDL_Event e = { .type = SDL_EVENT_DROP_FILE };
		/* never freed: nobody says when the event has been read, and it is one path per book */
		e.drop.data = strdup(path);
		if (e.drop.data) push_event(&e);
	}
}

/* once SDL takes events: PUSH is its SDL_PushEvent */
void one_copy_listen(void *push)
{
	pthread_t t;
	sigset_t all, old;
	if (sock < 0 || push_event) return;
	push_event = (bool (*)(SDL_Event *))push;
	sigfillset(&all);
	pthread_sigmask(SIG_SETMASK, &all, &old);       /* signals are for KOReader's own thread */
	if (pthread_create(&t, NULL, receive, NULL) == 0) pthread_detach(t);
	pthread_sigmask(SIG_SETMASK, &old, NULL);
}
