# kk-kabuk: third-party components and licences

Nothing third-party is stored in this directory; the build fetches or copies it (see `INDIRME.md`, pinned versions and sha256).

| Component | Version | Licence | How it is used |
|---|---|---|---|
| LVGL | v9.2.2 (tag archive) | MIT | `lvgl/src/**/*.c` compiled by `Makefile`; its cmake/python scripts are not run |
| DejaVu Sans, DejaVu Sans Bold | 2.37 (Debian/Ubuntu `fonts-dejavu-core`) | Bitstream Vera Fonts licence + public-domain DejaVu changes | embedded at build time and rendered with LVGL tiny_ttf (Turkish glyphs) |
| Icons | — | — | drawn with LVGL primitives in `src/kk-kabuk.c`; no icon font |

The shell itself (`src/`, `tools/`, `test/`) follows the licence of this repository.
