# `.ppkg` package format

A `.ppkg` file is a **ZIP-compatible archive** containing the package
source tree plus its `pooria.json`. It can be produced by `por publish`
or by any tool that writes stored (uncompressed) ZIP entries — e.g.
`zip -0 -r`. The reader lives in `src/zip.c`.

## Layout

```
hello-1.0.0.ppkg
├── pooria.json              required: the package manifest
├── src/main.pooria          whatever the package ships
├── README.md                optional, usual files
└── …
```

Rules enforced by `por publish` when packing:

* every regular file under the project root is included, except:
  `.pooria/`, `.git/`, `dist/`, `node_modules/`, `pooria.lock`,
  `.gitignore`, `*.ppkg`, `*.pbc`;
* symlinks are skipped (with a warning) — they are never packaged;
* entry names are `/`-separated relative paths;
* the archive is **deterministic**: entries sorted by name, fixed DOS
  timestamp (1980-01-01, `0x21`), time 0, "version made by" 2.0 —
  packing the same tree twice yields byte-identical files.

Companion files written next to the archive:

* `<name>-<version>.ppkg.sha256` — `<hex>  <filename>` (sha256sum format);
* `release.json` — tag, name, version, sha256, artifact filename,
  repository, `pooria` range, description, license (input for registry
  metadata).

## ZIP profile (v1)

| Property | Value |
| --- | --- |
| Compression method | **stored only** (method 0). Deflated entries are rejected with a message telling you to repack with `zip -0` |
| Encryption | rejected |
| Entries per archive | ≤ 1024 |
| Size per entry | ≤ 32 MiB |
| Total uncompressed | ≤ 64 MiB |
| Entry name | < 512 bytes, no NUL bytes |
| CRC | CRC-32 (IEEE, same polynomial as ZIP) verified for every entry read |

## Safe extraction

`zip_extract()` treats every archive as hostile input and rejects:

* absolute paths (`/…`), drive letters (`C:…`), backslashes as
  separators, empty names;
* path traversal (`..` components, including `a/../../b`);
* embedded NUL bytes in entry names;
* symlink entries (UNIX mode `0120000` in external attributes when a
  UNIX creator is declared);
* duplicate entry names, including names that differ only by ASCII case
  (`A.txt` / `a.txt` collide on Windows and macOS);
* directory entries that carry data; a DOS directory attribute (`0x10`)
  on a zero-byte entry without a trailing slash is extracted as a
  directory;
* local/central header name mismatches (swap attacks);
* encrypted entries, non-stored methods, size mismatches between the
  central directory and the local header;
* CRC mismatches (corruption or tampering);
* entry-count, per-file and total-size bombs;
* central directory not found within a bounded scan (≤ 65 557 bytes
  from EOF) or pointing outside the file, including 32-bit
  `cd_off`/`cd_size` sums that would wrap.

On failure, every file the call already wrote is removed before
returning; the caller's destination directory itself is not deleted.

Additional guarantees:

* parent directories are created as needed, but only inside the target
  directory;
* extracted files are written `0644` — **never executable**, so a
  package cannot plant an executable hook;
* extraction writes to the destination directly only after the whole
  archive passes validation of each entry as it streams; installs use a
  temporary directory + rename (see docs/package-manager.md).

## Integrity metadata

After installation the package manager writes
`.pooria/packages/<name>/<version>/.integrity.json`:

```json
{
  "version": 1,
  "files": {
    "pooria.json": "<sha256 hex>",
    "src/main.pooria": "<sha256 hex>"
  }
}
```

Keys are sorted; `.integrity.json` itself is excluded. `por verify`
re-hashes every listed file, fails on any mismatch, and also fails on
**unexpected extra files** (anything not listed). The embedded
`pooria.json` must name and version-match the lockfile entry.

## Reading pieces in memory

`zip_read_entry()` and `zip_has_entry()` let code inspect an archive
without extracting it (used by `por validate` for manifests and by the
tests for attack cases). `zip_path_safe()` is exposed for unit testing
the path rules.

## Versioning

The format itself has no header: it is plain ZIP, so tooling interoperates
with standard unzip tools. Format additions (e.g. deflation support)
will be additive; readers must keep rejecting what they cannot verify.
