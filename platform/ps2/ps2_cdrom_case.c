/******************************************************************************

	ps2_cdrom_case.c  (PicoDrive PS2)

	Lecture depuis un disque (cdrom0:) avec des noms ISO9660 en majuscules,
	et lecture des dossiers du disque.

	1) Les noms d'un disque ISO9660 sont en MAJUSCULES et le BIOS de la PS2
	   compare les noms en respectant la casse. PicoDrive demande "skin/...",
	   "config.txt", etc. en minuscules, ce qui echoue sur un disque.
	   Ce fichier intercepte (option du lien --wrap) fopen/open/stat/mkdir/
	   opendir : si le chemin est sur cdrom0: (ou relatif alors que le
	   repertoire courant est sur cdrom0:), tout ce qui suit "cdrom0:" est mis
	   en majuscules. Les autres chemins (mass:, mc0:, ...) ne sont jamais
	   modifies.

	2) Le pilote "cdrom0:" du BIOS ne sait pas lister un dossier (le journal
	   PCSX2 affiche "nulldev call"), donc le navigateur de fichiers restait
	   vide. opendir() sur cdrom0: est donc redirige vers le pilote "cdfs:"
	   (charge par ps2_drivers), qui sait lister les dossiers. Les fichiers
	   eux-memes continuent d'etre lus par cdrom0:.

******************************************************************************/

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <limits.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/types.h>
#include <sys/stat.h>

#define CDROM_PREFIX      "cdrom0:"
#define CDROM_PREFIX_LEN  7
#define CDFIX_MAX_LOGS    400
#define CDFIX_MAX_DIRLOGS 60

extern FILE          *__real_fopen(const char *path, const char *mode);
extern int            __real_open(const char *path, int flags, ...);
extern int            __real_stat(const char *path, struct stat *st);
extern int            __real_mkdir(const char *path, mode_t mode);
extern DIR           *__real_opendir(const char *path);
extern struct dirent *__real_readdir(DIR *dir);

static int  cwd_state = -1;         /* -1 = pas encore teste, 0 = non, 1 = oui */
static char cwd_saved[PATH_MAX];
static int  log_budget = CDFIX_MAX_LOGS;
static int  dirlog_budget = CDFIX_MAX_DIRLOGS;

/* Vrai si le repertoire courant est sur le disque (cdrom0:). */
static int cwd_is_cdrom(void)
{
	if (cwd_state < 0)
	{
		cwd_saved[0] = '\0';
		cwd_state = 0;
		if (getcwd(cwd_saved, sizeof(cwd_saved)) != NULL
			&& strncmp(cwd_saved, CDROM_PREFIX, CDROM_PREFIX_LEN) == 0)
			cwd_state = 1;
		printf("[cdfix] cwd=[%s] cdrom=%d\n", cwd_saved, cwd_state);
	}
	return cwd_state;
}

/* Renvoie le chemin corrige (dans out) ou le chemin d'origine s'il n'y a rien a faire. */
static const char *cdrom_fix_case(const char *path, char *out, size_t out_size)
{
	size_t i, n, start;

	if (path == NULL)
		return path;

	if (strncmp(path, CDROM_PREFIX, CDROM_PREFIX_LEN) == 0)
		start = CDROM_PREFIX_LEN;
	else if (strchr(path, ':') == NULL && cwd_is_cdrom())
		start = 0;
	else
		return path;

	n = strlen(path);
	if (n + 1 > out_size)
		return path;

	for (i = 0; i < n; i++)
	{
		char c = path[i];

		if (i >= start && c >= 'a' && c <= 'z')
			c = (char)(c - 'a' + 'A');
		out[i] = c;
	}
	out[n] = '\0';

	if (log_budget > 0 && strcmp(path, out) != 0)
	{
		log_budget--;
		printf("[cdfix] %s -> %s\n", path, out);
	}
	return out;
}

/* Fichiers sans extension : selon l'outil qui a cree l'ISO, le nom sur le
 * disque est "NOM" ou "NOM." (avec un point final). Si l'ouverture echoue,
 * on reessaie avec un point final. Renvoie 1 si alt est rempli. */
static int cdrom_alt_dot(const char *fixed, char *alt, size_t alt_size)
{
	const char *slash, *base;
	size_t n;

	if (fixed == NULL)
		return 0;
	if (strncmp(fixed, CDROM_PREFIX, CDROM_PREFIX_LEN) != 0 && !cwd_is_cdrom())
		return 0;

	slash = strrchr(fixed, '/');
	base = (slash != NULL) ? slash + 1 : fixed;
	if (*base == '\0' || strchr(base, '.') != NULL || strchr(base, ';') != NULL)
		return 0;

	n = strlen(fixed);
	if (n + 2 > alt_size)
		return 0;
	memcpy(alt, fixed, n);
	alt[n] = '.';
	alt[n + 1] = '\0';
	if (log_budget > 0)
	{
		log_budget--;
		printf("[cdfix] retry with dot: %s\n", alt);
	}
	return 1;
}

/* Transforme un chemin du disque en chemin "cdfs:/DOSSIER/SOUS" (anti-slash
 * remplaces par des slash, doubles slash supprimes, pas de slash final).
 * Renvoie 0 si le chemin n'est pas sur le disque. */
static int cdrom_to_cdfs(const char *path, char *out, size_t out_size)
{
	char tmp[PATH_MAX];
	const char *rest;
	size_t i, o = 0;

	if (path == NULL)
		return 0;

	if (strncmp(path, CDROM_PREFIX, CDROM_PREFIX_LEN) == 0)
	{
		rest = path + CDROM_PREFIX_LEN;
	}
	else if (strchr(path, ':') == NULL && cwd_is_cdrom())
	{
		/* chemin relatif : on le place apres le repertoire courant */
		if (strlen(cwd_saved) + strlen(path) + 2 > sizeof(tmp))
			return 0;
		strcpy(tmp, cwd_saved + CDROM_PREFIX_LEN);
		strcat(tmp, "/");
		strcat(tmp, path);
		rest = tmp;
	}
	else
		return 0;

	if (out_size < 8)
		return 0;
	memcpy(out, "cdfs:/", 6);
	o = 6;
	for (i = 0; rest[i] != '\0' && o + 1 < out_size; i++)
	{
		char c = rest[i];

		if (c == '\\')
			c = '/';
		if (c == '/' && out[o - 1] == '/')
			continue;
		out[o++] = c;
	}
	while (o > 6 && out[o - 1] == '/')
		o--;
	out[o] = '\0';
	return 1;
}

FILE *__wrap_fopen(const char *path, const char *mode)
{
	char buf[PATH_MAX], alt[PATH_MAX];
	const char *fixed = cdrom_fix_case(path, buf, sizeof(buf));
	FILE *f = __real_fopen(fixed, mode);

	if (f == NULL && cdrom_alt_dot(fixed, alt, sizeof(alt)))
		f = __real_fopen(alt, mode);
	/* Lecture seule : gros tampon stdio (256 Ko). Sans ca, chaque secteur
	 * du CD est relu 5-6 fois avec de petites lectures -> chargement tres lent. */
	if (f != NULL && mode != NULL && mode[0] == 'r' && strchr(mode, '+') == NULL)
		setvbuf(f, NULL, _IOFBF, 256 * 1024);
	return f;
}

int __wrap_open(const char *path, int flags, ...)
{
	char buf[PATH_MAX], alt[PATH_MAX];
	const char *fixed;
	int mode = 0, fd;

	if (flags & O_CREAT)
	{
		va_list ap;

		va_start(ap, flags);
		mode = va_arg(ap, int);
		va_end(ap);
	}
	fixed = cdrom_fix_case(path, buf, sizeof(buf));
	fd = __real_open(fixed, flags, mode);
	if (fd < 0 && !(flags & O_CREAT) && cdrom_alt_dot(fixed, alt, sizeof(alt)))
		fd = __real_open(alt, flags, mode);
	return fd;
}

int __wrap_stat(const char *path, struct stat *st)
{
	char buf[PATH_MAX], alt[PATH_MAX];
	const char *fixed = cdrom_fix_case(path, buf, sizeof(buf));
	int r = __real_stat(fixed, st);

	if (r != 0 && cdrom_alt_dot(fixed, alt, sizeof(alt)))
		r = __real_stat(alt, st);
	return r;
}

int __wrap_mkdir(const char *path, mode_t mode)
{
	char buf[PATH_MAX];

	return __real_mkdir(cdrom_fix_case(path, buf, sizeof(buf)), mode);
}

DIR *__wrap_opendir(const char *path)
{
	char buf[PATH_MAX], cdfs[PATH_MAX];
	DIR *d;

	if (cdrom_to_cdfs(path, cdfs, sizeof(cdfs)))
	{
		d = __real_opendir(cdfs);
		if (dirlog_budget > 0)
		{
			dirlog_budget--;
			printf("[cdfix] opendir %s -> %s : %s\n", path, cdfs, d ? "ok" : "ECHEC");
		}
		if (d != NULL)
			return d;
	}
	return __real_opendir(cdrom_fix_case(path, buf, sizeof(buf)));
}

/* Les noms lus sur un disque peuvent finir par ";1" (numero de version
 * ISO9660) : on l'enleve pour que le filtre d'extensions du navigateur
 * (.bin, .md, ...) fonctionne. */
struct dirent *__wrap_readdir(DIR *dir)
{
	struct dirent *e = __real_readdir(dir);

	if (e != NULL)
	{
		char *semi = strrchr(e->d_name, ';');

		if (semi != NULL && semi[1] >= '0' && semi[1] <= '9')
			*semi = '\0';
		if (dirlog_budget > 0)
		{
			dirlog_budget--;
			printf("[cdfix] readdir: %s (d_type=%d)\n", e->d_name, (int)e->d_type);
		}
	}
	return e;
}
