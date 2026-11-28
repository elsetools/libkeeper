# Hyphenation patterns

Liang hyphenation patterns (LibreOffice / hyphen `.dic` format), built into LibKeeper. The built-in
converter uses them to put soft hyphens into books for e-readers that do not hyphenate the
language themselves (`src/hyphenator.cpp`). They are taken from the LibreOffice dictionaries
(<https://git.libreoffice.org/dictionaries>), as packaged by Debian and calibre.

| File | Language | Authors | License |
|---|---|---|---|
| `hyph_ru_RU.dic` | Russian | © 1997–2008 Alexander I. Lebedev | BSD-style, below (unmodified) |
| `hyph_be_BY.dic` | Belarusian | © 2008 Aleś Bułojčyk | CC BY-SA 4.0 or LGPL-3 |
| `hyph_uk_UA.dic` | Ukrainian | © 1998–2002 Maksym Polyakov | GPL-2.0-or-later |
| `hyph_pl_PL.dic` | Polish | © 1987 Hanna Kołodziejska, 1987–1995 Bogusław Jackowski, Marek Ryćko; Artur Polaczyński (conversion) | LGPL; based on `plhyph.tex` 3.0a. Converted from ISO 8859-2 to UTF-8 for LibKeeper. |

## Russian patterns (hyph_ru_RU.dic)

Copyright (c) 1997-2008, Alexander I. Lebedev
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:

* Redistributions of source code must retain the above copyright
  notice, this list of conditions and the following disclaimer.
* Redistributions in binary form must reproduce the above copyright
  notice, this list of conditions and the following disclaimer in the
  documentation and/or other materials provided with the distribution.
* Modified versions must be clearly marked as such.
* The name of Alexander I. Lebedev may not be used to endorse or promote
  products derived from this software without specific prior written
  permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE
LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
POSSIBILITY OF SUCH DAMAGE.
