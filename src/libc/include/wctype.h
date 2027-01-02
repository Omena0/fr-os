/*
 * wctype.h - what kind of character a code point is.
 *
 * For Latin, Greek and Cyrillic that is exact, for the other scripts only as far as what is a
 * letter.
 */
#ifndef WCTYPE_H
#define WCTYPE_H

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned int wint_t;
typedef unsigned long wctype_t;

int iswalnum(wint_t c);
int iswalpha(wint_t c);
int iswblank(wint_t c);
int iswcntrl(wint_t c);
int iswdigit(wint_t c);
int iswgraph(wint_t c);
int iswlower(wint_t c);
int iswprint(wint_t c);
int iswpunct(wint_t c);
int iswspace(wint_t c);
int iswupper(wint_t c);
int iswxdigit(wint_t c);

/* By name, such as "alpha". Returns 0 if there is no such class. */
wctype_t wctype(const char *name);
int iswctype(wint_t c, wctype_t type);

wint_t towlower(wint_t c);
wint_t towupper(wint_t c);

/* "tolower" or "toupper". */
typedef const int *wctrans_t;
wctrans_t wctrans(const char *name);
wint_t towctrans(wint_t c, wctrans_t how);

#ifdef __cplusplus
}
#endif

#endif /* WCTYPE_H */
