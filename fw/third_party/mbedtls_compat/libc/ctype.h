#ifndef PANOTUNE_MBED_LIBC_CTYPE_H
#define PANOTUNE_MBED_LIBC_CTYPE_H
static inline int isdigit(int c) { return c >= '0' && c <= '9'; }
static inline int isxdigit(int c) { return isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
static inline int tolower(int c) { return (c >= 'A' && c <= 'Z') ? (c + ('a' - 'A')) : c; }
static inline int toupper(int c) { return (c >= 'a' && c <= 'z') ? (c - ('a' - 'A')) : c; }
static inline int isspace(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }
#endif
