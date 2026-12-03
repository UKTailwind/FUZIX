#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/stat.h>

unsigned short newmode;

void writes(const char *p)
{
    write(2, p, strlen(p));
}

/* With -p the missing parents are made first, walking a copy of the name
   from left to right.  This was a recursion on one static buffer, which
   never ended for an absolute name ("/" made "/" again): the stack ran
   down into newmode and the buffer, and mkdir -p /tmp/x made /tmp/x with
   a junk mode and a mode-000 directory with a junk name in the current
   directory.  It also lost the middle level of a/b/c. */
int make_dir(const char *name, int f)
{
    static char iname[512];
    struct stat st;
    char *p;

    if (f) {
	if (strlcpy(iname, name, sizeof(iname)) >= sizeof(iname)) {
	    errno = ENAMETOOLONG;
	    return 1;
	}
	p = iname;
	while (*p == '/')
	    p++;
	while ((p = strchr(p, '/')) != NULL) {
	    *p = 0;
	    mkdir(iname, newmode | 0300);	/* one that exists is fine */
	    *p = '/';
	    while (*p == '/')
		p++;
	}
    }
    if (mkdir(name, newmode) == 0)
	return 0;
    /* -p: a directory that is already there is not an error */
    if (f && errno == EEXIST && stat(name, &st) == 0 && S_ISDIR(st.st_mode))
	return 0;
    return 1;
}


int main(int argc, char *argv[])
{
    int i, parent = 0, er = 0;

    if (argv[1] && (argv[1][0] == '-') && (argv[1][1] == 'p'))
	parent = 1;

    newmode = 0777 & ~umask(0);

    for (i = parent + 1; i < argc; i++) {
	if (argv[i][0] != '-') {

	    if (make_dir(argv[i], parent)) {
	        writes("mkdir: cannot create directory '");
	        writes(argv[i]);
	        perror("'");
		er = 1;
	    }
	} else {
	    writes("mkdir: usage error\n");
	    exit(1);
	}
    }
    return er;
}
