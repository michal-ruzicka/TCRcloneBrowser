# CLAUDE.md - rclone File System Plugin for Total Commander (WFX)

Specification, security rules and conventions of TCRcloneBrowser. Read it
before changing anything; keep it current when a decision changes.

## 1. What this is

A **read-only File System Plugin (WFX)** for Total Commander, in **pure C11**,
that browses the remotes of the user's rclone configuration files and copies
files out of them (`F5`, `F3`, `Ctrl+Q`). It is a sibling of TCResticBrowser
(same repository layout, build, hardening and password handling) and runs the
official `rclone.exe` as a hidden child process for every operation. It
started from TCResticBrowser's code, a fork of Pietro Partescano's Restic WFX
Plugin, parts of which remain: their copyright line stays in `LICENSE.md` and
in the DLL's version resource (the MIT License requires it).

Out of scope, deliberately: anything that changes a remote (upload, delete,
move, mkdir, set time/attributes). Those `Fs*` functions are not exported,
because Total Commander enables an operation as soon as its symbol exists.

## 2. Decisions the maintainer made (do not revisit without them)

- **No rclone server, no listener.** No `rclone rcd`, `serve`, `mount` or
  anything else that listens on localhost: a local port cannot be secured
  reasonably against other processes of the same machine. Every listing and
  copy is its own `rclone` process talking over pipes.
- **The plugin INI holds no secrets and no remotes.** Remotes (with tokens
  and keys) stay in rclone's own configuration files, which the INI only
  points to; the user is encouraged to encrypt them
  (`rclone config encryption set`).
- **Several configuration files**, each under an alias in `[Configs]`, each a
  top-level folder. Without `[Configs]` there is one folder, `DefaultConfig`, for the
  file rclone finds itself (`%APPDATA%\rclone\rclone.conf`, or a portable
  `rclone.conf` next to `rclone.exe`).
- **Password of an encrypted configuration**, per alias: rclone runs
  `[Config: <alias>] PasswordCommand`, else the plugin prompts. **No password
  file**: rclone cannot read one itself, and the plugin must not feed rclone
  secrets from sources rclone does not support (the maintainer decided so). The
  INI configures only how rclone is called. A prompted
  password is handled exactly like TCResticBrowser's repository password: in
  protected memory only, for the minimum time (section 5).
- **Logging is optional and off by default** (`[Logging] LogPath`), and must
  never contain a password (only its length and whitespace/invisible
  character hints).

## 3. Configuration (`TCRcloneBrowser.ini`)

- Lookup, first existing file wins, no merging: next to Total Commander's
  `wincmd.ini` (`FsSetDefaultParams`), `%APPDATA%\GHISLER\`, the plugin
  folder. Never auto-created. Re-read on every operation (no reload needed).
- Encoding: UTF-8 (BOM optional), UTF-16 LE/BE with BOM, ANSI fallback.
- `[Settings]`: `RclonePath`, `RootName`, `PasswordTimeoutSeconds` (1800),
  `PasswordTimeoutResetOnUse` (no), `ListingCacheSeconds` (300),
  `ConnectionLog` (yes), `CsvSeparator` (the Windows list separator).
  `[Logging] LogPath`. `[Configs] <alias>=<file>`.
  `[Config: <alias>] PasswordCommand=`, `ServerModTime=` (remote name
  patterns, `*`/`?`, case ignored, `yes` = all: `--use-server-modtime`
  avoids S3's HEAD per object). The maintainer wants it in the plugin, not as
  `override.use_server_modtime` in rclone.conf: rclone used on its own keeps
  real times for copying and syncing. `NoModTime=` (patterns, `lsjson
  --no-modtime`, wins over ServerModTime), `ConnectTimeoutSeconds`,
  `LowLevelRetries` (fail fast while browsing), `DriveSkipGdocs`,
  `DriveSkipShortcuts`, `DriveSharedWithMe`, `DriveTrashedOnly`,
  `DriveExportFormats` (per alias: a second alias on the same file browses
  it differently), `VersionAt` (remotes offered as of a time; default: types
  s3 and b2, also behind an alias or crypt). Each maps to one option in
  `RcloneOptions` (`rclone_cli.c` writes it; export formats are re-checked there). Filters
  (`--exclude`, `--max-age`) are left out on purpose: rclone applies them
  after the backend sent the whole folder (only name filters spare S3's
  per-object HEAD, which ServerModTime/NoModTime already do). rclone already
  lists one folder with S3's `prefix=<path>/` and `delimiter=/`, so the
  folder's own prefix needs nothing from the plugin. The
  first occurrence of a key wins. Options reaching rclone are a fixed list;
  never pass free-form flags from the INI.
- Path settings: environment variables expanded (an unset variable is an
  error, not a literal), then a full path or one relative to the **plugin
  folder** (`LogPath` must be a full path) - never to the current directory, which follows the panel. Files
  must exist. An unusable setting is reported for its alias *before* rclone
  is started (`settings_error`, `check_config` in `main.c`).
- `rclone.exe` lookup: `RclonePath` exactly (never a fallback), else the
  plugin folder, else absolute `PATH` entries. Never `SearchPathW`, never the
  current directory. The binary must be absolute and a PE file.
- `PasswordCommand` has environment variables expanded once (so
  `%RCLONE_PASSWORD_COMMAND%` takes over the user's own; an unset one is an
  error), then is split the way rclone splits `--password-command`: a
  CSV record with `' '` as separator (Go `encoding/csv`): fields quoted with
  `"`, a quote inside written `""`, backslashes ordinary, no empty fields. A
  value naming an existing file is quoted for the user. rclone execs it
  without a shell (`2>nul` would be an argument) and captures its stderr.
- Inherited `RCLONE_*` variables never reach rclone; the user takes one over
  explicitly with `%VAR%` in a setting (`DefaultConfig=%RCLONE_CONFIG%`).
- The sample `src/TCRcloneBrowser.sample.ini` has everything commented out;
  `test_config` checks that it loads as "no configuration".

## 4. Navigation and rclone commands

```
\                         forget entry (while passwords are cached) + one folder per alias
                          + <alias>.rclone-config.url (made by the plugin, `config_link_make`)
\<alias>                  rclone listremotes --json      (only source "file"; valid names) + remotes.csv
\<alias>\<remote>[\...]   rclone lsjson --no-mimetype -- "<remote>:<path>"
F5 / F3 on a file         rclone cat -- "<remote>:<path>"  (after the kind is known, see below)
```

- Every run gets `--config "<file>"` (when set), `--ask-password=false` and
  `--use-json-log`, the subcommand, then `--` before the remote path. The
  allowed subcommands are exactly `version`, `listremotes`, `lsjson` (also
  `-R`, `--max-depth 2`, `--include` of one folder), `lsjson --stat` (also `--metadata`, `--hash`), `cat`, `size --json`,
  `about --json`, `config redacted [-- <remote>]`, `backend features -- <remote>:` and
  `backend versioning -- <remote>:[<bucket>]` (`lsjson`
  also with `--s3-versions --b2-versions`, and `--s3-version-deleted` only
  with those, never with a version-at time: rclone would then list a file
  deleted at that time as an empty one); add none that writes or listens.
  The maintainer's rule: a new command only when it provably never changes a
  remote or its settings (above all never switches versioning off).
  **`backend versioning` sets versioning when given one more argument** (rclone
  1.75.1 `setGetVersioning`: writes with exactly one): its command line is fixed in `rclone_bucket_versioning`,
  `RcloneOptions.version_at` is not passed to it, and `fake_rclone` prints
  `VERSIONING SET` for anything after the target, which the tests check.
  `--s3-version-at` makes rclone refuse writes but not backend commands.
- **As of a time** (`main.c`, `show_as_of`): the remote component
  `<remote> [YYYY-MM-DD HH.MM.SS[.mmm][ +HHMM]]` (no zone: local; rclone
  forbids `[` in remote names; `timestamp_parse_label`) adds
  `--s3-version-at` and `--b2-version-at` to every run below it, as UTC
  `...SS.mmm999999Z`: the end of the labelled millisecond, because rclone
  compares `LastModified.After(t)` and a backend may record finer than the
  millisecond rclone's version names carry. The dialog always writes the
  zone (the repeated hour at DST's end); a path whose remote is not
  offered (`check_as_of`) is refused with the reason. `Alt+Enter` inside a
  remote opens `IDD_AS_OF` (own dialog: RequestProc offers no buttons of the plugin's choosing), which goes there
  with `WM_COPYDATA "CD"` as in TCResticBrowser (Total Commander ignores
  `FS_EXEC_SYMLINK` from "properties"). Remote types come from
  `listremotes --json`, cached per file and remote with the listings; for
  type `alias`, `rclone_alias_target` asks `backend features`, which prints
  the remote behind it and its root, and the plugin goes by that type
  (`RemoteType`). Never read it from `config show`/`config dump`: they print
  secrets. `config redacted` masks the ones rclone knows, no more, so
  `rclone_remote_service` keeps a single allow-listed key (`provider`,
  `vendor`, `drive_type`) and never logs the output;
  `rclone_describe_remotes` (`remotes.csv`) likewise keeps `type` and, of
  `remote`, no options: a connection string may hold keys rclone does not
  mask. An alias may start inside a bucket, so its first path component is
  then no bucket (`RemoteType.bucket`). For type `crypt`, `resolve_crypt`
  follows `remote` in `config redacted` through alias and crypt
  (`rclone_storage_of`) to S3 or B2 and goes by that type
  (`RemoteType.crypt`): `backend features` stops at crypt, and `backend
  versioning` must run on the remote underneath. rclone decrypts versioned
  names; with `filename_encryption = off` the suffix comes behind the
  extension (`a.txt-v...`, `listing_version_split`).
- **A file and a folder of one name** (S3: `a.txt` and `a.txt/x`): both are
  listed, the folder first, but rclone given the path takes the file.
  `listing_cache_find` takes the file for copying and properties, the folder
  for entering. The folder is read through the one above, `lsjson -R
  --max-depth 2 --include "/a.txt/**"` (`lsjson_arguments`), once the path
  turned out to list only a file of its own name. `<file>\` is then that
  folder, so the versions are shown in `[versions]` only, where the file
  wins; a stored file named like a version (`a.txt/latest a.txt`, an
  uploaded folder of versions) is a file of its own (`real_file_operation`).
- **Empty folders**: rclone filters files by version-at but not folders (S3
  `CommonPrefixes`, any version below counts), so `drop_empty_folders`
  removes those without a hit in one `lsjson -R --no-modtime` of the folder
  (`rclone_folders_holding`, ended at the last hit). Unknown after 5 s: all
  stay. Not for the buckets at a remote's root. The same for `[deleted]`,
  with the versions: a hit is an earlier version whose latest is not listed
  right before it (`listing_entry_deleted`).
- **Versions of a file**: a file's path used as a folder (`<file>\`, as in
  TCResticBrowser) lists `lsjson --s3-versions --b2-versions
  --use-server-modtime` of its folder, keeping `listing_version_of` matches
  (rclone's `-vYYYY-MM-DD-HHMMSS-mmm` before the extension, UTC), named
  `<label with ms and zone> <file>` and `latest <file>`. That the path is a
  file comes from the parent's cached listing, else `list_operation`
  (`names_file`). Only s3/b2 types offered by VersionAt (`versions_offered`).
  Copying a version is `cat` of the file with `--s3-version-at` at the version's time;
  a version name is trusted only from a cached listing marked `versions`,
  else after `lsjson --stat` shows its folder is a file. rclone refuses
  `--s3-versions` with `--s3-version-at` (`format_options` too). S3 deletion
  markers come as empty versions (`isDeleteMarker` is a pointer to 0), so
  on S3 the folder is listed twice, with and without `--s3-version-deleted`
  (`add_deletion_markers`: empty versions only the second has); named
  `<label> (deleted) <file>`, copied as an empty file. B2 skips hidden files in every
  listing (`itemToDirEntry`): no deletion time there. A path `<file>\` that
  no longer exists falls back to its versions when it has any.
- **Deleted files**: the remote component `<remote> [deleted]`
  (`WfxParsedPath.deleted`, versions_offered only) lists a folder with
  `rclone_list_versions(file NULL)`: the folders holding some and each file without a
  latest version, as its newest version (`ftCreationTime` = that version's
  time, what F5 copies with version-at; `ftLastWriteTime` = the newest
  marker after it, else the version's). Kept in the listing cache like any
  folder; F5 without it lists the file's versions again
  (`latest_earlier_version`).
- **Files with earlier versions**: `<remote> [versions]`
  (`WfxParsedPath.history`, `history_operation`) lists such files as folders,
  marked in `dwReserved1` (`HISTORY_FILE_MARK`) in the cached listing; a path
  not in the cache is a file when it has versions. Below a file it is the same
  listing as `<file>\`. A deletion marker is copied as an empty file (an
  error would stop the copy of a whole folder at each one); one not in the
  cache is looked up first.
- **Made files** `versions.csv`, `deleted.csv`, `remotes.csv`
  (`made_file_operation`, `csv.c` after TCResticBrowser): added to listings by
  `add_made_file`, marked `MADE_FILE_MARK`, made anew at every copy. A remote's
  own entry of the name wins, also when nothing is cached (`MadeFile.real`).
- **Properties dialog** (`IDD_AS_OF`, `show_as_of`): details of a file from
  `lsjson --stat --metadata` (`--hash` only for `type_stores_hashes`: local
  and sftp compute hashes by reading the file), formatted and sanitized by
  `listing_format_details` (portable, fuzzed: controls, bidi and invisible
  characters become `?`, values cut at 1 KB). `Size`/`Space` run `rclone size`/`about` on a
  worker thread (`PropsJob`) that never prompts for a password
  (`run_with_password_ex`, may_prompt FALSE: TC's RequestProc belongs to its
  thread); the dialog joins it before returning without pumping messages, so
  the worker never calls LogProc itself (`t_BackgroundThread`: `conn_log`
  defers). The dialog opens on every
  remote; where as-of is not offered (also in an S3 bucket that never had
  versioning, with the versions and deleted files) the note says why and
  Close is the default. The `rclone lsl` line at the bottom (`props_command`) is only text
  for the user, never run; paths are untrusted there, so `listing_shell_safe`
  must hold for every part (cmd.exe and PowerShell). Whether `--config` is
  needed is worked out in `config_to_name`: `rclone config paths` would create
  `%APPDATA%\rclone`.
- **Remote names** are validated (`listing_remote_name_valid`): ASCII
  letters, digits, `_ . + @ -` and spaces (non-ASCII left to rclone), no
  leading `-` or space, no trailing space, so on-the-fly backends
  (`:s3,provider=...:`) and connection strings never reach rclone; never a
  single ASCII letter (rclone on Windows reads `C:` as the drive). Path
  components must pass `listing_name_usable` (separators, invalid UTF-8,
  only dots and spaces, 766+ bytes are refused); names that fail are left
  out of listings. They may hold controls and bidi characters: the details
  text replaces those (`hides_text`), the log flattens line breaks,
  `go_to_folder` refuses controls (`\r` ends a "CD" path), and a copy's
  whole local path must pass `config_is_plain_local_path` (TC creates the
  folders of a copied folder from remote names).
- **Listing cache** (`main.c`): FsFindFirstW shows a folder entered again
  from the last 16 listings while younger than `ListingCacheSeconds`, if read
  from the same configuration file. Total Commander does not announce a
  refresh; the same path asked for twice in a row (`g_LastListed`) is taken
  for one and always runs rclone. Normal navigation never repeats a path
  (checked in a real Total Commander log). Dropped with passwords.
- **A file is never `cat`-ed before it is known to be a file**: `rclone cat`
  of a folder writes all files below it. The kind comes from the listing
  cache (the folder Total Commander just listed, `ListingCacheSeconds`) or
  from `lsjson --stat`. `lsjson` of a file path lists the file itself; a
  listing of exactly one non-folder named like the path's last component is
  checked with `lsjson --stat` and refused (`ERROR_PATH_NOT_FOUND`) when it
  is a file without a folder of its name beside it. The remaining race (a folder replaced by a file between stat and
  cat) only yields wrong content in a local file, which is accepted.
- **Failure classification** (`rclone_cli.c`), from the JSON log on stderr:
  a critical "Failed to load config file" means PASSWORD_NEEDED ("not allowed
  to ask for password"), WRONG_PASSWORD ("unable to decrypt configuration")
  or a generic failure; exit codes 3/4 and "didn't find section in config
  file" mean PATH_NOT_FOUND. The message shown is the critical line, else the
  error line, else the first message.
- Minimum rclone version: **1.75.1**, the version CI pins and tests besides
  the latest release (the maintainer's choice; technically `listremotes --json`
  needs 1.68.0); `rclone version` is read once per exe path, size and modification time. A program that does
  not print `rclone vX.Y.Z`, or does not answer in `VERSION_TIMEOUT_MS`, is
  refused (fail closed); ESC cancels the check (`check_config`).
- Copies go to a temporary `~rc<thread>.tmp` (`CREATE_NEW`) next to the
  target and replace it only on success (`MoveFileEx`); the time comes from
  the listing. A copy's timeout is one of inactivity, that of every other run
  counts from its start. `rclone cat` of an S3/B2
  object deleted since the listing exits 0 with no output (the path is
  taken for an empty folder), so a file listed with a size above 0 that
  yields no byte is not found (`expect_data`), never an empty copy.

## 5. Processes, environment and passwords

- `CreateProcessW` hidden, suspended, inside a job object with
  `KILL_ON_JOB_CLOSE` (helpers rclone starts - a password command, ssh - end
  with it; only when rclone exits by itself with a `PasswordCommand` set does
  `close_job` lift the limit, so that `gpg-agent` stays; `BREAKAWAY_OK` is no
  substitute, GnuPG 2.5 does not ask for it), `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` (only the pipes are
  inherited), stdin is `NUL`, working directory is rclone's own folder. The
  read loop ends when the process exits, not on EOF.
- **Environment:** every inherited `RCLONE_*` variable is dropped (rclone
  reads each as an option or a remote definition). The password goes in as
  `RCLONE_CONFIG_PASS`, a command as `RCLONE_PASSWORD_COMMAND`; never on the
  command line. The environment block is wiped (`SecureZeroMemory`) right
  after `CreateProcessW`.
- **Password sessions** (`main.c`): 8 slots in `VirtualLock`ed pages excluded
  from Windows Error Reporting dumps, each password encrypted with
  `CryptProtectMemory(SAME_PROCESS)`, generation-checked; wiped on timeout
  (thread-pool timer), on the forget entry, on `FsDisconnectW`, on `FsInitW`
  and at unload. Only **typed** passwords are cached, and only after rclone
  proved them right (`password_proven`). Flow: run without a password, prompt on
  PASSWORD_NEEDED, at most 3 attempts; a cached password that is refused is
  forgotten. Forgetting a password also drops that alias's listings. A
  password typed before "forget all"/Disconnect and proven after it is not
  cached (`g_ForgetCount`).
- Deferred connection-log lines (callers holding a lock, the timer) run on
  the thread pool holding a module reference (`GetModuleHandleExW` +
  `FreeLibraryWhenCallbackReturns`), so the DLL cannot unload under them.

## 6. Source tree

| File | Role |
| --- | --- |
| `src/main.c` | WFX entry points, path routing, password sessions, listing cache, connection log |
| `src/config.c` | INI lookup and parsing, `[Config: <alias>]`, `rclone.exe` resolution, `PasswordCommand` splitting |
| `src/rclone_cli.c` | Process launch, environment, pipes, timeouts, failure classification, the commands |
| `src/csv.c` | Portable C11: CSV fields (RFC 4180, no formulas) |
| `src/listing.c` | Portable C11 (no Win32): `lsjson` stream and items, `listremotes --json`, name validation, version names, details/`size`/`about` output |
| `src/json.c`, `src/timestamp.c` | Portable: strict JSON reader with arena; RFC 3339 to FILETIME ticks, "as of" labels and rclone's version time |
| `src/log.c` | Optional diagnostic log (UTF-8, appended) |
| `src/TCRcloneBrowser.def` | The 15 exports; `test_plugin_dll` asserts the exact surface |
| `src/pluginst.inf` | `version=` is the single source of the version (`version.h.in`) |

## 7. Build, hardening and tests

- `build.cmd` (x64 + x86 Release, all tests, `dist\TCRcloneBrowser.v<ver>.zip`)
  and `build.cmd check` (Debug with CRT leak checks, `/analyze`, ASan).
  Pinned toolchain: `EXPECTED_VS`, `EXPECTED_CL`, `CMAKE_T`, `CMAKE_SDK` in
  `build.cmd`, `.vsconfig`, the CI workflow and
  `setup-build-environment-example.cmd` - bump them together.
- MSVC: `/W4 /WX /we4013 /permissive- /GS /utf-8 /Brepro`,
  `/experimental:deterministic`, `/pathmap`, linker `/BREPRO /DYNAMICBASE
  /NXCOMPAT`, static CRT. Imports only (tested) `KERNEL32.dll`, `USER32.dll` (the
  dialog) and `CRYPT32.dll`;
  CMake replaces the default import list with `kernel32.lib`, so name every
  other library on the target that needs it. Keep functions below the 16 KB
  stack of `/analyze` C6262 (large buffers `static`), initialize structures
  filled by a call (C4701), check `wcschr` results (C6011).
- Tests (`src/tests/`): `test_json`, `test_listing` (portable), `test_config`,
  `test_rclone_cli` (with `fake_rclone.exe`, whose behaviour is chosen by the
  path `fk:<mode>`), `test_plugin_dll` (loads the DLL like Total Commander,
  with the fake and the real rclone). The live parts need `tmp\rclone.exe`
  (git-ignored; `[SKIP]` without it); CI fetches it pinned by SHA-256 as
  `PINNED_RCLONE_*` (the minimum version), and the job `rclone-latest` runs
  the rclone tests again with rclone's latest release, checked by the pinned
  signing key (the maintainer's rule: always test both) - **never name an
  environment variable `RCLONE_*`** in CI or tests, rclone reads them as options.
- Fuzz targets `fuzz_json.c`, `fuzz_listing.c` (libFuzzer, clang); CI runs
  the portable tests under ASan/UBSan on Linux and fuzzes each for a minute.
- On Linux the whole suite cross-builds with the llvm-mingw toolchain and
  passes under Wine (a 64-bit prefix with WoW64 runs both builds), live tests
  included with the Windows `rclone.exe`; `/analyze` and ASan still need
  Windows. llvm-mingw misses MSVC-only errors: never use the CRT functions
  MSVC deprecates (`strcpy`, `sprintf`, `getenv`... C4996; portable files
  use `memcpy`/`snprintf`), initialize what one of several calls fills
  (C4701), never `memset`/`memcpy`/`free` an array of pointers to const
  without a cast (C4090), and before committing run clang with `-Wshadow
  -Wshorten-64-to-32 -Wimplicit-int-conversion -Wconditional-uninitialized
  -Wframe-larger-than=16000` (no `-O`: with `-O1` inlining puts
  `FsExecuteFileW` above it) over every file, tests
  included (`/analyze` covers them). `/analyze` does not look into callees: a NULL test hidden in
  a helper function is not seen (C6387, hence the `has_text` macro), and a
  freed pointer passed to a function that refills it still counts as freed
  (C6001: set it to NULL after `free`). Wine reuses process IDs quickly: per-PID scratch folders must be
  emptied before use.
- Text files are checked out with CRLF (`.gitattributes`, git stores LF); code is in
  English; no third-party code is vendored.
