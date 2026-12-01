/* std::char_traits<unsigned char> for WON's RawBuffer (VC6's library had a generic one; libc++ doesn't). */
#ifndef AVP2M_CHAR_TRAITS_H
#define AVP2M_CHAR_TRAITS_H
#include <string>
#include <cstring>
namespace std {
template <> struct char_traits<unsigned char> {
    typedef unsigned char char_type;
    typedef int int_type;
    typedef streamoff off_type;
    typedef streampos pos_type;
    typedef mbstate_t state_type;
    static void assign(char_type &a, const char_type &b) { a = b; }
    static bool eq(char_type a, char_type b) { return a == b; }
    static bool lt(char_type a, char_type b) { return a < b; }
    static int compare(const char_type *a, const char_type *b, size_t n) { return n ? memcmp(a, b, n) : 0; }
    static size_t length(const char_type *s) { size_t n = 0; while (s[n]) n++; return n; }
    static const char_type *find(const char_type *s, size_t n, const char_type &c)
    { return (const char_type *)(n ? memchr(s, c, n) : 0); }
    static char_type *move(char_type *d, const char_type *s, size_t n) { return n ? (char_type *)memmove(d, s, n) : d; }
    static char_type *copy(char_type *d, const char_type *s, size_t n) { return n ? (char_type *)memcpy(d, s, n) : d; }
    static char_type *assign(char_type *d, size_t n, char_type c) { return n ? (char_type *)memset(d, c, n) : d; }
    static int_type not_eof(int_type c) { return c == eof() ? 0 : c; }
    static char_type to_char_type(int_type c) { return (char_type)c; }
    static int_type to_int_type(char_type c) { return c; }
    static bool eq_int_type(int_type a, int_type b) { return a == b; }
    static int_type eof() { return -1; }
};
}
#endif
