#ifndef _TREMOR_COMPAT_CTYPE_H
#define _TREMOR_COMPAT_CTYPE_H
static inline int toupper(int c) { return (c >= 'a' && c <= 'z') ? (c - ('a' - 'A')) : c; }
static inline int tolower(int c) { return (c >= 'A' && c <= 'Z') ? (c + ('a' - 'A')) : c; }
#endif
