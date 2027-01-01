# Unicode 17.0.0 text data

This directory vendors the normative inputs of Xray's general categories,
default casing, and White_Space. Generators run offline.

- Unicode version: 17.0.0
- Download date: 2026-07-15

Versioned sources:

- `DerivedCoreProperties.txt`: https://www.unicode.org/Public/17.0.0/ucd/DerivedCoreProperties.txt
- `UnicodeData.txt`: https://www.unicode.org/Public/17.0.0/ucd/UnicodeData.txt
- `SpecialCasing.txt`: https://www.unicode.org/Public/17.0.0/ucd/SpecialCasing.txt
- `PropList.txt`: https://www.unicode.org/Public/17.0.0/ucd/PropList.txt
- `LICENSE.txt`: https://www.unicode.org/license.txt

The checked-in `SHA256SUMS` file is verified before generation. Refreshing any
input requires an explicit Unicode-version update and regenerated tables,
tests, size measurements, and performance measurements in the same change.

Generate the tables of letters and numbers, and those of casing and White_Space:

```sh
python3 scripts/gen_unicode_letter_table.py
python3 scripts/gen_unicode_text_source.py
```

Verification command:

```sh
python3 scripts/check_unicode_generated.py
```
