/* Minimal config.h stub for PsiConnect - plptools integration headers.
 * Generated instead of running autoconf configure. */
#pragma once

#define PACKAGE_NAME    "plptools"
#define PACKAGE_VERSION "1.0.26"
#define VERSION         PACKAGE_VERSION

/* Default ncpd TCP port */
#define DPORT 7501

/* Disable NLS to avoid libintl dependency */
#undef ENABLE_NLS

/* Prevent libintl.h from being included - we define all NLS macros as stubs */
#define _LIBINTL_H 1
#define __LIBINTL_H 1

/* Provide gettext stubs so nothing tries to call them */
#define gettext(s)         (s)
#define dgettext(d, s)     (s)
#define dcgettext(d, s, c) (s)
#define ngettext(s, p, n)  ((n) == 1 ? (s) : (p))
#define textdomain(d)
#define bindtextdomain(p, d)
#define bind_textdomain_codeset(d, c)

/* Translation macros as no-ops */
#define _(String)    (String)
#define N_(String)   (String)

/* Standard feature checks */
#define HAVE_UNISTD_H 1
#define HAVE_STRING_H 1
#define HAVE_STDLIB_H 1
#define HAVE_CONFIG_H 1
