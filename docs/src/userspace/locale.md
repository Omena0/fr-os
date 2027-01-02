# Locale

There is one locale: English, with text in **UTF-8**, and everything else as in C: a decimal point, no separators in numbers, and strings in the order of their bytes, which for UTF-8 is that of the characters.

Its names are `C`, `POSIX` and `C.UTF-8`. A program that calls `setlocale(LC_ALL, "")` gets it whatever `LANG` says, and other names are an error (`NULL`), so that programs notice that their language is not there.

`nl_langinfo(CODESET)` is `UTF-8`, which is how programs find out that they can use it, and `MB_CUR_MAX` is 4.

## Wide Characters

A `wchar_t` has 32 bits and is a Unicode code point. `wchar.h` has the functions for strings of them, and for the way from and to UTF-8.

- What is no UTF-8 is an error (`EILSEQ`): bytes that do not belong together, characters in more bytes than they need, surrogates (U+D800 to U+DFFF), and everything above U+10FFFF.
- A `mbstate_t` has the first bytes of a character whose others have not come yet. `mbrtowc` can therefore be given the data of a file in pieces.
- `wcwidth` says how many columns of a terminal a character takes: 2 for those of East Asia and most emoji, and 0 for marks that go onto the character ahead of them. The tables are in `src/libc/src/wcwidth.c`.
- Streams contain bytes. `fputwc` and `fputc` can be mixed on the same one, and `fwide` changes nothing.

`towupper`, `iswalpha` and the like are in `src/libc/src/wctype.c`.

## More Languages

Other locales would need files with their names of days and months, formats, and order of strings, and programs need their messages in each language. Nothing of that exists. `locale_t`, `newlocale` and `uselocale` are there for programs that want to be sure to have the C locale.

## Related Documents

- [C Library](libc.md)
